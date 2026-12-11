#pragma once
#include "advanced_skin_material.h"
#include "../common/sha256.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace metahead::advanced {
inline constexpr char cacheFolder[]="textures\\MetaHeadStudio\\ReceiverCache";
inline constexpr char ordinaryAlias[]="textures\\MetaHeadStudio\\Materials\\Receiver_s.dds";
inline std::string recipeKey(std::string_view pack,std::uint64_t chart,const CompanionMaps& body,const CompanionMaps& head,
                             const std::string& spec,std::uint64_t collar,const std::array<int,4>& transform) {
    std::string key=std::string(pack)+"|"+std::to_string(chart)+"|"+body.response+"|"+body.wet+"|"+head.response+"|"+head.wet+"|"+spec+"|"+std::to_string(collar);
    for (int axis:transform) key+="|"+std::to_string(axis);
    return key;
}

struct BakeInput {
    std::shared_ptr<const Chart> chart;
    std::array<UV,stations> rim,adjacent;
    Mip body,head,bodyWet,headWet,authoredSpec;
};
struct Binding {
    std::string alias=ordinaryAlias;
    std::string status="ordinary";
    bool extra=false,wet=false;
};
struct PendingInput {
    BakeInput input;
    MipTransfer body,head,bodyWet,headWet,authoredSpec;
    bool needsBake() const {return body.layout.size || bodyWet.layout.size;}
    bool advance() {
        constexpr size_t budget=128*1024;
        size_t left=budget;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(1);
        for (auto* t:{&body,&head,&bodyWet,&headWet,&authoredSpec}) {
            while (t->read) {
                if (!left || left<t->row.size() || std::chrono::steady_clock::now()>=deadline) return false;
                left-=t->step(left);
            }
        }
        input.body=std::move(body.result); input.head=std::move(head.result);
        input.bodyWet=std::move(bodyWet.result); input.headWet=std::move(headWet.result);
        input.authoredSpec=std::move(authoredSpec.result);
        return true;
    }
};
template<class Open>
inline PendingInput prepareInput(std::shared_ptr<const Chart> chart,const std::array<UV,stations>& rim,
                                 const CompanionMaps& body,const CompanionMaps& head,const std::string& spec,Open open) {
    PendingInput pending{};
    if (!chart) return pending;
    auto pair=[&](const std::string& path,const std::string& direct,std::string_view suffix,MipTransfer& b,MipTransfer& h) {
        if (path.empty()) return;
        b=MipTransfer(open(path),true);
        if (!b.read) return;
        if (!direct.empty()) h=MipTransfer(open(direct),true);
        const auto sibling=siblingHead(path,suffix);
        if (!h.read && !sibling.empty() && sibling!=direct) h=MipTransfer(open(sibling),true);
    };
    pair(body.response,head.response,"_rfaos.dds",pending.body,pending.head);
    pair(body.wet,head.wet,"_wet.dds",pending.bodyWet,pending.headWet);
    if (!pending.needsBake()) return pending;
    pending.input.chart=std::move(chart);
    pending.input.rim=rim;
    pending.input.adjacent=pending.input.chart->adjacent;
    if (!spec.empty()) pending.authoredSpec=MipTransfer(open(spec),false);
    return pending;
}
inline bool wetHeight(const Pixel& p) {
    return (p[1]==0 && p[2]==0) || (p[0]==p[1] && p[1]==p[2] && p[3]>=253);
}
inline void canonicalWet(Image& image,bool vectorWet) {
    for (auto& p:image.pixels) {
        if (wetHeight(p)) p=vectorWet ? Pixel{128,128,255,p[0]} : Pixel{p[0],0,0,255};
    }
}
inline Bytes projectMaterial(const BakeInput& input,const Mip& body,const Mip& head,bool wet) {
    Image b(body);
    std::optional<Image> h;
    if (!head.bytes.empty()) h.emplace(head);
    bool vectorWet=false;
    if (wet) {
        auto hasNormals=[](const Image& image){return !std::all_of(image.pixels.begin(),image.pixels.end(),wetHeight);};
        vectorWet=hasNormals(b) || (h && hasNormals(*h));
        canonicalWet(b,vectorWet);
        if (h) canonicalWet(*h,vectorWet);
    }
    return project(*input.chart,input.rim,b,h ? &*h : nullptr,vectorWet ? &input.adjacent : nullptr);
}
inline Bytes specularAlias(const Mip& mip) {
    if (mip.bytes.empty()) return linearDds(std::vector<Pixel>(16,Pixel{24,24,24,255}),4);
    Image image(mip);
    const unsigned n=std::min(side,std::bit_floor(std::max(image.w,image.h)));
    std::vector<Pixel> pixels(n*n);
    for (unsigned y=0;y<n;++y) for (unsigned x=0;x<n;++x)
        pixels[y*n+x]=toPixel(image.sample((x+.5f)/n,(y+.5f)/n));
    return linearDds(std::move(pixels),n);
}
inline bool sameFile(const std::filesystem::path& path,const Bytes& data) {
    std::error_code ec;
    if (std::filesystem::file_size(path,ec)!=data.size() || ec) return false;
    std::ifstream stream(path,std::ios::binary);
    std::array<char,8192> block;
    for (size_t i=0;i<data.size();) {
        const auto count=std::min(block.size(),data.size()-i);
        if (!stream.read(block.data(),count) || std::memcmp(block.data(),data.data()+i,count)!=0) return false;
        i+=count;
    }
    return true;
}
inline bool publish(const std::filesystem::path& path,const Bytes& data,std::string_view nonce) {
    namespace fs=std::filesystem;
    if (sameFile(path,data)) return true;
    auto temporary=path;
    temporary+="."+std::string(nonce)+".part";
    std::error_code ec;
    {
        std::ofstream out(temporary,std::ios::binary|std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(data.data()),data.size());
        out.close();
        if (!out) {fs::remove(temporary,ec); return false;}
    }
    fs::rename(temporary,path,ec);
    if (!ec) return true;
    fs::remove(temporary,ec);
    return sameFile(path,data);
}
// Content-addressed names are the normal resource lookup API for renderers.
// Old NiSourceTextures, including ones held by a renderer, keep their original contents.
inline Binding bake(const BakeInput& input,const std::filesystem::path& dataDir,std::string_view nonce) {
    namespace fs=std::filesystem;
    Bytes extra,wet;
    if (!input.body.bytes.empty()) extra=projectMaterial(input,input.body,input.head,false);
    if (!input.bodyWet.bytes.empty()) wet=projectMaterial(input,input.bodyWet,input.headWet,true);
    if (extra.empty() && wet.empty()) return {};
    const bool hasExtra=!extra.empty(),hasWet=!wet.empty();
    // A small valid texture selects the renderer's ordinary response for the
    // absent channel. Both pointers may be used when only one feature is active.
    if (!hasExtra) extra=linearDds(std::vector<Pixel>(16,Pixel{128,0,255,128}),4);
    if (!hasWet) wet=linearDds(std::vector<Pixel>(16,Pixel{0,0,0,255}),4);
    const auto spec=specularAlias(input.authoredSpec);
    Sha256 hash;
    for (const Bytes* data:std::array<const Bytes*,3>{&extra,&wet,&spec}) {
        const auto len=static_cast<std::uint32_t>(data->size());
        hash.Update(reinterpret_cast<const std::uint8_t*>(&len),sizeof(len));
        if (len) hash.Update(data->data(),len);
    }
    const auto key=hash.FinalHex();
    const fs::path directory=dataDir/cacheFolder;
    std::error_code ec;
    fs::create_directories(directory,ec);
    if (ec) return {ordinaryAlias,"cache-unwritable"};
    const auto alias=directory/(key+"_s.dds");
    const auto extraPath=directory/(key+"_rfaos.dds"), wetPath=directory/(key+"_wet.dds");
    if (!sameFile(alias,spec) || (!extra.empty() && !sameFile(extraPath,extra)) || (!wet.empty() && !sameFile(wetPath,wet))) {
        // This directory is exclusively for disposable derived resources. Leave
        // other profiles' files intact and bound growth even across game sessions.
        std::uintmax_t used=spec.size()+extra.size()+wet.size();
        for (fs::directory_iterator it(directory,ec),end;!ec && it!=end;it.increment(ec)) {
            if (it->is_regular_file(ec) && !ec) used+=it->file_size(ec);
            if (used>128ull*1024*1024) return {ordinaryAlias,"cache-full"};
        }
        if (ec || (!extra.empty() && !publish(extraPath,extra,nonce)) ||
            (!wet.empty() && !publish(wetPath,wet,nonce)) || !publish(alias,spec,nonce))
            return {ordinaryAlias,"cache-unwritable"};
    }
    return {std::string(cacheFolder)+"\\"+key+"_s.dds",hasExtra && input.head.bytes.empty() ? "body-collar" : "receiver",
            hasExtra,hasWet};
}

// Accessed under the framework runtime lock. One worker, no game or renderer
// objects in its capture, no blocking future::get on the game thread.
class BakeQueue {
public:
    template<class Prepare>
    Binding request(const std::string& key,std::uint32_t actor,const std::filesystem::path& dataDir,
                    std::string_view nonce,Prepare prepare) {
        if (auto i=finished.find(key);i!=finished.end()) return i->second;
        if (busy()) { waiting.insert(actor); return {ordinaryAlias,"pending"}; }
        auto input=prepare();
        if (!input.needsBake()) {
            remember(key,{}); return {};
        }
        waiting.insert(actor);
        active=key; directory=dataDir; token=nonce; reading.emplace(std::move(input));
        return {ordinaryAlias,"pending"};
    }
    template<class Notify> void poll(Notify notify) {
        if (reading) {
            try {
                if (!reading->advance()) return;
                job=std::async(std::launch::async,[input=std::move(reading->input),dir=directory,nonce=token] {
                    try {return bake(input,dir,nonce);} catch (...) {return Binding{ordinaryAlias,"cache-error"};}
                });
                reading.reset();
                return;
            } catch (...) {reading.reset(); remember(active,{ordinaryAlias,"cache-error"});}
        } else {
            if (!job.valid() || job.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return;
            remember(active,job.get());
        }
        for (auto id:waiting) notify(id);
        waiting.clear();
    }
    bool busy() const {return reading.has_value() || job.valid();}
private:
    void remember(const std::string& key,Binding result) {
        if (finished.size()>=256) finished.erase(finished.begin());
        finished.insert_or_assign(key,std::move(result));
    }
    std::unordered_map<std::string,Binding> finished;
    std::unordered_set<std::uint32_t> waiting;
    std::future<Binding> job;
    std::optional<PendingInput> reading;
    std::filesystem::path directory;
    std::string token;
    std::string active;
};
}
