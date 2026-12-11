# Plan: remove vitaGL completely (2026-12-09)

Status: PLAN ONLY, not started. Follows `GXM_BACKEND_PLAN.md` (Stage A, 2026-11-21).

## Goal and expectations

- Goal: the Vita build links no vitaGL. Our own GXM layer handles init, memory, display, shaders, textures, render targets, clears, queries and screenshots.
- Why:
  - The same approach as the other ports (Underground 2 is moving off vitaGL too).
  - Memory comes back from vitaGL's pools. HP2 has hit out-of-memory before (the track 64 freeze, the Quit Race crash).
  - No more vitaGL quirks: the 16-bit attribute offset overflow, `glClear` ignoring the colour mask, stencil quads for scissor, the forked patch.
- What NOT to expect: fewer slow frames. The 2026-11-21 test with zero submit cost moved over-41.7 ms frames only 53 -> 52. Expected gains:
  - Render thread: 4.6 ms down to about 2-3 ms per frame.
  - Memory: some megabytes freed (measured in step 0).
  - GPU: slightly less work from clears and scissor.

## Where vitaGL is still used (census 2026-12-09)

All rendering is in `src/ecstasy/ecstasy_gl.inc` (264 GL calls) plus init in `src/vita/main.cpp`. There is no other GL code. FMV is skipped on Vita (`skipMovies = 1`), so there is no movie path to port.

| Area | Now (vitaGL) | Replace with |
|---|---|---|
| Init | `vglInitExtended`, `vglSetParamBufferSize` (32 MB), `vglUseExtraMem(GL_FALSE)` | `sceGxmInitialize` + context + shader patcher, 32 MB parameter buffer |
| Display | `vglSwapBuffers`, `vglSetDisplayCallback(FlipCallback)`, `vglWaitVblankStart`, `vsync_interval` | 3 display buffers, display queue, flip callback that waits for vblank (keeps the 30 fps lock and `fps_uncapped.txt`) |
| Memory | `vglMemFree`/`vglMemTotal` (VRAM/RAM/PHYCONT/BUDGET), vitaGL's RAM pool (12 MB + 120 MB threshold) | our own CDRAM, uncached LPDDR and phycont allocators with the same stats lines |
| Shaders | GLSL uber-shader (`kGlVertexShader`/`kGlFragmentShader`, about 200 lines) plus sun-query and half-res shaders, built by vitaGL's GLSL->Cg path, `glProgramBinary` cache | the same shaders hand-ported to Cg once, compiled at runtime with SceShaccCg (vitaShaRK), GXP cache on ux0 keyed by source hash |
| Programs | `vglHp2ProgramInfo` hands GXPs to the direct path | our patcher IDs; vertex programs per (key, stream layout), fragment programs per (key, blend, colour mask), already cached in `GxmSetup`/`GxmFragment` |
| Buffers | `GlMappedBuffer` (`glMapBuffer`), `vglHp2UseBuffer` | our own mapped blocks and per-frame rings with notification fences |
| Uniforms | `vglHp2ReserveUniforms` | `sceGxmReserve{Vertex,Fragment}DefaultUniformBuffer` |
| Textures | `glTexImage2D`, `glTexParameteri`, `vglHp2UseTexture` | `sceGxmTextureInit*` in CDRAM, sampler state on the texture, deletes fenced by notification |
| Render targets | FBOs: mirror/offscreen targets, half/quarter-res particle target, `vglTexImageDepthBuffer` | `sceGxmCreateRenderTarget` + colour surfaces; depth-as-texture from the depth surface |
| Clears | `glClear` (full-screen draw + state restores) | depth/stencil background values, plus our own clear quad only where colour must be cleared |
| Scissor | stencil quads | `sceGxmSetRegionClip` (tile-aligned), stencil only for unaligned rectangles |
| Sun queries | `glBeginQuery(GL_SAMPLES_PASSED)` | visibility buffer + fragment notification |
| Screenshots | `glReadPixels` | read the colour surface after a notification wait (`shots.txt` unchanged) |
| Direct-path hooks | `vglHp2Sync`/`vglHp2Invalidate` around vitaGL draws | removed (only one owner of GXM state) |
| Leftover GL draws | vitaGL draw path behind `gxm_off.txt`; frontend/HUD draws that go through it | everything goes through the direct path |

## Steps

### 0. Baseline (Vita, about half a day)

1. Memory census: log every vitaGL pool (free and total VRAM/RAM/phycont) at boot, in the frontend, and at peak on tracks 21, 45 and 64. This is the memory that comes back, and it sets the new budgets.
2. Reference screenshots with the current build (`shots.txt` at fixed race-replay frames). Take a control run of the same build first to measure noise. Cover a city, a canyon and a forest track, the mirror, half-res smoke, sun flare, HUD, menus, loading screens and the pause menu.
3. Bench baseline: race replay plus `24 1`. Record `intervals_over_42ms`, GL thread ms, and late % on tracks 21 and 45.
4. List which draws still go through vitaGL in a frontend and a race frame (`gxm_prof.txt`), so step 3 has a complete list.

### 1. GXM core: `src/vita/gxm/` (our own code; vitaGL source is only a reference, nothing copied)

- Init, context and patcher. Map the patcher rings READ|WRITE (the `hp_gxm` lesson).
- Memory: a CDRAM heap (textures, display, depth, targets), an uncached LPDDR heap (rings, geometry), a phycont heap. Same stats output as `vglMemFree`.
- Frame rings for vertex streams, indices, instance rows and uniforms, fenced by notification.
- Deferred delete queue keyed by GPU notification, not frame count.
- Display: 3 buffers, display queue, flip callback. The vsync interval lives here, so the 30 fps lock and `FlipLogThread` keep working.
- Build switch: `HP2_VITA_GXM=ON` (new default) / `OFF` (old vitaGL build). There is no runtime `gxm_off.txt` any more. Both backends at once would mean two sets of memory pools.

### 2. Shaders

- Port the uber-shader and the auxiliary shaders (sun query, half-res composite and depth) from GLSL to Cg by hand. Keep the `#define` key scheme: FUNC, TEXTURING, ATEST, SHOWCASE, AFIX, CLAMPTL, GPUPOS, SHADE, AFFINE, DEPTHTEX, INST.
- Compile at runtime with SceShaccCg, as now. Cache GXPs on ux0 keyed by source hash plus a salt, and keep the boot prewarm.
- Users still need `ur0:data/libshacccg.suprx`. That doesn't change.
- Known traps (from the Journey port): Cg and GLSL matrix order, and never alias varyings with `#define`. Keep `frag_mediump.txt`/`frag_half.txt` as Cg precision variants.
- Check: compare each shader key's output to the vitaGL version on a test scene.

### 3. Port each feature to the new layer (order: most used first)

1. Textures and samplers (upload, formats, wrap/filter from `glTexParameteri`, the 1x1 white texture, texture prewarm).
2. Buffers and uniforms: replace `GlMappedBuffer` and the three `vglHp2Use*`/`Reserve` hooks.
3. Main scene: begin/end, clears, region-clip scissor, viewport and depth range.
4. The remaining non-direct draws: frontend, HUD and any `glDrawArrays` paths found in step 0.4.
5. Render targets: mirror and offscreen targets, half/quarter-res particles with the depth texture, and the depth store/load policy (`ecstasyHalfResDepthPolicy`).
6. Sun queries (visibility buffer).
7. Screenshots, `gpu_timeline`, `gpu_probe`, `gxm_prof` and the crash record's GPU state.
8. Startup and shutdown order: Quit Race OOM relaunch and the suspend/resume path.

### 4. Memory budgets

- Size the CDRAM/LPDDR heaps from the step 0 census, plus headroom.
- Give the freed RAM back to the engine: newlib arena and the kernel big-block budget (`kBigBlockBudget`, `_newlib_heap_size_user` in `main.cpp`).
- Re-run the track 64 and Quit Race out-of-memory cases.

### 5. Parity, benches, cleanup

- Screenshot diffs against step 0.2, judged against the control-run noise. Check every listed screen.
- Benches: race replay, `24 1`, the 17-track 30 fps sweep. Goal: no more late frames than the baseline, and a lower GL thread time.
- A long race on the Vita (several laps) plus a menu loop, to catch leaks and fence bugs.
- Then delete the vitaGL fork (`third_party/vitagl/hp2_vitagl.patch`, `native/deps/vitaGL_hp2`) and the `HP2_ENABLE_VITAGL` name. The `HP2_VITA_GXM=OFF` build is kept for one release as a fallback.

## Risks

- Cg port mismatches (matrix order, precision, vitaGL's own GLSL translation choices). Mitigation: screenshots per shader key.
- The game may rely on a vitaGL quirk (for example `glClear` ignoring the colour mask). Parity will show it; match the vitaGL output deliberately where the retail look depends on it.
- Memory sizing too tight causes out-of-memory errors on heavy tracks. Mitigation: census first, plus the existing OOM relaunch.
- Parameter-buffer overflow causes partial renders. Keep 32 MB.
- Display timing changes could break the 30 fps lock pacing. Check with the sweep.

## Size

About 4-6 days of work. Steps 1-3 are most of it; Stage A already did the draw path, programs and state caching. About 5-8 Vita runs (baseline, shader check, feature bring-up, parity, sweep), each under the Vita lock protocol.

## Sharing with Underground 2

Underground 2's GXM work (`OpenUG2_gxm`, branch `perf/gxm`) is still at the GL census stage. HP2 is further along, so the order could be:
1. Do it in HP2 first.
2. Move the game-independent parts (init, memory heaps, rings, display, GXP cache, deferred delete) into a small shared module.
3. Reuse that module in Underground 2.

Only the shaders and draw path are specific to each game.
