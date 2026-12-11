# Converts ecstasy_gxm.inc (a copy of ecstasy_gl.inc) to the hp2gxm layer. Part 1: declarations.
import sys
import os
exec(open(os.path.join(os.path.dirname(os.path.abspath(sys.argv[0])),'common.py')).read())

span('// vitaGL submission backend (PS Vita)','    GLint filter{},wrapS{},wrapT{};',
'''// Direct GXM submission backend (PS Vita, HP2_VITA_GXM) for the shared native
// Gather: the vitaGL backend (ecstasy_gl.inc) with each GL call replaced by
// the port's own GXM layer (src/vita/gxm/hp2gxm). The same programs (the Cg
// vitaGL's translator makes from the same GLSL, compiled with the same
// options), the same state and the same scene/scissor handling, so the GPU
// draws the same pixels. Included from ecstasye.cpp inside namespace hp2 in
// place of the Vulkan Storage.

// GL blend tokens, kept with GL's values so logs compare with the vitaGL build.
using GlEnum=std::uint32_t;
constexpr GlEnum GL_ZERO=0,GL_ONE=1,GL_SRC_ALPHA=0x0302,GL_ONE_MINUS_SRC_ALPHA=0x0303,GL_DST_ALPHA=0x0304,
    GL_ONE_MINUS_DST_ALPHA=0x0305,GL_FUNC_ADD=0x8006,GL_FUNC_SUBTRACT=0x800A,GL_FUNC_REVERSE_SUBTRACT=0x800B;

// Diagnostic: bytes of live textures (renderer.vitagl.memory).
inline std::atomic<std::uint64_t> glLiveTextureBytes{0},glLiveTextureCount{0},glTargetBuilds{0},glBufferBuilds{0};
inline SceGxmContext* gxmContext{};
inline SceGxmShaderPatcher* gxmPatcher{};
namespace {
// One GPU-visible buffer the CPU writes in place (uncached main RAM, or CDRAM).
struct GlMappedBuffer {
    std::size_t size{};
    std::uint8_t* mapped{};
    void Destroy() noexcept {
        hp2gxm::FreeLater(mapped); // queued frames may still read it
        size=0;mapped=nullptr;
    }
    // vram: CDRAM first (GPU-fast; CPU writes only, never read back), else
    // main RAM first: vitaGL's GL_STATIC_DRAW / GL_DYNAMIC_DRAW placement.
    void Ensure(std::size_t required,bool vram=false) {
        if(mapped && size>=required)return;
        // Grow by half again: each regrowth leaves the old block allocated
        // until its deferred free, so small steps churn GPU memory.
        // (Capacity is read before Destroy, which zeroes it.)
        const auto previous=size;
        const auto grown=previous ? previous+previous/2:std::size_t(0);
        Destroy();++glBufferBuilds;
        size=std::max<std::size_t>((std::max(required,grown)+65535u)&~std::size_t(65535u),65536u);
        mapped=static_cast<std::uint8_t*>(hp2gxm::Alloc(size,256,vram ? hp2gxm::Memory::Cdram:hp2gxm::Memory::Ram));
        Require(mapped!=nullptr,"GXM could not allocate a native geometry buffer");
    }
};

// A texture owned through a stable heap handle: the preparing thread refers
// to it while only the GL thread creates, fills or deletes it.
struct GlTexture {
    hp2gxm::Texture image;
    std::uint32_t bytes{};
};
// Small fixed programs (sun query, half depth copy, half composite): one
// vec2 attribute a_pos on stream 0.
struct GlSmallProgram {
    const SceGxmProgram* vertexGxp{};const SceGxmProgram* fragmentGxp{};
    SceGxmShaderPatcherId vertexId{},fragmentId{};
    SceGxmVertexProgram* vertex{};SceGxmFragmentProgram* fragment{};
};
struct GlPendingTexture {
    GlTexture* texture{};
    std::vector<std::uint8_t> rgba;
    std::uint32_t width{},height{};
    hp2gxm::Filter filter{};hp2gxm::Wrap wrapS{},wrapT{};
''')

span('struct GlProgram {','    std::uint32_t shading{UINT32_MAX};',
'''struct GlProgram {
    std::uint32_t program{}; // nonzero: compiled and registered with the patcher
    bool failed{};
    SceGxmShaderPatcherId vertexId{};
''')

rep('''    struct GlTarget {GLuint texture{},framebuffer{};std::uint32_t width{},height{};};''',
'''    struct GlTarget {hp2gxm::Texture texture;hp2gxm::Target target;std::uint32_t width{},height{};};''')
rep('''    GLuint halfDepthTexture{},halfCompositeProgram{},halfQuad{};''',
'''    using SmallProgram=GlSmallProgram;
    bool BuildSmallProgram(SmallProgram& program,const char* vertexSource,const char* fragmentSource,const char* what,
        const SceGxmBlendInfo& blend);
    SmallProgram halfCompositeProgram,halfDepthCopyProgram;
    float* halfQuad{};''')
rep('''    bool halfPrewarmed{};GLuint gpuDiagWhite{};GLuint halfDepthCopyProgram{};GLint halfDepthCopyMap{-1};bool halfDepthCopyFailed{},halfHardwareDepth{};
    GLint halfCompositeFlip{-1};
''','''    bool halfPrewarmed{};GlTexture gpuDiagWhite;bool halfDepthCopyFailed{},halfHardwareDepth{};
''')
rep('''std::array<float,4> halfBounds{{0.0f,0.0f,-1.0f,-1.0f}};GLuint halfBoundsQuad{};''',
'''std::array<float,4> halfBounds{{0.0f,0.0f,-1.0f,-1.0f}};''')
rep('''    int displayTargetScenes{};
''','')
rep('''    struct SunQuery {GLuint query{};EcstasyDepthTransfer request;bool pending{};};''',
'''    struct SunQuery {unsigned query{};EcstasyDepthTransfer request;bool pending{};};''')
rep('''    GLuint sunQueryProgram{},sunQueryBuffer{};GLint sunQueryDepth{-1};bool sunQueryFailed{};''',
'''    SmallProgram sunQueryProgram;bool sunQueryFailed{};''')
span('    // Direct GXM path ownership: GXM state issued','    bool gxmDirectTouched{},glTouchedSinceDirect{true};',
'''    // hp2gxm::StateEpoch at the last direct bind: a scene begin or the
    // layer's own draws (scissor mask, clear) invalidate the bindings.
    std::uint32_t directEpoch{};
''')
rep('''    void EnterGl() {if(gxmDirectTouched) {vglHp2Invalidate();gxmDirectTouched=false;}glTouchedSinceDirect=true;}
''','')
rep('''        glDisable(GL_CULL_FACE);
        glDepthFunc(GL_LEQUAL);
        glClearColor(0.0f,0.0f,0.0f,1.0f);
        glClearDepthf(1.0f);
''','''        gxmContext=hp2gxm::Context();gxmPatcher=hp2gxm::Patcher();
        hp2gxm::DepthFunc(SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
''')
rep('''            for(auto* texture:packet.deletes) {if(texture->name)glDeleteTextures(1,&texture->name);delete texture;}''',
'''            for(auto* texture:packet.deletes) {hp2gxm::ReleaseTexture(texture->image);delete texture;}''')
rep('''        for(auto& target:glTargets) {
            if(target.framebuffer)glDeleteFramebuffers(1,&target.framebuffer);
            if(target.texture)glDeleteTextures(1,&target.texture);
            target={};
        }''','''        for(auto& target:glTargets) {
            hp2gxm::ReleaseTarget(target.target);hp2gxm::ReleaseTexture(target.texture);
            target={};
        }''')
rep('''if(auto* handle=glTextureOf(texture)) {if(handle->name) {glDeleteTextures(1,&handle->name);glLiveTextureBytes-=handle->bytes;--glLiveTextureCount;}delete handle;}''',
'''if(auto* handle=glTextureOf(texture)) {if(handle->image.data) {hp2gxm::ReleaseTexture(handle->image);glLiveTextureBytes-=handle->bytes;--glLiveTextureCount;}delete handle;}''')
rep('''        for(auto& entry:programs)if(entry.second.program)glDeleteProgram(entry.second.program);
''','')
span('    // GL thread: (re)create a target\'s texture and framebuffer.','        glBindFramebuffer(GL_FRAMEBUFFER,0);\n    }',
'''    // GL thread: (re)create a target's colour texture and render target
    // (its depth buffer is created on first use, as vitaGL's hidden one).
    void EnsureGlTarget(std::size_t id,std::uint32_t width,std::uint32_t height)
    {
        auto& target=glTargets[id];
        if(target.texture.data && target.width==width && target.height==height)return;
        ++glTargetBuilds;
        target.width=width;target.height=height;
        hp2gxm::SetTextureImage(target.texture,width,height,nullptr);
        hp2gxm::SetTextureSampler(target.texture,hp2gxm::Filter::Linear,hp2gxm::Filter::Linear,hp2gxm::Wrap::Clamp,hp2gxm::Wrap::Clamp);
        hp2gxm::SetTarget(target.target,target.texture);
    }
''')
rep('''    building->uploads.push_back({handle,{},width,height,linear ? GL_LINEAR:GL_NEAREST,
        (wire[0x4c]&1u) ? GL_REPEAT:GL_CLAMP_TO_EDGE,(wire[0x4c]&2u) ? GL_REPEAT:GL_CLAMP_TO_EDGE});''',
'''    building->uploads.push_back({handle,{},width,height,linear ? hp2gxm::Filter::Linear:hp2gxm::Filter::Point,
        (wire[0x4c]&1u) ? hp2gxm::Wrap::Repeat:hp2gxm::Wrap::Clamp,(wire[0x4c]&2u) ? hp2gxm::Wrap::Repeat:hp2gxm::Wrap::Clamp});''')
save()
