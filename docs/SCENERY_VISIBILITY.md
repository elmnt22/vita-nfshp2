# Precomputed scenery visibility

The authored VisibleZone lists choose whole sections. Within them, roughly half of
the scenery drawn from the road is behind other scenery. `scenery_vis/<signature>.bin`
lists, per camera cell, the instances that can be skipped.

## At run time (`indep/src/scenery.cpp`, `SceneryResources::Visibility`)
- Loaded with the track, about 0.4-1.5 MB each. Vita: `ux0:data/NFSHP2/scenery_vis/`, then
  `app0:scenery_vis/` (in the VPK). PC: only when `HP2_SCENERY_VIS=<folder>` is set.
- The signature is a hash of the authored instance placement, so a list cannot be
  applied to other scenery. 22 and 25 share one; their list is the intersection.
- Used for the main view and the rear-view mirror, on normal cameras only (field of
  view 13000 or wider, not steep). No file, no cell, zoomed/cinematic camera: draw everything.
- Off switch: create `ux0:data/NFSHP2/scenery_vis_off.txt`.
- Log: `render.scenery_vis_file` at load, `render.scenery_vis` every 600 main views.

## Making the lists (PC, `tools/scenery_vis/`)
`baker.patch` (on top of this feature) adds a baker to a PC build. It is not part of the game. It flood-fills
the ground reachable from the road on an 8-unit grid, adds points just past open edges,
and looks from 1.0, 2.8 and 5.5 units up in four directions. A Vulkan occlusion query per
instance reports what is visible. Smashables, animated plants, direction-only barriers and
signs that turn in reverse races never count as cover, so one list serves both directions.
`bakeall.py <track>...` bakes, `lists.py` builds and scores a list, `spot.py` records
player-camera test views. `touchup.py` then puts back
anything those recordings really saw, in that cell and its neighbours (about 1% of entries);
it catches views that fall between baked points, and writes the shipped files. The scripts expect a PC build of the patched tree in `bw/` beside them. Set
`HP2_NATIVE` to the folder that holds `data_pal/ZZDATA.BIN` and `build-win/Saves`.
Rebake if scenery LOD or the player cameras change.

## Results (2026-12-23)
- Vita, track 21, demo driver with the camera held behind the car, one run each: late frames
  0.27% -> 0.06%, gather 13.3 -> 10.5 ms, main 21.2 -> 18.8 ms.
- Vita demo bench (about a third of views use lists; earlier lists), one run each:
  21 2.30 -> 1.47%, 24 2.37 -> 1.40%.
- PC, player-camera views (demo driver, chase camera), every race. Before the touch-up the
  worst view in each race lost 19 to 7,518 pixels; at most 0.2% of views lost over 50.
  After it these recorded views lose nothing, by construction. Holdout (22 and 25 share
  scenery): fitted on one and scored on the other, worst view 32 pixels, none over 50.
- Not yet tested: loading from `app0:`, reverse races on a Vita, the touched-up lists on a Vita.

| Race | Views | Scenery draws removed |
|---|---|---|
| 11 | 15082 | 24.9% |
| 12 | 10720 | 27.5% |
| 13 | 15822 | 32.1% |
| 14 | 18165 | 25.2% |
| 15 | 19168 | 26.0% |
| 16 | 18975 | 32.0% |
| 21 | 10288 | 42.3% |
| 22 | 20331 | 41.3% |
| 23 | 13341 | 51.3% |
| 24 | 7936 | 44.6% |
| 25 | 21717 | 39.3% |
| 26 | 13946 | 52.1% |
| 31 | 20192 | 22.3% |
| 32 | 17269 | 33.5% |
| 33 | 14338 | 24.3% |
| 34 | 19842 | 21.6% |
| 35 | 13677 | 33.7% |
| 36 | 20417 | 24.4% |
| 41 | 15479 | 33.6% |
| 42 | 14298 | 33.8% |
| 43 | 12265 | 40.0% |
| 44 | 9876 | 33.6% |
| 45 | 11540 | 34.1% |
| 46 | 10018 | 40.2% |
| 61 | 16625 | 24.5% |
| 62 | 9372 | 45.8% |
| 63 | 9071 | 30.6% |
| 64 | 15787 | 23.9% |
| 65 | 11832 | 46.6% |
| 66 | 8831 | 30.7% |
