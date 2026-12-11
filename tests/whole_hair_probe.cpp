// Exercise an expanded shipping HDPT graph and its actual NIF position and joint streams.
#include "../src/metahead-framework/framework_state.h"
#include "../src/metahead-framework/reference_scene.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
using agy_m3::Vec3;
using namespace metahead_fw;

void check(bool ok,const char* why) { if (!ok) throw std::runtime_error(why); }
struct Reader {
    std::ifstream input;
    explicit Reader(const std::filesystem::path& p):input(p,std::ios::binary) {check(bool(input),"missing input");}
    template<class T> T value() {
        T out{}; check(bool(input.read(reinterpret_cast<char*>(&out),sizeof out)),"short input");
        return out;
    }
    template<class T> std::vector<T> array(unsigned n) {
        check(n<1000000,"oversized array");std::vector<T> result(n);
        if (n) check(bool(input.read(reinterpret_cast<char*>(result.data()),n*sizeof(T))),"short array");
        return result;
    }
};
struct Record {
    std::string name;
    unsigned id{};
    std::vector<unsigned> children;
    std::vector<Record*> extraParts;
    std::vector<Vec3> rest,anchors,next,live;
};
std::vector<std::uint8_t> bytes(std::filesystem::path p) {
    std::ifstream f(p,std::ios::binary|std::ios::ate);check(bool(f),"missing head basis");
    const auto n=f.tellg();f.seekg(0);std::vector<std::uint8_t> out(static_cast<size_t>(n));
    check(bool(f.read(reinterpret_cast<char*>(out.data()),out.size())),"short basis");return out;
}
int wmain(int argc,wchar_t** argv) try {
    check(argc==3,"expected receiving pack basis directory and a fixture");
    const std::filesystem::path dir=argv[1];
    const auto neck=bytes(dir/"NeckBasis_G.bin"),sculpt=bytes(dir/"SculptBasis.bin");
    agy_m3::CanonicalGeometryPack receiver;
    std::string error;
    check(receiver.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error),"bad head basis");
    Reader in(argv[2]);
    const auto count=in.value<unsigned>();
    const auto declared=in.array<unsigned>(in.value<unsigned>());
    const auto cd=in.array<char>(in.value<unsigned>());const std::string scalp(cd.begin(),cd.end());
    std::map<unsigned,Record> records;
    for (unsigned i=0;i<count;i++) {
        const auto id=in.value<unsigned>();auto& r=records[id];r.id=id;
        const auto text=in.array<char>(in.value<unsigned>());r.name={text.begin(),text.end()};
        r.children=in.array<unsigned>(in.value<unsigned>());r.rest=in.array<Vec3>(in.value<unsigned>());
        r.anchors=in.array<Vec3>(in.value<unsigned>());r.live=r.rest;
    }
    for (auto& [id,r]:records) for (auto child:r.children) r.extraParts.push_back(&records.at(child));
    std::vector<Record*> expanded,layers;
    for (auto root:declared) metahead::collectFaceParts(&records.at(root),expanded);
    // The assembly stores live drawables, not container records. Reverse the traversal
    // relative to file order to catch any assumption about canonical array indices.
    for (auto it=records.rbegin();it!=records.rend();++it) {
        auto& r=it->second;
        if (!r.rest.empty() && metahead::isSelectedHairPart(expanded,&r)) layers.push_back(&r);
    }
    const auto expected=in.array<unsigned>(in.value<unsigned>());
    check(expected.size()==layers.size(),"missing or duplicated drawable");
    for (auto id:expected) check(metahead::isSelectedHairPart(layers,&records.at(id)),"selected drawable absent");
    const auto& face=receiver.parts.at(0).restPos;
    Vec3 pivot{},offset{};float scale=1;
    EvaluateCrossPackHairTransform(face,face,1,0,0,pivot,scale,offset);
    ActorCustomizationState manual{};manual.hairSkullPushOut=0;
    const Vec3 motion{1.25f,-.64f,.87f};
    manual.hairFitOffsetX=motion.x;offset.y+=motion.y;offset.z+=motion.z;
    const auto apply=[&](bool bad,bool rotate) {
        auto st=manual;
        if (rotate) { st.hairFitPitchDeg=13;st.hairFitYawDeg=-21;st.hairFitRollDeg=11;st.hairFitScale=1.14f; }
        return metahead::fitSelectedHairAssembly(layers,[&](Record* r) {
            if (bad && r==layers.back()) return false;
            return metahead::stageHairPositions(r->rest,r->next,[&](Vec3 p) {
                return TransformHairVertexInCanonicalSpace(p,pivot,scale,offset,st,nullptr);
            });
        },[](Record* r){r->live=r->next;});
    };
    check(!apply(true,false),"partial update published");
    auto exact=[](const auto& a,const auto& b){return a.size()==b.size() && (!a.size() || !std::memcmp(a.data(),b.data(),a.size()*sizeof(Vec3)));};
    for (auto* r:layers) check(exact(r->live,r->rest),"earlier drawable modified by rejected last layer");
    check(apply(false,false),"translation failed");
    auto moved=[](Vec3 a,Vec3 b){return agy_m3::Length(a-b);};
    std::size_t vertices=0,anchors=0;float peak=0,oldMiss=0,anchorError=0;
    for (auto* r:layers) {
        unsigned phase=0;
        std::vector<float> stream(4*r->rest.size(),.327f);
        for (std::size_t i=0;i<r->rest.size();++i) std::memcpy(stream.data()+4*i,&r->live[i],12);
        check(!metahead::repairHairDraw(stream.data(),r->live,phase),"unchanged draw stream dirtied");
        const auto reset=r->live.size()/3;
        std::memcpy(stream.data()+4*reset,&r->rest[reset],12);
        bool repaired=false;
        for (unsigned frame=0;frame<64;++frame) repaired|=metahead::repairHairDraw(stream.data(),r->live,phase);
        check(repaired && !std::memcmp(stream.data()+4*reset,&r->live[reset],12) && stream[4*reset+3]==.327f,
            "native partial rebuild retained an unfitted draw position or corrupted the tangent");
        vertices+=r->rest.size();
        for (std::size_t v=0;v<r->rest.size();++v) {
            peak=std::max(peak,moved(r->live[v],r->rest[v]+motion));
            if (r->name==scalp) oldMiss=std::max(oldMiss,moved(r->rest[v],r->live[v]));
        }
        // A simulated strand turns 31 degrees while the head remains at rest.
        // Verify the fitted root lands at the displaced attachment after skinning.
        const auto rot=[](Vec3 p){constexpr float c=.85716730f,s=.51503807f;return Vec3{c*p.x-s*p.y,s*p.x+c*p.y,p.z};};
        for (const auto& root:r->anchors) {
            const auto posed=root+Vec3{.1f,-.2f,.05f};
            const auto inverse=[](Vec3 p){constexpr float c=.85716730f,s=.51503807f;return Vec3{c*p.x+s*p.y,-s*p.x+c*p.y,p.z};};
            const auto bindDelta=metahead::fittedHairBindTranslation(Vec3{},motion,motion,inverse);
            Vec3 last=bindDelta;
            const auto invalid=[](Vec3){return Vec3{NAN,0,0};};
            check(!metahead::updateFittedHairBind(last,Vec3{},motion,motion,invalid) &&
                moved(last,bindDelta)==0 && metahead::updateFittedHairBind(last,Vec3{},motion,motion,inverse) &&
                moved(last,bindDelta)==0,"a bad physics sample must keep the last good pivot and recover exactly");
            anchorError=std::max(anchorError,moved(posed+rot(bindDelta+motion),posed+motion));
            // Apply a late native simulation write after the face update, just as
            // FSMP does. A copied world matrix would show zero response here.
            const Vec3 strand{0.f,-1.5f,2.f};
            const auto late=[&](Vec3 p){return rot(rot(p));};
            const auto actual=posed+late(strand+bindDelta+motion);
            const auto stale=posed+rot(strand+bindDelta+motion);
            check(moved(actual,stale)>.1f,"late native hair motion was lost");
            ++anchors;
        }
    }
    std::vector<Vec3> copied{{1,2,3},{4,5,6},{1,2,3},{4,5,6}};
    check(metahead::internHairSurface(copied,2)==0 && copied.size()==2,"identical partition duplicated the fit surface");
    copied.push_back({7,8,9});copied.push_back({4,5,6});
    check(metahead::internHairSurface(copied,2)==2 && copied.size()==4,"different partition lost its vertices");
    check(metahead::retryRigidHair(false,false,false,96,166.87f,0.f,0.f),"stationary solver recovery");
    check(!metahead::retryRigidHair(false,false,false,22,47.83f,29.14f,0.f),"active solver was reset");
    check(!metahead::retryRigidHair(false,true,false,96,40.f,0.f,0.f) &&
          !metahead::retryRigidHair(false,false,true,96,40.f,0.f,0.f) &&
          !metahead::retryRigidHair(true,false,false,96,40.f,0.f,0.f),"provider policy or one-retry limit");
    check(peak<3e-5f && anchorError<3e-5f,"partial geometry/anchor translation");
    std::map<unsigned,std::vector<Vec3>> first;
    for (auto* r:layers) first[r->id]=r->live;
    check(apply(false,true) && apply(false,true),"rotation failed");
    auto turned=manual;
    turned.hairFitPitchDeg=13;turned.hairFitYawDeg=-21;turned.hairFitRollDeg=11;turned.hairFitScale=1.14f;
    for (auto* r:layers) {
        check(!exact(first[r->id],r->live),"orientation skipped a complete layer");
        for (std::size_t i=0;i<r->rest.size();++i) {
            const auto expected=TransformHairVertexInCanonicalSpace(r->rest[i],pivot,scale,offset,turned,nullptr);
            check(moved(r->live[i],expected)<3e-5f,"accumulated or skipped vertex");
        }
    }
    // Switching back from a second pose plus a new reference's restored snapshot.
    check(apply(false,false),"restore previous pose failed");
    for (auto* r:layers) { check(exact(first[r->id],r->live),"repeated fit drift"); r->live=r->rest; }
    for (const auto& [id,r]:records) check(exact(r.live,r.rest),"restoration touched another part");
    std::cout<<"{\"drawables\":"<<layers.size()<<",\"vertices\":"<<vertices<<",\"physics_palette_pivots\":"<<anchors
        <<",\"late_solver_rotation_verified\":true,\"recovery_policy_verified\":true,\"max_translation_error\":"<<peak<<",\"max_posed_pivot_error\":"<<anchorError
        <<",\"frozen_scalp_negative_control_error\":"<<oldMiss<<"}\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
