# Plan: heavy-area fps, six items (2026-12-10)

Status: DONE 2026-12-11 (see Results at the end). Was: PLAN, approved unattended. Follows `PLAN_30FPS_2026-11-24.md` and the 11-28 review (c8d486a9).

## Where we are

- 30 fps lock. Late flips: track 21 about 2.0%, track 45 about 0.8%. Uncapped heavy replay is about 43 fps.
- The limiter is the game thread on core 0. In the track 21 heavy window, update plus capture is 33-40 ms:
  - scenery capture about 11 ms (traverse about 4, emit about 6);
  - collision 7-12 ms (participants 3.8, queue 4.7, resolve 2.2, find 1.1);
  - cars about 6 ms;
  - effects about 4 ms.
- Cores 1 and 2 are near saturation: render 80%+, GL 30-40%, helpers about 20% each, audio out about 17%.
- The exact-trick list from the 11-28 review is used up. Clocks are already at the maximum (444/222/222/166).

Target: no window over 33 ms on the game thread. That means cutting about 5-8 ms from the heavy windows, and getting rid of the race GO and first-mirror hitches.

## Rules (unchanged)

- Exact items first. Each one gets a PC verify harness with 0 mismatches and its own off switch (`*_off.txt` on Vita, an env var on PC).
- Each item gets its own Vita A/B: the demo bench on tracks 21/45 (late-flip %) plus the race replay (`padrec_synth64`). Commit only gains, and record no-gos in memory.
- Vita runs only on the user's go. Check the Vita lock first (`E:\vita_lock.txt`).
- Visual cuts (item 6) are opt-in toggles until the user has seen each one and picked.

## Step 0: baseline and census (PC plus one Vita run)

1. Build the current HEAD (48f9f708) with the current profile: this is the baseline eboot. Bench 21, 45 and the replay with `thread_cpu.txt` and `diag_fine.txt`.
2. New census counters (diagnostic, off by default), so the expected gains below can be checked before code is written:
   - **Terrain scan:** `surface->polygonCount` per `collisionSystemFindTerrainPairsBody` call, the number that pass the XY test (`collisionKindStats[17]`) and µs per call.
   - **Scenery walk:** nodes visited, leaves tested, and leaves that pass, per view. This tells whether walking the tree or testing leaves dominates.
   - **Race start:** the drain time at the GO cut (`resource.unload.drain`, already present) and a per-phase split of the first mirror frame (scenery, particles, skids, gather first-use).

## Item 1: PGO retrain (small, about half a day plus 1 Vita run)

The profile in `build-vita-pgo/profile-data` dates from 2026-11-24/25. Everything since (the 11-28 review items, controls, the #9/#10 fixes) builds with a stale profile.
- Build `build-vita-pgogen`. Train on the replay plus demo `21 1` and `45 1`. Merge with `gcsplit.py` and `gcov-tool merge` (the Windows stdin text-mode issue applies). Keep the old profile as `profile-data.r5`.
- A/B: new profile vs old profile.
- **Repeat the retrain after items 2-4 land**, as the final step.

## Item 2: race-start hitches (exact, about 1-1.5 days, 1-2 Vita runs)

### 2a. GO cut: retire PRERACEANIM after the frame instead of draining
- Now: `UnloadResourceFile("GLOBAL\\PRERACEANIM.LZC")` (`racecoordinator.cpp:928-938`) reaches `resourceloader.cpp:777`. That calls `NativeDrainRendering()`, which waits for the whole pipelined frame (`FinishFrames`, `src/vita/main.cpp:478`). It then frees model, animation and collision data (787-813). About 32 ms.
- Change: when a file has no outstanding I/O, move its owners (`data.shared`, `modelData`, `animationData`, `damage`, `collisionObjects`, camera groups) into a "retire after Complete" list on the frame in flight. This follows the existing `EcstasyFrame::RetireStripAfterCompletion` (`Ecstasy.hpp:1176`). The bindings and lookup tables are unlinked right away, as now, so the game cannot see the file. Only the bytes the in-flight frame may still read live one frame longer.
- Textures already outlive their owner through the retire stamp (`textureOwnerDeaths`/`OwnersAlive`), so no change is needed there.
- Restrict it to the cases the audit proves safe: PRERACEANIM first, then any other unload on the race path. Other unloads (track change, Quit Race) keep the drain.
- Safety:
  - Audit everything the frame borrows from the file (strips, model pointers, skin data). Driver animations are already cleared before the unload.
  - On PC, add a debug mode that poisons the retired bytes after `Complete()` and asserts no read happens before it.
  - Off switch `unload_drain.txt` restores the drain.
- Memory: the file is held for one more frame (a few MB at most), which fits the current headroom.

### 2b. First mirror frame (about 44 ms) prewarm
Do the first-use work behind the loading screen or the first displayed frame, alongside the existing half-res and sun-query prewarm (`ecstasy_gl.inc:2588-2610`):
- Create the mirror target with `EnsureTarget(7, …)` in the prewarm.
- Pre-create `AsyncSceneryFrame(0)` and `(1)` with reserved command capacity (their vectors grow from empty now).
- `sceneryFirstRecords.reserve` and resize at track load instead of lazily (`ecstasy_gather.inc:331`).
- Touch the helper threads' `thread_local` skid slot at boot.
- If the census shows that the mirror's first-use textures or geometry dominate, add the backward-facing PVS sections of the start grid to the texture prewarm list (it is per-pack fair already).
- Exactness: these only move allocations and uploads earlier, so commands are unchanged. Verify with the command-compare harness on PC. Off switch `mirror_prewarm_off.txt`.

## Item 3: collision (exact, about 2-3 days, 2 Vita runs)

### 3a. Terrain candidate grid
- Now: `collisionSystemFindTerrainPairsBody` (`collisionbody.cpp:1084`) loops over every polygon of the surface for each moving shape, and tests XY bounds on each.
- Change: at track load, build a uniform 2D grid per `TerrainSurface`. Each cell lists polygon indices in ascending order.
- Query:
  - Collect the indices from the cells the shape's XY box covers.
  - Merge them in ascending index order and remove duplicates, so the polygon order is the original one.
  - Then run the same tests unchanged (XY overlap, resident check, plane crossing, 48 cap) and the same `encoded` insertion sort. The result is the same set in the same order, so it is bit-exact.
- Cell size from the census (aim for about 4-16 polygons per cell). Surfaces are static per track, so the grid is built once. Check that nothing edits `surface->polygons` at runtime.
- Verify: `HP2_VERIFY_TERRAIN_GRID=1` runs both scans each call and compares the candidate list. Off switch `terrain_grid_off.txt`.
- The gain depends on the census. If polygonCount is small (fewer than about 200), this is a no-go and I'll say so.

### 3b. Queue stage (the 4.7 ms phase)
- The witness walk and memo are already tight (memo gate, prefetch, transform caches). The RNG must be consumed in serial order, so walks cannot be reordered.
- Candidate: an exact separation early-out before the V-Clip walk in `collisionPairQueueContact`.
  - Test whether the two shapes' bounding spheres or OBBs are separated by more than the contact distance at both bisection endpoints.
  - This is exact only if the walk's result in that case is provably "separated with no RNG draw and no witness change". The witness warm-start is carried over, so the skip must also leave `pair->witness` exactly as the walk would.
  - Prove it with `HP2_VERIFY_QUEUE_SKIP`, which runs the walk anyway and compares witness, RNG and result with memcmp. If the walk changes the witness while separated (likely: it moves toward the closest features), this item is a no-go. I'll measure that first and report.
- Fallback candidate: a pair census to see which pair class (car-car, car-terrain) dominates the queue, then hoist work out of that path only.

## Item 4: scenery walk flattening (exact, about 2-3 days, 2 Vita runs)

In `indep/src/scenery.cpp`, `SceneryResources::Render` (711):
- **Flatten once at track load.** Sections and `cullNodes` are immutable after the constructor.
  - Build per-section SoA arrays: node boxes as float min and max x/y/z, child ranges, and per-instance float bounds.
  - This removes the int16-to-float conversion that the `classify` lambda (780-786) does on every leaf visit.
  - Runtime-mutable data stays live and is read from the instance as now: flags (0x10 set by `fernflattener.cpp`/`smokeable.cpp`, 0x100), `nearDetailState`, model levels and replacement.
- **4-wide leaf classification.** Gather the leaves of a partial node into groups of 4 and classify them with one NEON pass.
  - It keeps `ecstasyClassifyBounds`' exact corner order (base plus X/Y/Z edges) and no FMA.
  - Each lane's result must equal the scalar classifier's. Check with `selftest.cpp` extended to the 4-wide form, plus `ecstasySceneryLeafVerify` on device.
  - Leaves are still evaluated in the original order after classification, so the LOD hysteresis and the near-detail writes keep their order.
- **Node walk.** A child is re-classified only when its parent's clip is 1. Batch the children of a partial node 4-wide the same way.
- Verify: the walk-verify (`ecstasySceneryPrefetch=2`) and `HP2_VERIFY_EMIT_RUNS` on PC (draw list and commands identical). Off switch `scenery_flat_off.txt`.
- Expected 1.5-3 ms in heavy windows (traverse is about 4 ms). The step 0 census decides whether nodes or leaves come first.

## Item 5: vitaGL removal, then the mirror job on core 2 (about 5-7 days, 6-9 Vita runs)

### 5a. vitaGL removal
Do it exactly as in `docs/VITAGL_REMOVAL_PLAN.md` (steps 0-5).
- Open question for the user, carried over from that plan: is a compile-time fallback (`HP2_VITA_GXM=OFF`) acceptable instead of `gxm_off.txt`?
- On its own it is expected to free GL-thread time on core 2 (render-side submit 4.6 drops to about 2-3 ms) and memory, but not to fix slow frames.

### 5b. Mirror scenery job pinned to core 2
- Now: the async mirror job (task 0, `ecstasye.cpp:5330-5367`) can be claimed by either helper. Helper 0 is on core 1, already saturated by render, so the job often waits or main runs it inline (`FinishMirror`, 5283).
- Change: an exact-slot claim, so task 0 goes only to helper 1 (core 2). Particle prepares (tasks 1-4) stay on any helper. Raise helper 1's running priority during the mirror job, but keep it below audio out (96). That is the 11-24 lesson that low-priority threads sharing a mutex need a boost; the job takes no game mutex, so this needs checking.
- Then, only if 5b gains: move more of view 3's capture (skids, the movers' world tail) onto the same job, using the same merge-at-fixed-position mechanism. Verify with `AsyncSceneryCommandsEqual` (`HP2_ASYNC_MIRROR=2`).
- Off switch `mirror_core2_off.txt`.
- This item depends on 5a. Without the GL thread's 30-40% load, core 2 has room.
- Why this could work now when the 11-21 gather-lane test failed: that test ran the job while core 2 still hosted the GL thread.
- Expected gain: maybe 2-5 ms in mirror-on windows. This is the least certain number in the plan.

## Item 6: visual cuts (opt-in toggles, about 1 day plus 1-2 Vita runs; each needs the user's pick)

Each one is a separate option file, default OFF, measured alone on the replay. The user then looks at each and picks what becomes default.

| Cut | Where | Notes |
|---|---|---|
| 6a. No specular on AI cars | `care.cpp:1325-1329` (`reducedDetail`) plus the strip flag mask at `ecstasye.cpp:4739-4743`. A new caller bit clears 0x40. | Removes the follower `SolidSpecularStrip` draws for opponents. Reduced AI already drops the env map, driver and sun shadow, so this fits the same LOD. File `ai_specular_off.txt`. |
| 6b. Single-pass specular | Specular is a follower draw per 0x40 strip (`ecstasye.cpp:3549-3555`, gather `ecstasy_gather.inc:1175`). Fold it into the base draw as a second texture (SpecularFalloff) in one shader variant. | Fewer draws and commands. Not bit-exact: the blend of the two passes is approximated in-shader, so it is listed as visual. Bigger job (new shader key, about 1 day). File `spec_single.txt`. |
| 6c. No skids in the mirror | `ecstasye.cpp:5482-5497` runs `RenderSkids` for every view `i<4`. Skip it for view 3. | Smallest look change. File `mirror_skids_off.txt`. |
| 6d. Simpler AI shadows | The sun hull shadow is already skipped for reduced AI (`care.cpp:1436`). What remains is the road blob (`care.cpp:1156+`), always drawn for AI and in every view. Option: no AI blob in the mirror, or a blob without the terrain conform. | Smallest gain of the four. Measure first, and drop it if it is under 0.2 ms. File `ai_blob_simple.txt`. |

Half-rate mirror stays off the list (rejected earlier).

## Order and size

| # | Step | Days | Vita runs | Depends on |
|---|---|---|---|---|
| 0 | Baseline + census | 0.5 | 1 | none |
| 1 | PGO retrain | 0.5 | 1 | 0 |
| 2 | GO retire + first-mirror prewarm | 1-1.5 | 1-2 | 0 |
| 3 | Terrain grid + queue early-out research | 2-3 | 2 | 0 census |
| 4 | Scenery flatten + 4-wide classify | 2-3 | 2 | 0 census |
| 5 | vitaGL removal, then mirror on core 2 | 5-7 | 6-9 | 5a before 5b |
| 6 | Visual cut toggles | 1-2 | 1-2 | none (user picks after) |
| 7 | Final PGO retrain + 17-track 30 fps sweep | 0.5 | 1 | all |

Total about 13-18 working days. Items 2-4 are independent PC work and can run before 5. Item 5 is long, but its Vita runs can batch with the other A/Bs.

## Expected result (honest range)

- Exact items 1-5: about 4-10 ms off heavy-window game-thread time, plus the two race-start hitches gone.
- At the low end, track 21 drops from about 2% to about 1% late. At the high end, heavy windows stay under 33 ms and late flips are near the noise floor (about 0.3%).
- Visual cuts 6a-6c: perhaps another 1-3 ms, depending on what the user picks.


## Results (2026-12-11)

- 5a vitaGL removal: own GXM layer is the default (f15500e2). Device: GL thread 5.4 -> 3.8 ms on track 21,
  replay 45.2 -> 46.0 fps uncapped; all 10 GXP variants byte-identical to vitaGL's. `-DHP2_VITA_GXM=OFF` keeps vitaGL.
- PGO retrained on the GXM build (3 streams: d21, d45, race replay). Neutral to slightly better:
  21 1.57% (avg of 2) vs 1.60%, 45 0.58% vs 0.65%, replay 0.08% vs 0.11% late. Kept.
- Race GO hitch fixed (7cdcb709); terrain scan prefetch exact (29f48f2a).
- No-gos: terrain grid, scenery flatten, mirror on core 2, road blob shadow, AI specular off, 3b early-out.
  6b single-pass specular skipped (25-98 draws/frame, too small).
- 30 fps sweep, demo bench 232 s each, late-flip %:

| Track | 11 | 12 | 13 | 21 | 22 | 23 | 24 | 31 | 32 | 33 |
|---|---|---|---|---|---|---|---|---|---|---|
| late % | 0.30 | 0.19 | 0.08 | ~1.57 | 0.16 | 0.24 | 1.35 | 0.11 | 0.17 | 0.13 |

| Track | 41 | 42 | 43 | 45 | 61 | 62 | 63 | 64 |
|---|---|---|---|---|---|---|---|---|
| late % | 0.14 | 0.57 | 0.11 | 0.58 | 0.13 | 0.30 | 0.19 | 0.09 |

Heaviest remaining: 21 and 24 (both ~1.4-1.6% late); every other track is under 0.6%.
