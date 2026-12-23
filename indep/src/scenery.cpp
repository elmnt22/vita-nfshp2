#include <chrono>
#include <cstdlib>
#include "indep/inc/Scenery.hpp"
#include "indep/inc/NativeRenderSettings.hpp"
#include "indep/inc/Ecstasy.hpp"
#include "bware/inc/bChunk.hpp"
#include "bware/inc/bWare.hpp"
#include "indep/inc/eMath.hpp"
#include "indep/inc/eLight.hpp"
#include "bware/inc/bWare.hpp"
#include "bware/inc/bMath.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <limits>
#include <set>

namespace { int32_t currentZoneNumber=-1; } // PAL3302B0.
extern uint32_t (*collisionWitnessClockMicros)();
// Diagnostic traversal counters (owner views): tested, clip pass, mask+facing pass, pixel pass, nodes.
static std::array<std::uint64_t,5> sceneryWalkCounters{};
// Diagnostic (diag_fine): owner walk split, node phase vs leaf phase (ms sums).
static std::array<double,2> sceneryWalkPhaseMs{};
extern int diagFineTimers;
// Two-phase section walk: collect the tree's leaves in visit order, then
// evaluate them with software prefetch ahead (same order and results; the
// Cortex-A9 otherwise stalls on each instance/model/footprint/frame line).
// Vita scenery_prefetch_off.txt = 0; PC HP2_SCENERY_PREFETCH (default 1).
namespace hp2 {
int ecstasySceneryPrefetch=[] {
#if !defined(__vita__)
    if(const char* value=std::getenv("HP2_SCENERY_PREFETCH"))return std::atoi(value);
#endif
    return 1;
}();
// Leaf fast path: per-view invariant checks hoisted, branch-free XY
// distances, saturating hardware conversion, in-place draw records. Same
// draws and near-detail state. Vita scenery_leaf_fast_off.txt = 0; PC
// HP2_SCENERY_LEAF_FAST (verified by HP2_SCENERY_PREFETCH=2).
int ecstasySceneryLeafFast=[] {
#if !defined(__vita__)
    if(const char* value=std::getenv("HP2_SCENERY_LEAF_FAST"))return std::atoi(value);
#endif
    return 1;
}();
// Device check of the fast leaf arithmetic against the source helpers
// (Vita scenery_leaf_verify.txt): checks and mismatches.
int ecstasySceneryLeafVerify=0;
std::array<std::uint64_t,2> ecstasySceneryLeafChecks{};
}
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
namespace {
// convertFloatToInt32 semantics (NaN 0, saturating, truncation). ARM VFP
// vcvt.s32.f32 (round toward zero) implements exactly that without compares.
inline std::int32_t sceneryLeafToInt32(float value) noexcept
{
#if defined(__arm__) && defined(__ARM_NEON)
    float converted;
    __asm__("vcvt.s32.f32 %0, %1":"=t"(converted):"t"(value));
    std::int32_t result;std::memcpy(&result,&converted,sizeof(result));
    return result;
#else
    return convertFloatToInt32(value);
#endif
}
// min(instance-bounds, cached-footprint) squared XY distance for a finite
// eye; equal to std::min(sceneryNativeDistanceSquaredXY(...),
// sceneryNativeDistanceSquaredFootprintXY(...)) there. Per axis the clamped
// delta max(lo-e, e-hi, 0) equals the source's branch chain (lo<=hi).
inline float sceneryLeafSquaredXY(const SceneryInstance& instance,const float footprint[4],bool footprintValid,
    const float eye[3]) noexcept
{
    const bool instanceValid=instance.minimum[0]<=instance.maximum[0] && instance.minimum[1]<=instance.maximum[1];
#if defined(__ARM_NEON)
    const auto e=vld1_f32(eye);
    const auto zero=vdup_n_f32(0.0f);
    const auto instanceLow=vcvt_f32_s32(vget_low_s32(vmovl_s16(vld1_s16(instance.minimum))));
    const auto instanceHigh=vcvt_f32_s32(vget_low_s32(vmovl_s16(vld1_s16(instance.maximum))));
    const auto instanceDelta=vmax_f32(vmax_f32(vsub_f32(instanceLow,e),vsub_f32(e,instanceHigh)),zero);
    const auto footprintDelta=vmax_f32(vmax_f32(vsub_f32(vld1_f32(footprint),e),vsub_f32(e,vld1_f32(footprint+2))),zero);
    // [instance x^2+y^2, footprint x^2+y^2]; an invalid source is +inf.
    auto sums=vpadd_f32(vmul_f32(instanceDelta,instanceDelta),vmul_f32(footprintDelta,footprintDelta));
    const uint32x2_t valid={instanceValid ? ~0u:0u,footprintValid ? ~0u:0u};
    sums=vbsl_f32(valid,sums,vdup_n_f32(std::numeric_limits<float>::infinity()));
    return vget_lane_f32(vpmin_f32(sums,sums),0);
#else
    (void)instanceValid;(void)footprintValid;
    return std::min(hp2::sceneryNativeDistanceSquaredXY(instance,eye),
        hp2::sceneryNativeDistanceSquaredFootprintXY(footprint,eye));
#endif
}
}
#if defined(__GNUC__)
#define HP2_PREFETCH(address) __builtin_prefetch(address)
#else
#define HP2_PREFETCH(address) ((void)(address))
#endif
namespace hp2 { extern std::atomic<int> ecstasyAsyncMirrorPhase; extern std::atomic<std::int64_t> ecstasyMirrorZonesNs,ecstasyMirrorSeenNs; extern int ecstasyFastSceneryCapture; extern int ecstasySceneryRuns; extern int ecstasySceneryStripCull; extern int ecstasyParallelSceneryEmit; extern int ecstasyParallelSceneryPrepare; }
namespace hp2 { extern std::array<std::uint64_t,8> ecstasySceneryRejectReasons,ecstasySceneryModelStateReasons; extern std::uint64_t ecstasyRigidSceneryBatched; }
namespace hp2 {int ecstasyParallelEmitRigid=1;} // parallel emit defers rejected rigid models (Vita emit_rigid_off.txt)
int32_t sceneryCurrentZoneNumber(void) {return currentZoneNumber;} // PAL14F8E0.

SceneryInstance* sceneryFindInstanceByIndex(const Scenery* scenery,int32_t section,int32_t instance)
{
    if(!scenery || section<0 || instance<0 || static_cast<size_t>(section)>=scenery->sectionCount)return nullptr;
    ScenerySection* group=scenery->sections[section];
    if(!group || static_cast<size_t>(instance)>=group->instanceCount)return nullptr;
    return group->instances+instance;
}

SceneryInstance* sceneryFindInstance(const Scenery* scenery,uint32_t key)
{
    if(!scenery)return nullptr;
    for(size_t index=0;index<scenery->loadedSectionCount;++index){
        ScenerySection* section=scenery->loadedSections[index];
        for(size_t instance=0;instance<section->instanceCount;++instance){
            SceneryInstance* placement=section->instances+instance;
            if(section->models[placement->modelIndex].levels[0].key==key)return placement;
        }
    }
    return nullptr;
}

void sceneryInstanceFrame(const SceneryInstance* instance,float frame[16])
{
    for(int row=0;row<3;++row){
        for(int column=0;column<3;++column)
            frame[row*4+column]=static_cast<float>(instance->rotation[row*3+column])*0.000030517578125f;
        frame[row*4+3]=0.0f;
        frame[12+row]=instance->position[row];
    }
    frame[15]=1.0f;
}

void sceneryFlipObjectsOnBackwardsTrack(ScenerySection* section)
{
    for(size_t index=0;index<section->instanceCount;++index){
        SceneryInstance& instance=section->instances[index];
        if(!(instance.flags&0x400u))continue;
        // PAL1506C8 loads 0x38800000 (1/16384) for all nine
        // orientation lanes. The separate GetMatrix helper uses1/32768
        // for its own consumers and would halve these placements here.
        float frame[16]{};frame[15]=1.0f;
        for(int row=0;row<3;++row)for(int column=0;column<3;++column)
            frame[row*4+column]=static_cast<float>(instance.rotation[row*3+column])*0.00006103515625f;
        motionMatrixRotateYaw(frame,frame,0x8000u);
        for(int row=0;row<3;++row)for(int column=0;column<3;++column){
            const uint16_t bits=static_cast<uint16_t>(convertFloatToInt32(frame[row*4+column]*16384.0f));
            std::memcpy(instance.rotation+row*3+column,&bits,sizeof(bits));
        }
        // PAL1506E0 requantizes the rotated orientation using16384.
        // Position remains the same point during this half-turn.
    }
}

void sceneryNormalizeSmokeableRotation(int16_t rotation[9])
{
    // InitSmokeables21F270..21F500 rebuilds the actual spawner basis via
    //11BD90, then publishes nine signed lanes at1/16384. This is ordinary
    // native basis construction; no VU/register execution is retained.
    float input[16]{},output[16]{};
    for(int row=0;row<3;++row)for(int lane=0;lane<3;++lane)
        input[row*4+lane]=static_cast<float>(rotation[row*3+lane])/16384.0f;
    const double x=input[0],y=input[1],z=input[2];
    const double crossX=y*input[6]-z*input[5];
    const double crossY=z*input[4]-x*input[6];
    const double crossZ=x*input[5]-y*input[4];
    hp2::Require(x*x+y*y+z*z>0.0 && crossX*crossX+crossY*crossY+crossZ*crossZ>0.0,
        "Smokeable placement has a zero or collinear authored basis");
    motionMatrixOrthonormalize(output,input);
    int16_t rebuilt[9];
    for(int row=0;row<3;++row)for(int lane=0;lane<3;++lane) {
        const float encoded=output[row*4+lane]*16384.0f;
        hp2::Require(std::isfinite(encoded) && encoded>=-32768.0f && encoded<32768.0f,
            "Smokeable normalized orientation exceeds its authored lane");
        // The format carries a truncated signed fixed-point lane. Retain
        // that quantization, not an instruction-specific conversion model.
        rebuilt[row*3+lane]=static_cast<int16_t>(encoded);
    }
    std::memcpy(rotation,rebuilt,sizeof(rebuilt));
}

int32_t sceneryPointInVisibleZone(const float point[2],const float (*polygon)[2],int32_t count)
{
    int32_t inside=0,previous=count-1;
    for (int32_t current=0;current<count;++current) {
        const float* a=polygon[current];const float* b=polygon[previous];
        if ((a[1]<=point[1] && point[1]<b[1]) || (b[1]<=point[1] && point[1]<a[1])) {
            float intersection=(b[0]-a[0])*(point[1]-a[1]);
            intersection/=b[1]-a[1];intersection+=a[0];
            if (point[0]<intersection)inside=!inside;
        }
        previous=current;
    }
    return inside;
}

SceneryVisibleZone* sceneryFindVisibleZone(Scenery* scenery,const float point[2])
{
    for (auto* zone=scenery->firstVisibleZone;zone;zone=zone->next)
        if (sceneryPointInVisibleZone(point,zone->polygon,zone->polygonCount)) {
            if (zone->previous)zone->previous->next=zone->next;
            else scenery->firstVisibleZone=zone->next;
            if (zone->next)zone->next->previous=zone->previous;
            else scenery->lastVisibleZone=zone->previous;
            zone->next=scenery->firstVisibleZone;zone->previous=nullptr;
            if (zone->next)zone->next->previous=zone;
            else scenery->lastVisibleZone=zone;
            scenery->firstVisibleZone=zone;return zone;
        }
    return nullptr;
}

int32_t sceneryVisibleZoneFindIndexTo(const SceneryVisibleZone* zone,int32_t target)
{
    for (int32_t index=0;index<zone->adjacentCount;++index)
        if (zone->adjacentZones[index]==target)return index;
    return -1;
}

int32_t sceneryVisibleZoneFindNextFreeIndex(SceneryVisibleZone* zone)
{
    const int32_t free=sceneryVisibleZoneFindIndexTo(zone,-1);
    if (free>=0)return free;
    if (zone->adjacentCount==64)return -1;
    return zone->adjacentCount++;
}

namespace hp2 {
namespace {
std::int16_t sceneryHalf(const std::uint8_t* data)
{
    const auto bits=ReadU16(data);std::int16_t result;
    std::memcpy(&result,&bits,sizeof(result));return result;
}
float sceneryReal(const std::uint8_t* data)
{
    const auto bits=ReadU32(data);float result;
    std::memcpy(&result,&bits,sizeof(result));
    Require(std::isfinite(result),"Scenery position is not finite");return result;
}
}

struct SceneryResources::SectionStorage {
    ScenerySection native{};
    std::vector<SceneryModel> models;
    std::vector<SceneryInstance> instances;
    // The static source instance rotation is immutable after the reverse
    // track flip. Decode the physical render matrix once at track load;
    // facade billboards remain camera-facing and are evaluated each view.
    std::vector<std::array<float,16>> staticRenderFrames;
    // XY footprint of the actual level-0 model, cached at load time;
    // no borrowed geometry pointer survives a resource reload.
    std::vector<std::array<float,4>> staticFineFootprints;
    // 1 when that footprint was produced (finite, ordered bounds).
    std::vector<std::uint8_t> staticFineFootprintValid;
    // A per-instance near-field state is written by the main view only.
    // Secondary/mirror cameras read their own eye for the near test and
    // cannot alter the main view's choice or render model identities.
    std::vector<std::uint8_t> nearDetailState;
    std::vector<SceneryRecord34104> records34104;
    // Derived once from the retained immutable authored tree. Source
    // records remain the one published resource representation.
    struct CullNode {
        std::array<float,3> minimum{},maximum{};
        std::array<std::int16_t,5> children{};
        std::int16_t count{};
    };
    std::vector<CullNode> cullNodes;
    std::vector<uint8_t> header;
};

// Precomputed scenery visibility (scenery_vis/<signature>.bin, made by the PC
// baker; docs/SCENERY_VISIBILITY.md). Per 16-unit camera cell and height range:
// one bit per scenery instance that other fixed scenery hides from everywhere in
// that cell. The signature covers the authored placement, so a list can never be
// applied to other scenery. No file, no cell, or a zoomed or steep camera: draw
// everything.
struct SceneryResources::Visibility {
    static constexpr std::uint32_t Magic=0x32534956u; // VIS2
    struct Cell {std::int32_t x,y;float low,high;std::uint32_t first,count;};
    struct Entry {std::uint16_t section,words;std::uint32_t offset;};
    float size{};std::vector<Cell> cells;std::vector<Entry> entries;std::vector<std::uint32_t> bits;
    std::uint64_t views{},listed{};std::atomic<std::uint64_t> dropped{0};
    static std::unique_ptr<Visibility> Load(std::uint32_t signature)
    {
        std::vector<std::string> folders;
#if defined(__vita__)
        if(std::FILE* off=std::fopen("ux0:data/NFSHP2/scenery_vis_off.txt","rb")) {std::fclose(off);return nullptr;}
        folders={"ux0:data/NFSHP2/scenery_vis/","app0:scenery_vis/"};
#else
        if(const char* folder=std::getenv("HP2_SCENERY_VIS"))folders.push_back(std::string(folder)+"/");
#endif
        char text[96];
        for(const auto& folder:folders) {
            char name[16];std::snprintf(name,sizeof(name),"%08x.bin",static_cast<unsigned>(signature));
            const std::unique_ptr<std::FILE,int(*)(std::FILE*)> file(std::fopen((folder+name).c_str(),"rb"),&std::fclose);
            if(!file)continue;
            std::unique_ptr<Visibility> list;
            try {list=Read(file.get(),signature);} catch(const std::bad_alloc&) {}
            std::snprintf(text,sizeof(text),"signature=%08x valid=%d cells=%u bytes=%u",static_cast<unsigned>(signature),list ? 1:0,
                list ? static_cast<unsigned>(list->cells.size()):0u,list ? static_cast<unsigned>(list->bits.size()*4+
                list->entries.size()*sizeof(Entry)+list->cells.size()*sizeof(Cell)):0u);
            platform::RecordSessionEvent("render.scenery_vis_file",text);
            return list;
        }
        std::snprintf(text,sizeof(text),"signature=%08x none",static_cast<unsigned>(signature));
        platform::RecordSessionEvent("render.scenery_vis_file",text);
        return nullptr;
    }
    const Cell* Find(const CarCinematicViewFrame& camera) const noexcept
    {
        // Baked at the pixel density of the player's cameras (13020 and up).
        if(camera.fieldOfView<13000 || !(std::fabs(camera.forward[2])<0.35f) ||
            !(std::fabs(camera.eye[0])<100000.0f) || !(std::fabs(camera.eye[1])<100000.0f))return nullptr;
        const auto x=static_cast<std::int32_t>(std::floor(camera.eye[0]/size)),y=static_cast<std::int32_t>(std::floor(camera.eye[1]/size));
        auto at=std::lower_bound(cells.begin(),cells.end(),std::make_pair(x,y),[](const Cell& cell,const std::pair<std::int32_t,std::int32_t>& key) {
            return cell.x!=key.first ? cell.x<key.first:cell.y<key.second;});
        for(;at!=cells.end() && at->x==x && at->y==y;++at)
            if(camera.eye[2]>=at->low && camera.eye[2]<=at->high)return &*at;
        return nullptr;
    }
private:
    static std::unique_ptr<Visibility> Read(std::FILE* file,std::uint32_t signature)
    {
        struct Header {std::uint32_t magic,signature,cells,entries,words;float size;} head{};
        if(std::fread(&head,sizeof(head),1,file)!=1 || head.magic!=Magic || head.signature!=signature ||
            !(head.size>=1.0f && head.size<=1024.0f) || !head.cells || head.cells>65536u || head.entries>1048576u || head.words>4194304u)return nullptr;
        auto list=std::make_unique<Visibility>();list->size=head.size;
        list->cells.resize(head.cells);list->entries.resize(head.entries);list->bits.resize(head.words);
        const auto read=[&](void* out,std::size_t bytes) {return !bytes || std::fread(out,1,bytes,file)==bytes;};
        if(!read(list->cells.data(),list->cells.size()*sizeof(Cell)) || !read(list->entries.data(),list->entries.size()*sizeof(Entry)) ||
            !read(list->bits.data(),list->bits.size()*4))return nullptr;
        for(const auto& cell:list->cells)if(cell.first>list->entries.size() || cell.count>list->entries.size()-cell.first)return nullptr;
        for(const auto& entry:list->entries)if(entry.offset>list->bits.size() || entry.words>list->bits.size()-entry.offset)return nullptr;
        return list;
    }
};

SceneryResources::SceneryResources(const std::vector<std::uint8_t>& bundle,
    EditorMarkerResources& modelResources,bool reverse)
    :models_(&modelResources)
{
    // Only physical spawners receive InitSmokeables basis preparation.
    // Other scenery can intentionally contain scale. Collect addresses
    // before decoding sections because authored chunk order is independent.
    std::set<std::pair<std::int32_t,std::int32_t>> smokeableInstances;
    const auto collect=[&](const auto& self,std::size_t begin,std::size_t size,unsigned depth)->void {
        Require(depth<=32,"Smokeable scenery nesting exceeds32 levels");
        for(const auto& chunk:ReadChunks(bundle,begin,size)) {
            if(chunk.id==0x34027u) {
                Require(chunk.size%8u==0,"Smokeable scenery array has a partial record");
                for(auto cursor=chunk.payloadOffset;cursor<chunk.endOffset;cursor+=8u) {
                    const auto section=sceneryHalf(bundle.data()+cursor+4);
                    const auto instance=sceneryHalf(bundle.data()+cursor+6);
                    Require(section>=0 && instance>=0,"Smokeable scenery address is negative");
                    smokeableInstances.emplace(section,instance);
                }
            } else if(chunk.IsContainer())self(self,chunk.payloadOffset,chunk.size,depth+1);
        }
    };
    collect(collect,0,bundle.size(),0);
    const auto visit=[&](const auto& self,size_t begin,size_t size,unsigned depth)->void {
        Require(depth<=32,"Scenery nesting exceeds 32 levels");
        for(const auto& group:ReadChunks(bundle,begin,size)){
            if (group.id==0x34106u) {
                // LoaderScenery appends the complete authored VisibleZone
                // rows, then clears only their mutable source+14 field.
                const auto count=group.size/288u;
                for (std::size_t index=0;index<count;++index) {
                    const auto* data=bundle.data()+group.payloadOffset+index*288u;
                    auto zone=std::make_unique<SceneryVisibleZone>();
                    for (std::size_t lane=0;lane<3;++lane)zone->authoredParameters[lane]=ReadU32(data+8+lane*4);
                    zone->runtimeState14=0;
                    const auto adjacent=ReadU32(data+0x18),polygon=ReadU32(data+0x9c);
                    Require(adjacent<=64 && polygon<=16,"VisibleZone authored counts exceed their actual arrays");
                    zone->adjacentCount=static_cast<int32_t>(adjacent);zone->polygonCount=static_cast<int32_t>(polygon);
                    for (std::size_t lane=0;lane<64;++lane)zone->adjacentZones[lane]=sceneryHalf(data+0x1c+lane*2);
                    for (std::size_t vertex=0;vertex<16;++vertex)
                        for (std::size_t axis=0;axis<2;++axis) {
                            const auto bits=ReadU32(data+0xa0+vertex*8+axis*4);
                            std::memcpy(&zone->polygon[vertex][axis],&bits,4);
                            if (vertex<polygon)Require(std::isfinite(zone->polygon[vertex][axis]),"VisibleZone polygon is not finite");
                        }
                    auto* node=zone.get();node->previous=native_.lastVisibleZone;
                    if (node->previous)node->previous->next=node;
                    else native_.firstVisibleZone=node;
                    native_.lastVisibleZone=node;
                    visibleZones_.push_back(std::move(zone));
                }
                continue;
            }
            if(group.id!=0x80034100u){
                if(group.IsContainer())self(self,group.payloadOffset,group.size,depth+1);
                continue;
            }
            Chunk header{},models{},instances{},records34104{};
            for(const auto& child:ReadChunks(bundle,group.payloadOffset,group.size)){
                if(child.id==0x34101u){Require(!header.id,"Repeated scenery header");header=child;}
                else if(child.id==0x34102u){Require(!models.id,"Repeated scenery model table");models=child;}
                else if(child.id==0x34103u){Require(!instances.id,"Repeated scenery instance table");instances=child;}
                else if(child.id==0x34104u){Require(!records34104.id,"Repeated scenery34104 array");records34104=child;}
            }
            Require(header.id && models.id && instances.id,"Scenery section is incomplete");
            const size_t hs=(header.payloadOffset+15u)&~size_t(15u);
            const size_t first=(instances.payloadOffset+15u)&~size_t(15u);
            Require(hs<=header.endOffset && header.endOffset-hs>=12,"Scenery header is truncated");
            Require(first<=instances.endOffset && (instances.endOffset-first)%48u==0,"Scenery instance table is partial");
            Require(models.size%40u==0,"Scenery model table is partial");
            auto owned=std::make_unique<SectionStorage>();
            auto* storage=owned.get();sections_.push_back(std::move(owned));
            auto& section=storage->native;
            storage->header.assign(bundle.begin()+static_cast<std::ptrdiff_t>(hs),
                bundle.begin()+static_cast<std::ptrdiff_t>(header.endOffset));
            section.authoredHeader=storage->header.data();section.authoredHeaderSize=storage->header.size();
            section.number=ReadU32(bundle.data()+hs+8);
            Require(section.number<=65535u,"Scenery section exceeds its packed key");
            if(sectionIndex_.size()<=section.number) {
                sectionIndex_.resize(size_t(section.number)+1,nullptr);
                sectionStorageByNumber_.resize(size_t(section.number)+1,nullptr);
            }
            Require(!sectionIndex_[section.number],"Scenery section number repeats");
            storage->models.resize(models.size/40u);
            storage->instances.resize((instances.endOffset-first)/48u);
            const auto sign=[&](std::uint32_t word) {signature_=(signature_^word)*16777619u;};
            sign(section.number);sign(static_cast<std::uint32_t>(storage->instances.size()));
            for(std::size_t at=first;at<instances.endOffset;at+=4)sign(ReadU32(bundle.data()+at));
            for(size_t index=0;index<storage->models.size();++index){
                const auto* data=bundle.data()+models.payloadOffset+index*40u;
                for(size_t level=0;level<3;++level){
                    const auto key=ReadU32(data+level*4);
                    if(key)editorMarkerModelInitialize(&storage->models[index].levels[level],models_,key);
                    storage->models[index].minimumPixels[level]=sceneryHalf(data+0x0c+level*2);
                    std::memcpy(&storage->models[index].facade[level],data+0x20+level,1);
                }
                storage->models[index].radius=sceneryReal(data+0x24);
            }
            for(size_t index=0;index<storage->instances.size();++index){
                const auto* data=bundle.data()+first+index*48u;
                auto& instance=storage->instances[index];
                for(int axis=0;axis<3;++axis){
                    instance.minimum[axis]=sceneryHalf(data+axis*2);
                    instance.maximum[axis]=sceneryHalf(data+6+axis*2);
                    instance.position[axis]=sceneryReal(data+16+axis*4);
                }
                instance.modelIndex=sceneryHalf(data+12);
                instance.flags=ReadU16(data+14);
                Require(instance.modelIndex>=0 && static_cast<size_t>(instance.modelIndex)<storage->models.size(),
                    "Scenery instance has an invalid model index");
                for(int lane=0;lane<9;++lane)instance.rotation[lane]=sceneryHalf(data+28+lane*2);
            }
            section.models=storage->models.data();section.modelCount=storage->models.size();
            section.instances=storage->instances.data();section.instanceCount=storage->instances.size();
            if (records34104.id) {
                const auto count=records34104.size/24u;storage->records34104.resize(count);
                storage->cullNodes.resize(count);
                for (std::size_t index=0;index<count;++index)
                    for (std::size_t field=0;field<6;++field)
                        storage->records34104[index].fields[field]=ReadU32(bundle.data()+records34104.payloadOffset+index*24+field*4);
                for(std::size_t index=0;index<count;++index) {
                    const auto* data=bundle.data()+records34104.payloadOffset+index*24;
                    auto& node=storage->cullNodes[index];
                    for(std::size_t axis=0;axis<3;++axis) {
                        node.minimum[axis]=static_cast<float>(sceneryHalf(data+axis*2));
                        node.maximum[axis]=static_cast<float>(sceneryHalf(data+(axis+3)*2));
                    }
                    node.count=sceneryHalf(data+12);
                    for(std::size_t child=0;child<node.children.size();++child)
                        node.children[child]=sceneryHalf(data+14+child*2);
                }
                section.records34104=storage->records34104.data();section.record34104Count=count;
            }
            if(reverse)sceneryFlipObjectsOnBackwardsTrack(&section);
            // LoaderScenery performs the reverse flip before the track-load
            // completion calls InitSmokeables. Finalize that same generation
            // before either matrix or footprint cache is created.
            for(std::size_t index=0;index<storage->instances.size();++index)
                if(smokeableInstances.count({static_cast<std::int32_t>(section.number),
                    static_cast<std::int32_t>(index)}))
                    sceneryNormalizeSmokeableRotation(storage->instances[index].rotation);
            // Cache only invariant native transforms; do not reuse a pose
            // for a camera-facing billboard or a source view-only Z offset.
            storage->staticRenderFrames.resize(storage->instances.size());
            storage->staticFineFootprints.resize(storage->instances.size());
            storage->staticFineFootprintValid.assign(storage->instances.size(),0);
            storage->nearDetailState.assign(storage->instances.size(),0);
            for(std::size_t index=0;index<storage->instances.size();++index) {
                const auto& instance=storage->instances[index];
                auto& matrix=storage->staticRenderFrames[index];
                matrix.fill(0.0f);matrix[15]=1.0f;
                if(instance.flags&0x200u) {
                    matrix[0]=matrix[5]=matrix[10]=1.0f;
                } else {
                    for(std::size_t row=0;row<3;++row) {
                        for(std::size_t column=0;column<3;++column)
                            matrix[row*4+column]=static_cast<float>(instance.rotation[row*3+column])*0.00006103515625f;
                        matrix[12+row]=instance.position[row];
                    }
                }
                // A source instance may have bounds that do not agree with
                // its source mesh after the actual native transform. Cache
                // BOTH independently; a union of disjoint boxes would
                // incorrectly promote whole stretches of a track to LOD0.
                auto& footprint=storage->staticFineFootprints[index];
                footprint={std::numeric_limits<float>::infinity(),
                    std::numeric_limits<float>::infinity(),
                    -std::numeric_limits<float>::infinity(),
                    -std::numeric_limits<float>::infinity()};
                const auto& model=storage->models[instance.modelIndex];
                if(!(instance.flags&0x200u) && !model.facade[0])
                    storage->staticFineFootprintValid[index]=
                        sceneryNativeModelFootprintXY(model,matrix.data(),footprint.data()) ? 1u:0u;
            }
            sectionIndex_[section.number]=&section;
            sectionStorageByNumber_[section.number]=storage;
            if(section.number>=90u)loadedSections_.insert(loadedSections_.begin(),&section);
            else loadedSections_.push_back(&section);
        }
    };
    try {
        visit(visit,0,bundle.size(),0);
        for(const auto& storage:sections_) {
            Require(storage->instances.size()<=std::numeric_limits<std::size_t>::max()-nativeInstanceCapacity_,
                "Native scenery instance count exceeds its address range");
            nativeInstanceCapacity_+=storage->instances.size();
        }
    }
    catch (...) {
        for (const auto& section:sections_)for (auto& model:section->models)
            for (auto& level:model.levels)editorMarkerModelDispose(&level);
        native_.firstVisibleZone=native_.lastVisibleZone=nullptr;
        throw;
    }
    native_.sections=sectionIndex_.data();native_.sectionCount=sectionIndex_.size();
    native_.loadedSections=loadedSections_.data();native_.loadedSectionCount=loadedSections_.size();
    visibility_=Visibility::Load(signature_);
}

SceneryResources::~SceneryResources()
{
    for(const auto& section:sections_)for(auto& model:section->models)
        for(auto& level:model.levels)editorMarkerModelDispose(&level);
    native_.firstVisibleZone=native_.lastVisibleZone=nullptr;
}

const SceneryVisibleZone* SceneryResources::CollectSections(const CarCinematicScreen& view,
    std::vector<std::int16_t>& output,std::size_t capacity,std::size_t* sourceCount)
{
    // PAL150950..150B0C. This now borrows a preallocated native scratch
    // buffer. The retained source zone LRU order and truncation are identical.
    Require(view.view,"Scenery view has no actual camera");
    output.clear();
    auto* zone=sceneryFindVisibleZone(&native_,view.view->current.eye);
    const auto put=[&](std::int32_t number) {
        if (number>=0 && static_cast<std::size_t>(number)<native_.sectionCount &&
            native_.sections[number] && output.size()<capacity)
            output.push_back(static_cast<std::int16_t>(number));
    };
    if (!zone) {
        for (std::size_t index=0;index<native_.loadedSectionCount;++index) {
            const auto number=native_.loadedSections[index]->number;
            if (number<100 && output.size()<capacity)output.push_back(static_cast<std::int16_t>(number));
        }
    } else {
        for (std::int32_t number=90;number<100;++number)put(number);
        for (std::int32_t index=0;index<zone->adjacentCount;++index)put(zone->adjacentZones[index]);
    }
    if(sourceCount)*sourceCount=output.size();
    const float distanceScale=nativeViewDistanceScale(view.id);
    if(zone && distanceScale>1.0f && output.size()<capacity) {
        // Authored PVS is a console draw-distance limit, not a resource-load
        // boundary: every section below is already owned by this live track.
        // Preserve the exact PVS prefix and append nearby physical sections in
        // load order. Layout/direction instance masks and tree culling still run.
        // Sections90..99 are global; >=100 are PVS proxies (often subsets
        // of ordinary cells). Render deduplicates appended instances against
        // that original prefix; it does not also append the proxy cells.
        double radiusSquared=128.0*128.0;
        for(const auto number:output)if(number>=0 && number<90) {
            const auto* storage=sectionStorageByNumber_[static_cast<std::size_t>(number)];
            if(!storage || storage->cullNodes.empty())continue;
            const auto& bounds=storage->cullNodes.front();double extent=0.0;
            for(std::size_t axis=0;axis<2;++axis) {
                const double eye=view.view->current.eye[axis];
                const double delta=std::max(std::fabs(bounds.minimum[axis]-eye),std::fabs(bounds.maximum[axis]-eye));
                extent+=delta*delta;
            }
            radiusSquared=std::max(radiusSquared,extent);
        }
        radiusSquared*=static_cast<double>(distanceScale)*distanceScale;
        for(const auto* section:loadedSections_) {
            if(section->number>=90u || output.size()>=capacity)continue;
            const auto number=static_cast<std::int16_t>(section->number);
            if(std::find(output.begin(),output.end(),number)!=output.end())continue;
            const auto* storage=sectionStorageByNumber_[section->number];
            if(!storage || storage->cullNodes.empty())continue;
            const auto& bounds=storage->cullNodes.front();double nearestSquared=0.0;
            for(std::size_t axis=0;axis<2;++axis) {
                const double eye=view.view->current.eye[axis];
                const double delta=eye<bounds.minimum[axis] ? bounds.minimum[axis]-eye :
                    eye>bounds.maximum[axis] ? eye-bounds.maximum[axis]:0.0;
                nearestSquared+=delta*delta;
            }
            if(nearestSquared<=radiusSquared)put(number);
        }
    }
    if(view.id==1)currentZoneNumber=zone?static_cast<std::int32_t>(zone->authoredParameters[0]):-1;
    return zone;
}

std::vector<std::int16_t> SceneryResources::WhatSectionsShouldWeDraw(
    const CarCinematicScreen& view,std::size_t capacity)
{
    // External tools receive their own vector by value; the production
    // Render() below uses the persistent scratch and avoids this allocation.
    std::vector<std::int16_t> result;
    CollectSections(view,result,capacity);
    return result;
}

float sceneryNativeDistanceToInstanceSurface(const SceneryInstance& instance,
    const float eye[3]) noexcept
{
    if(!eye)return std::numeric_limits<float>::infinity();
    // The source's signed 16-bit world bounds are already passed to the
    // real scenery culler. They are a conservative envelope for large assets.
    // A building's world center is not useful for near-field detail policy.
    double distanceSquared=0.0;
    for(std::size_t axis=0;axis<3;++axis) {
        const float value=eye[axis];
        if(!std::isfinite(value) || instance.minimum[axis]>instance.maximum[axis])
            return std::numeric_limits<float>::infinity();
        const double delta=value<instance.minimum[axis] ?
            static_cast<double>(instance.minimum[axis])-value :
            value>instance.maximum[axis] ?
            value-static_cast<double>(instance.maximum[axis]) : 0.0;
        distanceSquared+=delta*delta;
    }
    return static_cast<float>(std::sqrt(distanceSquared));
}

float sceneryNativeDistanceSquaredXY(const SceneryInstance& instance,
    const float eye[3]) noexcept
{
    if(!eye)return std::numeric_limits<float>::infinity();
    float distanceSquared=0.0f;
    for(std::size_t axis=0;axis<2;++axis) {
        const float value=eye[axis];
        if(!std::isfinite(value) || instance.minimum[axis]>instance.maximum[axis])
            return std::numeric_limits<float>::infinity();
        const float delta=value<instance.minimum[axis] ?
            static_cast<float>(instance.minimum[axis])-value :
            value>instance.maximum[axis] ?
            value-static_cast<float>(instance.maximum[axis]):0.0f;
        distanceSquared+=delta*delta;
    }
    return distanceSquared;
}

bool sceneryNativeModelFootprintXY(const SceneryModel& model,const float frame[16],
    float bounds[4]) noexcept
{
    if(!frame || !bounds || !model.levels[0].solid || model.facade[0])return false;
    const auto* fine=model.levels[0].solid;
    for(std::size_t axis=0;axis<3;++axis) {
        if(!std::isfinite(fine->minimum[axis]) || !std::isfinite(fine->maximum[axis]) ||
           fine->minimum[axis]>fine->maximum[axis])return false;
    }
    float values[4]={std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity()};
    // Eight native transform corners, once when a real track section loads.
    // An AABB of the transformed source mesh is conservative for rotation.
    for(unsigned mask=0;mask<8;++mask) {
        const float p[3]={ (mask&1)?fine->maximum[0]:fine->minimum[0],
            (mask&2)?fine->maximum[1]:fine->minimum[1],
            (mask&4)?fine->maximum[2]:fine->minimum[2]};
        for(unsigned axis=0;axis<2;++axis) {
            const float world=((frame[axis]*p[0]+frame[4+axis]*p[1])+
                frame[8+axis]*p[2])+frame[12+axis];
            if(!std::isfinite(world))return false;
            values[axis]=std::min(values[axis],world);
            values[2+axis]=std::max(values[2+axis],world);
        }
    }
    std::copy_n(values,4,bounds);
    return true;
}

float sceneryNativeDistanceSquaredFootprintXY(const float bounds[4],
    const float eye[3]) noexcept
{
    if(!bounds || !eye)return std::numeric_limits<float>::infinity();
    float squared=0.0f;
    for(unsigned axis=0;axis<2;++axis) {
        if(!std::isfinite(eye[axis]) || !std::isfinite(bounds[axis]) ||
            !std::isfinite(bounds[axis+2]) || bounds[axis]>bounds[axis+2])
            return std::numeric_limits<float>::infinity();
        const float delta=eye[axis]<bounds[axis] ? bounds[axis]-eye[axis] :
            eye[axis]>bounds[axis+2] ? eye[axis]-bounds[axis+2]:0.0f;
        squared+=delta*delta;
    }
    return squared;
}

bool sceneryNativeNearDetailState(float distanceSquared,bool previous) noexcept
{
    if(!std::isfinite(distanceSquared) || distanceSquared<0.0f)return false;
    const float reach=previous ? nativeSceneQuality().nearDetailExit : nativeSceneQuality().nearDetailEnter;
    return distanceSquared<=reach*reach;
}

void sceneryNativeBillboardFacing(float output[16],const float towardEyeXY[2],
    const float origin[3]) noexcept
{
    if(!output || !towardEyeXY || !origin)return;
    std::fill_n(output,16,0.0f);
    output[10]=output[15]=1.0f;
    const float x=towardEyeXY[0],y=towardEyeXY[1];
    const float squared=x*x+y*y;
    if(std::isfinite(squared) && squared>1.0e-4f) {
        const float inverse=1.0f/std::sqrt(squared);
        const float cosine=x*inverse,sine=y*inverse;
        output[0]=cosine;output[1]=sine;
        output[4]=-sine;output[5]=cosine;
    } else {
        // PAL25A8C0..25A978 retains dominant axis and quadrant when its
        // explicit squared-distance threshold sets the angle ratio to zero.
        // Equal absolute X/Y selects Y; all signed-zero pairs select +90.
        float cosine=0.0f,sine=1.0f;
        if(std::isfinite(squared)) {
            if(std::fabs(y)<std::fabs(x)) {
                cosine=x<0.0f ? -1.0f:1.0f;
                sine=0.0f;
            } else if(y<0.0f)sine=-1.0f;
        }
        output[0]=cosine;output[1]=sine;
        output[4]=-sine;output[5]=cosine;
    }
    output[12]=origin[0];output[13]=origin[1];output[14]=origin[2];
}

std::size_t sceneryNativeSelectDetailLod(const SceneryModel& model,
    std::int32_t originalPixels,float distanceToSurface) noexcept
{
    // PAL14FFC4..150030 first finds an existing authored mesh at its source
    // pixel threshold. A PC detail preference must not make an invisible
    // single-LOD fine section overlap its separately authored distant section.
    std::size_t visibleLod=0;
    for(;visibleLod<3;++visibleLod)
        if(originalPixels>=model.minimumPixels[visibleLod] && model.levels[visibleLod].solid)break;
    if(visibleLod==3)return visibleLod;
    const auto detailPixels=nativeDetailLodPixels(originalPixels,
        nativeSceneQuality().sceneryLod);
    std::size_t lod=0;
    for(;lod<visibleLod;++lod)
        if(detailPixels>=model.minimumPixels[lod] && model.levels[lod].solid)break;
    // B25: the B24 projected-pixel multiplier could not protect oversized
    // structures whose authored LOD threshold was still reached only a
    // meter from a pump, wall or building edge. Keep the REAL high-detail
    // solid while its world envelope is near; never fabricate a missing LOD.
    // PAL visibility cutoff has already run in the caller, unchanged.
    if(lod>0 && model.levels[0].solid && std::isfinite(distanceToSurface) &&
        distanceToSurface>=0.0f &&
        distanceToSurface<=nativeSceneQuality().highDetailSurface)return 0;
    return lod;
}

std::size_t sceneryNativeSelectDetailLod(const SceneryModel& model,
    std::int32_t originalPixels) noexcept
{
    return sceneryNativeSelectDetailLod(model,originalPixels,
        std::numeric_limits<float>::infinity());
}

// Diagnostic: why the parallel emit fell back (logged as render.scenery_emit_bail).
static std::array<std::uint64_t,5> sceneryEmitBail{};
void SceneryResources::Render(const CarCinematicScreen& view,EcstasyFrame& frame,
    std::uint32_t viewMask,std::int32_t worldFrames,bool emitGeometry,AsyncCapture* async)
{
    auto& S=scratch_[view.id==3 ? 1:0];
    if(hp2::ecstasyDiagSkipScenery)emitGeometry=false;
    // PAL150D98/150B10/150378/14FE18/150EB8. Native vectors replace only the
    // original temporary cull-list allocation; their entries still borrow
    // the same models, placements, source trees and viewport camera.
    Require(view.view && view.matricesCalculated,"Scenery rendering requires current view matrices");
    const auto splitStarted=std::chrono::steady_clock::now();
    Require(std::isfinite(view.sourcePixelScale) && view.sourcePixelScale>0.0f,
        "Scenery thresholds require the calculated source focal scale");
    // Copy the issuing camera/projection values once. Loaded section/model
    // owners remain live and immutable during each synchronous preparation.
    const auto camera=view.view->current;
    const auto viewId=view.id;
    const auto sourcePixelScale=view.sourcePixelScale;
    std::array<float,16> worldToScreenClip;
    std::copy_n(view.matrices.worldToScreenClip,16,worldToScreenClip.begin());
    const float distanceScale=nativeViewDistanceScale(view.id);
    S.nativeRenderStatistics_={};
    const bool extendedRange=distanceScale>1.0f;
    if(extendedRange) {
        if(S.renderIdentityScratch_.empty()) {
            Require(nativeInstanceCapacity_<=std::numeric_limits<std::size_t>::max()/2,
                "Native scenery identity capacity overflow");
            std::size_t capacity=2;
            while(capacity<nativeInstanceCapacity_*2) {
                Require(capacity<=std::numeric_limits<std::size_t>::max()/2,
                    "Native scenery identity table overflow");
                capacity*=2;
            }
            S.renderIdentityScratch_.resize(capacity);
        }
        if(++S.renderGeneration_==0) {
            for(auto& bucket:S.renderIdentityScratch_)bucket.generation=0;
            S.renderGeneration_=1;
        }
    }
    bool journalSample=false;
    if(!async && view.id>=0 && view.id<static_cast<std::int32_t>(journalTicks_.size())) {
        const auto index=static_cast<std::size_t>(view.id);
        const auto bit=std::uint32_t(1)<<index;
        const auto ticks=platform::TicksNow();
        if(!(journalViews_&bit) || ticks-journalTicks_[index]>=platform::kTickerFrequency*5u) {
            journalViews_|=bit;journalTicks_[index]=ticks;journalSample=true;
        }
    }
    // Count only the sampled view. No second visibility/LOD traversal and
    // no GPU readback is performed for this bounded process-journal row.
    std::array<std::size_t,3> journalLods{};
    std::size_t journalInstances=0,journalNodes=0;
    const auto commandBegin=journalSample ? frame.Commands().size():0;
    auto& draws=S.drawScratch_;
    auto& chunks=S.sectionCaptureScratch_;
    auto& preparedLights=S.lightContextScratch_;
    draws.clear();preparedLights.clear();
    struct ClearPreparation {
        std::vector<RenderSectionCapture>& chunks;
        std::vector<std::optional<SceneLightContext>>& lights;
        std::size_t chunksUsed{};
        ~ClearPreparation() {
            for(std::size_t index=0;index<chunksUsed;++index) {
                auto& chunk=chunks[index];
                chunk.draws.clear();chunk.nodes.clear();chunk.lods={};chunk.visited=0;
            }
            lights.clear();
        }
    } clear{chunks,preparedLights};
    const auto classify=[&](const std::int16_t* minimum,const std::int16_t* maximum) {
        float lo[3],hi[3];
        for (std::size_t axis=0;axis<3;++axis) {lo[axis]=static_cast<float>(minimum[axis]);hi[axis]=static_cast<float>(maximum[axis]);}
        // SetupSceneryCullInfo10F878 copies eView+0x50, the source
        // CalculateLocalToScreenClip matrix; TreeCull150410 and
        // DrawAScenery14FE84 both consume that retained cull matrix.
        return ecstasyClassifyBounds(lo,hi,worldToScreenClip.data());
    };
    // Zone selection is the original owner-side operation: it relinks the
    // PVS list and publishes currentZoneNumber. Workers never visit that list.
    const auto sectionCapacity=distanceScale>1.0f ?
        std::max<std::size_t>(128,loadedSections_.size()+74u):128u;
    if(async && async->collectReady)while(!async->collectReady->load(std::memory_order_acquire)) {}
    if(async) {hp2::ecstasyAsyncMirrorPhase.fetch_add(1);hp2::ecstasyMirrorSeenNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
    const auto* selectedZone=CollectSections(view,S.sectionScratch_,sectionCapacity,&S.nativeRenderStatistics_.sourceSections);
    if(!async && collectSignal_) {
        hp2::ecstasyMirrorZonesNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        collectSignal_->store(1,std::memory_order_release);
    }
    const auto splitCollected=std::chrono::steady_clock::now();
    const auto sourceSections=S.nativeRenderStatistics_.sourceSections;
    S.nativeRenderStatistics_.extendedSections=S.sectionScratch_.size()-sourceSections;
    std::size_t preparationWork=0,validSections=0;
    // A loaded section can contain thousands of instances while its root is
    // outside this view. Classify that same root once before deciding whether
    // useful visible work warrants waking the pool; the tree walk reuses the
    // exact result. No PVS list, admission, LOD or near-state rule changes.
    // Per-thread scratch reused across views and frames (the async mirror
    // renders on a helper); contents are rebuilt exactly as fresh locals.
    static thread_local std::vector<std::int32_t> rootClipsSlot;
    auto& rootClips=rootClipsSlot;rootClips.assign(S.sectionScratch_.size(),0);
    for(std::size_t ordinal=0;ordinal<S.sectionScratch_.size();++ordinal) {
        const auto number=S.sectionScratch_[ordinal];
        const auto& section=*native_.sections[number];
        if(journalSample)journalInstances+=section.instanceCount;
        if(!section.records34104 || !section.record34104Count)continue;
        auto* storage=sectionStorageByNumber_[number];
        Require(storage && section.records34104==storage->records34104.data() &&
            section.record34104Count==storage->cullNodes.size(),
            "Scenery cull tree no longer belongs to its loaded section");
        const auto& root=storage->cullNodes.front();
        const auto clip=ecstasyClassifyBounds(root.minimum.data(),root.maximum.data(),worldToScreenClip.data());
        rootClips[ordinal]=clip;
        if(clip) {
            ++validSections;
            preparationWork+=std::min<std::size_t>(512-preparationWork,section.instanceCount);
        }
    }
    const auto splitRooted=std::chrono::steady_clock::now();
    // Leaf fast path inputs, invariant for this view. Non-finite eye or
    // quality values keep the original per-leaf helper calls.
    const auto& leafQuality=nativeSceneQuality();
    const float leafReachEnter=leafQuality.nearDetailEnter*leafQuality.nearDetailEnter;
    const float leafReachExit=leafQuality.nearDetailExit*leafQuality.nearDetailExit;
    bool leafFast=hp2::ecstasySceneryLeafFast!=0 && std::isfinite(leafReachEnter) && std::isfinite(leafReachExit);
    const bool leafEyeFinite=std::isfinite(camera.eye[0]) && std::isfinite(camera.eye[1]);
    const bool leafLodScaled=std::isfinite(leafQuality.sceneryLod) && leafQuality.sceneryLod>1.0f;
    const bool leafNearSurface=0.0f<=leafQuality.highDetailSurface;
    // Approved visual cut (2026-11-25): projected scenery pixel size scale
    // below retail (1 = retail): earlier LOD steps and pixel-size culling.
    const float pixelCut=viewId==3 ? hp2::ecstasySceneryPixelCut[1]:hp2::ecstasySceneryPixelCut[0];
    // Main view and rear-view mirror (possibly on its helper thread: read only).
    const Visibility::Cell* visibleCell=visibility_ && (viewId==1 || viewId==3) ? visibility_->Find(camera):nullptr;
    if(visibility_ && viewId==1 && !async) {
        if(visibleCell)++visibility_->listed;
        if(++visibility_->views==600) {
            char text[96];std::snprintf(text,sizeof(text),"views=600 listed=%llu dropped_per_view=%.1f",
                static_cast<unsigned long long>(visibility_->listed),static_cast<double>(visibility_->dropped.exchange(0))/600.0);
            platform::RecordSessionEvent("render.scenery_vis",text);visibility_->views=visibility_->listed=0;
        }
    }
    const auto prepareSection=[&](const SectionStorage& storage,std::size_t ordinal,std::int32_t rootClip,
        std::vector<RenderDraw>& output,std::vector<RenderNode>& stack,std::vector<RenderNode>& nodeLeaves,
        std::vector<std::uint8_t>& nearState,std::size_t& visited,
        std::array<std::size_t,3>& lods) {
        const auto& section=storage.native;
        const bool extendedSection=ordinal>=sourceSections;
        const std::uint32_t* hidden=nullptr;std::size_t hiddenCount=0,droppedHere=0;
        if(visibleCell) {
            const auto* entry=visibility_->entries.data()+visibleCell->first;const auto* end=entry+visibleCell->count;
            while(entry!=end && entry->section!=section.number)++entry;
            if(entry!=end) {hidden=visibility_->bits.data()+entry->offset;hiddenCount=std::size_t(entry->words)*32u;}
        }
        const auto isHidden=[&](std::size_t index) {
            if(index>=hiddenCount || !((hidden[index>>5]>>(index&31u))&1u))return false;
            ++droppedHere;return true;
        };
        struct DropCount {
            Visibility* owner;const std::size_t& count;
            ~DropCount() {if(count)owner->dropped.fetch_add(count,std::memory_order_relaxed);}
        } dropCount{visibility_.get(),droppedHere};
        const auto drawInstance=[&](std::size_t index,std::int32_t inheritedClip) {
            Require(index<section.instanceCount,"Scenery tree leaf leaves its retained instance array");
            const auto& instance=section.instances[index];
            const auto clip=inheritedClip==1 ? classify(instance.minimum,instance.maximum):inheritedClip;
            if(!async)++sceneryWalkCounters[0];
            if (!clip || (instance.flags&viewMask&0xffu))return;
            if(!async)++sceneryWalkCounters[1];
            Require(instance.modelIndex>=0 && static_cast<std::size_t>(instance.modelIndex)<section.modelCount,
                "Scenery instance has no actual model");
            auto& model=section.models[instance.modelIndex];
            const float delta[3]={instance.position[0]-camera.eye[0],instance.position[1]-camera.eye[1],
                instance.position[2]-camera.eye[2]};
            const float radius=model.radius+4.0f;
            const float facing=(delta[0]*camera.forward[0]+delta[1]*camera.forward[1])+delta[2]*camera.forward[2];
            if (facing < -radius)return;
            if(!async)++sceneryWalkCounters[2];
            if(leafFast) {
                const float distance=std::sqrt((delta[0]*delta[0]+delta[1]*delta[1])+delta[2]*delta[2])-radius;
                const float scale=(radius<distance ? radius*sourcePixelScale/distance:sourcePixelScale)*pixelCut;
                const auto pixels=sceneryLeafToInt32(scale);
                const auto visibilityPixels=distanceScale==1.0f ? pixels:sceneryLeafToInt32(scale*distanceScale);
                if (visibilityPixels<2)return;
                if(!async)++sceneryWalkCounters[3];
                // View3 and a non-finite eye: +inf distance, never near.
                bool near=false;
                if(viewId!=3 && leafEyeFinite) {
                    const float squaredXY=sceneryLeafSquaredXY(instance,storage.staticFineFootprints[index].data(),
                        storage.staticFineFootprintValid[index]!=0,camera.eye);
                    const bool wasNear=viewId==1 && nearState[index]!=0;
                    near=squaredXY<=(wasNear ? leafReachExit:leafReachEnter);
                }
                if(hp2::ecstasySceneryLeafVerify && !async) {
                    const float referenceSquared=viewId==3 ? std::numeric_limits<float>::infinity():std::min(
                        hp2::sceneryNativeDistanceSquaredXY(instance,camera.eye),
                        hp2::sceneryNativeDistanceSquaredFootprintXY(storage.staticFineFootprints[index].data(),camera.eye));
                    const bool referenceNear=sceneryNativeNearDetailState(referenceSquared,viewId==1 && nearState[index]!=0);
                    const auto referencePixels=convertFloatToInt32(scale);
                    const auto referenceVisibility=distanceScale==1.0f ? referencePixels:convertFloatToInt32(scale*distanceScale);
                    ++hp2::ecstasySceneryLeafChecks[0];
                    if(referenceNear!=near || referencePixels!=pixels || referenceVisibility!=visibilityPixels)
                        ++hp2::ecstasySceneryLeafChecks[1];
                }
                if(viewId==1)nearState[index]=static_cast<std::uint8_t>(near);
                if(!emitGeometry)return;
                // sceneryNativeSelectDetailLod with this view's quality.
                std::size_t lod=0;
                for(;lod<3;++lod)if(pixels>=model.minimumPixels[lod] && model.levels[lod].solid)break;
                if(lod<3) {
                    const auto visibleLod=lod;
                    const auto detailPixels=leafLodScaled ? nativeDetailLodPixels(pixels,leafQuality.sceneryLod):pixels;
                    for(lod=0;lod<visibleLod;++lod)
                        if(detailPixels>=model.minimumPixels[lod] && model.levels[lod].solid)break;
                    if(lod>0 && model.levels[0].solid && near && leafNearSurface)lod=0;
                }
                const bool originalAdmission=pixels>=2 && lod<3;
                if(lod==3 && distanceScale>1.0f) {
                    for(std::size_t level=3;level>0;--level)
                        if(model.levels[level-1].solid && model.minimumPixels[level-1]<=visibilityPixels) {
                            lod=level-1;break;
                        }
                }
                if (lod==3)return;
                const bool identity=(instance.flags&0x200u)!=0;
                auto& draw=output.emplace_back(&model.levels[lod],storage.staticRenderFrames[index],clip,identity,
                    extendedSection || !originalAdmission,static_cast<std::uint8_t>(lod));
                if(!identity) {
                    if (model.facade[lod])hp2::sceneryNativeBillboardFacing(draw.matrix.data(),delta,instance.position);
                    if (instance.flags&viewMask&0x100u)draw.matrix[14]+=2.0f;
                }
                if(journalSample)++lods[lod];
                return;
            }
            const float distance=std::sqrt((delta[0]*delta[0]+delta[1]*delta[1])+delta[2]*delta[2])-radius;
            // PAL150E04..150E14 copies eView+8 into CullInfo+C0; the thresholds
            // consume that source focal input, before native output enlargement.
            const float scale=(radius<distance ? radius*sourcePixelScale/distance:sourcePixelScale)*pixelCut;
            const auto pixels=convertFloatToInt32(scale);
            const auto visibilityPixels=distanceScale==1.0f ? pixels:convertFloatToInt32(scale*distanceScale);
            if (visibilityPixels<2)return;
            if(!async)++sceneryWalkCounters[3];
            // Original pixels still choose existing near/medium model detail.
            // Extended visibility admits distant geometry at its coarsest actual
            // authored LOD; it does not multiply every nearby high-detail mesh.
            // The rear-view mirror (view3) keeps the PS2's pure pixel-size LOD:
            // the native near-detail guard applies to the other views only.
            const bool nearGuard=viewId!=3;
            const float squaredXY=!nearGuard ? std::numeric_limits<float>::infinity():std::min(
                hp2::sceneryNativeDistanceSquaredXY(instance,camera.eye),
                hp2::sceneryNativeDistanceSquaredFootprintXY(
                    storage.staticFineFootprints[index].data(),camera.eye));
            // A source AABB has sometimes poorly fitting vertical extents. Use
            // horizontal proximity, which is also the meaningful test for a
            // player entering a canopy or passing roadside props. This is a
            // squared native float test (no sqrt/console math per object).
            const bool wasNear=viewId==1 && nearState[index]!=0;
            const bool near=sceneryNativeNearDetailState(squaredXY,wasNear);
            if(viewId==1)nearState[index]=static_cast<std::uint8_t>(near);
            if(!emitGeometry)return;
            std::size_t lod=hp2::sceneryNativeSelectDetailLod(model,pixels,
                near?0.0f:std::numeric_limits<float>::infinity());
            const bool originalAdmission=pixels>=2 && lod<3;
            if(lod==3 && distanceScale>1.0f) {
                for(std::size_t level=3;level>0;--level)
                    if(model.levels[level-1].solid && model.minimumPixels[level-1]<=visibilityPixels) {
                        lod=level-1;break;
                    }
            }
            if (lod==3)return;
            RenderDraw draw{&model.levels[lod],{},clip,(instance.flags&0x200u)!=0};
            if (instance.flags&0x200u)draw.matrix=storage.staticRenderFrames[index];
            else {
                if (model.facade[lod]) {
                    hp2::sceneryNativeBillboardFacing(draw.matrix.data(),delta,instance.position);
                } else {
                    // Render-specific source transform was decoded once when
                    // the ScenerySection loaded (not an interpreted PS2 matrix).
                    draw.matrix=storage.staticRenderFrames[index];
                }
                if (instance.flags&viewMask&0x100u)draw.matrix[14]+=2.0f;
                // PAL1500D8..150208 keeps this authored instance matrix for
                // every solid LOD. Different mesh bounds do not rescale it.
            }
            draw.nativeExtended=extendedSection || !originalAdmission;
            draw.nativeLod=static_cast<std::uint8_t>(lod);
            if(journalSample)++lods[lod];
            output.push_back(draw);
        };
        stack.clear();stack.push_back({0,1});
        bool rootNode=true;
        if(hp2::ecstasySceneryPrefetch) {
            // Phase 1: the same node walk; leaves are recorded in the order
            // the single-phase walk would evaluate them (drawInstance never
            // touches the node stack, so deferring it keeps that order).
            auto& leaves=nodeLeaves;leaves.clear();
            const bool timeWalk=diagFineTimers && !async;
            const auto walkStarted=timeWalk ? std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
            while(!stack.empty()) {
                const auto item=stack.back();stack.pop_back();
                Require(item.index<section.record34104Count && ++visited<=section.record34104Count,
                    "Scenery culling tree contains an invalid index or repeated cycle");
                const auto& node=storage.cullNodes[item.index];
                const auto clip=rootNode ? rootClip:item.clip==1 ? ecstasyClassifyBounds(node.minimum.data(),
                    node.maximum.data(),worldToScreenClip.data()):item.clip;
                rootNode=false;
                if(!async)++sceneryWalkCounters[4];
                if(!clip)continue;
                Require(node.count>=0 && node.count<=5,"Scenery tree node exceeds its five authored children");
                for(std::int32_t child=0;child<node.count;++child) {
                    const auto value=node.children[child];
                    if(value>=0) {
                        if(isHidden(static_cast<std::size_t>(value)))continue;
                        leaves.push_back({static_cast<std::size_t>(value),clip});
                        HP2_PREFETCH(section.instances+value);
                    }
                    else stack.push_back({static_cast<std::size_t>(-static_cast<std::int32_t>(value)),clip});
                }
            }
            // Phase 2: dependent lines (model via modelIndex, footprint,
            // frame) are fetched a few leaves ahead of their use.
            constexpr std::size_t ahead=3;
            const auto prefetchDependents=[&](std::size_t index) {
                if(index>=section.instanceCount)return; // drawInstance reports it
                const auto& instance=section.instances[index];
                if(instance.modelIndex>=0 && static_cast<std::size_t>(instance.modelIndex)<section.modelCount) {
                    const auto* model=section.models+instance.modelIndex;
                    HP2_PREFETCH(model);HP2_PREFETCH(&model->radius);
                }
                HP2_PREFETCH(storage.staticFineFootprints.data()+index);
                HP2_PREFETCH(storage.staticRenderFrames.data()+index);
                HP2_PREFETCH(reinterpret_cast<const char*>(storage.staticRenderFrames.data()+index)+60);
            };
            const auto leavesStarted=timeWalk ? std::chrono::steady_clock::now():walkStarted;
            for(std::size_t at=0;at<leaves.size() && at<ahead;++at)prefetchDependents(leaves[at].index);
            for(std::size_t at=0;at<leaves.size();++at) {
                if(at+ahead<leaves.size())prefetchDependents(leaves[at+ahead].index);
                drawInstance(leaves[at].index,leaves[at].clip);
            }
            if(timeWalk) {
                const auto done=std::chrono::steady_clock::now();
                sceneryWalkPhaseMs[0]+=std::chrono::duration<double,std::milli>(leavesStarted-walkStarted).count();
                sceneryWalkPhaseMs[1]+=std::chrono::duration<double,std::milli>(done-leavesStarted).count();
            }
            return;
        }
        while(!stack.empty()) {
            const auto item=stack.back();stack.pop_back();
            Require(item.index<section.record34104Count && ++visited<=section.record34104Count,
                "Scenery culling tree contains an invalid index or repeated cycle");
            const auto& node=storage.cullNodes[item.index];
            const auto clip=rootNode ? rootClip:item.clip==1 ? ecstasyClassifyBounds(node.minimum.data(),
                node.maximum.data(),worldToScreenClip.data()):item.clip;
            rootNode=false;
            if(!async)++sceneryWalkCounters[4];
            if(!clip)continue;
            Require(node.count>=0 && node.count<=5,"Scenery tree node exceeds its five authored children");
            for(std::int32_t child=0;child<node.count;++child) {
                const auto value=node.children[child];
                if(value>=0) {if(!isHidden(static_cast<std::size_t>(value)))drawInstance(static_cast<std::size_t>(value),clip);}
                else stack.push_back({static_cast<std::size_t>(-static_cast<std::int32_t>(value)),clip});
            }
        }
    };
    if(async || !hp2::ecstasyParallelSceneryPrepare || hp2::ecstasySceneryPrefetch==2 || preparationWork<512 || validSections<2 || NativeSceneEffectiveHardwareConcurrency()<2) {
        // Preserve direct owner execution for a small workload or one CPU:
        // no chunk copies, thread wakeups or temporary hysteresis arrays.
#if !defined(__vita__) && !defined(__SWITCH__)
        // PC HP2_SCENERY_PREFETCH=2: run the single-phase walk first, restore
        // the hysteresis it wrote, then compare the two-phase walk's draws.
        std::vector<RenderDraw> referenceDraws;
        std::vector<std::vector<std::uint8_t>> savedNear,referenceNear;
        const bool verifyWalk=hp2::ecstasySceneryPrefetch==2;
        if(verifyWalk) {
            for(std::size_t ordinal=0;ordinal<S.sectionScratch_.size();++ordinal)
                savedNear.push_back(sectionStorageByNumber_[S.sectionScratch_[ordinal]] ?
                    sectionStorageByNumber_[S.sectionScratch_[ordinal]]->nearDetailState:std::vector<std::uint8_t>{});
            hp2::ecstasySceneryPrefetch=0;
            const bool checkedLeafFast=leafFast;leafFast=false;
            const auto before=draws.size();
            for(std::size_t ordinal=0;ordinal<S.sectionScratch_.size();++ordinal) {
                const auto number=S.sectionScratch_[ordinal];
                const auto& section=*native_.sections[number];
                if(!section.records34104 || !section.record34104Count)continue;
                auto& storage=*sectionStorageByNumber_[number];std::size_t visited=0;
                std::array<std::size_t,3> lods{};
                prepareSection(storage,ordinal,rootClips[ordinal],draws,S.nodeScratch_,S.leafScratch_,storage.nearDetailState,visited,lods);
            }
            referenceDraws.assign(draws.begin()+before,draws.end());draws.resize(before);
            leafFast=checkedLeafFast;
            referenceNear.clear();
            for(std::size_t ordinal=0;ordinal<S.sectionScratch_.size();++ordinal)
                referenceNear.push_back(sectionStorageByNumber_[S.sectionScratch_[ordinal]] ?
                    sectionStorageByNumber_[S.sectionScratch_[ordinal]]->nearDetailState:std::vector<std::uint8_t>{});
            for(std::size_t ordinal=S.sectionScratch_.size();ordinal-->0;)
                if(auto* storage=sectionStorageByNumber_[S.sectionScratch_[ordinal]])storage->nearDetailState=savedNear[ordinal];
            hp2::ecstasySceneryPrefetch=2;
        }
        const auto verifyBegin=draws.size();
#endif
        for(std::size_t ordinal=0;ordinal<S.sectionScratch_.size();++ordinal) {
            const auto number=S.sectionScratch_[ordinal];
            const auto& section=*native_.sections[number];
            if(!section.records34104 || !section.record34104Count)continue;
            auto& storage=*sectionStorageByNumber_[number];std::size_t visited=0;
            prepareSection(storage,ordinal,rootClips[ordinal],draws,S.nodeScratch_,S.leafScratch_,storage.nearDetailState,visited,journalLods);
            if(journalSample)journalNodes+=visited;
        }
#if !defined(__vita__) && !defined(__SWITCH__)
        if(verifyWalk) {
            static std::uint64_t checks=0,mismatches=0;
            bool same=draws.size()-verifyBegin==referenceDraws.size();
            for(std::size_t at=0;same && at<referenceDraws.size();++at) {
                const auto& a=draws[verifyBegin+at];const auto& b=referenceDraws[at];
                same=a.model==b.model && a.matrix==b.matrix && a.clip==b.clip && a.identity==b.identity &&
                    a.nativeExtended==b.nativeExtended && a.nativeLod==b.nativeLod;
            }
            // Repeated PVS sections end with the last walk's state in both.
            for(std::size_t ordinal=0;same && ordinal<referenceNear.size();++ordinal)
                if(auto* storage=sectionStorageByNumber_[S.sectionScratch_[ordinal]])
                    same=storage->nearDetailState==referenceNear[ordinal];
            ++checks;if(!same)++mismatches;
            if((checks&1023u)==0 || (!same && mismatches<=4)) {
                char text[96];std::snprintf(text,sizeof(text),"checks=%llu mismatches=%llu",
                    (unsigned long long)checks,(unsigned long long)mismatches);
                platform::RecordSessionEvent("render.scenery_walk_verify",text);
            }
        }
#endif
    } else {
        if(chunks.size()<S.sectionScratch_.size())chunks.resize(S.sectionScratch_.size());
        clear.chunksUsed=S.sectionScratch_.size();
        struct SectionGroup {
            SectionStorage* storage{};
            std::vector<std::size_t> ordinals;
            std::vector<std::uint8_t> nearState;
        };
        // Reused group records keep their vectors' capacity; groupCount
        // are live, each reset to exactly the fresh {storage,{},{}} state.
        static thread_local std::vector<SectionGroup> groupPoolSlot;
        auto& groupPool=groupPoolSlot; // a reference: the job lambda runs on workers
        std::size_t groupCount=0;
        const auto groupsEnd=[&] {return groupPool.begin()+static_cast<std::ptrdiff_t>(groupCount);};
        for(std::size_t ordinal=0;ordinal<S.sectionScratch_.size();++ordinal) {
            const auto number=S.sectionScratch_[ordinal];
            const auto& section=*native_.sections[number];
            if(!section.records34104 || !section.record34104Count)continue;
            if(!rootClips[ordinal]) {
                // The original walk visits this root and emits no children.
                // Keep that journal count without publishing an empty job.
                chunks[ordinal].visited=1;continue;
            }
            auto* storage=sectionStorageByNumber_[number];
            auto group=std::find_if(groupPool.begin(),groupsEnd(),
                [storage](const SectionGroup& item){return item.storage==storage;});
            if(group==groupsEnd()) {
                if(groupCount==groupPool.size())groupPool.emplace_back();
                group=groupPool.begin()+static_cast<std::ptrdiff_t>(groupCount++);
                group->storage=storage;group->ordinals.clear();group->nearState.clear();
                if(viewId==1)group->nearState.assign(storage->nearDetailState.begin(),storage->nearDetailState.end());
            }
            // Repeated PVS sections stay in one job and see the same evolving
            // local hysteresis. Each occurrence keeps its source output slot.
            group->ordinals.push_back(ordinal);
        }
        RunNativeSceneJobs(groupCount,[&](std::size_t groupIndex) {
            auto& group=groupPool[groupIndex];
            for(const auto ordinal:group.ordinals) {
                auto& chunk=chunks[ordinal];
                prepareSection(*group.storage,ordinal,rootClips[ordinal],chunk.draws,chunk.nodes,chunk.leaves,
                    group.nearState,chunk.visited,chunk.lods);
            }
        },2);
        // Every reader drains before this ordered owner commit. Each real
        // section has one hysteresis writer even for repeated PVS entries.
        if(viewId==1)for(std::size_t groupIndex=0;groupIndex<groupCount;++groupIndex) {
            const auto& group=groupPool[groupIndex];
            std::copy(group.nearState.begin(),group.nearState.end(),group.storage->nearDetailState.begin());
        }
        for(std::size_t ordinal=0;ordinal<S.sectionScratch_.size();++ordinal) {
            auto& chunk=chunks[ordinal];
            if(journalSample) {
                journalNodes+=chunk.visited;
                for(std::size_t lod=0;lod<journalLods.size();++lod)journalLods[lod]+=chunk.lods[lod];
            }
            draws.insert(draws.end(),chunk.draws.begin(),chunk.draws.end());
        }
    }
    S.nativeRenderStatistics_.drawnInstances=draws.size();
    const auto splitTraversed=std::chrono::steady_clock::now();
    // The view still publishes culling/LOD hysteresis on discarded frames.
    // Lighting and GPU packet capture have no consumer on those frames.
    if(!emitGeometry)return;
    if(extendedRange) {
        const auto alreadyPresent=[&](const RenderDraw& draw) {
            // Proxy sections can carry different culling boxes/LOD thresholds
            // but render the same solid at the exact same native transform.
            // Compare the selected draw, not a lossy position or those boxes.
            std::array<std::uintptr_t,22> key{};
            key[0]=reinterpret_cast<std::uintptr_t>(draw.model->solid);
            key[1]=reinterpret_cast<std::uintptr_t>(draw.model->resources);
            key[2]=reinterpret_cast<std::uintptr_t>(draw.model->replacement);
            key[3]=draw.model->rigidAnimationStart;
            key[4]=static_cast<std::uint8_t>(draw.model->replacementCount) |
                (static_cast<std::uintptr_t>(static_cast<std::uint8_t>(draw.model->detailLevel))<<8u);
            key[5]=draw.identity ? 1u:0u;
            std::size_t hash=static_cast<std::size_t>(1469598103934665603ull);
            for(std::size_t lane=0;lane<16;++lane) {
                std::uint32_t bits;std::memcpy(&bits,&draw.matrix[lane],sizeof(bits));key[lane+6]=bits;
            }
            for(const auto word:key) {hash^=static_cast<std::size_t>(word);hash*=static_cast<std::size_t>(1099511628211ull);}
            const auto mask=S.renderIdentityScratch_.size()-1;
            auto slot=hash&mask;
            while(S.renderIdentityScratch_[slot].generation==S.renderGeneration_ &&
                S.renderIdentityScratch_[slot].key!=key)slot=(slot+1)&mask;
            auto& bucket=S.renderIdentityScratch_[slot];
            const bool present=bucket.generation==S.renderGeneration_;
            if(!present) {bucket.key=key;bucket.generation=S.renderGeneration_;}
            return present;
        };
        // Reserve every already-visible authored draw before admitting any
        // extension. A proxy first encountered earlier in the PVS must not
        // displace a real source draw that appears later in that same order.
        for(const auto& draw:draws)if(!draw.nativeExtended)(void)alreadyPresent(draw);
        std::size_t output=0;
        for(std::size_t index=0;index<draws.size();++index) {
            const auto& draw=draws[index];
            if(draw.nativeExtended && alreadyPresent(draw)) {
                ++S.nativeRenderStatistics_.duplicateExtendedInstances;
                --S.nativeRenderStatistics_.drawnInstances;
                if(journalSample)--journalLods[draw.nativeLod];
                continue;
            }
            if(output!=index)draws[output]=draw;
            ++output;
        }
        draws.resize(output);
    }
    // StuffScenery publishes in the exact leaf traversal order. Fully inside
    // entries set eModel flag4; intersecting entries use strip-level culling.
    const auto splitPrepared=std::chrono::steady_clock::now();
    auto* resources=models_->resourceRegistry;
    std::optional<SceneLightContext> worldContext;
    std::uint64_t worldContextKey=0; // frame light key of *worldContext
    static thread_local std::vector<std::size_t> lightJobsSlot;
    auto& lightJobs=lightJobsSlot;lightJobs.clear();
    // Lighting is per-draw pure owner input (no shared writes), so the pool
    // takes it once there is enough work to amortize the wakeup.
    if(!async && resources && draws.size()>=32 && NativeSceneEffectiveHardwareConcurrency()>1) {
        for(std::size_t index=0;index<draws.size();++index) {
            const auto& draw=draws[index];
            if(!draw.identity && draw.model->solid && (draw.model->solid->renderFlags&0x1c0u))
                lightJobs.push_back(index);
        }
        if(lightJobs.size()>=24) {
            preparedLights.resize(draws.size());
            const auto applicationState=frame.ApplicationState();
            const auto* environment=frame.EnvironmentMatrix();
            RunNativeSceneJobs(lightJobs.size(),[&](std::size_t job) {
                const auto index=lightJobs[job];
                preparedLights[index]=SetupLightContext(resources->Lights(),draws[index].matrix.data(),
                    environment,camera.eye,view,applicationState);
            },24);
        }
    }
    const auto splitLit=std::chrono::steady_clock::now();
    std::size_t splitBatched=0,splitInlineLights=0;double splitInlineLightMs=0,splitModelMs=0;
    std::size_t splitRejected=0,splitRejectedStrips=0,splitOverLimit=0,splitOverLimitStrips=0,splitModelCommands=0;
#if !defined(__SWITCH__) && !defined(__vita__)
    // PC diagnostics only: HP2_CACHED_SCENERY=1 exercises the console path.
    static const bool cachedScenery=[] {const char* value=std::getenv("HP2_CACHED_SCENERY");return value && *value=='1';}();
    // PC HP2_VERIFY_SCENERY_EMIT=1: build the parallel emit unmerged, take
    // the serial path and compare every cached draw's commands with it.
    static const bool verifyParallelEmit=[] {const char* value=std::getenv("HP2_VERIFY_SCENERY_EMIT");return value && *value=='1';}();
#else
    constexpr bool cachedScenery=true,verifyParallelEmit=false;
#endif
    const auto lightContextFor=[&](std::size_t drawIndex,std::optional<SceneLightContext>& localContext)->const SceneLightContext* {
        auto& draw=draws[drawIndex];
        if(!(draw.identity || (draw.model->solid && (draw.model->solid->renderFlags&0x1c0u))))return nullptr;
        Require(resources,"Scenery light context lost its canonical resource registry");
        if(draw.identity) {
            if(!worldContext) {worldContext=frame.SetupWorldLightContext(*resources,view);worldContextKey=frame.NewLightKey();}
            return &*worldContext;
        }
        // PAL150F9C calls elSetupLightContext for IsLit models;
        // the instance matrix and actual environment orientation are
        // consumed together before the frame copies this context.
        if(drawIndex<preparedLights.size() && preparedLights[drawIndex])
            return &*preparedLights[drawIndex];
        // A preceding draw can select a new vertex-animation
        // solid on this same live model. Re-evaluate the original
        // predicate above and retain its owner-side fallback.
        const auto lightStart=std::chrono::steady_clock::now();
        localContext=SetupLightContext(resources->Lights(),draw.matrix.data(),
            frame.EnvironmentMatrix(),camera.eye,view,frame.ApplicationState());
        ++splitInlineLights;
        splitInlineLightMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-lightStart).count();
        return &*localContext;
    };
    const auto renderRejected=[&](std::size_t drawIndex,const SceneLightContext* context) {
        auto& draw=draws[drawIndex];
        if(async) {
            // The owner renders it at the merge. Same rule as the parallel
            // emit: such a model must not change a table later draws read.
            const auto* solid=draw.model->solid;
            // Rigid animation only changes this model's own start (read
            // later just by its deferred RenderModel and the extended-range
            // dedup key), so it is deferred like any other rejected model.
            if(draw.model->replacement || !solid || (solid->rigidAnimation && extendedRange) || solid->vertexAnimation) {
                async->abort=true;
                async->abortReason=draw.model->replacement ? 1:!solid ? 2:solid->rigidAnimation ? 3:4;
                return;
            }
            AsyncCapture::Rejected entry;
            entry.command=frame.Commands().size();entry.model=draw.model;entry.matrix=draw.matrix;entry.clip=draw.clip;
            if(context)entry.context=*context;
            async->rejected.push_back(std::move(entry));
            return;
        }
        const auto commandsBefore=frame.Commands().size();
        const auto modelStart=std::chrono::steady_clock::now();
        frame.RenderModel(*draw.model,draw.matrix.data(),view,draw.clip==2 ? 4u:0u,1.0f,worldFrames,context);
        splitModelMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-modelStart).count();
        splitModelCommands+=frame.Commands().size()-commandsBefore;
    };
    // Parallel cached-scenery emit, exact: the owner prepares every batch
    // cache, light context and instance slot in draw order; workers build
    // each cached draw's commands (pure reads); the owner then appends them
    // and renders the rejected models in the original draw order. Returns
    // false (nothing emitted) when one batch would need two lit states, or a
    // rejected model could change a solid/texture table read by later draws.
    constexpr std::size_t emitChunkDraws=48;
    // Diagnostic: emit phases (plan+lights, instances, build, merge).
    static std::array<double,4> emitPhases{};static std::array<double,3> emitCounts{};
    const auto parallelEmit=[&](bool merge)->bool {
        auto phaseMark=std::chrono::steady_clock::now();
        const auto phase=[&](std::size_t index) {
            const auto now=std::chrono::steady_clock::now();
            emitPhases[index]+=std::chrono::duration<double,std::milli>(now-phaseMark).count();phaseMark=now;
        };
        const auto pass=++S.emitPass_;
        auto& plan=S.emitPlanScratch_;
        plan.assign(draws.size(),EmitPlan{});
        static thread_local std::vector<const void*> rigidRejectedSlot;
        auto& rigidRejected=rigidRejectedSlot;rigidRejected.clear();
        if(preparedLights.size()<draws.size())preparedLights.resize(draws.size());
        for(std::size_t drawIndex=0;drawIndex<draws.size();++drawIndex) {
            auto& draw=draws[drawIndex];
            std::optional<SceneLightContext> localContext;
            auto* context=lightContextFor(drawIndex,localContext);
            if(localContext) {preparedLights[drawIndex]=std::move(localContext);context=&*preparedLights[drawIndex];}
            plan[drawIndex].context=context;
            const auto* solid=draw.model->solid;
            const bool stripCull=draw.clip==1 && hp2::ecstasySceneryStripCull && hp2::ecstasySceneryRuns;
            const bool gpuClip=draw.clip==1 && solid && solid->geometry &&
                (stripCull || solid->geometry->strips.size()<=nativeGpuSceneryClipMaximumStrips);
            if(solid && (draw.clip==2 || gpuClip)) {
                auto& batch=S.opaqueBatches_[draw.model->solid];
                const bool lit=context!=nullptr;
                if(batch.emitPass==pass && batch.emitPassLit!=lit) {++sceneryEmitBail[0];return false;}
                if(frame.PrepareOpaqueSceneryBatch(batch,*draw.model,lit)) {
                    batch.emitPass=pass;batch.emitPassLit=lit;
                    plan[drawIndex].batch=&batch;plan[drawIndex].stripCull=stripCull;
                    continue;
                }
                if(merge) {++splitRejected;splitRejectedStrips+=solid->geometry->strips.size();}
            } else if(merge && solid && solid->geometry) {++splitOverLimit;splitOverLimitStrips+=solid->geometry->strips.size();}
            // A rejected rigid-animated model changes only its own animation
            // start (read by its own deferred RenderModel), so it renders at
            // the ordered merge like the async mirror's, unless the same
            // solid is batched in this view or extended-range dedup reads it.
            if(solid && solid->rigidAnimation && !solid->vertexAnimation && !draw.model->replacement &&
                !extendedRange && hp2::ecstasyParallelEmitRigid) {
                rigidRejected.push_back(solid);continue;
            }
            if(draw.model->replacement || !solid || solid->rigidAnimation || solid->vertexAnimation) {
                ++sceneryEmitBail[draw.model->replacement ? 1:!solid ? 2:solid->rigidAnimation ? 3:4];return false;
            }
        }
        if(!rigidRejected.empty()) {
            for(const auto& entry:plan)
                if(entry.batch && std::find(rigidRejected.begin(),rigidRejected.end(),
                    draws[static_cast<std::size_t>(&entry-plan.data())].model->solid)!=rigidRejected.end()) {
                    ++sceneryEmitBail[0];return false;
                }
        }
        Require(view.target && view.target->enabled && view.matricesCalculated,"Opaque scenery batch lost its live view");
        phase(0);
        const auto& projection=frame.SceneryProjection(view);
        for(auto& entry:plan)if(entry.batch)entry.instance=&frame.AllocateInstance();
        phase(1);
        const auto chunkCount=(draws.size()+emitChunkDraws-1)/emitChunkDraws;
        auto& chunks=S.emitChunkScratch_;
        if(chunks.size()<chunkCount)chunks.resize(chunkCount);
        RunNativeSceneJobs(chunkCount,[&](std::size_t chunkIndex) {
            auto& chunk=chunks[chunkIndex];
            chunk.commands.clear();chunk.runStrips.clear();
            const auto first=chunkIndex*emitChunkDraws,last=std::min(first+emitChunkDraws,draws.size());
            for(auto drawIndex=first;drawIndex<last;++drawIndex) {
                auto& entry=plan[drawIndex];
                if(!entry.batch)continue;
                const auto& draw=draws[drawIndex];
                EcstasyFrame::FillInstance(*entry.instance,draw.matrix.data(),view,entry.context);
                entry.begin=static_cast<std::uint32_t>(chunk.commands.size());
                frame.EmitOpaqueSceneryRuns(*entry.batch,*draw.model,draw.matrix.data(),view,*entry.instance,
                    projection,entry.stripCull,chunk.commands,chunk.runStrips);
                entry.end=static_cast<std::uint32_t>(chunk.commands.size());
            }
        },2);
        phase(2);
        if(!merge)return true;
        double rejectedBefore=splitModelMs;
        for(std::size_t chunkIndex=0;chunkIndex<chunkCount;++chunkIndex) {
            emitCounts[0]+=static_cast<double>(chunks[chunkIndex].commands.size());
            emitCounts[1]+=static_cast<double>(chunks[chunkIndex].runStrips.size());
            auto& chunk=chunks[chunkIndex];
            const auto runBase=frame.AppendSceneryRunStrips(chunk.runStrips);
            const auto first=chunkIndex*emitChunkDraws,last=std::min(first+emitChunkDraws,draws.size());
            for(auto drawIndex=first;drawIndex<last;++drawIndex) {
                const auto& entry=plan[drawIndex];
                if(entry.batch) {
                    frame.AppendOpaqueSceneryCommands(chunk.commands.data()+entry.begin,entry.end-entry.begin,runBase);
                    ++splitBatched;
                } else renderRejected(drawIndex,entry.context);
            }
        }
        phase(3);
        emitPhases[3]-=splitModelMs-rejectedBefore; // rejected models are model_ms
        emitCounts[2]+=1.0;
        return true;
    };
    const bool parallelCandidate=!async && cachedScenery && hp2::ecstasyParallelSceneryEmit && hp2::ecstasySceneryRuns &&
        draws.size()>=2*emitChunkDraws && NativeSceneEffectiveHardwareConcurrency()>1 &&
        // Serial jobs (Vita default): chunk buffers + merge are only extra
        // command copies; the direct serial path is the reference.
        !hp2::NativeSceneJobsSerialHere();
    const bool parallelDone=parallelCandidate && !verifyParallelEmit && parallelEmit(true);
    if(parallelDone) {
        ++S.parallelEmitViews_;
    } else {
    const bool verifying=parallelCandidate && verifyParallelEmit && parallelEmit(false);
    std::vector<std::pair<std::size_t,std::size_t>> serialRanges;
    if(verifying)serialRanges.assign(draws.size(),{0,0});
    // Sampled split of the serial emit: 1 main view in 16.
    // Separate accumulators for the main view (t1) and the mirror (t3).
    const std::size_t sampleView=view.id==3 ? 1:0;
    static std::array<unsigned,2> emitSampleTicks{};
    static std::array<std::array<double,6>,2> emitSamples{}; // light, prepare, capture, emit, rejected, views
    static std::array<double,2> emitSampleDrawsAll{},emitSampleBatchedAll{};
    auto& emitSample=emitSamples[sampleView];
    auto& emitSampleDraws=emitSampleDrawsAll[sampleView];auto& emitSampleBatched=emitSampleBatchedAll[sampleView];
    const bool sampleEmit=!async && (view.id==1 || view.id==3) && (++emitSampleTicks[sampleView]&15u)==0;
    const auto sampleBatchedBefore=splitBatched;
    const auto sampleRejectedMsBefore=splitModelMs;
    if(!async)hp2::ecstasyEmitSampling=sampleEmit;
    static std::array<std::array<std::uint64_t,5>,2> emitCounterViews{};
    if(sampleEmit)hp2::ecstasyEmitCounters={};
    if(!async)hp2::ecstasyEmitSampleMs={};
    const bool emitTwice=!async && hp2::ecstasyDiagEmitTwice && view.id==1 && !sampleEmit && collisionWitnessClockMicros && !verifying;
    const auto twiceCommands=frame.Commands().size(),twiceInstances=frame.CapturedInstanceCount(),twiceRuns=frame.SceneryRunStrips().size();
    const auto twiceSplit=splitBatched,twiceRejected=splitRejected,twiceRejectedStrips=splitRejectedStrips,
        twiceOver=splitOverLimit,twiceOverStrips=splitOverLimitStrips,twiceModelCommands=splitModelCommands;
    const auto twiceModelMs=splitModelMs;
    static unsigned twiceViewCounter=0;
    const unsigned ablation=emitTwice ? (twiceViewCounter++)%5u:0u;
    const EcstasyDrawProjection* viewProjection=nullptr;
    const bool fastSceneryCapture=hp2::ecstasyFastSceneryCapture!=0;
    const std::uint64_t preparePass=++S.preparePass_;
    for(int twicePass=emitTwice ? 0:1;twicePass<2;++twicePass) {
    const std::uint32_t twiceStart=emitTwice ? collisionWitnessClockMicros():0u;
    if(emitTwice && twicePass==0) {
        // Diagnostic ablation pass (discarded): 0 full batched path,
        // 1 prepare+capture (no emit), 2 prepare+allocate/fill, 3 full
        // without strip culling, 4 lookup+prepare.
        const auto& projection=frame.SceneryProjection(view);(void)projection;
        for(std::size_t drawIndex=0;drawIndex<draws.size();++drawIndex) {
            auto& draw=draws[drawIndex];
            std::optional<SceneLightContext> localContext;
            const SceneLightContext* context=lightContextFor(drawIndex,localContext);
            const auto* solid=draw.model->solid;
            const bool stripCull=draw.clip==1 && hp2::ecstasySceneryStripCull && hp2::ecstasySceneryRuns;
            const bool gpuClip=draw.clip==1 && solid && solid->geometry &&
                (stripCull || solid->geometry->strips.size()<=nativeGpuSceneryClipMaximumStrips);
            if(!(solid && (draw.clip==2 || gpuClip)))continue;
            auto& batch=S.opaqueBatches_[draw.model->solid];
            if(ablation==0 || ablation==3) {(void)frame.RenderOpaqueSceneryBatch(batch,*draw.model,draw.matrix.data(),view,context,ablation==0 && stripCull);continue;}
            if(!frame.PrepareOpaqueSceneryBatch(batch,*draw.model,context!=nullptr) || ablation==4)continue;
            if(ablation==1) {frame.DiagCaptureOnly(draw.matrix.data(),view,context);continue;}
            auto& instance=frame.AllocateInstance();
            EcstasyFrame::FillInstance(instance,draw.matrix.data(),view,context);
        }
        hp2::ecstasyDiagEmitAblation[ablation]+=collisionWitnessClockMicros()-twiceStart;
        ++hp2::ecstasyDiagEmitAblation[5+ablation];
        frame.DiagTruncateCapture(twiceCommands,twiceInstances,twiceRuns);
        continue;
    }
    // Read-only prefetch of later draws' dependent lines, staged so each
    // pointer it follows was fetched by an earlier stage (no state changes:
    // the batch cache slot is only read, never filled, ahead of its draw).
    const auto prefetchEmit=[&](std::size_t index,int stage) {
        if(!hp2::ecstasySceneryPrefetch || index>=draws.size())return;
        const auto* model=draws[index].model;
        if(stage==0) {HP2_PREFETCH(model);HP2_PREFETCH(draws[index].model->solid);return;}
        const auto* solid=model->solid;
        if(!solid)return;
        const auto bits=reinterpret_cast<std::uintptr_t>(solid);
        const auto& slot=S.opaqueBatchCache_[((bits>>3)^(bits>>14))&2047u];
        if(stage==1) {HP2_PREFETCH(solid->geometry);HP2_PREFETCH(&slot);HP2_PREFETCH(slot.second);return;}
        if(slot.first!=solid || !slot.second)return;
        const auto& batch=*slot.second;
        HP2_PREFETCH(batch.bindings.data());HP2_PREFETCH(batch.uniqueTextures.data());
        HP2_PREFETCH(batch.emitRuns.data());
        if(solid->geometry)HP2_PREFETCH(solid->geometry->textures.data());
    };
    for(std::size_t drawIndex=0;drawIndex<draws.size();++drawIndex) {
        if(async && async->abort)break;
        prefetchEmit(drawIndex+4,0);prefetchEmit(drawIndex+2,1);prefetchEmit(drawIndex+1,2);
        auto& draw=draws[drawIndex];
        std::optional<SceneLightContext> localContext;
        std::chrono::steady_clock::time_point lightMark{};
        if(sampleEmit)lightMark=std::chrono::steady_clock::now();
        const SceneLightContext* context=lightContextFor(drawIndex,localContext);
        if(sampleEmit)emitSample[0]+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-lightMark).count();
        if(cachedScenery)
        {
        // Small opaque models can use the GPU clipper at the frustum edge.
        // Bound the extra submitted geometry before using the cached path.
        const auto* solid=draw.model->solid;
        const bool stripCull=draw.clip==1 && hp2::ecstasySceneryStripCull && hp2::ecstasySceneryRuns;
        const bool gpuClip=draw.clip==1 && solid && solid->geometry &&
            (stripCull || solid->geometry->strips.size()<=nativeGpuSceneryClipMaximumStrips);
        if(solid && (draw.clip==2 || gpuClip)) {
            auto& batch=S.OpaqueBatchFor(draw.model->solid);
            const auto commandsBefore=frame.Commands().size();
            // The view projection is captured once per view (the serial
            // draws capture the same snapshot); the world context has a key.
            if(!viewProjection)viewProjection=&frame.SceneryProjection(view);
            if(frame.RenderOpaqueSceneryBatch(batch,*draw.model,draw.matrix.data(),view,context,stripCull,
                fastSceneryCapture ? viewProjection:nullptr,
                fastSceneryCapture && worldContext && context==&*worldContext ? worldContextKey:0,preparePass,worldFrames)) {
                if(verifying)serialRanges[drawIndex]={commandsBefore,frame.Commands().size()};
                ++splitBatched;continue;
            }
            ++splitRejected;splitRejectedStrips+=solid->geometry->strips.size();
        } else if(solid && solid->geometry) {++splitOverLimit;splitOverLimitStrips+=solid->geometry->strips.size();}
        }
        renderRejected(drawIndex,context);
    }
    if(emitTwice) {
        hp2::ecstasyDiagEmitTwiceMicros[static_cast<std::size_t>(twicePass)]+=collisionWitnessClockMicros()-twiceStart;
        (void)twiceSplit;(void)twiceRejected;(void)twiceRejectedStrips;(void)twiceOver;(void)twiceOverStrips;(void)twiceModelCommands;(void)twiceModelMs;
        if(false) {
        } else if(++hp2::ecstasyDiagEmitTwiceMicros[2]>=150) {
            auto& t=hp2::ecstasyDiagEmitTwiceMicros;auto& a=hp2::ecstasyDiagEmitAblation;
            const auto per=[&](int m) {return a[5+m] ? a[m]/1000.0/a[5+m]:0.0;};
            char text[200];std::snprintf(text,sizeof(text),"views=%llu real_ms=%.3f full=%.3f capture=%.3f alloc_fill=%.3f no_cull=%.3f prepare=%.3f",
                static_cast<unsigned long long>(t[2]),t[1]/1000.0/t[2],per(0),per(1),per(2),per(3),per(4));
            platform::RecordSessionEvent("render.emit_ablation",text);t={};a={};
        }
    }
    }
    if(!async)hp2::ecstasyEmitSampling=false;
    if(sampleEmit) {
        for(std::size_t index=0;index<3;++index)emitSample[1+index]+=hp2::ecstasyEmitSampleMs[index];
        for(std::size_t index=0;index<5;++index)emitCounterViews[sampleView][index]+=hp2::ecstasyEmitCounters[index];
        emitSample[4]+=splitModelMs-sampleRejectedMsBefore;emitSample[5]+=1;
        emitSampleDraws+=static_cast<double>(draws.size());emitSampleBatched+=static_cast<double>(splitBatched-sampleBatchedBefore);
        if(emitSample[5]>=16) {
            const double n=emitSample[5];
            char text[256];
            auto& c=emitCounterViews[sampleView];
            std::snprintf(text,sizeof(text),"view=%d views=%.0f draws=%.1f batched=%.1f light_ms=%.3f prepare_ms=%.3f capture_ms=%.3f emit_ms=%.3f rejected_ms=%.3f runs=%.1f box_tests=%.1f strip_tests=%.1f commands=%.1f culled_models=%.1f",
                static_cast<int>(view.id),n,emitSampleDraws/n,emitSampleBatched/n,emitSample[0]/n,emitSample[1]/n,emitSample[2]/n,emitSample[3]/n,emitSample[4]/n,
                c[0]/n,c[1]/n,c[2]/n,c[3]/n,c[4]/n);
            c={};
            platform::RecordSessionEvent("render.scenery_emit_sample",text);
            emitSample={};emitSampleDraws=emitSampleBatched=0;
        }
    }
#if !defined(__SWITCH__) && !defined(__vita__)
    if(verifying) {
        // Compare each cached draw's unmerged parallel commands with the
        // serial ones: every field the gather reads, run strips by value and
        // the instance by value (instance slots differ by design).
        static std::uint64_t checks=0,mismatches=0;
        const auto& commands=frame.Commands();const auto& runStrips=frame.SceneryRunStrips();
        for(std::size_t drawIndex=0;drawIndex<draws.size();++drawIndex) {
            const auto& entry=S.emitPlanScratch_[drawIndex];
            if(!entry.batch)continue;
            ++checks;
            const auto& chunk=S.emitChunkScratch_[drawIndex/emitChunkDraws];
            const auto [serialFirst,serialLast]=serialRanges[drawIndex];
            bool same=serialLast-serialFirst==entry.end-entry.begin;
            for(std::size_t at=0;same && at<entry.end-entry.begin;++at) {
                const auto& a=chunk.commands[entry.begin+at];const auto& b=commands[serialFirst+at];
                same=a.kind==b.kind && a.strip==b.strip && a.model==b.model && a.texture==b.texture &&
                    a.clipToScreen==b.clipToScreen && a.view==b.view && a.target==b.target &&
                    a.drawFlags==b.drawFlags && a.lightMaterial==b.lightMaterial && a.clipClass==b.clipClass &&
                    a.textureQScale==b.textureQScale && a.cachedOpaqueScenery==b.cachedOpaqueScenery &&
                    a.nativeRenderEggState==b.nativeRenderEggState && a.sceneryRunCount==b.sceneryRunCount &&
                    a.instance && b.instance && a.instance->localToClip==b.instance->localToClip &&
                    (a.LightContext()!=nullptr)==(b.LightContext()!=nullptr) &&
                    (!a.LightContext() || std::memcmp(a.LightContext(),b.LightContext(),
                        sizeof(SceneLightContext))==0);
                for(std::uint32_t strip=0;same && strip<a.sceneryRunCount;++strip)
                    same=chunk.runStrips[a.sceneryRunFirst+strip]==runStrips[b.sceneryRunFirst+strip];
            }
            if(!same)++mismatches;
        }
        if((++S.verifyParallelEmitViews_&255u)==0) {
            char text[96];std::snprintf(text,sizeof(text),"checks=%llu mismatches=%llu",
                (unsigned long long)checks,(unsigned long long)mismatches);
            platform::RecordSessionEvent("render.scenery_emit_verify",text);
        }
    }
#endif
    }
    if(!async) {
        // Diagnostic: prepare / light / emit split per view (logged every 300 renders).
        const auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        static std::array<double,5> split{};static std::array<double,9> counts{};static unsigned renders=0;
        static std::array<double,4> stages{};static double parallelViews=0,candidateViews=0;
        stages[0]+=ms(splitStarted,splitCollected);stages[1]+=ms(splitCollected,splitRooted);
        stages[2]+=ms(splitRooted,splitTraversed);stages[3]+=ms(splitTraversed,splitPrepared);
        parallelViews+=parallelDone;candidateViews+=parallelCandidate;
        const auto now=std::chrono::steady_clock::now();
        split[0]+=ms(splitStarted,splitPrepared);split[1]+=ms(splitPrepared,splitLit);split[2]+=ms(splitLit,now);
        counts[0]+=draws.size();counts[1]+=splitBatched;counts[2]+=lightJobs.size();counts[3]+=splitInlineLights;
        split[3]+=splitInlineLightMs;split[4]+=splitModelMs;
        counts[4]+=splitRejected;counts[5]+=splitRejectedStrips;counts[6]+=splitOverLimit;counts[7]+=splitOverLimitStrips;
        counts[8]+=splitModelCommands;
        // Per render target (main view vs mirror etc.): renders, ms, draws, batched.
        static std::array<std::array<double,4>,16> perTarget{};
        {
            const auto id=view.target ? static_cast<std::size_t>(view.target->id)&15u:15u;
            perTarget[id][0]+=1;perTarget[id][1]+=ms(splitStarted,now);perTarget[id][2]+=draws.size();perTarget[id][3]+=splitBatched;
        }
        if(++renders==300) {
            char text[420];
            std::snprintf(text,sizeof(text),"renders=300 prepare_ms=%.3f light_ms=%.3f emit_ms=%.3f inline_light_ms=%.3f model_ms=%.3f draws=%.1f batched=%.1f light_jobs=%.1f inline_lights=%.1f rejected=%.1f rejected_strips=%.1f over_limit=%.1f over_limit_strips=%.1f model_commands=%.1f",
                split[0]/300,split[1]/300,split[2]/300,split[3]/300,split[4]/300,counts[0]/300,counts[1]/300,counts[2]/300,counts[3]/300,
                counts[4]/300,counts[5]/300,counts[6]/300,counts[7]/300,counts[8]/300);
            platform::RecordSessionEvent("render.scenery_split",text);
            {
                auto& r=hp2::ecstasySceneryRejectReasons;
                std::snprintf(text,sizeof(text),"per_render model_state=%.1f no_texture=%.1f depth_sorted=%.1f flag100=%.1f flag40=%.1f not_resident=%.1f",
                    r[1]/300.0,r[2]/300.0,r[3]/300.0,r[4]/300.0,r[5]/300.0,r[6]/300.0);
                platform::RecordSessionEvent("render.scenery_reject",text);r={};
                auto& m=hp2::ecstasySceneryModelStateReasons;
                std::snprintf(text,sizeof(text),"per_render no_solid=%.1f no_geometry=%.1f replacement=%.1f rigid_anim=%.1f vertex_anim=%.1f flag1000=%.1f dashboard=%.1f no_zwrite=%.1f rigid_batched=%.1f",
                    m[0]/300.0,m[1]/300.0,m[2]/300.0,m[3]/300.0,m[4]/300.0,m[5]/300.0,m[6]/300.0,m[7]/300.0,hp2::ecstasyRigidSceneryBatched/300.0);
                hp2::ecstasyRigidSceneryBatched=0;
                platform::RecordSessionEvent("render.scenery_model_state",text);m={};
            }
            std::snprintf(text,sizeof(text),"collect_ms=%.3f roots_ms=%.3f traverse_ms=%.3f dedupe_ms=%.3f parallel_emit=%.2f candidates=%.2f tested=%.1f clip_pass=%.1f facing_pass=%.1f pixel_pass=%.1f nodes=%.1f node_walk_ms=%.3f leaf_ms=%.3f leaf_fast=%d leaf_checks=%llu leaf_mismatches=%llu",
                stages[0]/300,stages[1]/300,stages[2]/300,stages[3]/300,parallelViews/300,candidateViews/300,
                sceneryWalkCounters[0]/300.0,sceneryWalkCounters[1]/300.0,sceneryWalkCounters[2]/300.0,
                sceneryWalkCounters[3]/300.0,sceneryWalkCounters[4]/300.0,sceneryWalkPhaseMs[0]/300,sceneryWalkPhaseMs[1]/300,
                hp2::ecstasySceneryLeafFast,static_cast<unsigned long long>(hp2::ecstasySceneryLeafChecks[0]),
                static_cast<unsigned long long>(hp2::ecstasySceneryLeafChecks[1]));
            sceneryWalkCounters={};sceneryWalkPhaseMs={};
            platform::RecordSessionEvent("render.scenery_prepare",text);
            std::snprintf(text,sizeof(text),"two_lit=%llu replacement=%llu no_solid=%llu rigid=%llu vertex=%llu",
                (unsigned long long)sceneryEmitBail[0],(unsigned long long)sceneryEmitBail[1],(unsigned long long)sceneryEmitBail[2],
                (unsigned long long)sceneryEmitBail[3],(unsigned long long)sceneryEmitBail[4]);
            platform::RecordSessionEvent("render.scenery_emit_bail",text);sceneryEmitBail={};
            {
                std::size_t length=0;text[0]=0;
                for(std::size_t id=0;id<perTarget.size();++id) {
                    const auto& t=perTarget[id];
                    if(!t[0])continue;
                    length+=std::snprintf(text+length,sizeof(text)-length," t%u:n=%.0f,ms=%.3f,draws=%.1f,batched=%.1f",
                        static_cast<unsigned>(id),t[0],t[1]/t[0],t[2]/t[0],t[3]/t[0]);
                    if(length>=sizeof(text))break;
                }
                perTarget={};
                platform::RecordSessionEvent("render.scenery_targets",text);
            }
            if(emitCounts[2]>0) {
                const double n=emitCounts[2];
                std::snprintf(text,sizeof(text),"views=%.0f plan_ms=%.3f instances_ms=%.3f build_ms=%.3f merge_ms=%.3f commands=%.1f run_strips=%.1f",
                    n,emitPhases[0]/n,emitPhases[1]/n,emitPhases[2]/n,emitPhases[3]/n,emitCounts[0]/n,emitCounts[1]/n);
                platform::RecordSessionEvent("render.scenery_emit",text);
                emitPhases={};emitCounts={};
            }
            stages={};parallelViews=candidateViews=0;
            split={};counts={};renders=0;
        }
    }
    if(journalSample) {
        char detail[1536]{};
        const auto written=std::snprintf(detail,sizeof(detail),
            "view=%d world_frame=%d eye=(%.3f,%.3f,%.3f) forward=(%.4f,%.4f,%.4f) "
            "fov=%.3f source_focal=%.3f output_focal=%.3f pvs_zone=%d pvs_fallback=%d "
            "loaded_sections=%" HP2_ZU " selected_sections=%" HP2_ZU " candidate_instances=%" HP2_ZU " tree_nodes=%" HP2_ZU " "
            "visible_instances=%" HP2_ZU " lod=(%" HP2_ZU ",%" HP2_ZU ",%" HP2_ZU ") commands=%" HP2_ZU " sections=",
            view.id,worldFrames,static_cast<double>(camera.eye[0]),static_cast<double>(camera.eye[1]),
            static_cast<double>(camera.eye[2]),static_cast<double>(camera.forward[0]),
            static_cast<double>(camera.forward[1]),static_cast<double>(camera.forward[2]),
            static_cast<double>(view.fieldOfViewDegrees),static_cast<double>(view.sourcePixelScale),
            static_cast<double>(view.pixelScale),
            selectedZone?static_cast<std::int32_t>(selectedZone->authoredParameters[0]):-1,
            selectedZone?0:1,native_.loadedSectionCount,S.sectionScratch_.size(),journalInstances,journalNodes,
            draws.size(),journalLods[0],journalLods[1],journalLods[2],frame.Commands().size()-commandBegin);
        auto used=written>0 ? std::min(static_cast<std::size_t>(written),sizeof(detail)-1):0;
        for(const auto number:S.sectionScratch_) {
            const auto count=std::snprintf(detail+used,sizeof(detail)-used,"%d,",static_cast<int>(number));
            if(count<0 || static_cast<std::size_t>(count)>=sizeof(detail)-used)break;
            used+=static_cast<std::size_t>(count);
        }
        platform::RecordSessionEvent("renderer.visibility",detail);
    }
}

// PAL14F848/14F898 allocate and release one real eModel. The original
// visible-zone polygons remain in SceneryResources, not in this owner.
VisibleZoneResources::VisibleZoneResources(EditorMarkerResources& models)
{
    editorMarkerModelInitialize(&boundary_,&models,hashString("MARKER_BOUNDARY"));
}
VisibleZoneResources::~VisibleZoneResources() {editorMarkerModelDispose(&boundary_);}
}
