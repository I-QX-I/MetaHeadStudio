#include "../src/metahead-framework/canonical_hair_surface.h"
#include "../src/metahead-framework/hair_rest_cache.h"
#include "../src/metahead-framework/neck_width_landmarks.h"
#include <chrono>
#include <fstream>
#include <iostream>

using V=agy_m3::Vec3;
using Clock=std::chrono::steady_clock;
struct Pack {
    std::vector<V> points;
    std::vector<std::int16_t> classes;
    std::vector<std::uint16_t> scalp,all,neck;
    std::vector<std::uint8_t> tri;
    std::vector<metahead_fw::HairFaceAnchor> anchors;
    std::shared_ptr<const metahead_fw::HairClearanceProfile> profile;
    explicit Pack(const char* file) {
        std::ifstream input(file,std::ios::binary);
        std::uint32_t dims[3]{};
        input.read(reinterpret_cast<char*>(dims),sizeof(dims));
        if(!input || !dims[0] || dims[0]>65535 || dims[1]>65535 || dims[2]>32000000) throw std::runtime_error("invalid face fixture");
        points.resize(dims[0]);classes.resize(dims[0]);scalp.resize(dims[1]);tri.resize(dims[2]);
        auto read=[&](auto& v){input.read(reinterpret_cast<char*>(v.data()),v.size()*sizeof(v[0]));};
        read(points);read(classes);read(scalp);read(tri);
        if (!input) throw std::runtime_error("incomplete fixture");
    }
    float build() {
        auto start=Clock::now();
        anchors=metahead_fw::ReadHairFaceAnchors(tri,classes);
        neck=metahead_fw::NeckSectionTriangles(tri,points,classes,&all);
        profile=metahead_fw::HairClearanceProfile::Build(points,classes,neck,all);
        if (!profile) throw std::runtime_error("missing surface");
        return std::chrono::duration<float,std::milli>(Clock::now()-start).count();
    }
};

static void measureStreams(const char* path,const std::shared_ptr<const metahead_fw::CanonicalHairSurface>& surface) {
    std::ifstream input(path,std::ios::binary);
    std::uint32_t n{};
    input.read(reinterpret_cast<char*>(&n),sizeof(n));
    if(!n || n>512) throw std::runtime_error("invalid groom fixture");
    std::vector<std::vector<V>> originals(n);
    std::size_t total=0;
    for(auto& stream:originals) {
        std::uint32_t size{};
        input.read(reinterpret_cast<char*>(&size),sizeof(size));
        if(!input || size>65535) throw std::runtime_error("invalid groom stream");
        stream.resize(size);
        input.read(reinterpret_cast<char*>(stream.data()),size*sizeof(V));
        if(!input) throw std::runtime_error("incomplete groom stream");
        total+=size;
    }
    metahead_fw::HairRestCache cache;
    std::vector<std::shared_ptr<const std::vector<V>>> actors[2];
    std::unordered_map<const void*,std::size_t> unique;
    double elapsed[2]{};
    for(int i=0;i<2;++i) {
        auto start=Clock::now();
        for(const auto& vertices:originals) actors[i].push_back(cache.acquire(surface,vertices));
        elapsed[i]=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    }
    if (actors[0]!=actors[1]) throw std::runtime_error("identical actors duplicated rest vertices");
    for (const auto& row:actors[0]) unique[row.get()]=row->size()*sizeof(V);
    std::size_t retained=0;
    for (const auto& row:unique) retained+=row.second;
    std::weak_ptr released=actors[0].front();
    actors[0].clear(); actors[1].clear();
    if (!released.expired()) throw std::runtime_error("last actor retained rest vertices");
    std::cout<<"{\"nif_streams\":"<<n<<",\"vertices\":"<<total<<",\"shared_position_bytes\":"<<retained
             <<",\"first_actor_ms\":"<<elapsed[0]<<",\"second_actor_sha_and_reuse_ms\":"<<elapsed[1]
             <<",\"released\":true}";
}

int main(int argc,char** argv) try {
    if (argc<3) return 1;
    Pack a(argv[1]),b(argv[2]);
    std::vector<float> times1,times2;
    for (int i=0;i<9;++i) {times1.push_back(a.build());times2.push_back(b.build());}
    auto p50=[](auto v){std::sort(v.begin(),v.end());return v[v.size()/2];};
    metahead_fw::HairSurfaceCache cache;
    int builds=0;
    auto make=[&](auto& s){++builds;
        if (!s.build(a.points,b.points,a.scalp,b.scalp,a.anchors,b.anchors)) throw std::runtime_error("invalid donor/target field");
        s.includeSkinProfiles(a.profile,b.profile);
    };
    auto start=Clock::now();
    auto first=cache.acquire("donor",make,true);
    float cold=std::chrono::duration<float,std::milli>(Clock::now()-start).count();
    auto ref=first.get();start=Clock::now();
    for (int i=0;i<100000;++i) if(cache.acquire("donor",make,true).get()!=ref) return 2;
    auto warm=std::chrono::duration<float,std::nano>(Clock::now()-start).count()/100000;
    std::weak_ptr hold=first;
    std::cout<<"{\"profile_bytes\":"<<sizeof(metahead_fw::HairClearanceProfile)
      <<",\"donor_vertices\":"<<a.points.size()<<",\"target_vertices\":"<<b.points.size()
      <<",\"donor_triangles\":"<<a.all.size()/3<<",\"target_triangles\":"<<b.all.size()/3
      <<",\"donor_first_ms\":"<<times1.front()<<",\"target_first_ms\":"<<times2.front()
      <<",\"donor_median9_ms\":"<<p50(times1)<<",\"target_median9_ms\":"<<p50(times2)
      <<",\"cold_pair_ms\":"<<cold<<",\"identical_100k_avg_ns\":"<<warm
      <<",\"builds\":"<<builds<<",\"grooms\":[";
    for (int i=3;i<argc;++i) {if(i!=3) std::cout<<','; measureStreams(argv[i],first);}
    first.reset();
    if(!hold.expired()||builds!=1)return 3;
    std::cout<<"],\"released\":true}\n";
} catch (const std::exception& ex) { std::cerr<<ex.what()<<"\n"; return 1; }
