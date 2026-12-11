// Exact per-frame NIF triangle tests after conservative spatial binning.
// Windows SDK's DirectXCollision intersects both coplanar and crossing triangles.
#include <DirectXCollision.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <omp.h>
using Point = DirectX::XMFLOAT3;
struct Triangle { uint32_t a, b, c; };
struct Bounds { Point lo, hi; };
struct Target { Point a, b, c; uint32_t lowMask, highMask; };
struct Hit { uint32_t frame, triangle, lowMask, highMask; };
static_assert(sizeof(Target)==44 && sizeof(Bounds)==24 && sizeof(Point)==12);
template<class T> std::vector<T> read(const std::filesystem::path& file) {
    auto bytes=std::filesystem::file_size(file);
    if(bytes % sizeof(T)) throw std::runtime_error("Misaligned geometry input");
    std::vector<T> v(bytes/sizeof(T)); std::ifstream in(file,std::ios::binary);
    if(bytes && !in.read(reinterpret_cast<char*>(v.data()),bytes)) throw std::runtime_error("Truncated geometry input");
    return v;
}
Bounds bounds(const Point& a,const Point& b,const Point& c) {
    return {{std::min({a.x,b.x,c.x}),std::min({a.y,b.y,c.y}),std::min({a.z,b.z,c.z})},
            {std::max({a.x,b.x,c.x}),std::max({a.y,b.y,c.y}),std::max({a.z,b.z,c.z})}};
}
bool overlap(const Bounds& a,const Bounds& b) {
    return a.lo.x<=b.hi.x && a.hi.x>=b.lo.x && a.lo.y<=b.hi.y && a.hi.y>=b.lo.y &&
           a.lo.z<=b.hi.z && a.hi.z>=b.lo.z;
}
template<class F> void cells(const Bounds& b,F fn) {
    auto at=[](float x){return static_cast<int>(std::floor(x*2.5f));};
    for(int x=at(b.lo.x);x<=at(b.hi.x);++x)
        for(int y=at(b.lo.y);y<=at(b.hi.y);++y)
            for(int z=at(b.lo.z);z<=at(b.hi.z);++z) {
                // The tested meshes span fewer than 2^20 cells per axis.
                uint64_t key=(static_cast<uint64_t>(x)&0xfffff)<<40 |
                             (static_cast<uint64_t>(y)&0xfffff)<<20 | (static_cast<uint64_t>(z)&0xfffff);
                fn(key);
            }
}
int wmain(int argc,wchar_t** argv) {
    try {
        if(argc!=2) return 2;
        const auto dir=std::filesystem::path(argv[1]);
        uint32_t frames{},vertices{};
        if(!(std::ifstream(dir/L"dimensions.txt")>>frames>>vertices)||!frames) throw std::runtime_error("No frame dimensions");
        const auto positions=read<Point>(dir/L"positions.bin");
        const auto mesh=read<Triangle>(dir/L"triangles.bin");
        const auto swept=read<Bounds>(dir/L"bounds.bin");
        const auto targets=read<Target>(dir/L"targets.bin");
        if(positions.size()!=static_cast<size_t>(vertices)*frames||mesh.size()!=swept.size()) throw std::runtime_error("Mismatched geometry sizes");
        std::unordered_map<uint64_t,std::vector<uint32_t>> grid;
        std::vector<Bounds> boxes; boxes.reserve(targets.size());
        for(uint32_t j=0;j<targets.size();++j) {
            const auto& t=targets[j]; boxes.push_back(bounds(t.a,t.b,t.c));
            cells(boxes.back(),[&](uint64_t key){grid[key].push_back(j);});
        }
        const auto& index=grid;
        std::ofstream output(dir/L"hits.bin",std::ios::binary);
        omp_set_num_threads(std::min(6,omp_get_max_threads()));
        #pragma omp parallel
        {
            std::vector<Hit> hits;
            std::vector<uint32_t> candidates, touched(targets.size(),std::numeric_limits<uint32_t>::max());
            #pragma omp for schedule(dynamic,32)
            for(int i=0;i<static_cast<int>(mesh.size());++i) {
                candidates.clear();
                cells(swept[i],[&](uint64_t key) {
                    auto found=index.find(key); if(found==index.end())return;
                    for(auto j:found->second) if(touched[j]!=static_cast<uint32_t>(i)) {
                        touched[j]=i; if(overlap(swept[i],boxes[j])) candidates.push_back(j);
                    }
                });
                if(candidates.empty()) continue;
                const auto tri=mesh[i];
                for(uint32_t frame=0;frame<frames;++frame) {
                    const Point* p=positions.data()+static_cast<size_t>(frame)*vertices;
                    const auto& a=p[tri.a];const auto& b=p[tri.b];const auto& c=p[tri.c];
                    const auto box=bounds(a,b,c); uint32_t low=0,high=0;
                    for(auto j:candidates) {
                        const auto& t=targets[j];
                        if((!(t.lowMask&~low)&&!(t.highMask&~high))||!overlap(box,boxes[j])) continue;
                        if(DirectX::TriangleTests::Intersects(XMLoadFloat3(&a),XMLoadFloat3(&b),XMLoadFloat3(&c),
                                                               XMLoadFloat3(&t.a),XMLoadFloat3(&t.b),XMLoadFloat3(&t.c))) {
                            low|=t.lowMask; high|=t.highMask;
                        }
                    }
                    if(low||high) hits.push_back({frame,static_cast<uint32_t>(i),low,high});
                }
            }
            #pragma omp critical
            output.write(reinterpret_cast<const char*>(hits.data()),hits.size()*sizeof(Hit));
        }
        if(!output) throw std::runtime_error("Cannot write intersections");
    } catch(const std::exception& err) {std::cerr<<err.what()<<'\n';return 1;}
    return 0;
}
