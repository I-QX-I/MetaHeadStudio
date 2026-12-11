#pragma once
#include "framework_state.h"
#include <future>

namespace metahead_fw {

// VFS and publication stay on the game thread. The worker owns ordinary byte vectors and
// computes the sculpt/neck/selection data without touching the renderer, an actor, or the VFS.
class StudioGeometryPreparation {
public:
    enum class Result { pending, ready, failed };

    Result Advance(const std::string& id,MultiPackRegistry& registry,const MultiPackRegistry::VirtualReaderFn& read,
                   std::string& error) try {
        bool published=false;
        if (worker.valid()) {
            if (worker.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return Result::pending;
            auto prepared=worker.get();
            const auto usedId=std::exchange(target,{});
            const auto it=registry.loadedPacks.find(usedId);
            if (revision==registry.geometryGeneration && it!=registry.loadedPacks.end() && !it->second.geomLoaded) {
                if (prepared.head && it->second.admittedBasisHashes==prepared.head->admittedBasisHashes &&
                    it->second.meta.faceNifSha256==prepared.head->meta.faceNifSha256) {
                    auto& dst=it->second;
                    auto& src=*prepared.head;
                    registry.residentGeometryIds.insert(usedId);
                    dst.geomPack=std::move(src.geomPack);
                    dst.neckMusclePsd=std::move(src.neckMusclePsd);
                    dst.hairFaceAnchors=std::move(src.hairFaceAnchors);
                    dst.cranialTriangles=std::move(src.cranialTriangles);
                    dst.hairSkinProfile=std::move(src.hairSkinProfile);
                    dst.lashRootNode=std::move(src.lashRootNode);
                    dst.lashRoots=std::move(src.lashRoots);
                    dst.lashPose=std::move(src.lashPose);
                    dst.meta.estimatedHeadMetrics=std::move(src.meta.estimatedHeadMetrics);
                    dst.meta.packHeadMetrics=std::move(src.meta.packHeadMetrics);
                    dst.hasValidatedNeckPsd=src.hasValidatedNeckPsd;
                    dst.geometryLease=std::move(src.geometryLease);
                    dst.lastGeometryUse=++registry.geometryUseSequence;
                    dst.geometryRetryAfterMs=0;
                    dst.geomLoaded=true;
                    published=true;
                } else if (id==usedId) {
                    error=prepared.error.empty() ? "Head package changed while preparing" : std::move(prepared.error);
                    return Result::failed;
                }
            }
        }
        // An empty request discards unfinished reads and cheaply drains any completed worker.
        if (id.empty()) { batch.reset(); target.clear(); return Result::ready; }
        auto it=registry.loadedPacks.find(id);
        if (it==registry.loadedPacks.end()) {error="Unknown head pack";return Result::failed;}
        if (it->second.geomLoaded) return Result::ready;
        if (published) return Result::pending;
        if (target!=id || !batch || revision!=registry.geometryGeneration) {
            target=id;
            revision=registry.geometryGeneration;
            batch=std::make_unique<Batch>();
            batch->meta=it->second.meta;
            batch->hashes=it->second.admittedBasisHashes;
            const auto base="SKSE\\Plugins\\MetaHeadPacks\\"+batch->meta.folder+"\\";
            const auto face="meshes\\MetaHeadPacks\\"+batch->meta.folder+"\\"+batch->meta.faceGeometryNodeName;
            for (const auto& path:std::array<std::string,6>{base+"NeckBasis_G.bin",base+"SculptBasis.bin",face+".nif",
                      base+"NeckMusclePSD.bin",face+".tri",base+"LashRoots.bin"}) batch->files.push_back({path,{},false});
        }
        auto& next=batch->files[batch->next++];
        next.found=read(next.path,next.bytes);
        if (batch->next==batch->files.size())
            worker=std::async(std::launch::async,&StudioGeometryPreparation::Decode,std::move(batch));
        return Result::pending;
    } catch (const std::exception& ex) {
        error=ex.what();batch.reset();target.clear();return Result::failed;
    }

    // A worker already computing owns its inputs. Abandon its eventual publication without waiting.
    void Cancel() noexcept {batch.reset();target.clear();}
    bool HasWork() const noexcept {return !target.empty() || worker.valid();}
private:
    struct Input {std::string path; std::vector<std::uint8_t> bytes; bool found;};
    struct Batch {
        PackRegistryEntry meta;
        std::array<std::string,2> hashes;
        std::vector<Input> files;
        std::size_t next=0;
    };
    struct Prepared {std::unique_ptr<LoadedHeadPack> head; std::string error;};
    static Prepared Decode(std::unique_ptr<Batch> batch) {
        MultiPackRegistry local;
        const auto id=batch->meta.packId;
        auto& head=local.loadedPacks[id];
        head.meta=std::move(batch->meta);
        head.admittedBasisHashes=std::move(batch->hashes);
        auto read=[&](const std::string& path,auto& out) {
            for (auto& f:batch->files) if (f.path==path && f.found) {out=std::move(f.bytes);return true;}
            return false;
        };
        std::string error;
        if (!local.EnsureGeometryLoaded(id,read,error)) return {{},std::move(error)};
        return {std::make_unique<LoadedHeadPack>(std::move(head)),{}};
    }
    std::string target;
    std::uint64_t revision=0;
    std::unique_ptr<Batch> batch;
    std::future<Prepared> worker;
};
} // namespace metahead_fw
