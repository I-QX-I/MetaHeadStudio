#include "framework_state.h"
#include "collar_partitions.h"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <stdexcept>

using namespace metahead_fw;
using agy_m3::Vec3;
using Ring=std::array<Vec3,26>;

static std::vector<std::uint8_t> read(const fs::path& file) {
    std::ifstream input(file,std::ios::binary);
    if (!input) throw std::runtime_error("input missing");
    return {std::istreambuf_iterator<char>(input),{}};
}
static void check(bool ok,const char* why) {if (!ok) throw std::runtime_error(why);}

static void printMetrics(const char* name,const HeadAnatomyMetrics& m) {
    std::cout<<name<<' '<<m.headWidth<<' '<<m.headHeight<<' '<<m.neckLength<<' '<<m.midNeckWidth<<' '<<m.collarRadius<<' '<<m.collarZ<<'\n';
}

// Exercise the live body path using an actual weight-interpolated torso in head bind space.
static void readBodyCollar(const fs::path& path, const agy_m3::CanonicalGeometryPack& pack,
                           Ring& target, Ring& inward) {
    std::ifstream body(path, std::ios::binary);
    std::uint32_t vertices=0, triangles=0;
    body.read(reinterpret_cast<char*>(&vertices),4);
    body.read(reinterpret_cast<char*>(&triangles),4);
    check(body && vertices>=26 && vertices<=65535 && triangles>=26 && triangles<=300000,
          "Invalid torso fixture");
    std::vector<Vec3> points(vertices);
    std::vector<std::uint16_t> indices(3*triangles);
    body.read(reinterpret_cast<char*>(points.data()),sizeof(Vec3)*vertices);
    body.read(reinterpret_cast<char*>(indices.data()),sizeof(std::uint16_t)*indices.size());
    agy_m3::CachedCollarTopology seam;
    check(body && agy_m3::ExtractCollarTopology(points.data(),vertices,indices.data(),triangles,seam),
          "No torso collar in fixture");
    std::vector<Vec3> rim, directions;
    for (std::size_t i=0; i<seam.cycleVertices.size(); ++i) {
        const auto point=points[seam.cycleVertices[i]];
        const auto& neighbors=seam.interiorNeighbors[i];
        Vec3 mean{};
        for (auto n:neighbors) mean+=points[n];
        rim.push_back(point);
        directions.push_back(neighbors.empty()?Vec3{}:mean*(1.f/static_cast<float>(neighbors.size()))-point);
    }
    check(IsAnatomicalCollarRingValid(rim,pack.collarHeadRest),"Non-anatomical torso rim");
    bool direct=false;
    agy_m3::MatchOrResampleCollar26(rim,directions,pack.collarHeadRest,pack.collarAngles,target,inward,direct);
    std::cout<<"body_ring "<<rim.size()<<' '<<direct<<'\n';
}

using PartPositions = std::vector<std::vector<Vec3>>;

static float largestVertexChange(const PartPositions& before, const PartPositions& after) {
    check(before.size() == after.size(), "Part count changed during sculpt");
    float largest = 0.f;
    for (std::size_t p = 0; p < before.size(); ++p) {
        check(before[p].size() == after[p].size(), "Vertex count changed during sculpt");
        for (std::size_t v = 0; v < before[p].size(); ++v) {
            const float delta = agy_m3::Length(after[p][v] - before[p][v]);
            check(std::isfinite(delta), "Non-finite deformed vertex");
            largest = std::max(largest, delta);
        }
    }
    return largest;
}

static void checkHeadSliders(const agy_m3::CanonicalGeometryPack& pack, const std::string& id) {
    static constexpr const char* names[] = {
#define MH_SCULPT_CHANNEL(name) #name,
#include "../include/MetaHeadStudio/SculptChannels.inc"
#undef MH_SCULPT_CHANNEL
    };
    ActorCustomizationState state{};
    state.packId = id;
    state.metaHeadEnabled = true;
    static_assert(std::size(names) == std::tuple_size_v<decltype(state.sculptWeights)>);
    const auto evaluate = [&](const ActorCustomizationState& current) {
        PartPositions vertices;
        agy_m3::EvaluateMultiPartGeometry(pack, &pack.collarHeadRest, &pack.bodyInwardRest,
                                          current.sculptWeights, vertices);
        return vertices;
    };
    const auto reload = [&](const ActorCustomizationState& current) {
        std::unordered_map<std::uint32_t, ActorCustomizationState> records{{0x14, current}}, restored;
        const auto blob = SerializeActorMapToCosaveBlob(records);
        check(DeserializeActorMapFromCosaveBlob(blob.data(), blob.size(), restored,
              [](std::uint32_t key, std::uint32_t& resolved){ resolved = key; return true; }),
              "Actor save could not be restored");
        check(restored.at(0x14).packId == id, "Restored a different head");
        return restored.at(0x14);
    };
    const auto neutral = evaluate(state);
    for (std::size_t i = 0; i < state.sculptWeights.size(); ++i) {
        PartPositions first;
        for (const float weight : {-.5f, .5f}) {
            state.sculptWeights[i] = weight;
            const auto changed = evaluate(state);
            const auto peak = largestVertexChange(neutral, changed);
            check(peak > 1e-5f, "Slider produced no geometry response");
            check(largestVertexChange(changed, evaluate(reload(state))) == 0.f,
                  "Slider geometry differs after reloading");
            if (weight < 0.f) first = changed;
            else check(largestVertexChange(first, changed) > 1e-5f, "Slider endpoints produce identical geometry");
            std::cout << names[i] << '\t' << weight << '\t' << peak << '\n';
        }
        state.sculptWeights[i] = 0.f;
        check(largestVertexChange(neutral, evaluate(reload(state))) == 0.f,
              "Reset did not reproduce the original head");
    }
}

static void checkPackedTorsoStream(const fs::path& meshFile,const fs::path& skinFile) {
    std::ifstream mesh(meshFile,std::ios::binary);
    std::uint32_t vertices{},faces{};
    mesh.read(reinterpret_cast<char*>(&vertices),4).read(reinterpret_cast<char*>(&faces),4);
    check(vertices>=26 && vertices<=65535 && faces>=12 && faces<=300000,"Invalid torso fixture");
    std::vector<Vec3> points(vertices);
    std::vector<std::uint16_t> indices(faces*3);
    mesh.read(reinterpret_cast<char*>(points.data()),vertices*sizeof(Vec3));
    mesh.read(reinterpret_cast<char*>(indices.data()),indices.size()*2);
    agy_m3::CachedCollarTopology rim;
    check(mesh && agy_m3::ExtractCollarTopology(points.data(),vertices,indices.data(),faces,rim),"Missing torso boundary");
    const auto skin=read(skinFile);
    check(skin.size()>vertices*12 && skin.size()<=vertices*12+256,"Invalid packed torso fixture");
    const auto count=skin.size()-vertices*12;
    std::vector<CollarBoneRole> roles;
    for (std::size_t i=0;i<count;++i) {
        check(skin[i]<=2,"Invalid bone role");
        roles.push_back(static_cast<CollarBoneRole>(skin[i]));
    }
    const auto weights=ReadPackedCollarWeights(rim.cycleVertices,roles,
        [&](std::uint16_t v){return skin.data()+count+12u*v;}, HalfBitsToFloat16);
    std::cout<<"torso_stream "<<rim.cycleVertices.size()<<' '<<weights.torso<<' '<<weights.head<<' '<<weights.supportsTorso()<<'\n';
}

int wmain(int argc,wchar_t** argv) {
    try {
        if (argc==4 && std::wstring_view(argv[1])==L"--torso-stream") {
            checkPackedTorsoStream(argv[2],argv[3]);return 0;
        }
        check(argc>=3 && argc<=7,"specify basis, original geometry, optional output directory, torso fixture and --scene-parts or logged measurements with --benchmark or --sections");
        const bool sceneParts=argc==6 && std::wstring_view(argv[5])==L"--scene-parts";
        const bool benchmark=argc==7 && std::wstring_view(argv[6])==L"--benchmark";
        const bool sections=argc==7 && std::wstring_view(argv[6])==L"--sections";
        check(argc!=7 || benchmark || sections,"Unknown probe option");
        const fs::path directory=argv[1];
        const auto neck=read(directory/"NeckBasis_G.bin"), sculpt=read(directory/"SculptBasis.bin");
        agy_m3::CanonicalGeometryPack pack;
        std::string error;
        check(pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error),"Package load failed");
        HeadAnatomyMetrics reference;
        const auto data=directory.parent_path().parent_path().parent_path().parent_path();
        const auto tri=data/"meshes"/"MetaHeadPacks"/directory.filename()/(pack.parts.front().name+".tri");
        const auto indicesOnNeck=fs::is_regular_file(tri) ? NeckSectionTriangles(read(tri),pack)
                                                           : std::vector<std::uint16_t>{};
        pack.lowerNeck.build(pack.parts.front().restPos,pack.renderVertexClass,indicesOnNeck,pack.scalpToHeadRender);
        check(DerivePackHeadMetrics(pack,reference,indicesOnNeck),"Candidate neck measurements unavailable");
        if (argc == 3 && std::wstring_view(argv[2]) == L"--slider-readback") {
            checkHeadSliders(pack, directory.filename().string());
            return 0;
        }
        std::ifstream input(fs::path(argv[2]),std::ios::binary);
        std::uint32_t nPoints=0,nTri=0;
        input.read(reinterpret_cast<char*>(&nPoints),4);
        input.read(reinterpret_cast<char*>(&nTri),4);
        check(input && nPoints>=120 && nPoints<65536 && nTri>=20 && nTri<300000,"Invalid face fixture header");
        std::vector<Vec3> original(nPoints);
        std::vector<std::uint16_t> indices(3*nTri);
        input.read(reinterpret_cast<char*>(original.data()),12*nPoints);
        input.read(reinterpret_cast<char*>(indices.data()),6*nTri);
        check(bool(input),"Original geometry truncated");
        agy_m3::CachedCollarTopology seam;
        check(ExtractOriginalHeadCollar(original,indices,seam),"Original collar unavailable");
        HeadAnatomyMetrics before;
        check(ComputeBindSpaceHeadMetrics(original.data(),original.size(),&seam,before,nullptr,nullptr,indices),"Original landmarks unavailable");
        check(before.measuredCollar && before.neckLength>0.f,"No reliable original length");
        float actorWeight=.5f;
        std::array<float,3> loggedWeights{};
        bool useLoggedWeights=false;
        if (argc>=6 && !sceneParts) {
            std::ifstream capture{fs::path(argv[5])};
            check(bool(capture>>before.headWidth>>before.headHeight>>before.neckLength>>before.midNeckWidth
                               >>before.collarRadius>>before.collarZ>>actorWeight),"Invalid logged character measurements");
            capture>>std::ws;
            if (!capture.eof()) {
                check(bool(capture>>loggedWeights[0]>>loggedWeights[1]>>loggedWeights[2]),"Invalid captured applied weights");
                useLoggedWeights=true;
            }
            check(actorWeight>=0.f && actorWeight<=1.f,"Invalid character weight");
        }
        std::cout<<std::setprecision(10);
        printMetrics("original",before);
        printMetrics("pack",reference);
        std::vector<Vec3> sourceCollar,unused(seam.cycleVertices.size(),Vec3{0,0,-1});
        for(auto i:seam.cycleVertices) sourceCollar.push_back(original[i]);
        Ring target{},ignored{};
        bool direct=false;
        agy_m3::MatchOrResampleCollar26(sourceCollar,unused,pack.collarHeadRest,pack.collarAngles,target,ignored,direct);
        auto inward=pack.bodyInwardRest;
        if (argc>=5) readBodyCollar(argv[4],pack,target,inward);
        // Retriangulating a locally planar torso can shift its neighbour
        // centroids along the boundary. The cross-rim slope is unchanged.
        Ring diagonal=inward, rimDelta{};
        for (std::size_t j=0;j<diagonal.size();++j) {
            const Vec3 chord=target[(j+1)%26]-target[(j+25)%26];
            diagonal[j]+=chord*((j%2 ? .35f : -.35f));
        }
        std::array<Vec3,agy_m3::kMaxNeckFree> baseFit{}, diagonalFit{};
        agy_m3::SolveNeckFreeDisplacements(pack,target,inward,rimDelta,baseFit);
        agy_m3::SolveNeckFreeDisplacements(pack,target,diagonal,rimDelta,diagonalFit);
        float diagonalDrift=0;
        for (std::size_t j=0;j<pack.numFree;++j)
            diagonalDrift=std::max(diagonalDrift,agy_m3::Length(diagonalFit[j]-baseFit[j]));
        check(diagonalDrift<1e-4f,"Re-triangulation alone twisted the fitted neck");
        std::cout<<"collar_diagonal_drift "<<diagonalDrift<<'\n';
        agy_m3::CachedCollarTopology canonical;
        std::array<bool,26> used{};
        for (std::size_t i=0;i<pack.renderVertexClass.size();++i) {
            int j=pack.renderVertexClass[i]-1000;
            if(j>=0 && j<26 && !used[j]) {
                canonical.cycleVertices.push_back(static_cast<std::uint16_t>(i));
                used[j]=true;
            }
        }
        canonical.valid=canonical.cycleVertices.size()==26;
        check(canonical.valid,"Candidate collar unavailable");
        float h,l,g;
        ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&target,actorWeight,0.f,0.f,true,h,l,g,&reference,&before,&pack,&inward);
        if (benchmark) {
            std::vector<double> times;
            const auto measure=[&](bool exact) {
                times.clear();
                double checksum=0;
                for (unsigned i=0;i<400;++i) {
                    auto rim=target;
                    for (auto& p:rim) p.z+=static_cast<float>(i%10)*.002f;
                    float bh,bl,bg;
                    const auto start=std::chrono::steady_clock::now();
                    ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&rim,actorWeight,0,0,true,
                        bh,bl,bg,&reference,&before,exact ? &pack : nullptr,&inward);
                    const auto duration=std::chrono::steady_clock::now()-start;
                    checksum+=bh+bl+bg;
                    times.push_back(std::chrono::duration<double,std::micro>(duration).count());
                }
                std::sort(times.begin(),times.end());
                std::cout<<(exact?"section_wall_us ":"linear_wall_us ")<<times[200]<<' '<<times[380]<<' '<<checksum<<'\n';
            };
            measure(false);measure(true);
        }
        if (useLoggedWeights) {h=loggedWeights[0]; l=loggedWeights[1]; g=loggedWeights[2];}
        std::array<float,24> weights{};
        for (bool enable:{false,true}) {
            if(enable) ApplyAutoProportionBiases(weights,h,l,g);
            std::vector<std::vector<Vec3>> parts;
            EvaluateMultiPartGeometry(pack,&target,&inward,weights,parts);
            HeadAnatomyMetrics m;
            check(ComputeBindSpaceHeadMetrics(parts[0].data(),parts[0].size(),&canonical,m),"Output measurements unavailable");
            printMetrics(enable?"fitted":"seamOnly",m);
            if (sections) {
                const auto output=fs::path(argv[3]);
                std::ofstream file(output/(enable?"auto.f32":"seam-only.f32"),std::ios::binary);
                file.write(reinterpret_cast<const char*>(parts[0].data()),parts[0].size()*sizeof(Vec3));
                check(bool(file),"Could not write fit stage");
                if (enable) {
                    agy_m3::NeckMusclePsdPack psd;
                    const auto bytes=read(directory/"NeckMusclePSD.bin");
                    check(psd.LoadForGeometry(bytes.data(),bytes.size(),pack,error),"Could not load muscle geometry");
                    for (int c=0;c<6;++c) {
                        std::ofstream deltas(output/("channel-"+std::to_string(c)+".f32"),std::ios::binary);
                        const auto& ch=psd.channelDeltas[c];
                        deltas.write(reinterpret_cast<const char*>(ch.data()),ch.size()*sizeof(Vec3));
                        check(bool(deltas),"Could not write muscle channel");
                    }
                }
            }
            if (!indicesOnNeck.empty()) {
                check(ComputeBindSpaceHeadMetrics(parts[0].data(),parts[0].size(),&canonical,m,nullptr,nullptr,indicesOnNeck),
                      "Exact fitted section unavailable");
                printMetrics(enable?"fitted_exact":"seamOnly_exact",m);
            }
        }
        std::cout<<"weights "<<h<<' '<<l<<' '<<g<<"\nseams "<<sourceCollar.size()<<' '<<direct<<'\n';
        if (argc>=4) {
            const fs::path output=argv[3];
            using Records=std::unordered_map<std::uint32_t,ActorCustomizationState>;
            ActorCustomizationState actor;
            actor.packId=directory.filename().string();
            actor.metaHeadEnabled=true;
            actor.hasCapturedOrigHeadMetrics=true;
            actor.origHeadMetrics=before;
            const auto reload=[](const ActorCustomizationState& state) {
                auto data=SerializeActorMapToCosaveBlob(Records{{100,state}});
                Records loaded;
                check(DeserializeActorMapFromCosaveBlob(data.data(),data.size(),loaded,
                    [](auto form,auto& mapped){mapped=form;return true;}),"could not load actual NPC reference fit");
                return loaded.at(100);
            };
            const auto write=[&](const char* name,const ActorCustomizationState& state,const Ring& rim,bool dressed) {
                float head=0,length=0,girth=0;
                ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&rim,actorWeight,0,0,true,
                    head,length,girth,&reference,&state.origHeadMetrics,&pack,&inward);
                if (useLoggedWeights) {head=loggedWeights[0];length=loggedWeights[1];girth=loggedWeights[2];}
                auto local=state.sculptWeights;
                ApplyAutoProportionBiases(local,head,length,girth);
                std::vector<std::vector<Vec3>> shapes;
                EvaluateMultiPartGeometry(pack,&rim,&inward,local,shapes,state.neckInclinationDeg);
                if (state.neckInclinationDeg != 0.f) {
                    PartPositions neutral;
                    EvaluateMultiPartGeometry(pack,&rim,&inward,local,neutral);
                    const auto skull=std::find(pack.renderVertexClass.begin(),pack.renderVertexClass.end(),-1);
                    check(skull!=pack.renderVertexClass.end(),"Missing rigid cranial surface");
                    const auto cranial=static_cast<std::size_t>(skull-pack.renderVertexClass.begin());
                    const Vec3 rigid=shapes[0][cranial]-neutral[0][cranial];
                    for (std::size_t part=1;part<shapes.size();++part)
                        for (std::size_t i=0;i<shapes[part].size();++i) {
                            Vec3 wanted=rigid;
                            if (part==8 && i<pack.scalpToHeadRender.size()) {
                                const auto linked=pack.scalpToHeadRender[i];
                                wanted=shapes[0][linked]-neutral[0][linked];
                            }
                            check(agy_m3::Length(shapes[part][i]-neutral[part][i]-wanted)<2e-6f,
                                  "Attachment separated during neck inclination");
                        }
                }
                if (dressed) ApplyClothedSubCollarClearanceTuck(shapes[0],rim,state.collarAntiClipTuck,pack.renderVertexClass);
                std::ofstream file(output/(std::string(name)+".f32"),std::ios::binary);
                file.write(reinterpret_cast<const char*>(shapes[0].data()),shapes[0].size()*sizeof(Vec3));
                check(bool(file),"could not write measured fit");
                if (sceneParts && std::string_view(name)=="fitted") {
                    std::ofstream parts(output/"scene-parts.bin",std::ios::binary);
                    auto count=[&](std::uint32_t value){parts.write(reinterpret_cast<const char*>(&value),sizeof(value));};
                    count(static_cast<std::uint32_t>(shapes.size()));
                    for (std::size_t part=0;part<shapes.size();++part) {
                        const auto& id=pack.parts[part].name;
                        count(static_cast<std::uint32_t>(id.size()));parts.write(id.data(),id.size());
                        count(static_cast<std::uint32_t>(shapes[part].size()));
                        parts.write(reinterpret_cast<const char*>(shapes[part].data()),shapes[part].size()*sizeof(Vec3));
                    }
                    check(bool(parts),"could not export fitted scene parts");
                }
            };
            write("fitted",actor,target,false);
            write("reloaded",reload(actor),target,false);
            write("clothed",actor,target,true);
            for (float angle : {-10.f,10.f}) {
                actor.neckInclinationDeg=angle;
                const bool forward=angle>0;
                write(forward?"forward":"backward",actor,target,true);
                write(forward?"forward-load":"backward-load",reload(actor),target,true);
            }
            actor.neckInclinationDeg=0.f;
            write("upright",actor,target,true);
            auto different=target;
            for(auto& p:different) {p.x*=1.035f;p.y*=1.035f;}
            write("outfit",actor,different,true);
            actor.sculptWeights[1]=.45f;
            write("manual",actor,target,false);
            write("manual-load",reload(actor),target,false);
        }
    } catch(const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
