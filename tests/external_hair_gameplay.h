#pragma once
// Recorded NIF weights, per-joint head-local transforms and the shipping receiver.
// Frame 0 is rest. Other frames can be captured or imposed by the fixture producer.
inline void replayGameplayHair(const agy_m3::CanonicalGeometryPack& pack,
    const std::vector<std::uint16_t>& triangles,const std::vector<std::uint16_t>& lower,
    const std::filesystem::path& input,const std::filesystem::path& output) {
    std::ifstream in(input,std::ios::binary);
    std::ofstream out(output,std::ios::binary);
    const auto read=[&](auto& value) {
        in.read(reinterpret_cast<char*>(&value),sizeof(value));check(bool(in),"incomplete gameplay input");
    };
    const auto write=[&](const auto& value) { out.write(reinterpret_cast<const char*>(&value),sizeof(value)); };
    struct Vertex {Vec3 source;std::array<std::uint16_t,4> joint;std::array<float,4> weight;};
    std::uint32_t count{},joints{},frames{};float push{};
    read(count);read(joints);read(frames);read(push);
    check(count && count<=1000000 && joints && joints<=8192 && frames && frames<=120,"gameplay counts");
    const auto& face=pack.parts.front().restPos;
    const auto contact=ExternalHairContact::build(face,triangles,lower);
    check(bool(contact),"no receiver surface");
    const auto head=pack.restBones[2];
    Mat4 inv{};
    check(metahead::invertHairBindFrame(head,inv),"receiver frame");
    ActorCustomizationState state;state.hairSkullPushOut=push;
    CranialAntiClipField skull;
    BuildCranialAntiClipField(face,skull,triangles);
    std::vector<Mat4> rig(joints),inverseRig(joints);
    for (unsigned b=0;b<joints;++b) {
        read(rig[b]);check(metahead::invertHairBindFrame(rig[b],inverseRig[b]),"joint rest frame");
    }
    std::vector<Vertex> vertices(count);
    std::vector<HairContactProbes> probes(joints);
    std::vector<Vec3> rest(count);
    for (unsigned v=0;v<count;++v) {
        auto& row=vertices[v];read(row);
        const auto p=head.TransformPoint(row.source);
        auto fitted=TransformHairVertexInCanonicalSpace(p,{},1.f,{},state,push>0.f?&skull:nullptr);
        rest[v]=contact->outside(fitted);
        row.source=inv.TransformPoint(rest[v]);
        for (unsigned k=0;k<4;++k) {
            check(row.joint[k]<joints && std::isfinite(row.weight[k]),"gameplay weights");
            if (row.joint[k] && row.weight[k]>=.25f)
                probes[row.joint[k]].add({rest[v],inverseRig[row.joint[k]].TransformPoint(row.source),{},contact->clearance(rest[v])});
        }
    }
    // The exported face has an open, inclined body boundary. Close it in the
    // independent ray test so a point underneath the cut counts as outside.
    std::array<std::uint16_t,26> ring;
    ring.fill(UINT16_MAX);
    for (unsigned i=0;i<pack.renderVertexClass.size();++i) {
        const int station=pack.renderVertexClass[i]-1000;
        if (station>=0 && station<26 && ring[station]==UINT16_MAX) ring[station]=static_cast<std::uint16_t>(i);
    }
    std::vector<std::uint16_t> cap;
    if (std::find(ring.begin(),ring.end(),UINT16_MAX)==ring.end()) {
        Vec3 centre{};
        for (auto v:ring) centre+=face[v]*(1.f/ring.size());
        const auto angle=[&](auto v){return std::atan2(face[v].y-centre.y,face[v].x-centre.x);};
        std::sort(ring.begin(),ring.end(),[&](auto a,auto b){return angle(a)<angle(b);});
        for (unsigned i=1;i+1<ring.size();++i) cap.insert(cap.end(),{ring[0],ring[i+1],ring[i]});
    }
    const std::uint32_t nf=static_cast<std::uint32_t>(face.size()),nt=static_cast<std::uint32_t>(triangles.size()+lower.size()+cap.size());
    write(nf);write(nt);write(count);write(frames);
    for (auto v:face) write(v);
    for (auto i:triangles) write(i);
    for (auto i:lower) write(i);
    for (auto i:cap) write(i);
    for (auto v:rest) write(v);
    for (auto& probe:probes) probe.seal();
    std::vector<Mat4> world(joints),display(joints);
    std::vector<Vec3> adjustment(joints);
    std::vector<long long> elapsed;
    for (unsigned frame=0;frame<frames;++frame) {
        const auto start=std::chrono::steady_clock::now();
        for (unsigned b=0;b<joints;++b) {
            Mat4 pose;read(pose);world[b]=head*pose;
            const auto liveJoint=world[b]*rig[b];
            const auto result=probes[b].resolve(*contact,head*rig[b],liveJoint);
            adjustment[b]=result.push;
            display[b]=world[b];
            if (result.limited) {
                Mat4 inverse{};
                check(metahead::invertHairBindFrame(liveJoint,inverse),"live joint");
                // Re-read the result via the live bone times the private draw bind.
                display[b]=liveJoint*(inverse*result.pose)*inverseRig[b];
            }
        }
        elapsed.push_back(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count());
        for (const auto& row:vertices) {
            Vec3 raw{},delta{};
            for (unsigned k=0;k<4;++k) if (row.weight[k]>0) {
                const auto b=row.joint[k];
                raw+=world[b].TransformPoint(row.source)*row.weight[k];
                delta+=(display[b].TransformPoint(row.source)+adjustment[b])*row.weight[k];
            }
            write(raw);write(delta);
        }
    }
    check(in.peek()==std::char_traits<char>::eof() && bool(out),"invalid gameplay fixture length");
    std::sort(elapsed.begin(),elapsed.end());
    std::cout << elapsed[elapsed.size()/2u] << " " << elapsed.back();
}
