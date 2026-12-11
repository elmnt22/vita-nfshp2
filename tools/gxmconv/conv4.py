# Part 4: sun queries, half-resolution pass, screenshots, presentation.
import sys,os
exec(open(os.path.join(os.path.dirname(os.path.abspath(sys.argv[0])),'common.py')).read())

span('''bool EcstasyVulkanDevice::Storage::EnsureSunQueryProgram()''','''    return true;
}

void EcstasyVulkanDevice::Storage::IssueSunQueries(const GlFramePacket& packet)''',
r'''namespace {
SceGxmBlendInfo GxmNoColorWrite() noexcept
{
    // glDisable(GL_BLEND) + glColorMask(GL_FALSE x4).
    SceGxmBlendInfo info{};
    info.colorMask=SCE_GXM_COLOR_MASK_NONE;
    info.colorFunc=SCE_GXM_BLEND_FUNC_NONE;info.alphaFunc=SCE_GXM_BLEND_FUNC_NONE;
    info.colorSrc=SCE_GXM_BLEND_FACTOR_SRC_ALPHA;info.colorDst=SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    info.alphaSrc=SCE_GXM_BLEND_FACTOR_ONE;info.alphaDst=SCE_GXM_BLEND_FACTOR_ZERO;
    return info;
}
}

bool EcstasyVulkanDevice::Storage::BuildSmallProgram(SmallProgram& program,const char* vertexSource,const char* fragmentSource,
    const char* what,const SceGxmBlendInfo& blend)
{
    char name[40];std::snprintf(name,sizeof(name),"%s_v",what);
    program.vertexGxp=hp2gxm::CompileProgram(vertexSource,false,name);
    std::snprintf(name,sizeof(name),"%s_f",what);
    program.fragmentGxp=hp2gxm::CompileProgram(fragmentSource,true,name);
    if(!program.vertexGxp || !program.fragmentGxp || !hp2gxm::Register(program.vertexGxp,&program.vertexId) ||
        !hp2gxm::Register(program.fragmentGxp,&program.fragmentId))return false;
    const auto* position=sceGxmProgramFindParameterByName(program.vertexGxp,"a_pos");
    if(!position)return false;
    SceGxmVertexAttribute attribute{};
    attribute.streamIndex=0;attribute.offset=0;attribute.format=SCE_GXM_ATTRIBUTE_FORMAT_F32;attribute.componentCount=2;
    attribute.regIndex=static_cast<unsigned short>(sceGxmProgramParameterGetResourceIndex(position));
    SceGxmVertexStream stream{};
    stream.stride=2*sizeof(float);stream.indexSource=SCE_GXM_INDEX_SOURCE_INDEX_32BIT;
    if(sceGxmShaderPatcherCreateVertexProgram(gxmPatcher,program.vertexId,&attribute,1,&stream,1,&program.vertex)<0)return false;
    return sceGxmShaderPatcherCreateFragmentProgram(gxmPatcher,program.fragmentId,SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        SCE_GXM_MULTISAMPLE_NONE,&blend,program.vertexGxp,&program.fragment)>=0;
}

namespace {
// Draws `count` a_pos vertices (vec2) of a small program as `primitive`; the
// caller has run hp2gxm::PrepareDraw. Its bindings replace the frame's.
void SmallDraw(const GlSmallProgram& program,const float* vertices,std::uint32_t count,
    SceGxmPrimitiveType primitive,const void* linearIndices)
{
    auto* data=hp2gxm::Transient(static_cast<std::size_t>(count)*2*sizeof(float),16);
    if(!data)return;
    std::memcpy(data,vertices,static_cast<std::size_t>(count)*2*sizeof(float));
    sceGxmSetVertexProgram(gxmContext,program.vertex);
    sceGxmSetFragmentProgram(gxmContext,program.fragment);
    sceGxmSetVertexStream(gxmContext,0,data);
    sceGxmDraw(gxmContext,primitive,SCE_GXM_INDEX_FORMAT_U32,linearIndices,count);
}
void SmallUniform(const SceGxmProgram* gxp,bool fragment,const char* name,const float* values,unsigned count)
{
    const auto* parameter=sceGxmProgramFindParameterByName(gxp,name);
    void* buffer{};
    if(fragment)sceGxmReserveFragmentDefaultUniformBuffer(gxmContext,&buffer);
    else sceGxmReserveVertexDefaultUniformBuffer(gxmContext,&buffer);
    if(parameter && buffer)sceGxmSetUniformDataF(buffer,parameter,0,count,values);
}
int SmallSampler(const SceGxmProgram* gxp,const char* name)
{
    const auto* parameter=sceGxmProgramFindParameterByName(gxp,name);
    if(!parameter || sceGxmProgramParameterGetCategory(parameter)!=SCE_GXM_PARAMETER_CATEGORY_SAMPLER)return -1;
    return static_cast<int>(sceGxmProgramParameterGetResourceIndex(parameter));
}
}

// Sun occlusion: one visibility query per request (hp2gxm slots 0-7).
bool EcstasyVulkanDevice::Storage::EnsureSunQueryProgram()
{
    if(!ecstasySunQuery || sunQueryFailed)return false;
    if(!sunQueryProgram.vertex) {
        if(!BuildSmallProgram(sunQueryProgram,kCgSunVertex,kCgSunFragment,"sun_query",GxmNoColorWrite())) {
            sunQueryFailed=true;
            platform::RecordSessionEvent("renderer.vitagl.sun_query","program failed; sun stays unoccluded");
            return false;
        }
        for(std::size_t slot=0;slot<sunQueries.size();++slot)sunQueries[slot].query=static_cast<unsigned>(slot);
    }
    return true;
}

void EcstasyVulkanDevice::Storage::IssueSunQueries(const GlFramePacket& packet)''')

span('''    const auto width=static_cast<std::int32_t>(packet.width),height=static_cast<std::int32_t>(packet.height);
    glBindFramebuffer(GL_FRAMEBUFFER,0);''','''        glDrawArrays(GL_TRIANGLES,0,3);
    }''','''    const auto width=static_cast<std::int32_t>(packet.width),height=static_cast<std::int32_t>(packet.height);
    hp2gxm::BindDisplay();
    hp2gxm::Viewport(0,0,width,height);hp2gxm::DepthRange(0.0f,1.0f);
    hp2gxm::ScissorEnable(false);
    hp2gxm::DepthTest(true);hp2gxm::DepthMask(false);hp2gxm::DepthFunc(SCE_GXM_DEPTH_FUNC_LESS);
    // Scene and scissor-mask updates first, outside every query.
    if(!hp2gxm::PrepareDraw())return;''')
rep('''        const double limit=1.0-1.5/static_cast<double>(request.maximumDepth);
        glUniform1f(sunQueryDepth,static_cast<float>(2.0*limit-1.0));
        slot.request=request;slot.pending=true;
        glBeginQuery(GL_SAMPLES_PASSED,slot.query);
        if(!sunQueryVertices.empty()) {
            glBufferData(GL_ARRAY_BUFFER,static_cast<GLsizeiptr>(sunQueryVertices.size()*sizeof(float)),
                sunQueryVertices.data(),GL_STREAM_DRAW);
            glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,0,nullptr);
            glDrawArrays(GL_TRIANGLES,0,static_cast<GLsizei>(sunQueryVertices.size()/2));
        }
        glEndQuery(GL_SAMPLES_PASSED);
    }
    for(GLuint attribute=1;attribute<4;++attribute)glEnableVertexAttribArray(attribute);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glDepthFunc(GL_LEQUAL);''','''        const double limit=1.0-1.5/static_cast<double>(request.maximumDepth);
        const float z=static_cast<float>(2.0*limit-1.0);
        slot.request=request;slot.pending=true;
        hp2gxm::BeginQuery(slot.query);
        const auto count=static_cast<std::uint32_t>(std::min<std::size_t>(sunQueryVertices.size()/2,60000u));
        if(count) {
            SmallUniform(sunQueryProgram.vertexGxp,false,"u_z",&z,1);
            SmallDraw(sunQueryProgram,sunQueryVertices.data(),count,SCE_GXM_PRIMITIVE_TRIANGLES,linearIndices.mapped);
        }
        hp2gxm::EndQuery(slot.query);
    }
    directEpoch=0; // the query program replaced the frame's bindings
    hp2gxm::DepthFunc(SCE_GXM_DEPTH_FUNC_LESS_EQUAL);''')
rep('''        GLint available=0;glGetQueryObjectiv(slot.query,GL_QUERY_RESULT_AVAILABLE,&available);
        if(!available)continue;
        GLuint passed=0;glGetQueryObjectuiv(slot.query,GL_QUERY_RESULT_NO_WAIT,&passed);''','''        std::uint32_t passed=0;
        if(!hp2gxm::QueryResult(slot.query,passed))continue;''')

span('''void EcstasyVulkanDevice::Storage::BeginHalfParticles(std::uint32_t width,std::uint32_t height)''','''    platform::RecordSessionEvent("renderer.vitagl.screenshot",path);
}''',r'''void EcstasyVulkanDevice::Storage::BeginHalfParticles(std::uint32_t width,std::uint32_t height)
{
    // Diagnostic (Vita halfres_sync.txt): wait for the GPU before the half pass.
    if(ecstasyHalfResSync)hp2gxm::Finish();
    // The display depth, stored at the end of this scene, is sampled as a
    // texture (vglTexImageDepthBuffer forced the store the same way).
    sceGxmDepthStencilSurfaceSetForceStoreMode(hp2gxm::DisplayDepth(),SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
    const auto halfWidth=width/halfDivisor,halfHeight=height/halfDivisor;
    halfTargetCurrent=halfDivisor>2 ? 1:0;
    auto& target=halfTargets[halfTargetCurrent];
    if(!target.texture.data || target.width!=halfWidth || target.height!=halfHeight) {
        target.width=halfWidth;target.height=halfHeight;
        hp2gxm::SetTextureImage(target.texture,halfWidth,halfHeight,nullptr);
        hp2gxm::SetTextureSampler(target.texture,hp2gxm::Filter::Linear,hp2gxm::Filter::Linear,hp2gxm::Wrap::Clamp,hp2gxm::Wrap::Clamp);
        hp2gxm::SetTarget(target.target,target.texture);
    }
    hp2gxm::BindTarget(target.target);
    hp2gxm::ScissorEnable(false);
    hp2gxm::Viewport(0,0,static_cast<int>(halfWidth),static_cast<int>(halfHeight));
    {static const float transparent[4]={0.0f,0.0f,0.0f,0.0f};hp2gxm::Clear(true,transparent,false,1.0f);}
    halfHardwareDepth=false;
    if(ecstasyHalfResHardwareDepth && !halfDepthCopyFailed) {
        if(!halfDepthCopyProgram.vertex &&
            !BuildSmallProgram(halfDepthCopyProgram,kCgDepthCopyVertex,kCgDepthCopyFragment,"half_depth_copy",GxmNoColorWrite())) {
            halfDepthCopyFailed=true;
            platform::RecordSessionEvent("renderer.vitagl.halfres","depth copy program failed; discard depth test");
        }
        if(halfDepthCopyProgram.vertex && halfQuad) {
            const float w=static_cast<float>(halfWidth),h=static_cast<float>(halfHeight);
            const float map[4]={1.0f/w,ecstasyHalfResDepthFlip ? -1.0f/h:1.0f/h,0.0f,ecstasyHalfResDepthFlip ? 1.0f:0.0f};
            hp2gxm::DepthTest(true);hp2gxm::DepthFunc(SCE_GXM_DEPTH_FUNC_ALWAYS);hp2gxm::DepthMask(true);
            if(hp2gxm::PrepareDraw()) {
                SmallUniform(halfDepthCopyProgram.fragmentGxp,true,"u_depthmap",map,4);
                const int unit=SmallSampler(halfDepthCopyProgram.fragmentGxp,"u_depth");
                if(unit>=0)sceGxmSetFragmentTexture(gxmContext,static_cast<unsigned>(unit),hp2gxm::DisplayDepthTexture());
                SmallDraw(halfDepthCopyProgram,halfQuad,4,SCE_GXM_PRIMITIVE_TRIANGLE_STRIP,linearIndices.mapped);
                directEpoch=0;
            }
            hp2gxm::DepthFunc(SCE_GXM_DEPTH_FUNC_LESS_EQUAL);hp2gxm::DepthMask(false);
            halfHardwareDepth=true;
        }
    }
    hp2gxm::ScissorEnable(true);
    ++halfRuns;
}

void EcstasyVulkanDevice::Storage::EndHalfParticles(std::uint32_t width,std::uint32_t height)
{
    if(!halfCompositeProgram.vertex && !halfCompositeFailed) {
        // Premultiplied "over": glBlendEquationSeparate(ADD,ADD) +
        // glBlendFuncSeparate(ONE,ONE_MINUS_SRC_ALPHA,ZERO,ONE).
        SceGxmBlendInfo blend{};
        blend.colorMask=SCE_GXM_COLOR_MASK_ALL;
        blend.colorFunc=SCE_GXM_BLEND_FUNC_ADD;blend.alphaFunc=SCE_GXM_BLEND_FUNC_ADD;
        blend.colorSrc=SCE_GXM_BLEND_FACTOR_ONE;blend.colorDst=SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alphaSrc=SCE_GXM_BLEND_FACTOR_ZERO;blend.alphaDst=SCE_GXM_BLEND_FACTOR_ONE;
        if(!BuildSmallProgram(halfCompositeProgram,kCgCompositeVertex,kCgCompositeFragment,"half_composite",blend)) {
            halfCompositeProgram.vertex=nullptr;halfCompositeFailed=true;
            platform::RecordSessionEvent("renderer.vitagl.halfres","composite program failed; full resolution");
        } else {
            static const float quad[8]={-1.0f,-1.0f,1.0f,-1.0f,-1.0f,1.0f,1.0f,1.0f};
            halfQuad=static_cast<float*>(hp2gxm::Alloc(sizeof(quad),16,hp2gxm::Memory::Ram));
            if(halfQuad)std::memcpy(halfQuad,quad,sizeof(quad));
        }
    }
    hp2gxm::BindDisplay();
    hp2gxm::ScissorEnable(false);
    hp2gxm::Viewport(0,0,static_cast<int>(width),static_cast<int>(height));
    if(!halfCompositeProgram.vertex || !halfQuad) {hp2gxm::ScissorEnable(true);return;}
    hp2gxm::DepthTest(false);hp2gxm::DepthMask(false);
    const float w=1.0f/static_cast<float>(width),h=1.0f/static_cast<float>(height);
    const float map[4]={w,ecstasyHalfResCompositeFlip ? -h:h,0.0f,ecstasyHalfResCompositeFlip ? 1.0f:0.0f};
    // halfBounds (window pixels, set by drawPass): x1<0 full screen, an
    // empty rectangle draws nothing (nothing was drawn into the half target).
    const auto bounds=halfBounds;halfBounds={{0.0f,0.0f,-1.0f,-1.0f}};
    const bool full=bounds[2]<0.0f;
    if(!full && (bounds[2]<=bounds[0] || bounds[3]<=bounds[1])) {++halfCompositeSkipped;hp2gxm::ScissorEnable(true);return;}
    float quad[8];
    if(full)std::memcpy(quad,halfQuad,sizeof(quad));
    else {
        const float W=static_cast<float>(width),H=static_cast<float>(height);
        const float l=bounds[0]/W*2.0f-1.0f,r=bounds[2]/W*2.0f-1.0f,b=bounds[1]/H*2.0f-1.0f,t=bounds[3]/H*2.0f-1.0f;
        const float corners[8]={l,b,r,b,l,t,r,t};
        std::memcpy(quad,corners,sizeof(quad));
        halfCompositeArea+=static_cast<double>((bounds[2]-bounds[0])*(bounds[3]-bounds[1]))/(W*H);
        ++halfCompositeBounded;
    }
    if(hp2gxm::PrepareDraw()) {
        SmallUniform(halfCompositeProgram.fragmentGxp,true,"u_map",map,4);
        const int unit=SmallSampler(halfCompositeProgram.fragmentGxp,"u_tex");
        if(unit>=0)sceGxmSetFragmentTexture(gxmContext,static_cast<unsigned>(unit),&halfTargets[halfTargetCurrent].texture.gxm);
        SmallDraw(halfCompositeProgram,quad,4,SCE_GXM_PRIMITIVE_TRIANGLE_STRIP,linearIndices.mapped);
        directEpoch=0;
    }
    hp2gxm::ScissorEnable(true);
}

void EcstasyVulkanDevice::Storage::SaveScreenshot(std::uint32_t width,std::uint32_t height,std::uint64_t frame)
{
    // The back buffer once the GPU is done with this frame's display scene,
    // stored bottom-up like glReadPixels (the vitaGL build's shots).
    hp2gxm::Finish();
    const auto* source=hp2gxm::BackBuffer();
    const auto stride=static_cast<std::size_t>(hp2gxm::Stride());
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width)*height);
    for(std::uint32_t y=0;y<height;++y)
        std::memcpy(pixels.data()+static_cast<std::size_t>(height-1-y)*width,source+y*stride,width*sizeof(std::uint32_t));
    char path[96];std::snprintf(path,sizeof(path),"ux0:data/NFSHP2/shot_%llu_%ux%u.rgba",
        static_cast<unsigned long long>(frame),width,height);
    if(FILE* file=std::fopen(path,"wb")) {std::fwrite(pixels.data(),4,pixels.size(),file);std::fclose(file);}
    platform::RecordSessionEvent("renderer.vitagl.screenshot",path);
}''')
rep('''    else vglWaitVblankStart(vsync ? GL_TRUE:GL_FALSE);''','''    else hp2gxm::SetVsyncInterval(vsync ? 1u:0u);''')
save()
