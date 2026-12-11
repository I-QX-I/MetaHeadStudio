// Evaluate the shipped fit on NIF vertices and inverse-bind pivots for the
// triangle-level collision tests. Input and output use packed float3.
#include "../src/metahead-framework/canonical_hair_surface.h"
#include "../src/metahead-framework/neck_width_landmarks.h"
#include <fstream>

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    std::ifstream in(argv[1],std::ios::binary);
    std::ofstream out(argv[2],std::ios::binary);
    std::uint32_t ns{}, nr{}, np{}, ne{}, nl{}, nm{}, ts{}, tr{}, revised{};
    in.read(reinterpret_cast<char*>(&ns), sizeof(ns));
    in.read(reinterpret_cast<char*>(&nr), sizeof(nr));
    in.read(reinterpret_cast<char*>(&np), sizeof(np));
    in.read(reinterpret_cast<char*>(&ne), sizeof(ne));
    in.read(reinterpret_cast<char*>(&nl), sizeof(nl));
    in.read(reinterpret_cast<char*>(&nm), sizeof(nm));
    in.read(reinterpret_cast<char*>(&ts), sizeof(ts));
    in.read(reinterpret_cast<char*>(&tr), sizeof(tr));
    in.read(reinterpret_cast<char*>(&revised), sizeof(revised));
    if (!in || ns == 0 || ns > 65536 || !nr || nr > 65536 || nm > 65536 || np > 1u<<24 ||
        ne > 1u<<22 || nl > 1u<<22 || ts>32000000 || tr>32000000) return 2;
    using agy_m3::Vec3;
    static_assert(sizeof(Vec3) == 12);
    std::vector<Vec3> owner(ns), receiver(nr), points(np), eyes(ne), lashes(nl);
    std::vector<std::uint16_t> ownerScalp(nm), receiverScalp(nm);
    const auto read = [&](auto& v) { if (!v.empty()) in.read(reinterpret_cast<char*>(v.data()), v.size()*sizeof(v[0])); };
    read(owner); read(receiver); read(points); read(eyes); read(lashes);
    metahead_fw::CanonicalHairSurface surface;
    read(ownerScalp); read(receiverScalp);
    const auto models=[&](const std::vector<Vec3>& positions,unsigned bytes) {
        std::vector<std::int16_t> classes(bytes ? positions.size() : 0);
        std::vector<std::uint8_t> tri(bytes);
        read(classes); read(tri);
        std::vector<std::uint16_t> faceTriangles;
        auto triangles=metahead_fw::NeckSectionTriangles(tri,positions,classes,&faceTriangles);
        return std::pair(metahead_fw::ReadHairFaceAnchors(tri,classes),
                         metahead_fw::HairClearanceProfile::Build(positions,classes,triangles,faceTriangles));
    };
    const auto source=models(owner,ts), target=models(receiver,tr);
    if (!in || !surface.build(owner, receiver, ownerScalp, receiverScalp,source.first,target.first)) return 3;
    surface.includeEyes(eyes,true);
    surface.includeEyes(lashes);
    if (revised) surface.retainPreviousFit();
    surface.includeSkinProfiles(source.second,target.second);
    for (auto& p : points) p = surface.fit(p);
    out.write(reinterpret_cast<const char*>(points.data()), points.size()*sizeof(Vec3));
    return out ? 0 : 4;
}
