// HP2's own GXM layer (PS Vita): GPU memory, context, display, render
// targets, textures, shader compile, and the few GL-like state rules the
// renderer relies on (viewport, scissor, depth, clear), written to issue
// the same GPU commands vitaGL issued for them. Replaces vitaGL (HP2_VITA_GXM).
// Everything except Init/Shutdown and the memory statistics runs on the
// renderer's GL thread.
#pragma once
#include <cstddef>
#include <cstdint>
#include <psp2/gxm.h>

namespace hp2gxm {

enum class Memory {Cdram,Ram,Phycont};

struct Config {
    int width{960},height{544};
    std::uint32_t parameterBufferBytes{32u*1024u*1024u};
    // Main RAM left to the application: the RAM heap takes the free user
    // memory minus this (vitaGL's ram_threshold rule).
    std::uint32_t ramReserveBytes{16u*1024u*1024u};
    void (*displayCallback)(void* framebuffer){};
    void (*log)(const char* event,const char* detail){};
};

bool Init(const Config& config);
void Shutdown();
SceGxmContext* Context();
SceGxmShaderPatcher* Patcher();
int Width();
int Height();

// GPU memory. Alloc tries the preferred heap first, then the others (vitaGL
// order: for the GPU CDRAM, RAM, phycont; for the CPU RAM, phycont, CDRAM).
void* Alloc(std::size_t size,std::size_t alignment,Memory preferred);
// Freed once the GPU has finished every scene issued so far.
void FreeLater(void* pointer);
void FreeNow(void* pointer);
std::size_t FreeBytes(Memory memory);
std::size_t TotalBytes(Memory memory);
// Per-frame transient GPU-visible memory (uniform blocks, small vertex
// arrays): valid until the GPU finishes the frame it was taken in.
void* Transient(std::size_t size,std::size_t alignment=16);

// Shader programs: compiled from Cg with vitaGL's compiler options
// (SHARK_OPT_FAST, fast math, full precision, fast int), cached as .gxp
// under cacheDirectory by a hash of the source. malloc'd; never freed.
const SceGxmProgram* CompileProgram(const char* source,bool fragment,const char* what);
bool Register(const SceGxmProgram* program,SceGxmShaderPatcherId* id);
bool CompilerAvailable();

// Textures: linear RGBA8 (U8U8U8U8_ABGR, rows padded to 8 texels).
struct Texture {
    SceGxmTexture gxm{};
    void* data{};
    std::uint32_t width{},height{},bytes{};
};
enum class Filter {Point,Linear};
enum class Wrap {Clamp,Repeat,Mirror};
// (Re)fills texture with new GPU memory (the old memory is freed later);
// pixels may be null (zero-filled).
bool SetTextureImage(Texture& texture,std::uint32_t width,std::uint32_t height,const void* pixels);
void SetTextureSampler(Texture& texture,Filter minFilter,Filter magFilter,Wrap wrapU,Wrap wrapV);
void ReleaseTexture(Texture& texture);

// Offscreen colour target over a texture; its depth buffer (DF32M, no
// stencil) is created on first use, as vitaGL did for a colour-only FBO.
struct Target {
    Texture* color{};
    SceGxmColorSurface surface{};
    SceGxmRenderTarget* renderTarget{};
    SceGxmDepthStencilSurface depth{};
    void* depthData{};
    std::uint32_t width{},height{};
    bool depthReady{};
};
bool SetTarget(Target& target,Texture& color);
void ReleaseTarget(Target& target);

// Render state with OpenGL semantics (y up, display origin bottom-left;
// offscreen targets unflipped as vitaGL's flipped FBOs). Scene changes are
// lazy: the first Clear/PrepareDraw after a bind ends the open scene.
void BindDisplay();
void BindTarget(Target& target);
void Viewport(int x,int y,int width,int height);
void DepthRange(float nearValue,float farValue);
void ScissorEnable(bool enable);
void Scissor(int x,int y,int width,int height);
void DepthTest(bool enable);
void DepthMask(bool enable);
void DepthFunc(SceGxmDepthFunc function);
void Clear(bool color,const float rgba[4],bool depth,float depthValue);
// Before a draw: begins the scene and redraws the scissor mask if needed.
// Returns false when no scene could be begun.
bool PrepareDraw();
// Bumped whenever the layer issued GXM state of its own (clear, scissor
// quads, scene begin): callers caching programs/uniforms/textures must rebind.
std::uint32_t StateEpoch();
bool RenderingDisplay();
// Draws issued by callers that change cull/two-sided/stencil must restore
// what PrepareDraw assumes: cull none, stencil from the scissor mask rules.

// Display depth (DF32M_S8): force load/store control (the caller sets force
// store before sampling it), and the depth as a texture.
SceGxmDepthStencilSurface* DisplayDepth();
const SceGxmTexture* DisplayDepthTexture();

// Frame end: ends the open scene and queues the back buffer for display;
// the display callback then waits vsyncInterval vblanks (0 = none).
void Swap();
void SetVsyncInterval(std::uint32_t interval);
std::uint32_t VsyncInterval();
// Ends the open scene and waits for the GPU (screenshots).
void Finish();
// Number of scenes ended so far and the last one the GPU has completed.
std::uint32_t ScenesIssued();
std::uint32_t ScenesDone();
// The display buffer drawn this frame (valid until Swap; GPU must be idle
// to read it, see Finish): RGBA8 rows of Stride() pixels, top row first.
const std::uint32_t* BackBuffer();
int Stride();

// Occlusion queries (SAMPLES_PASSED): up to kQueries slots.
constexpr unsigned kQueries=16;
void BeginQuery(unsigned slot);
void EndQuery(unsigned slot);
// true once the GPU has finished the query's scene; passed = sample count.
bool QueryResult(unsigned slot,std::uint32_t& passed);

} // namespace hp2gxm
