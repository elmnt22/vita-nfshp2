// HP2's own GXM layer: see hp2gxm.hpp. The scene, viewport, scissor and
// clear rules follow what vitaGL (the renderer's previous GL layer, built
// with the tile clipper on and flipped FBOs) issued for the same calls, so
// the GPU draws the same pixels: scissor = mask-update quads plus a tile
// region clip, clear = a full-target quad, depth state applied eagerly.
#include "src/vita/gxm/hp2gxm.hpp"

#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <vitashark.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace hp2gxm {
namespace {

constexpr std::uint32_t Align(std::uint32_t value,std::uint32_t alignment) {return (value+alignment-1u)&~(alignment-1u);}
constexpr int kDisplayBuffers=3;
constexpr const char* kCacheDirectory="ux0:data/NFSHP2/gxp_cache";
constexpr const char* kShaderSalt="hp2gxm-1"; // bump when compile options change

Config g_config;
void Log(const char* event,const char* detail) {if(g_config.log)g_config.log(event,detail);}

// --- GPU heaps (first-fit, sorted block list) ---------------------------------------------------
struct Block {std::uint32_t offset,size;bool free;};
struct Heap {
    std::uint8_t* base{};
    std::uint32_t size{};
    SceUID uid{-1};
    std::vector<Block> blocks;
    volatile std::uint32_t freeBytes{};
    bool Init(const char* name,SceKernelMemBlockType type,std::uint32_t bytes,std::uint32_t granularity)
    {
        bytes=bytes/granularity*granularity;
        while(bytes>=granularity) {
            uid=sceKernelAllocMemBlock(name,type,bytes,nullptr);
            if(uid>=0)break;
            bytes-=granularity;
        }
        if(uid<0)return false;
        sceKernelGetMemBlockBase(uid,reinterpret_cast<void**>(&base));
        if(sceGxmMapMemory(base,bytes,static_cast<SceGxmMemoryAttribFlags>(SCE_GXM_MEMORY_ATTRIB_READ|SCE_GXM_MEMORY_ATTRIB_WRITE))<0) {
            sceKernelFreeMemBlock(uid);uid=-1;base=nullptr;return false;
        }
        size=bytes;blocks.reserve(1024);blocks.push_back({0,bytes,true});freeBytes=bytes;
        return true;
    }
    void* Alloc(std::uint32_t bytes,std::uint32_t alignment)
    {
        if(!base || !bytes)return nullptr;
        bytes=Align(bytes,16);alignment=std::max<std::uint32_t>(alignment,16);
        for(std::size_t at=0;at<blocks.size();++at) {
            if(!blocks[at].free)continue;
            const std::uint32_t start=Align(blocks[at].offset,alignment),pad=start-blocks[at].offset;
            if(blocks[at].size<pad+bytes)continue;
            if(pad) {
                blocks.insert(blocks.begin()+static_cast<std::ptrdiff_t>(at),Block{blocks[at].offset,pad,true});
                ++at;blocks[at].offset+=pad;blocks[at].size-=pad;
            }
            if(blocks[at].size>bytes)
                blocks.insert(blocks.begin()+static_cast<std::ptrdiff_t>(at)+1,Block{blocks[at].offset+bytes,blocks[at].size-bytes,true});
            blocks[at].size=bytes;blocks[at].free=false;freeBytes-=bytes;
            return base+blocks[at].offset;
        }
        return nullptr;
    }
    bool Owns(const void* pointer) const
    {return base && static_cast<const std::uint8_t*>(pointer)>=base && static_cast<const std::uint8_t*>(pointer)<base+size;}
    void Free(void* pointer)
    {
        const auto offset=static_cast<std::uint32_t>(static_cast<std::uint8_t*>(pointer)-base);
        const auto found=std::lower_bound(blocks.begin(),blocks.end(),offset,[](const Block& block,std::uint32_t value) {return block.offset<value;});
        if(found==blocks.end() || found->offset!=offset || found->free) {
            char detail[64];std::snprintf(detail,sizeof(detail),"pointer=%p",pointer);Log("hp2gxm.bad_free",detail);return;
        }
        auto at=static_cast<std::size_t>(found-blocks.begin());
        blocks[at].free=true;freeBytes+=blocks[at].size;
        if(at+1<blocks.size() && blocks[at+1].free) {blocks[at].size+=blocks[at+1].size;blocks.erase(blocks.begin()+static_cast<std::ptrdiff_t>(at)+1);}
        if(at>0 && blocks[at-1].free) {blocks[at-1].size+=blocks[at].size;blocks.erase(blocks.begin()+static_cast<std::ptrdiff_t>(at));}
    }
};
Heap g_heaps[3]; // Memory order: Cdram, Ram, Phycont

struct LaterFree {void* pointer;std::uint32_t scene;};
std::vector<LaterFree> g_later;

// --- GXM objects --------------------------------------------------------------------------------
SceGxmContext* g_context{};
SceGxmShaderPatcher* g_patcher{};
SceGxmRenderTarget* g_displayTarget{};
void* g_displayMemory[kDisplayBuffers]{};
SceGxmColorSurface g_displaySurface[kDisplayBuffers]{};
SceGxmSyncObject* g_displaySync[kDisplayBuffers]{};
SceGxmDepthStencilSurface g_displayDepth{};
SceGxmTexture g_displayDepthTexture{};
int g_back=0,g_front=0;
int g_stride=960;
volatile std::uint32_t* g_fence{};   // scene fence: the GPU writes each ended scene's number
std::uint32_t g_scenesIssued{};       // scenes ended (the number of the last one)
std::uint32_t g_vsyncInterval{};
std::uint32_t* g_visibility{};
std::uint32_t g_querySync[kQueries]{};

// Clear / scissor programs (vitaGL's: a 4-index fan from a uniform rectangle).
const SceGxmProgram* g_clearVertexGxp{};
const SceGxmProgram* g_clearFragmentGxp{};
SceGxmShaderPatcherId g_clearVertexId{},g_clearFragmentId{};
SceGxmVertexProgram* g_clearVertex{};
SceGxmFragmentProgram* g_clearFragment{};
SceGxmFragmentProgram* g_maskFragment{};
const SceGxmProgramParameter* g_clearPosition{};
const SceGxmProgramParameter* g_clearDepth{};
const SceGxmProgramParameter* g_clearColor{};
std::uint16_t* g_fanIndices{};
float* g_fullRect{}; // clear_vertices: (-1,1,1,-1)
float* g_maskClearUniforms{};

// Per-frame transient ring.
constexpr std::uint32_t kRingSegments=3,kRingSegmentBytes=4u*1024u*1024u;
std::uint8_t* g_ring{};
std::uint32_t g_ringOffset{},g_ringSegment{};
std::uint32_t g_ringSegmentScene[kRingSegments]{};
std::uint32_t g_ringSpills{};

// --- GL-like state ------------------------------------------------------------------------------
Target* g_bound{};          // nullptr: display
bool g_sceneOpen{};
Target* g_sceneTarget{};
std::uint32_t g_epoch{1};
struct {int x,y,w,h;} g_viewport{0,0,960,544};
float g_zPort=0.5f,g_zScale=0.5f;
bool g_scissorOn{};
struct {int glx,gly,glw,glh;int x,y,w,h;} g_region{0,0,960,544,0,0,960,544};
bool g_dirtyScissor{true},g_skipScissorInvalidation{};
bool g_depthTest{},g_depthMask{true};
SceGxmDepthFunc g_depthFunc{SCE_GXM_DEPTH_FUNC_LESS};

int ActiveWidth() {return g_bound ? static_cast<int>(g_bound->width):g_config.width;}
int ActiveHeight() {return g_bound ? static_cast<int>(g_bound->height):g_config.height;}

void SetViewportRaw(float xPort,float xScale,float yPort,float yScale,float zPort,float zScale)
{sceGxmSetViewport(g_context,xPort,xScale,yPort,yScale,zPort,zScale);}
// glViewport(x,y,w,h) for the bound target (integer halving as vitaGL).
void ApplyViewport(int x,int y,int w,int h)
{
    const float xScale=static_cast<float>(w>>1),xPort=static_cast<float>(x)+xScale;
    float yScale=-static_cast<float>(h>>1);
    float yPort=static_cast<float>(ActiveHeight()-y)+yScale;
    if(g_bound) {yPort=static_cast<float>(g_bound->height)-yPort;yScale=-yScale;}
    SetViewportRaw(xPort,xScale,yPort,yScale,g_zPort,g_zScale);
}
void ValidateViewport() {ApplyViewport(g_viewport.x,g_viewport.y,g_viewport.w,g_viewport.h);}
void InvalidateViewport()
{
    if(!g_bound)SetViewportRaw(g_config.width*0.5f,g_config.width*0.5f,g_config.height*0.5f,-g_config.height*0.5f,0.5f,0.5f);
    else ApplyViewport(0,0,static_cast<int>(g_bound->width),static_cast<int>(g_bound->height));
}
void ApplyDepthWrite(bool enable)
{
    const auto mode=enable ? SCE_GXM_DEPTH_WRITE_ENABLED:SCE_GXM_DEPTH_WRITE_DISABLED;
    sceGxmSetFrontDepthWriteEnable(g_context,mode);sceGxmSetBackDepthWriteEnable(g_context,mode);
}
void ApplyDepth(bool test)
{
    const auto function=test ? g_depthFunc:SCE_GXM_DEPTH_FUNC_ALWAYS;
    sceGxmSetFrontDepthFunc(g_context,function);sceGxmSetBackDepthFunc(g_context,function);
    ApplyDepthWrite(g_depthMask && test);
}
void Stencil(SceGxmStencilFunc function,std::uint8_t compareMask,std::uint8_t writeMask)
{
    sceGxmSetFrontStencilFunc(g_context,function,SCE_GXM_STENCIL_OP_KEEP,SCE_GXM_STENCIL_OP_KEEP,SCE_GXM_STENCIL_OP_KEEP,compareMask,writeMask);
    sceGxmSetBackStencilFunc(g_context,function,SCE_GXM_STENCIL_OP_KEEP,SCE_GXM_STENCIL_OP_KEEP,SCE_GXM_STENCIL_OP_KEEP,compareMask,writeMask);
}
void RefreshStencil() {Stencil(SCE_GXM_STENCIL_FUNC_ALWAYS,0,0);}
// vector4f_convert_to_local_space: (x0,x1,ytop,ybottom) in clip space.
void LocalRect(float* out,int x,int y,int w,int h)
{
    const float tw=static_cast<float>(ActiveWidth()),th=static_cast<float>(ActiveHeight());
    out[0]=static_cast<float>(2*x)/tw-1.0f;
    out[1]=static_cast<float>(2*(x+w))/tw-1.0f;
    out[2]=1.0f-static_cast<float>(2*y)/th;
    out[3]=1.0f-static_cast<float>(2*(y+h))/th;
}
void DrawFan() {sceGxmDraw(g_context,SCE_GXM_PRIMITIVE_TRIANGLE_FAN,SCE_GXM_INDEX_FORMAT_U16,g_fanIndices,4);}

void UpdateScissor()
{
    ++g_epoch;
    sceGxmSetVertexProgram(g_context,g_clearVertex);
    sceGxmSetFragmentProgram(g_context,g_maskFragment);
    InvalidateViewport();
    sceGxmSetCullMode(g_context,SCE_GXM_CULL_NONE);
    const int w=ActiveWidth(),h=ActiveHeight();
    g_region.x=g_region.glx<0 ? 0:g_region.glx;
    g_region.w=g_region.glw;g_region.h=g_region.glh;
    g_region.y=h-g_region.gly-g_region.glh;
    if(g_region.y<0)g_region.y=0;
    if(g_region.x+g_region.w>w)g_region.w=w-g_region.x;
    if(g_region.y+g_region.h>h)g_region.h=h-g_region.y;
    sceGxmSetRegionClip(g_context,SCE_GXM_REGION_CLIP_OUTSIDE,0,0,static_cast<unsigned>(w-1),static_cast<unsigned>(h-1));
    float rect[4];
    if(g_skipScissorInvalidation) {
        g_skipScissorInvalidation=false;
        if(g_scissorOn)LocalRect(rect,g_region.x,g_region.y,g_region.w,g_region.h);
    } else if(g_scissorOn) {
        LocalRect(rect,g_region.x,g_region.y,g_region.w,g_region.h);
        // Clear the mask over the whole target (stencil NEVER).
        Stencil(SCE_GXM_STENCIL_FUNC_NEVER,0,0);
        sceGxmSetVertexDefaultUniformBuffer(g_context,g_maskClearUniforms);
        DrawFan();
    }
    Stencil(SCE_GXM_STENCIL_FUNC_ALWAYS,0,0);
    void* uniforms{};
    sceGxmReserveVertexDefaultUniformBuffer(g_context,&uniforms);
    sceGxmSetUniformDataF(uniforms,g_clearPosition,0,4,g_scissorOn ? rect:g_fullRect);
    const float depth=1.0f;
    sceGxmSetUniformDataF(uniforms,g_clearDepth,0,1,&depth);
    DrawFan();
    ValidateViewport();
    sceGxmSetCullMode(g_context,SCE_GXM_CULL_NONE);
    if(g_scissorOn) {
        if(g_bound) {
            const int y=g_region.gly>0 ? g_region.gly:0;
            sceGxmSetRegionClip(g_context,SCE_GXM_REGION_CLIP_OUTSIDE,static_cast<unsigned>(g_region.x),static_cast<unsigned>(y),
                static_cast<unsigned>(g_region.x+g_region.w-1),static_cast<unsigned>(y+g_region.h-1));
        } else {
            sceGxmSetRegionClip(g_context,SCE_GXM_REGION_CLIP_OUTSIDE,static_cast<unsigned>(g_region.x),static_cast<unsigned>(g_region.y),
                static_cast<unsigned>(g_region.x+g_region.w-1),static_cast<unsigned>(g_region.y+g_region.h-1));
        }
    }
    RefreshStencil();
    g_dirtyScissor=false;
}

void ProcessFrees()
{
    const auto done=*g_fence;
    std::size_t kept=0;
    for(auto& entry:g_later) {
        if(static_cast<std::int32_t>(done-entry.scene)>=0)FreeNow(entry.pointer);
        else g_later[kept++]=entry;
    }
    g_later.resize(kept);
}

void EndScene()
{
    if(!g_sceneOpen)return;
    ++g_scenesIssued;
    SceGxmNotification notification{};
    notification.address=g_fence;notification.value=g_scenesIssued;
    const int result=sceGxmEndScene(g_context,nullptr,&notification);
    if(result<0) {
        static int logged;
        if(logged++<8) {char detail[48];std::snprintf(detail,sizeof(detail),"error=0x%08x",static_cast<unsigned>(result));Log("hp2gxm.end_scene",detail);}
    }
    g_sceneOpen=false;g_sceneTarget=nullptr;
}

void DisplayQueueCallback(const void* data)
{
    void* address=*static_cast<void* const*>(data);
    if(g_config.displayCallback)g_config.displayCallback(address);
    SceDisplayFrameBuf frame{};
    frame.size=sizeof(frame);frame.base=address;frame.pitch=static_cast<unsigned>(g_stride);
    frame.pixelformat=SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    frame.width=static_cast<unsigned>(g_config.width);frame.height=static_cast<unsigned>(g_config.height);
    sceDisplaySetFrameBuf(&frame,SCE_DISPLAY_SETBUF_NEXTFRAME);
    if(g_vsyncInterval)sceDisplayWaitVblankStartMulti(g_vsyncInterval);
}

void* PatcherHostAlloc(void*,unsigned int size) {return std::malloc(size);}
void PatcherHostFree(void*,void* memory) {std::free(memory);}

void* UsseMemory(bool fragment,std::uint32_t size,unsigned int* offset)
{
    size=Align(size,4096);
    const SceUID uid=sceKernelAllocMemBlock(fragment ? "hp2gxm_fusse":"hp2gxm_vusse",SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,size,nullptr);
    if(uid<0)return nullptr;
    void* memory{};sceKernelGetMemBlockBase(uid,&memory);
    const int mapped=fragment ? sceGxmMapFragmentUsseMemory(memory,size,offset):sceGxmMapVertexUsseMemory(memory,size,offset);
    return mapped<0 ? nullptr:memory;
}

void InitDepthSurface(SceGxmDepthStencilSurface& surface,std::uint32_t width,std::uint32_t height,bool stencil,void** depthOut)
{
    const std::uint32_t alignedWidth=Align(width,SCE_GXM_TILE_SIZEX),alignedHeight=Align(height,SCE_GXM_TILE_SIZEY);
    const std::uint32_t samples=alignedWidth*alignedHeight;
    void* depth=Alloc(4u*samples,SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT,Memory::Cdram);
    void* stencilData=stencil ? Alloc(samples,SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT,Memory::Cdram):nullptr;
    sceGxmDepthStencilSurfaceInit(&surface,stencil ? SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M_S8:SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M,
        SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR,alignedWidth,depth,stencilData);
    // vitaGL's surfaces: background depth 1.0, stencil 0 (mask bit checked below).
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&surface,1.0f);
    sceGxmDepthStencilSurfaceSetBackgroundStencil(&surface,0);
    if(depthOut)*depthOut=depth;
    // vitaGL writes the words by hand (vglDepthStencilSurfaceInit): the same
    // as the SDK's except the background mask bit (0x100 in word 4), which
    // vitaGL leaves clear. Use its words for every surface.
    static bool checked=false;
    {
        std::uint32_t expected[5]{};
        expected[0]=(SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR&0x11000u)|0x100000u|
            ((stencil ? SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M_S8:SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M)&0x7EEE000u)|((8u*((alignedWidth>>5)-1u))&0x7F8u);
        expected[1]=reinterpret_cast<std::uint32_t>(depth);expected[2]=reinterpret_cast<std::uint32_t>(stencilData);
        expected[3]=0x3F800000u;expected[4]=0x200u;
        const bool same=std::memcmp(&surface,expected,sizeof(expected))==0;
        const auto* words=reinterpret_cast<const std::uint32_t*>(&surface);
        char detail[160];std::snprintf(detail,sizeof(detail),"sdk_matches_vitagl=%d sdk_words=%08x %08x %08x %08x %08x (vitaGL words used)",same ? 1:0,
            static_cast<unsigned>(words[0]),static_cast<unsigned>(words[1]),static_cast<unsigned>(words[2]),
            static_cast<unsigned>(words[3]),static_cast<unsigned>(words[4]));
        if(!checked) {checked=true;Log("hp2gxm.depth_surface",detail);}
        if(!same)std::memcpy(&surface,expected,sizeof(expected));
    }
}

bool CreateRenderTarget(SceGxmRenderTarget** target,std::uint32_t width,std::uint32_t height,unsigned scenes)
{
    SceGxmRenderTargetParams params{};
    params.flags=0;params.width=static_cast<std::uint16_t>(width ? width:1);params.height=static_cast<std::uint16_t>(height ? height:1);
    params.scenesPerFrame=static_cast<std::uint16_t>(scenes);params.multisampleMode=SCE_GXM_MULTISAMPLE_NONE;
    params.multisampleLocations=0;params.driverMemBlock=-1;
    return sceGxmCreateRenderTarget(&params,target)>=0;
}

const char kClearVertexCg[]=
    "float4 main(unsigned int idx : INDEX, uniform float4 position, uniform float u_clear_depth) : POSITION\n"
    "{\n"
    "    float x = (idx == 1 || idx == 2) ? position.y : position.x;\n"
    "    float y = (idx >= 2) ? position.w : position.z;\n"
    "    return float4(x, y, u_clear_depth, 1.0f);\n"
    "}\n";
const char kClearFragmentCg[]=
    "float4 main(uniform float4 u_clear_color) : COLOR\n"
    "{\n"
    "    return u_clear_color;\n"
    "}\n";

bool g_sharkOnline{};
std::uint64_t Fnv(std::uint64_t hash,const void* data,std::size_t size)
{
    const auto* bytes=static_cast<const std::uint8_t*>(data);
    for(std::size_t at=0;at<size;++at) {hash^=bytes[at];hash*=0x100000001B3ull;}
    return hash;
}
SceGxmProgram* ReadGxp(const char* path)
{
    const SceUID file=sceIoOpen(path,SCE_O_RDONLY,0);
    if(file<0)return nullptr;
    const SceOff size=sceIoLseek(file,0,SCE_SEEK_END);sceIoLseek(file,0,SCE_SEEK_SET);
    SceGxmProgram* program{};
    if(size>0 && size<4*1024*1024) {
        program=static_cast<SceGxmProgram*>(std::malloc(static_cast<std::size_t>(size)));
        if(program && sceIoRead(file,program,static_cast<SceSize>(size))!=static_cast<int>(size)) {std::free(program);program=nullptr;}
    }
    sceIoClose(file);
    if(program && (sceGxmProgramCheck(program)<0 || sceGxmProgramGetSize(program)>static_cast<unsigned>(size))) {std::free(program);program=nullptr;}
    return program;
}
void WriteFile(const char* path,const void* data,std::size_t size)
{
    char temporary[160];std::snprintf(temporary,sizeof(temporary),"%s.tmp",path);
    const SceUID file=sceIoOpen(temporary,SCE_O_WRONLY|SCE_O_CREAT|SCE_O_TRUNC,0666);
    if(file<0)return;
    const bool written=sceIoWrite(file,data,static_cast<SceSize>(size))==static_cast<int>(size);
    sceIoClose(file);
    if(written) {sceIoRemove(path);sceIoRename(temporary,path);}
    else sceIoRemove(temporary);
}

} // namespace

// --- memory -------------------------------------------------------------------------------------
void* Alloc(std::size_t size,std::size_t alignment,Memory preferred)
{
    static const int gpuOrder[3]={0,1,2},cpuOrder[3]={1,2,0};
    const int* order=preferred==Memory::Cdram ? gpuOrder:cpuOrder;
    if(preferred==Memory::Phycont) {static const int phycontOrder[3]={2,1,0};order=phycontOrder;}
    for(int at=0;at<3;++at)
        if(void* pointer=g_heaps[order[at]].Alloc(static_cast<std::uint32_t>(size),static_cast<std::uint32_t>(alignment)))return pointer;
    // Out of memory: release what the GPU has finished with and retry once.
    if(g_fence) {
        ProcessFrees();
        for(int at=0;at<3;++at)
            if(void* pointer=g_heaps[order[at]].Alloc(static_cast<std::uint32_t>(size),static_cast<std::uint32_t>(alignment)))return pointer;
    }
    static int logged;
    if(logged++<20) {
        char detail[160];
        std::snprintf(detail,sizeof(detail),"bytes=%u free_kb cdram=%u ram=%u phycont=%u",static_cast<unsigned>(size),
            static_cast<unsigned>(g_heaps[0].freeBytes/1024),static_cast<unsigned>(g_heaps[1].freeBytes/1024),static_cast<unsigned>(g_heaps[2].freeBytes/1024));
        Log("hp2gxm.out_of_memory",detail);
    }
    return nullptr;
}
void FreeNow(void* pointer)
{
    if(!pointer)return;
    for(auto& heap:g_heaps)if(heap.Owns(pointer)) {heap.Free(pointer);return;}
    Log("hp2gxm.bad_free","pointer outside the heaps");
}
void FreeLater(void* pointer)
{
    if(!pointer)return;
    // Every scene issued so far, and the open one, may still read it.
    g_later.push_back({pointer,g_scenesIssued+(g_sceneOpen ? 1u:0u)});
}
std::size_t FreeBytes(Memory memory) {return g_heaps[static_cast<int>(memory)].freeBytes;}
std::size_t TotalBytes(Memory memory) {return g_heaps[static_cast<int>(memory)].size;}

void* Transient(std::size_t size,std::size_t alignment)
{
    const std::uint32_t start=Align(g_ringOffset,static_cast<std::uint32_t>(std::max<std::size_t>(alignment,4)));
    if(start+size<=kRingSegmentBytes) {
        g_ringOffset=start+static_cast<std::uint32_t>(size);
        return g_ring+static_cast<std::size_t>(g_ringSegment)*kRingSegmentBytes+start;
    }
    if(!g_ringSpills++)Log("hp2gxm.ring_full","frame ring segment full: spilling to the heap");
    void* pointer=Alloc(size,alignment,Memory::Ram);
    FreeLater(pointer);
    return pointer;
}

// --- init ---------------------------------------------------------------------------------------
bool Init(const Config& config)
{
    g_config=config;
    g_viewport={0,0,config.width,config.height};
    g_region={0,0,config.width,config.height,0,0,config.width,config.height};
    g_stride=static_cast<int>(Align(static_cast<std::uint32_t>(config.width),64));
    SceGxmInitializeParams init{};
    init.flags=0;init.displayQueueMaxPendingCount=kDisplayBuffers-1;
    init.displayQueueCallback=DisplayQueueCallback;init.displayQueueCallbackDataSize=sizeof(void*);
    init.parameterBufferSize=config.parameterBufferBytes;
    int result=sceGxmInitialize(&init);
    if(result<0) {char detail[48];std::snprintf(detail,sizeof(detail),"error=0x%08x",static_cast<unsigned>(result));Log("hp2gxm.initialize_failed",detail);return false;}

    // Heaps: as vitaGL sized them (all free CDRAM and phycont; RAM minus the reserve, uncached, <= 200 MB).
    SceKernelFreeMemorySizeInfo free{};free.size=sizeof(free);
    sceKernelGetFreeMemorySize(&free);
    std::uint32_t ram=free.size_user>static_cast<int>(config.ramReserveBytes) ? static_cast<std::uint32_t>(free.size_user)-config.ramReserveBytes:0u;
    ram=std::min<std::uint32_t>(ram,0xC800000u);
    const bool cdram=g_heaps[0].Init("hp2gxm_cdram",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,Align(static_cast<std::uint32_t>(free.size_cdram),256u*1024u),256u*1024u);
    const bool main=g_heaps[1].Init("hp2gxm_ram",SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,ram,4u*1024u);
    const bool phycont=g_heaps[2].Init("hp2gxm_phycont",SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,static_cast<std::uint32_t>(free.size_phycont),1024u*1024u);
    {
        char detail[160];
        std::snprintf(detail,sizeof(detail),"heaps_kb cdram=%u(%d) ram=%u(%d) phycont=%u(%d) free_user_kb=%d",
            g_heaps[0].size/1024,cdram ? 1:0,g_heaps[1].size/1024,main ? 1:0,g_heaps[2].size/1024,phycont ? 1:0,free.size_user/1024);
        Log("hp2gxm.heaps",detail);
    }
    if(!main)return false;

    // Context.
    static void* hostMemory=std::malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    SceGxmContextParams context{};
    context.hostMem=hostMemory;context.hostMemSize=SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    context.vdmRingBufferMem=Alloc(SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE,4096,Memory::Cdram);
    context.vdmRingBufferMemSize=SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    context.vertexRingBufferMem=Alloc(SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE,4096,Memory::Cdram);
    context.vertexRingBufferMemSize=SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    context.fragmentRingBufferMem=Alloc(SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE,4096,Memory::Cdram);
    context.fragmentRingBufferMemSize=SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    unsigned int fragmentUsseOffset{};
    context.fragmentUsseRingBufferMem=UsseMemory(true,SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE,&fragmentUsseOffset);
    context.fragmentUsseRingBufferMemSize=SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    context.fragmentUsseRingBufferOffset=fragmentUsseOffset;
    result=sceGxmCreateContext(&context,&g_context);
    if(result<0) {char detail[48];std::snprintf(detail,sizeof(detail),"error=0x%08x",static_cast<unsigned>(result));Log("hp2gxm.context_failed",detail);return false;}

    // Display: 3 buffers, DF32M_S8 depth, a render target for 2 scenes a
    // frame (the half-resolution particle pass splits the display frame).
    if(!CreateRenderTarget(&g_displayTarget,static_cast<std::uint32_t>(config.width),static_cast<std::uint32_t>(config.height),2))return false;
    for(int at=0;at<kDisplayBuffers;++at) {
        const std::uint32_t bytes=4u*static_cast<std::uint32_t>(g_stride*config.height);
        g_displayMemory[at]=Alloc(Align(bytes,1024u*1024u),4096,Memory::Cdram);
        if(!g_displayMemory[at])return false;
        std::memset(g_displayMemory[at],0,bytes);
        sceGxmColorSurfaceInit(&g_displaySurface[at],SCE_GXM_COLOR_FORMAT_A8B8G8R8,SCE_GXM_COLOR_SURFACE_LINEAR,
            SCE_GXM_COLOR_SURFACE_SCALE_NONE,SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,static_cast<unsigned>(config.width),
            static_cast<unsigned>(config.height),static_cast<unsigned>(g_stride),g_displayMemory[at]);
        sceGxmSyncObjectCreate(&g_displaySync[at]);
    }
    void* depthData{};
    InitDepthSurface(g_displayDepth,static_cast<std::uint32_t>(config.width),static_cast<std::uint32_t>(config.height),true,&depthData);
    sceGxmTextureInitLinear(&g_displayDepthTexture,depthData,SCE_GXM_TEXTURE_FORMAT_DF32M,
        static_cast<unsigned>(config.width),static_cast<unsigned>(config.height),0);

    // Shader patcher (vitaGL's sizes: 1 MB buffer + 1 MB per USSE heap).
    SceGxmShaderPatcherParams patcher{};
    patcher.hostAllocCallback=PatcherHostAlloc;patcher.hostFreeCallback=PatcherHostFree;
    patcher.bufferMem=Alloc(1024u*1024u,4,Memory::Cdram);patcher.bufferMemSize=1024u*1024u;
    unsigned int vertexUsseOffset{},fragmentPatcherOffset{};
    patcher.vertexUsseMem=UsseMemory(false,1024u*1024u,&vertexUsseOffset);patcher.vertexUsseMemSize=1024u*1024u;
    patcher.vertexUsseOffset=vertexUsseOffset;
    patcher.fragmentUsseMem=UsseMemory(true,1024u*1024u,&fragmentPatcherOffset);patcher.fragmentUsseMemSize=1024u*1024u;
    patcher.fragmentUsseOffset=fragmentPatcherOffset;
    result=sceGxmShaderPatcherCreate(&patcher,&g_patcher);
    if(result<0) {char detail[48];std::snprintf(detail,sizeof(detail),"error=0x%08x",static_cast<unsigned>(result));Log("hp2gxm.patcher_failed",detail);return false;}

    g_fence=sceGxmGetNotificationRegion();*g_fence=0;
    g_visibility=static_cast<std::uint32_t*>(Alloc(kQueries*4u*sizeof(std::uint32_t),16,Memory::Ram));
    std::memset(g_visibility,0,kQueries*4u*sizeof(std::uint32_t));
    sceGxmSetVisibilityBuffer(g_context,g_visibility,kQueries*sizeof(std::uint32_t));
    g_ring=static_cast<std::uint8_t*>(Alloc(kRingSegments*kRingSegmentBytes,256,Memory::Ram));
    if(!g_ring)return false;

    // Clear and scissor-mask programs.
    sceIoMkdir(kCacheDirectory,0777);
    g_clearVertexGxp=CompileProgram(kClearVertexCg,false,"clear_v");
    g_clearFragmentGxp=CompileProgram(kClearFragmentCg,true,"clear_f");
    if(!g_clearVertexGxp || !g_clearFragmentGxp || !Register(g_clearVertexGxp,&g_clearVertexId) || !Register(g_clearFragmentGxp,&g_clearFragmentId))
        return false;
    g_clearPosition=sceGxmProgramFindParameterByName(g_clearVertexGxp,"position");
    g_clearDepth=sceGxmProgramFindParameterByName(g_clearVertexGxp,"u_clear_depth");
    g_clearColor=sceGxmProgramFindParameterByName(g_clearFragmentGxp,"u_clear_color");
    if(sceGxmShaderPatcherCreateVertexProgram(g_patcher,g_clearVertexId,nullptr,0,nullptr,0,&g_clearVertex)<0 ||
        sceGxmShaderPatcherCreateFragmentProgram(g_patcher,g_clearFragmentId,SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
            SCE_GXM_MULTISAMPLE_NONE,nullptr,nullptr,&g_clearFragment)<0 ||
        sceGxmShaderPatcherCreateMaskUpdateFragmentProgram(g_patcher,&g_maskFragment)<0)return false;
    g_fanIndices=static_cast<std::uint16_t*>(Alloc(4*sizeof(std::uint16_t),16,Memory::Ram));
    for(std::uint16_t at=0;at<4;++at)g_fanIndices[at]=at;
    g_fullRect=static_cast<float*>(Alloc(4*sizeof(float),16,Memory::Ram));
    LocalRect(g_fullRect,0,0,config.width,config.height);
    g_maskClearUniforms=static_cast<float*>(Alloc(sceGxmProgramGetDefaultUniformBufferSize(g_clearVertexGxp)+16,16,Memory::Ram));
    sceGxmSetUniformDataF(g_maskClearUniforms,g_clearPosition,0,4,g_fullRect);
    {const float depth=1.0f;sceGxmSetUniformDataF(g_maskClearUniforms,g_clearDepth,0,1,&depth);}
    sceGxmSetTwoSidedEnable(g_context,SCE_GXM_TWO_SIDED_ENABLED);
    sceGxmSetCullMode(g_context,SCE_GXM_CULL_NONE);
    RefreshStencil();
    ApplyDepth(g_depthTest);
    char detail[96];std::snprintf(detail,sizeof(detail),"display=%dx%d stride=%d pbuf_kb=%u",config.width,config.height,g_stride,
        static_cast<unsigned>(config.parameterBufferBytes/1024));
    Log("hp2gxm.initialized",detail);
    return true;
}

void Shutdown()
{
    if(!g_context)return;
    EndScene();
    sceGxmFinish(g_context);
    sceGxmDisplayQueueFinish();
    ProcessFrees();
}

SceGxmContext* Context() {return g_context;}
SceGxmShaderPatcher* Patcher() {return g_patcher;}
int Width() {return g_config.width;}
int Height() {return g_config.height;}

// --- programs -----------------------------------------------------------------------------------
bool CompilerAvailable()
{
    static int state=-1;
    if(state<0) {
        shark_set_allocators(std::malloc,std::free);
        g_sharkOnline=shark_init(nullptr)>=0 || shark_init("ur0:data/external/libshacccg.suprx")>=0;
        state=g_sharkOnline ? 1:0;
        Log("hp2gxm.compiler",g_sharkOnline ? "online":"libshacccg.suprx not found");
    }
    return state==1;
}
const SceGxmProgram* CompileProgram(const char* source,bool fragment,const char* what)
{
    std::uint64_t hash=0xCBF29CE484222325ull;
    hash=Fnv(hash,kShaderSalt,std::strlen(kShaderSalt));
    hash=Fnv(hash,fragment ? "F":"V",1);
    hash=Fnv(hash,source,std::strlen(source));
    char path[128];std::snprintf(path,sizeof(path),"%s/%016llx.gxp",kCacheDirectory,static_cast<unsigned long long>(hash));
    if(SceGxmProgram* cached=ReadGxp(path))return cached;
    if(!CompilerAvailable())return nullptr;
    const auto started=sceKernelGetProcessTimeWide();
    std::uint32_t size=static_cast<std::uint32_t>(std::strlen(source));
    // vitaGL's defaults: SHARK_OPT_FAST, fastmath on, fastprecision off, fastint on.
    const SceGxmProgram* output=shark_compile_shader_extended(source,&size,fragment ? SHARK_FRAGMENT_SHADER:SHARK_VERTEX_SHADER,
        SHARK_OPT_FAST,1,0,1);
    if(!output || !size) {
        char detail[300];
        const SceShaccCgCompileOutput* diagnostics=shark_get_internal_compile_output();
        if(diagnostics && diagnostics->diagnosticCount>0 && diagnostics->diagnostics[0].message)
            std::snprintf(detail,sizeof(detail),"%s line=%d %s",what,diagnostics->diagnostics[0].location ?
                static_cast<int>(diagnostics->diagnostics[0].location->lineNumber):-1,diagnostics->diagnostics[0].message);
        else std::snprintf(detail,sizeof(detail),"%s (no diagnostics)",what);
        shark_clear_output();
        Log("hp2gxm.compile_failed",detail);
        char failed[128];std::snprintf(failed,sizeof(failed),"%s/fail_%016llx.cg",kCacheDirectory,static_cast<unsigned long long>(hash));
        WriteFile(failed,source,std::strlen(source));
        return nullptr;
    }
    auto* program=static_cast<SceGxmProgram*>(std::malloc(size));
    std::memcpy(program,output,size);
    shark_clear_output();
    WriteFile(path,program,size);
    char detail[160];std::snprintf(detail,sizeof(detail),"%s bytes=%u ms=%.1f hash=%016llx",what,static_cast<unsigned>(size),
        (sceKernelGetProcessTimeWide()-started)/1000.0,static_cast<unsigned long long>(hash));
    Log("hp2gxm.compiled",detail);
    return program;
}
bool Register(const SceGxmProgram* program,SceGxmShaderPatcherId* id)
{return program && sceGxmShaderPatcherRegisterProgram(g_patcher,program,id)>=0;}

// --- textures and targets -----------------------------------------------------------------------
bool SetTextureImage(Texture& texture,std::uint32_t width,std::uint32_t height,const void* pixels)
{
    const std::uint32_t stride=Align(width,8);
    const std::uint32_t bytes=stride*height*4u;
    void* data=Alloc(bytes,SCE_GXM_TEXTURE_ALIGNMENT,Memory::Cdram);
    if(!data)return false;
    if(pixels) {
        if(stride==width)std::memcpy(data,pixels,bytes);
        else for(std::uint32_t row=0;row<height;++row)
            std::memcpy(static_cast<std::uint8_t*>(data)+static_cast<std::size_t>(row)*stride*4u,
                static_cast<const std::uint8_t*>(pixels)+static_cast<std::size_t>(row)*width*4u,width*4u);
    } else std::memset(data,0,bytes);
    FreeLater(texture.data);
    texture.data=data;texture.width=width;texture.height=height;texture.bytes=bytes;
    sceGxmTextureInitLinear(&texture.gxm,data,SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,width,height,0);
    return true;
}
void SetTextureSampler(Texture& texture,Filter minFilter,Filter magFilter,Wrap wrapU,Wrap wrapV)
{
    const auto filter=[](Filter value) {return value==Filter::Linear ? SCE_GXM_TEXTURE_FILTER_LINEAR:SCE_GXM_TEXTURE_FILTER_POINT;};
    const auto wrap=[](Wrap value) {
        return value==Wrap::Repeat ? SCE_GXM_TEXTURE_ADDR_REPEAT:value==Wrap::Mirror ? SCE_GXM_TEXTURE_ADDR_MIRROR:SCE_GXM_TEXTURE_ADDR_CLAMP;
    };
    sceGxmTextureSetMinFilter(&texture.gxm,filter(minFilter));
    sceGxmTextureSetMagFilter(&texture.gxm,filter(magFilter));
    sceGxmTextureSetMipFilter(&texture.gxm,SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
    sceGxmTextureSetUAddrMode(&texture.gxm,wrap(wrapU));
    sceGxmTextureSetVAddrMode(&texture.gxm,wrap(wrapV));
}
void ReleaseTexture(Texture& texture) {FreeLater(texture.data);texture=Texture{};}

bool SetTarget(Target& target,Texture& color)
{
    if(target.renderTarget && (target.width!=color.width || target.height!=color.height))ReleaseTarget(target);
    target.color=&color;target.width=color.width;target.height=color.height;
    sceGxmColorSurfaceInit(&target.surface,SCE_GXM_COLOR_FORMAT_A8B8G8R8,SCE_GXM_COLOR_SURFACE_LINEAR,
        SCE_GXM_COLOR_SURFACE_SCALE_NONE,SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,color.width,color.height,Align(color.width,8),color.data);
    return true;
}
void ReleaseTarget(Target& target)
{
    if(target.renderTarget) {
        // Render targets cannot be freed while the GPU may use them.
        EndScene();sceGxmFinish(g_context);
        sceGxmDestroyRenderTarget(target.renderTarget);
    }
    FreeLater(target.depthData);
    if(target.depth.stencilData)FreeLater(target.depth.stencilData);
    if(g_bound==&target)g_bound=nullptr;
    target=Target{};
}

// --- state --------------------------------------------------------------------------------------
void BindDisplay() {g_bound=nullptr;}
void BindTarget(Target& target) {g_bound=&target;}
bool RenderingDisplay() {return !g_bound;}
void Viewport(int x,int y,int width,int height)
{
    g_viewport={x,y,width,height};
    if(g_sceneOpen && g_sceneTarget==g_bound)ApplyViewport(x,y,width,height);
}
void DepthRange(float nearValue,float farValue)
{
    g_zPort=(farValue+nearValue)/2.0f;g_zScale=(farValue-nearValue)/2.0f;
    if(g_sceneOpen && g_sceneTarget==g_bound)ValidateViewport();
}
// As glEnable/glDisable(GL_SCISSOR_TEST) and glScissor in vitaGL: any
// enable call marks the mask dirty, a rectangle only while the test is on.
void ScissorEnable(bool enable) {g_scissorOn=enable;g_dirtyScissor=true;}
void Scissor(int x,int y,int width,int height)
{
    g_region.glx=x;g_region.gly=y;g_region.glw=width;g_region.glh=height;
    if(g_scissorOn)g_dirtyScissor=true;
}
void DepthTest(bool enable) {if(enable!=g_depthTest) {g_depthTest=enable;ApplyDepth(g_depthTest);}}
void DepthMask(bool enable) {if(enable!=g_depthMask) {g_depthMask=enable;ApplyDepthWrite(g_depthMask && g_depthTest);}}
void DepthFunc(SceGxmDepthFunc function) {if(function!=g_depthFunc) {g_depthFunc=function;ApplyDepth(g_depthTest);}}
std::uint32_t StateEpoch() {return g_epoch;}

bool PrepareDraw()
{
    if(!g_sceneOpen || g_sceneTarget!=g_bound) {
        EndScene();
        if(g_bound && g_bound->color) {
            auto& target=*g_bound;
            if(!target.depthReady) {
                InitDepthSurface(target.depth,target.width,target.height,false,&target.depthData);
                target.depthReady=true;
            }
            if(!target.renderTarget && !CreateRenderTarget(&target.renderTarget,target.width,target.height,1)) {
                Log("hp2gxm.target_failed","render target");return false;
            }
            if(sceGxmBeginScene(g_context,0,target.renderTarget,nullptr,nullptr,nullptr,&target.surface,&target.depth)<0) {
                Log("hp2gxm.begin_failed","offscreen");return false;
            }
        } else {
            if(sceGxmBeginScene(g_context,0,g_displayTarget,nullptr,nullptr,g_displaySync[g_back],&g_displaySurface[g_back],&g_displayDepth)<0) {
                Log("hp2gxm.begin_failed","display");return false;
            }
        }
        g_sceneOpen=true;g_sceneTarget=g_bound;++g_epoch;
        ValidateViewport();
        sceGxmSetCullMode(g_context,SCE_GXM_CULL_NONE);
        const int w=ActiveWidth(),h=ActiveHeight();(void)w;(void)h;
        if(g_scissorOn)
            sceGxmSetRegionClip(g_context,SCE_GXM_REGION_CLIP_OUTSIDE,static_cast<unsigned>(g_region.x),static_cast<unsigned>(g_region.y),
                static_cast<unsigned>(g_region.x+g_region.w-1),static_cast<unsigned>(g_region.y+g_region.h-1));
        g_dirtyScissor=true;g_skipScissorInvalidation=true;
    }
    if(g_dirtyScissor)UpdateScissor();
    return true;
}

void Clear(bool color,const float rgba[4],bool depth,float depthValue)
{
    if(!PrepareDraw())return;
    ++g_epoch;
    InvalidateViewport();
    sceGxmSetCullMode(g_context,SCE_GXM_CULL_NONE);
    ApplyDepth(false);
    ApplyDepthWrite(g_depthMask && depth);
    sceGxmSetFrontDepthBias(g_context,0,0);sceGxmSetBackDepthBias(g_context,0,0);
    sceGxmSetFrontPolygonMode(g_context,SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetBackPolygonMode(g_context,SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetVertexProgram(g_context,g_clearVertex);
    sceGxmSetFragmentProgram(g_context,g_clearFragment);
    void* vertexUniforms{};void* fragmentUniforms{};
    sceGxmReserveVertexDefaultUniformBuffer(g_context,&vertexUniforms);
    sceGxmSetUniformDataF(vertexUniforms,g_clearPosition,0,4,g_fullRect);
    const float clearDepth=depthValue*2.0f-1.0f;
    sceGxmSetUniformDataF(vertexUniforms,g_clearDepth,0,1,&clearDepth);
    sceGxmReserveFragmentDefaultUniformBuffer(g_context,&fragmentUniforms);
    sceGxmSetUniformDataF(fragmentUniforms,g_clearColor,0,4,rgba);
    if(!color) {
        sceGxmSetFrontFragmentProgramEnable(g_context,SCE_GXM_FRAGMENT_PROGRAM_DISABLED);
        sceGxmSetBackFragmentProgramEnable(g_context,SCE_GXM_FRAGMENT_PROGRAM_DISABLED);
    }
    Stencil(SCE_GXM_STENCIL_FUNC_ALWAYS,0xFF,0xFF);
    DrawFan();
    ApplyDepth(g_depthTest);
    RefreshStencil();
    sceGxmSetFrontFragmentProgramEnable(g_context,SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    sceGxmSetBackFragmentProgramEnable(g_context,SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    ValidateViewport();
    sceGxmSetCullMode(g_context,SCE_GXM_CULL_NONE);
}

SceGxmDepthStencilSurface* DisplayDepth() {return &g_displayDepth;}
const SceGxmTexture* DisplayDepthTexture() {return &g_displayDepthTexture;}

// --- frame --------------------------------------------------------------------------------------
void Swap()
{
    EndScene();
    void* address=g_displayMemory[g_back];
    sceGxmDisplayQueueAddEntry(g_displaySync[g_front],g_displaySync[g_back],&address);
    g_front=g_back;g_back=(g_back+1)%kDisplayBuffers;
    // Next frame's ring segment: wait until the GPU is done with its last use.
    g_ringSegmentScene[g_ringSegment]=g_scenesIssued;
    g_ringSegment=(g_ringSegment+1)%kRingSegments;g_ringOffset=0;
    const auto needed=g_ringSegmentScene[g_ringSegment];
    if(needed && static_cast<std::int32_t>(*g_fence-needed)<0) {
        const auto started=sceKernelGetProcessTimeWide();
        while(static_cast<std::int32_t>(*g_fence-needed)<0) {
            if(sceKernelGetProcessTimeWide()-started>2000000u) {Log("hp2gxm.ring_wait","GPU not done after 2 s; going on");break;}
            sceKernelDelayThread(100);
        }
    }
    ProcessFrees();
}
void SetVsyncInterval(std::uint32_t interval) {g_vsyncInterval=interval;}
std::uint32_t VsyncInterval() {return g_vsyncInterval;}
void Finish()
{
    if(!g_context)return;
    EndScene(); // the next draw begins a new scene (colour reloads, depth as its force-load mode says)
    sceGxmFinish(g_context);
}
std::uint32_t ScenesIssued() {return g_scenesIssued;}
std::uint32_t ScenesDone() {return g_fence ? *g_fence:0u;}
const std::uint32_t* BackBuffer() {return static_cast<const std::uint32_t*>(g_displayMemory[g_back]);}
int Stride() {return g_stride;}

void BeginQuery(unsigned slot)
{
    if(slot>=kQueries)return;
    sceGxmSetFrontVisibilityTestOp(g_context,SCE_GXM_VISIBILITY_TEST_OP_INCREMENT);
    sceGxmSetBackVisibilityTestOp(g_context,SCE_GXM_VISIBILITY_TEST_OP_INCREMENT);
    for(unsigned core=0;core<4;++core)g_visibility[slot+kQueries*core]=0;
    sceGxmSetFrontVisibilityTestIndex(g_context,slot);sceGxmSetBackVisibilityTestIndex(g_context,slot);
    sceGxmSetFrontVisibilityTestEnable(g_context,SCE_GXM_VISIBILITY_TEST_ENABLED);
    sceGxmSetBackVisibilityTestEnable(g_context,SCE_GXM_VISIBILITY_TEST_ENABLED);
}
void EndQuery(unsigned slot)
{
    if(slot>=kQueries)return;
    sceGxmSetFrontVisibilityTestEnable(g_context,SCE_GXM_VISIBILITY_TEST_DISABLED);
    sceGxmSetBackVisibilityTestEnable(g_context,SCE_GXM_VISIBILITY_TEST_DISABLED);
    g_querySync[slot]=g_scenesIssued+1u; // the open scene
}
bool QueryResult(unsigned slot,std::uint32_t& passed)
{
    if(slot>=kQueries || static_cast<std::int32_t>(*g_fence-g_querySync[slot])<0)return false;
    passed=g_visibility[slot]+g_visibility[slot+kQueries]+g_visibility[slot+kQueries*2]+g_visibility[slot+kQueries*3];
    return true;
}

} // namespace hp2gxm
