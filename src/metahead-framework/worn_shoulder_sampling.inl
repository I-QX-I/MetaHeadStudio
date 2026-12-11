// Some outfits use a vertex buffer per partition, others share a whole-shape buffer.
unsigned wornBufferCount(RE::ID3D11Buffer* buffer, unsigned stride, unsigned declared) {
    if(!buffer || !stride || !declared) return 0;
    D3D11_BUFFER_DESC desc{};
    reinterpret_cast<ID3D11Buffer*>(buffer)->GetDesc(&desc);
    return std::min<unsigned>(declared,desc.ByteWidth/stride);
}

void updateShoulderSurface(State& state, RE::Actor* actor, const RE::NiTransform& inverse,
                           const ShoulderFrame& frame, uint64_t now) {
    state.surfaceFrame=frame;
    if(!frame.width || state.wornShapes.empty()) return;
    const auto* actorBase=actor->GetActorBase();
    const float weight=actorBase?actorBase->GetWeight():0;
    if(now>=state.inspectMeshAt || weight!=state.samplingWeight){
        uint64_t signature=1469598103934665603ull;
        auto mix=[&](uintptr_t value){signature=(signature^value)*1099511628211ull;};
        for(const auto& shape:state.wornShapes){
            const auto skin=shape->GetGeometryRuntimeData().skinInstance;
            mix(reinterpret_cast<uintptr_t>(shape.get()));
            mix(reinterpret_cast<uintptr_t>(skin.get()));
            if(skin){
                SkinTryLockGuard lock(skin.get());
                if(!lock.acquired){state.inspectMeshAt=now+120;return;}
                const auto& part=skin->skinPartition;
                mix(reinterpret_cast<uintptr_t>(part.get()));
                if(part && part->numPartitions && part->numPartitions<=64 && part->partitions.data() &&
                   part->numPartitions<=part->partitions.size()){
                    const auto* buf=part->partitions[0].buffData;
                    if(buf){
                        mix(reinterpret_cast<uintptr_t>(buf->rawVertexData));
                        // BodySlide/OBody can morph a retained allocation in place.
                        uint64_t desc=0;std::memcpy(&desc,&buf->vertexDesc,8);
                        const unsigned stride=unsigned((desc&15)*4);
                        if(buf->rawVertexData && stride>=12 && part->vertexCount<=65535 &&
                           buf->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX)){
                            const auto count=wornBufferCount(buf->vertexBuffer,stride,part->vertexCount);
                            mix(count);
                            for(unsigned k=0;count && k<9;++k){
                                const size_t i=(count-1)*k/8;
                                std::array<uint32_t,3> xyz;
                                std::memcpy(xyz.data(),buf->rawVertexData+i*stride,12);
                                for(auto value:xyz) mix(value);
                            }
                        }
                    }
                }
            }
            mix(shape->GetAppCulled());
        }
        if(signature!=state.meshSignature || weight!=state.samplingWeight || (!state.samplingSurface && !state.surface)){
            state.samplingSurface=std::make_shared<ShoulderSurface>();
            state.sampleShape=0;state.samplePartition=0;state.sampleTriangle=0;state.lockRetries=0;
            state.meshSignature=signature;state.samplingWeight=weight;
        }
        state.inspectMeshAt=now+1000;
    }
    if(!state.samplingSurface) return;
    unsigned budget=512;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::microseconds(380);
    while(budget && state.sampleShape<state.wornShapes.size()){
        auto& shape=state.wornShapes[state.sampleShape];
        auto nextShape=[&](){++state.sampleShape;state.samplePartition=0;state.sampleTriangle=0;state.lockRetries=0;};
        const auto skin=shape->GetGeometryRuntimeData().skinInstance;
        if(!shape->parent || shape->GetAppCulled() || !skin){nextShape();continue;}
        SkinTryLockGuard lock(skin.get());
        if(!lock.acquired){if(++state.lockRetries<8) return;nextShape();continue;}
        state.lockRetries=0;
        const auto part=skin->skinPartition;
        const auto data=skin->skinData;
        if(!part || !part->partitions.data() || !data || !skin->bones || !part->vertexCount || part->vertexCount>65535 ||
           part->numPartitions>64 || part->numPartitions>part->partitions.size() || state.samplePartition>=part->numPartitions ||
           !data->GetBoneCount() || data->GetBoneCount()>256 || data->GetBoneCount()!=skin->numMatrices ||
           !REL::RelocateMember<RE::NiSkinData::BoneData*>(data.get(),0x50,0x50)){nextShape();continue;}
        const auto& pt=part->partitions[state.samplePartition];
        auto nextPartition=[&](){++state.samplePartition;state.sampleTriangle=0;};
        const auto* buf=pt.buffData;
        if(!buf || !buf->rawVertexData || pt.strips || !pt.bones || !pt.numBones || pt.numBones>256 ||
           (!buf->rawIndexData && !pt.triList) || !buf->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX) ||
           !buf->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED)){
            nextPartition();continue;
        }
        uint64_t descriptor=0;std::memcpy(&descriptor,&buf->vertexDesc,8);
        const unsigned stride=(descriptor&15)*4,off=buf->vertexDesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_SKINNING);
        const auto vertices=wornBufferCount(buf->vertexBuffer,stride,part->vertexCount);
        const auto rawTriangles=buf->rawIndexData?wornBufferCount(buf->indexBuffer,3*sizeof(uint16_t),pt.triangles):0;
        const auto triangles=rawTriangles?rawTriangles:pt.triangles;
        const auto* indices=rawTriangles?buf->rawIndexData:pt.triList;
        if(stride<24 || off<12 || off+12>stride || !vertices || !indices){nextPartition();continue;}
        // Cache the skinning transforms for this small batch only. Every index is
        // checked against its own partition's palette and the current skin.
        std::array<RE::NiTransform,256> bind;
        std::array<bool,256> known{};
        auto point=[&](unsigned index,V3& output){
            if(!rawTriangles && pt.vertexMap){if(index>=pt.vertices) return false;index=pt.vertexMap[index];}
            if(index>=vertices) return false;
            const auto* raw=buf->rawVertexData+size_t(index)*stride;
            RE::NiPoint3 local,p{};std::memcpy(&local,raw,12);
            if(!std::isfinite(local.x+local.y+local.z)) return false;
            float sum=0;
            for(unsigned j=0;j<4;++j){
                uint16_t half;std::memcpy(&half,raw+off+j*2,2);
                const float weight=metahead_fw::HalfBitsToFloat16(half);
                if(weight==0) continue;
                const unsigned palette=raw[off+8+j];
                if(!(weight>0 && weight<=1.001f) || palette>=pt.numBones) return false;
                const unsigned bone=pt.bones[palette];
                if(bone>=data->GetBoneCount() || !skin->bones[bone]) return false;
                if(!known[palette]){bind[palette]=inverse*skin->bones[bone]->world*data->GetBoneDataSkinToBone(bone);known[palette]=true;}
                p+=(bind[palette]*local)*weight;sum+=weight;
            }
            if(!(sum>.96f && sum<1.04f)) return false;
            output=frame.local({p.x/sum,p.y/sum,p.z/sum});return true;
        };
        while(budget && state.sampleTriangle<triangles){
            const auto* tri=indices+3*state.sampleTriangle++;
            V3 a,b,c;
            if(point(tri[0],a) && point(tri[1],b) && point(tri[2],c)) state.samplingSurface->triangle(a,b,c);
            if((--budget&31)==0 && std::chrono::steady_clock::now()>=deadline) return;
        }
        if(state.sampleTriangle>=triangles) nextPartition();
    }
    if(state.sampleShape>=state.wornShapes.size()){
        state.surface=std::move(state.samplingSurface);
        state.sleeping=false;state.quietSteps=0;
    }
}
