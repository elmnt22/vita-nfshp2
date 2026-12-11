# Part 3: Submit (uploads, passes, draws, swap, stats).
import sys,os
exec(open(os.path.join(os.path.dirname(os.path.abspath(sys.argv[0])),'common.py')).read())

rep('''        const std::uint32_t observed=*static_cast<volatile std::uint32_t*>(query_fence.address);''',
'''        const std::uint32_t observed=hp2gxm::ScenesDone();''')
rep('''        record.fence=query_fence.value;''','''        record.fence=hp2gxm::ScenesIssued();''')
s=s.replace('gxm_context','gxmContext')
s=s.replace('&gxm_depth_stencil_surface','hp2gxm::DisplayDepth()')
rep('''    struct GpuFrameCounts {unsigned draws,blended,passes,scissorUpdates,alphaTested;double textureBytes;std::vector<GLuint> seen;};''',
'''    struct GpuFrameCounts {unsigned draws,blended,passes,scissorUpdates,alphaTested;double textureBytes;std::vector<const SceGxmTexture*> seen;};''')
span('    for(auto& upload:packet.uploads) {','        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,upload.wrapT);\n    }',
'''    for(auto& upload:packet.uploads) {
        auto* texture=upload.texture;
        if(!texture->image.data)++glLiveTextureCount;
        glLiveTextureBytes-=texture->bytes;texture->bytes=upload.width*upload.height*4u;glLiveTextureBytes+=texture->bytes;
        hp2gxm::SetTextureImage(texture->image,upload.width,upload.height,upload.rgba.empty() ? nullptr:upload.rgba.data());
        hp2gxm::SetTextureSampler(texture->image,upload.filter,upload.filter,upload.wrapS,upload.wrapT);
    }
''')
rep('''residentVertices.Ensure(GL_ARRAY_BUFFER,packet.residentVertexCapacity,ecstasyResidentVram ? GL_STATIC_DRAW:GL_DYNAMIC_DRAW);''',
'''residentVertices.Ensure(packet.residentVertexCapacity,ecstasyResidentVram!=0);''')
rep('''residentIndices.Ensure(GL_ELEMENT_ARRAY_BUFFER,packet.residentIndexCapacity,ecstasyResidentVram ? GL_STATIC_DRAW:GL_DYNAMIC_DRAW);''',
'''residentIndices.Ensure(packet.residentIndexCapacity,ecstasyResidentVram!=0);''')
for name in ('vertexStream','indexStream','instanceStream','linearIndices'):
    for target in ('GL_ARRAY_BUFFER','GL_ELEMENT_ARRAY_BUFFER'):
        s=s.replace(name+'.Ensure('+target+',',name+'.Ensure(')
rep('''            !glTargets[static_cast<std::size_t>(batch.sampledTarget)].texture))return false;''',
'''            !glTargets[static_cast<std::size_t>(batch.sampledTarget)].texture.data))return false;''')
rep('''    for(GLuint attribute=0;attribute<4;++attribute)glEnableVertexAttribArray(attribute);
''','')
rep('''    if(instanceRows) {
        for(GLuint attribute=4;attribute<9;++attribute) {glEnableVertexAttribArray(attribute);glVertexAttribDivisor(attribute,1);}
    }
''','')
rep('''    GLuint activeVertexBuffer=0,activeIndexBuffer=0,activeTexture=~0u;
    // Shading indices address this frame's table only; direct uniform
    // blocks live in vitaGL's circular pool and are reused within a frame only.
    for(auto& entry:programs) {
        entry.second.shading=UINT32_MAX;entry.second.dShading=UINT32_MAX;''',
'''    // Shading indices address this frame's table only; direct uniform
    // blocks live in this frame's transient ring and are reused within it only.
    for(auto& entry:programs) {
        entry.second.dShading=UINT32_MAX;''')
rep('''    if(ecstasyGxmDirect && !linearIndices.name) {''','''    if(!linearIndices.mapped) {''')
rep('''        if(ecstasyGxmDirect && ++directFrames==300) {''','''        if(++directFrames==300) {''')

# Pass binding and clear.
span('''        GLint height=static_cast<GLint>(packet.height);
        EnterGl();''','''        glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);''',
'''        int height=static_cast<int>(packet.height);
        hp2gxm::ScissorEnable(false);
        if(offscreen) {
            auto& target=glTargets[static_cast<std::size_t>(id)];
            height=static_cast<int>(target.height);
            hp2gxm::BindTarget(target.target);
            hp2gxm::Viewport(0,0,static_cast<int>(target.width),static_cast<int>(target.height));
        } else {
            hp2gxm::BindDisplay();
            hp2gxm::Viewport(0,0,static_cast<int>(packet.width),static_cast<int>(packet.height));
        }
        hp2gxm::DepthMask(true);
        {static const float black[4]={0.0f,0.0f,0.0f,1.0f};hp2gxm::Clear(true,black,true,1.0f);}
''')
span('''        int scissorOn=-1;std::array<GLint,4> scissorRect{{-1,-1,-1,-1}};''','''            if(changed && gpuProbeFrame)++gpuCounts.scissorUpdates;
        };''',
'''        int scissorOn=-1;std::array<int,4> scissorRect{{-1,-1,-1,-1}};
        const int passWidth=offscreen ? static_cast<int>(glTargets[static_cast<std::size_t>(id)].width):static_cast<int>(packet.width);
        const auto applyScissor=[&](int x,int y,int w,int h,int fullWidth,int fullHeight) {
            if(!ecstasyScissorElide) {
                if(scissorOn!=1) {hp2gxm::ScissorEnable(true);scissorOn=1;}
                const std::array<int,4> rect{{x,y,w,h}};
                if(rect!=scissorRect) {hp2gxm::Scissor(x,y,w,h);scissorRect=rect;if(gpuProbeFrame)++gpuCounts.scissorUpdates;}
                return;
            }
            const bool full=x<=0 && y<=0 && x+w>=fullWidth && y+h>=fullHeight;
            if(full) {
                if(scissorOn!=0) {hp2gxm::ScissorEnable(false);scissorOn=0;if(gpuProbeFrame)++gpuCounts.scissorUpdates;}
                return;
            }
            const std::array<int,4> rect{{x,y,w,h}};
            const bool changed=rect!=scissorRect || scissorOn!=1;
            if(rect!=scissorRect) {hp2gxm::Scissor(x,y,w,h);scissorRect=rect;}
            if(scissorOn!=1) {hp2gxm::ScissorEnable(true);scissorOn=1;}
            if(changed && gpuProbeFrame)++gpuCounts.scissorUpdates;
        };''')
rep('''        const GlProgram* activeProgram{};
        const VkDrawBatch* previous{};
        GlBlendState activeBlend;bool blendKnown=false;
        int activeDepth=-1,activeDepthWrite=-1;
        activeTexture=~0u;
        // Direct GXM bindings issued since the last vitaGL activity.''','''        const VkDrawBatch* previous{};
        int activeDepth=-1,activeDepthWrite=-1;
        // Direct GXM bindings issued since the layer last invalidated them.''')

# The draw body from the flip onward: direct GXM only.
span('''            const float drawFlip=halfMode ? 1.0f:yflip;''','''            ++drawn;previous=&batch;
        };''',
r'''            const float drawFlip=halfMode ? 1.0f:yflip;
            // Every draw goes direct: the same programs, state and buffers the
            // vitaGL build handed to GXM. (A variant the patcher cannot set up
            // was drawn through vitaGL's own path there; here it is skipped
            // and counted in renderer.gxm.direct "gl".)
            SceGxmFragmentProgram* directFragment{};
            if(GxmSetup(program,key,instanced) && (texturing || program.textureUnit<0) && (halfMode || program.depthUnit<0)) {
                if(&program==lastFragmentProgram && blend==lastFragmentBlend && halfMode==lastFragmentHalf)directFragment=lastFragment;
                else {
                    directFragment=GxmFragment(program,GxmBlendFor(blend,halfMode));
                    lastFragmentProgram=&program;lastFragmentBlend=blend;lastFragmentHalf=halfMode;lastFragment=directFragment;
                }
            }
            if(!directFragment) {++directFallbacks;++skipped;return;}
            if(program.uYflip>=0 && (!program.dFlipValid || program.dFlip!=drawFlip)) {
                program.vertexUniforms[static_cast<std::size_t>(program.uYflip)]=drawFlip;
                program.dFlip=drawFlip;program.dFlipValid=true;program.vertexDirty=true;
            }
            if(halfMode && program.uDepthmap>=0 && (!program.dDepthmapValid || program.dDepthmapDivisor!=halfDivisor)) {
                program.dDepthmapDivisor=halfDivisor;
                const float w=static_cast<float>(packet.width/halfDivisor),h=static_cast<float>(packet.height/halfDivisor);
                float* map=program.fragmentUniforms.data()+program.uDepthmap;
                if(ecstasyHalfResDepthFlip) {map[0]=1.0f/w;map[1]=-1.0f/h;map[2]=0.0f;map[3]=1.0f;}
                else {map[0]=1.0f/w;map[1]=1.0f/h;map[2]=0.0f;map[3]=0.0f;}
                program.dDepthmapValid=true;program.fragmentDirty=true;
            }
            if(halfMode) {++halfBatches;if(batch.depthWrite)++halfDepthWrites;}
            auto* const vertexBase=batch.residentGeometry ? residentVertices.mapped:vertexStream.mapped;
            if(!vertexBase) {++skipped;return;}
            if(halfMode && (!previous || std::memcmp(&previous->viewport,&batch.viewport,sizeof(batch.viewport)))) {
                const auto& viewport=batch.viewport;
                const float scale=1.0f/static_cast<float>(halfDivisor);
                hp2gxm::Viewport(static_cast<int>(viewport.x*scale),static_cast<int>(viewport.y*scale),
                    static_cast<int>(viewport.width*scale),static_cast<int>(viewport.height*scale));
                hp2gxm::DepthRange(viewport.minDepth,viewport.maxDepth);
            } else if(!previous || std::memcmp(&previous->viewport,&batch.viewport,sizeof(batch.viewport))) {
                const auto& viewport=batch.viewport;
                hp2gxm::Viewport(static_cast<int>(viewport.x),
                    offscreen ? static_cast<int>(viewport.y):
                    height-static_cast<int>(viewport.y)-static_cast<int>(viewport.height),
                    static_cast<int>(viewport.width),static_cast<int>(viewport.height));
                hp2gxm::DepthRange(viewport.minDepth,viewport.maxDepth);
            }
            if(halfMode) {
                const auto& scissor=batch.scissor;
                const int d=static_cast<int>(halfDivisor);
                const int x0=scissor.offset.x/d,y0=scissor.offset.y/d;
                const int x1=(scissor.offset.x+static_cast<int>(scissor.extent.width)+d-1)/d;
                const int y1=(scissor.offset.y+static_cast<int>(scissor.extent.height)+d-1)/d;
                applyScissor(x0,y0,x1-x0,y1-y0,static_cast<int>(packet.width)/d,static_cast<int>(packet.height)/d);
            } else {
                const auto& scissor=batch.scissor;
                applyScissor(scissor.offset.x,offscreen ? scissor.offset.y:
                    height-scissor.offset.y-static_cast<int>(scissor.extent.height),
                    static_cast<int>(scissor.extent.width),static_cast<int>(scissor.extent.height),passWidth,height);
            }
            const int depth=batch.depth && (!halfMode || halfHardwareDepth) ? 1:0,depthWrite=batch.depthWrite && !halfMode ? 1:0;
            if(depth!=activeDepth) {hp2gxm::DepthTest(depth!=0);activeDepth=depth;}
            if(depthWrite!=activeDepthWrite) {hp2gxm::DepthMask(depthWrite!=0);activeDepthWrite=depthWrite;}
            std::uint32_t texWidth{},texHeight{};
            const SceGxmTexture* directTexture{};
            if(texturing) {
                if(sampled) {
                    const auto& source=glTargets[static_cast<std::size_t>(batch.sampledTarget)];
                    directTexture=source.texture.data ? &source.texture.gxm:nullptr;texWidth=source.width;texHeight=source.height;
                } else {
                    Require(batch.texture<packet.textures.size(),"vitaGL draw lost its cached texture");
                    const auto& texture=packet.textures[batch.texture];
                    directTexture=texture.texture && texture.texture->image.data ? &texture.texture->image.gxm:nullptr;
                    texWidth=texture.width;texHeight=texture.height;
                }
                if((ecstasyGpuDiag==1||ecstasyGpuDiag==7) && !sampled) {
                    if(!gpuDiagWhite.image.data) {
                        static const std::uint8_t white[4]={255,255,255,128};
                        hp2gxm::SetTextureImage(gpuDiagWhite.image,1,1,white);
                        hp2gxm::SetTextureSampler(gpuDiagWhite.image,hp2gxm::Filter::Point,hp2gxm::Filter::Point,hp2gxm::Wrap::Repeat,hp2gxm::Wrap::Repeat);
                    }
                    directTexture=&gpuDiagWhite.image.gxm;
                }
                if(gpuProbeFrame && std::find(gpuCounts.seen.begin(),gpuCounts.seen.end(),directTexture)==gpuCounts.seen.end()) {
                    gpuCounts.seen.push_back(directTexture);gpuCounts.textureBytes+=4.0*texWidth*texHeight;
                }
            }
            if(gpuProbeFrame) {++gpuCounts.draws;if(blend.enable)++gpuCounts.blended;}
            if(ecstasyGpuDiag==3) {hp2gxm::ScissorEnable(true);hp2gxm::Scissor(0,0,8,8);scissorOn=-1;scissorRect={{-1,-1,-1,-1}};}
            if(program.uFparam>=0) {
                const float texelX=texWidth ? 1.0f/static_cast<float>(texWidth):0.0f;
                const float texelY=texHeight ? 1.0f/static_cast<float>(texHeight):0.0f;
                const std::array<float,4> parameters{{batch.blendConstant,texelX,texelY,0.0f}};
                if(!program.dParametersValid || parameters!=program.dParameters) {
                    std::memcpy(program.fragmentUniforms.data()+program.uFparam,parameters.data(),sizeof(parameters));
                    program.dParameters=parameters;program.dParametersValid=true;program.fragmentDirty=true;
                }
            }
            std::uint32_t instances=1;
            if(instanced)instances=instanceRun[batchIndex];
            else if(batch.nativeGpuPosition) {
                std::array<float,20> transform;
                std::copy_n(batch.nativeLocalToClip.begin(),16,transform.begin());
                std::copy_n(batch.nativeClipMapping.begin(),4,transform.begin()+16);
                if(!program.dTransformValid || std::memcmp(transform.data(),program.dTransform.data(),sizeof(transform))) {
                    float* u=program.vertexUniforms.data();
                    const int offsets[5]={program.uM0,program.uM1,program.uM2,program.uM3,program.uClipmap};
                    for(int row=0;row<5;++row)if(offsets[row]>=0)std::memcpy(u+offsets[row],transform.data()+row*4,4*sizeof(float));
                    program.dTransform=transform;program.dTransformValid=true;program.vertexDirty=true;
                }
            }
            if(shade && batch.nativeShadingIndex!=program.dShading) {
                const auto first=batch.nativeShadingIndex;
                Require(first+19u<=gatheredGlyphBounds.size(),"vitaGL shading record exceeds the frame table");
                const auto& record=gatheredGlyphBounds;
                std::uint32_t flags{},mode{},material{};
                std::memcpy(&flags,&record[first][0],4);std::memcpy(&mode,&record[first][1],4);
                std::memcpy(&material,&record[first][2],4);
                float* u=program.vertexUniforms.data();
                if(program.uShade>=0)std::memcpy(u+program.uShade,record[first].data(),19*4*sizeof(float));
                if(program.uMat>=0) {
                    if(material && material+4u<=gatheredGlyphBounds.size())
                        for(int row=0;row<4;++row)std::memcpy(u+program.uMat+row*4,record[material+row].data(),4*sizeof(float));
                    else std::fill_n(u+program.uMat,16,0.0f);
                }
                if(program.uFlags>=0) {
                    u[program.uFlags]=(flags&128u) ? 1.0f:0.0f;u[program.uFlags+1]=(flags&64u) ? 1.0f:0.0f;
                    u[program.uFlags+2]=(flags&4u) ? 1.0f:0.0f;u[program.uFlags+3]=(mode&1u) ? 1.0f:0.0f;
                }
                if(program.uFlags2>=0) {
                    u[program.uFlags2]=(mode&2u) ? 1.0f:0.0f;u[program.uFlags2+1]=0.0f;u[program.uFlags2+2]=0.0f;u[program.uFlags2+3]=0.0f;
                }
                program.dShading=first;program.vertexDirty=true;
            }
            // Wireframe (debug): the triangle index list read as lines, as GL_LINES did.
            const auto topology=batch.wireframe ? SCE_GXM_PRIMITIVE_LINES:SCE_GXM_PRIMITIVE_TRIANGLES;
            if(ecstasyGpuDiag==6) {++skipped;previous=&batch;return;}
            const auto issueStart=profNow();
            if(prof) {profPre+=issueStart-drawStart;profDraws+=1;}
            const void* indexBase=batch.indexed ? (batch.residentIndices ? residentIndices.mapped:indexStream.mapped):linearIndices.mapped;
            if(!indexBase) {++skipped;previous=&batch;return;}
            // Scene begin and scissor mask (the layer's own draws) come first;
            // any of them invalidates the bindings below.
            {
                const auto syncStart=profNow();
                if(!hp2gxm::PrepareDraw()) {++skipped;previous=&batch;return;}
                if(hp2gxm::StateEpoch()!=directEpoch) {
                    directReset();directEpoch=hp2gxm::StateEpoch();++directScissorSyncs;
                    if(prof)profSync+=static_cast<std::uint32_t>(sceKernelGetSystemTimeWide())-syncStart;
                }
            }
            const bool programChanged=&program!=dProgram;
            if(programChanged) {sceGxmSetVertexProgram(gxmContext,program.vertexProgram);dProgram=&program;++directCalls[0];}
            if(directFragment!=dFragment) {sceGxmSetFragmentProgram(gxmContext,directFragment);dFragment=directFragment;++directCalls[1];}
            if(!program.vertexUniforms.empty() && (program.vertexDirty || !program.vertexBlock || programChanged)) {
                if(program.vertexDirty || !program.vertexBlock) {
                    program.vertexBlock=hp2gxm::Transient(program.vertexUniforms.size()*sizeof(float),16);
                    std::memcpy(program.vertexBlock,program.vertexUniforms.data(),program.vertexUniforms.size()*sizeof(float));
                    program.vertexDirty=false;
                }
                sceGxmSetVertexDefaultUniformBuffer(gxmContext,program.vertexBlock);++directCalls[2];
            }
            if(!program.fragmentUniforms.empty() && (program.fragmentDirty || !program.fragmentBlock || programChanged)) {
                if(program.fragmentDirty || !program.fragmentBlock) {
                    program.fragmentBlock=hp2gxm::Transient(program.fragmentUniforms.size()*sizeof(float),16);
                    std::memcpy(program.fragmentBlock,program.fragmentUniforms.data(),program.fragmentUniforms.size()*sizeof(float));
                    program.fragmentDirty=false;
                }
                sceGxmSetFragmentDefaultUniformBuffer(gxmContext,program.fragmentBlock);++directCalls[3];
            }
            if(program.textureUnit>=0) {
                if(directTexture && (directTexture!=dTexture || program.textureUnit!=dTextureUnit)) {
                    sceGxmSetFragmentTexture(gxmContext,static_cast<unsigned>(program.textureUnit),directTexture);
                    dTexture=directTexture;dTextureUnit=program.textureUnit;++directCalls[4];
                }
            }
            if(program.depthUnit>=0) {
                const auto* texture=hp2gxm::DisplayDepthTexture();
                if(texture!=dDepthTexture || program.depthUnit!=dDepthUnit) {
                    sceGxmSetFragmentTexture(gxmContext,static_cast<unsigned>(program.depthUnit),texture);
                    dDepthTexture=texture;dDepthUnit=program.depthUnit;++directCalls[5];
                }
            }
            if(instanced) {
                const void* instanceBase=instanceStream.mapped+static_cast<std::size_t>(instanceRow[batchIndex])*80u;
                if(instanceBase!=dStream1) {sceGxmSetVertexStream(gxmContext,1,instanceBase);dStream1=instanceBase;++directCalls[7];}
                ++directCalls[8];
            }
            if(ecstasyDiagNoDraw==1 || (ecstasyDiagNoDraw==2 && batch.particle)) {}
            else if(batch.indexed) {
                if(vertexBase!=dStream0) {sceGxmSetVertexStream(gxmContext,0,vertexBase);dStream0=vertexBase;++directCalls[6];}
                ++directCalls[9];
                const auto* indices=static_cast<const std::uint8_t*>(indexBase)+static_cast<std::size_t>(batch.first)*sizeof(std::uint32_t);
                if(instanced)sceGxmDrawInstanced(gxmContext,topology,SCE_GXM_INDEX_FORMAT_U32,indices,batch.count*instances,batch.count);
                else sceGxmDraw(gxmContext,topology,SCE_GXM_INDEX_FORMAT_U32,indices,batch.count);
            } else {
                constexpr std::uint32_t chunk=60000u;
                for(std::uint32_t done=0;done<batch.count;done+=chunk) {
                    const auto n=std::min(chunk,batch.count-done);
                    const void* stream=vertexBase+static_cast<std::size_t>(batch.first+done)*sizeof(VkVertex);
                    if(stream!=dStream0) {sceGxmSetVertexStream(gxmContext,0,stream);dStream0=stream;++directCalls[6];}
                    if(instanced)sceGxmDrawInstanced(gxmContext,topology,SCE_GXM_INDEX_FORMAT_U32,indexBase,n,n);
                    else sceGxmDraw(gxmContext,topology,SCE_GXM_INDEX_FORMAT_U32,indexBase,n);
                }
            }
            ++directDraws;++drawn;previous=&batch;
            if(ecstasyGxmFlushDraws>0 && ++sinceFlush>=ecstasyGxmFlushDraws) {
                sinceFlush=0;
                const int result=sceGxmMidSceneFlush(gxmContext,0,nullptr,nullptr);
                static int flushErrors=0;
                if(result<0 && flushErrors<4) {
                    ++flushErrors;char detail[48];std::snprintf(detail,sizeof(detail),"error=0x%08x",static_cast<unsigned>(result));
                    platform::RecordSessionEvent("renderer.gxm.midscene_flush",detail);
                }
            }
            if(prof)profIssue+=static_cast<std::uint32_t>(sceKernelGetSystemTimeWide())-issueStart;
        };''')
rep('''        const auto resetState=[&] {
            activeProgram=nullptr;previous=nullptr;blendKnown=false;activeDepth=activeDepthWrite=-1;
            activeTexture=~0u;activeVertexBuffer=0;
            scissorOn=-1;scissorRect={{-1,-1,-1,-1}}; // half begin/end leave the test on
        };''','''        const auto resetState=[&] {
            previous=nullptr;activeDepth=activeDepthWrite=-1;
            scissorOn=-1;scissorRect={{-1,-1,-1,-1}}; // half begin/end leave the test on
        };''')
s=s.replace('                EnterGl();\n','')
s=s.replace('            EnterGl();\n','')
rep('''        EnterGl();
        glDisable(GL_SCISSOR_TEST);
        if(prof)profPass+=''','''        hp2gxm::ScissorEnable(false);
        if(prof)profPass+=''')
span('''    if(ecstasyGxmParity && ecstasyGxmDirect && nextScreenshot<ecstasyScreenshotFrames.size() &&''','''        ecstasyGxmDirect=1;
    }''','')
rep('''    for(std::size_t id=1;id<kTargets;++id)if(!visited[id])skipped+=targetBatches[id].size();
    glDisable(GL_SCISSOR_TEST);''','''    for(std::size_t id=1;id<kTargets;++id)if(!visited[id])skipped+=targetBatches[id].size();
    hp2gxm::ScissorEnable(false);''')
rep('''        if(texture->name) {glDeleteTextures(1,&texture->name);glLiveTextureBytes-=texture->bytes;--glLiveTextureCount;}''',
'''        if(texture->image.data) {hp2gxm::ReleaseTexture(texture->image);glLiveTextureBytes-=texture->bytes;--glLiveTextureCount;}''')
rep('''        gpuHeavyShotPending=false;
        EnterGl();''','''        gpuHeavyShotPending=false;''') if s.count('''        gpuHeavyShotPending=false;
        EnterGl();''') else None
rep('''    if(vsync>=0)vglWaitVblankStart(vsync ? GL_TRUE:GL_FALSE);
    if(ecstasyVsyncInterval>0 && vsync_interval!=0u)vsync_interval=static_cast<std::uint32_t>(ecstasyVsyncInterval);''',
'''    if(vsync>=0)hp2gxm::SetVsyncInterval(vsync ? 1u:0u);
    if(ecstasyVsyncInterval>0 && hp2gxm::VsyncInterval()!=0u)hp2gxm::SetVsyncInterval(static_cast<std::uint32_t>(ecstasyVsyncInterval));''')
rep('''    vglSwapBuffers(GL_FALSE);''','''    hp2gxm::Swap();''')
span('''    if(ecstasyHalfResParticles && !displayTargetScenes) {''','''        platform::RecordSessionEvent("renderer.vitagl.display_target",detail);
    }''','')
rep('''                    static_cast<unsigned>(vglMemFree(VGL_MEM_VRAM)/1024),static_cast<unsigned>(vglMemFree(VGL_MEM_RAM)/1024),
                    static_cast<unsigned>(vglMemFree(VGL_MEM_PHYCONT)/1024),''','''                    static_cast<unsigned>(hp2gxm::FreeBytes(hp2gxm::Memory::Cdram)/1024),static_cast<unsigned>(hp2gxm::FreeBytes(hp2gxm::Memory::Ram)/1024),
                    static_cast<unsigned>(hp2gxm::FreeBytes(hp2gxm::Memory::Phycont)/1024),''')
rep('''            static_cast<unsigned>(vglMemFree(VGL_MEM_VRAM)/1024),static_cast<unsigned>(vglMemFree(VGL_MEM_RAM)/1024),
            static_cast<unsigned>(vglMemFree(VGL_MEM_PHYCONT)/1024),static_cast<unsigned>(vglMemFree(VGL_MEM_BUDGET)/1024),
            static_cast<unsigned>(vglMemTotal(VGL_MEM_VRAM)/1024),static_cast<unsigned>(vglMemTotal(VGL_MEM_RAM)/1024),
            static_cast<unsigned>(vglMemTotal(VGL_MEM_PHYCONT)/1024));''','''            static_cast<unsigned>(hp2gxm::FreeBytes(hp2gxm::Memory::Cdram)/1024),static_cast<unsigned>(hp2gxm::FreeBytes(hp2gxm::Memory::Ram)/1024),
            static_cast<unsigned>(hp2gxm::FreeBytes(hp2gxm::Memory::Phycont)/1024),
            static_cast<unsigned>((hp2gxm::FreeBytes(hp2gxm::Memory::Cdram)+hp2gxm::FreeBytes(hp2gxm::Memory::Ram)+hp2gxm::FreeBytes(hp2gxm::Memory::Phycont))/1024),
            static_cast<unsigned>(hp2gxm::TotalBytes(hp2gxm::Memory::Cdram)/1024),static_cast<unsigned>(hp2gxm::TotalBytes(hp2gxm::Memory::Ram)/1024),
            static_cast<unsigned>(hp2gxm::TotalBytes(hp2gxm::Memory::Phycont)/1024));''')
save()
