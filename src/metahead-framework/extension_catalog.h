#pragma once
#include "../../include/MetaHeadStudio/API.h"
#include "framework_state.h"
#include <mutex>

namespace metahead_sdk {
// Fixed slots keep dispatch allocation-free. Look up a token immediately
// before invoking it, since an earlier callback may remove other listeners.
class StudioEvents {
    struct Listener {
        uint64_t token{};
        MHS_Subscription hook{};
        bool running{}, faulted{};
    };
    std::mutex mutex_;
    std::array<Listener,64> listeners_{};
    uint64_t next_=uint64_t{1}<<63; // disjoint from action tokens
public:
    uint32_t Add(const MHS_Subscription* input,uint64_t* token) {
        if (!token) return MHS_BAD_ARGUMENT;
        *token=0;
        if (!input || input->size!=sizeof(MHS_Subscription) || !input->mask ||
            (input->mask & ~uint32_t(MHS_ALL_STUDIO_EVENTS)) || !input->receive) return MHS_BAD_ARGUMENT;
        std::lock_guard guard(mutex_);
        Listener* free=nullptr;
        for (auto& e:listeners_) {
            if (!e.token) { if (!free) free=&e; continue; }
            if (e.hook.receive==input->receive && e.hook.context==input->context) return MHS_BAD_ARGUMENT;
        }
        if (!free) return MHS_BUSY;
        *free={next_++,*input};
        *token=free->token;
        return MHS_OK;
    }
    uint32_t Remove(uint64_t token) {
        if (!token) return MHS_NOT_FOUND;
        std::lock_guard guard(mutex_);
        for (auto& e:listeners_) if (e.token==token) {
            if (e.running) return MHS_BUSY;
            e={};
            return MHS_OK;
        }
        return MHS_NOT_FOUND;
    }
    unsigned Emit(const MHS_Event& event) {
        std::array<uint64_t,64> snapshot{};
        {
            std::lock_guard guard(mutex_);
            for (size_t i=0;i<listeners_.size();++i) {
                const auto& e=listeners_[i];
                if (!e.running && !e.faulted && (e.hook.mask & event.kind)) snapshot[i]=e.token;
            }
        }
        unsigned faults=0;
        for (size_t i=0;i<snapshot.size();++i) if (snapshot[i]) {
            MHS_Subscription hook;
            auto& e=listeners_[i];
            {
                std::lock_guard guard(mutex_);
                if (e.token!=snapshot[i] || e.running || e.faulted) continue;
                e.running=true;
                hook=e.hook;
            }
            bool failed=false;
            try { const auto copy=event; hook.receive(&copy,hook.context); }
            catch (...) { failed=true; ++faults; }
            std::lock_guard guard(mutex_);
            e.faulted=failed;
            e.running=false;
        }
        return faults;
    }
};

struct SessionEvents {
    uint64_t session=0;
    uint32_t actor=0;
    unsigned Update(StudioEvents& events,uint64_t current,uint32_t selected,bool preserve) {
        if (!current || !selected || (session==current && actor==selected)) return 0;
        const uint32_t kind=session==current ? MHS_TARGET_CHANGED : MHS_STUDIO_OPENED;
        session=current;
        actor=selected;
        return events.Emit({sizeof(MHS_Event),kind,selected,preserve ? uint32_t(MHS_PRESERVE_CAMERA) : 0u,current});
    }
    unsigned Close(StudioEvents& events,bool preserve) {
        const auto previous=*this;
        *this={};
        if (!previous.session) return 0;
        return events.Emit({sizeof(MHS_Event),MHS_STUDIO_CLOSED,previous.actor,
            preserve ? uint32_t(MHS_PRESERVE_CAMERA) : 0u, previous.session});
    }
};

class StudioActions {
    struct Entry { uint64_t token; MHS_Action action; bool running; bool faulted=false; };
    std::mutex mutex_;
    std::vector<Entry> entries_;
    uint64_t next_=1;
public:
    uint32_t Add(const MHS_Action* input,uint64_t* token) {
        if (!token) return MHS_BAD_ARGUMENT;
        *token=0;
        if (!input || input->size!=sizeof(MHS_Action) || !input->run ||
            !std::memchr(input->id,0,sizeof(input->id)) || !std::memchr(input->label,0,sizeof(input->label)) ||
            !*input->id || !*input->label) return MHS_BAD_ARGUMENT;
        const std::string_view id(input->id), label(input->label);
        if (id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-")!=id.npos ||
            std::any_of(label.begin(),label.end(),[](unsigned char c){return c<32 || c==127;})) return MHS_BAD_ARGUMENT;
        if (!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,label.data(),static_cast<int>(label.size()),nullptr,0)) return MHS_BAD_ARGUMENT;
        std::lock_guard guard(mutex_);
        if (std::any_of(entries_.begin(),entries_.end(),[&](auto& e){return e.action.id==id;})) return MHS_BAD_ARGUMENT;
        if (entries_.size()>=64) return MHS_BUSY;
        entries_.push_back({next_++,*input,false});
        *token=entries_.back().token;
        return MHS_OK;
    }
    uint32_t Remove(uint64_t token) {
        std::lock_guard guard(mutex_);
        auto it=std::find_if(entries_.begin(),entries_.end(),[&](auto& e){return e.token==token;});
        if (it==entries_.end()) return MHS_NOT_FOUND;
        if (it->running) return MHS_BUSY;
        entries_.erase(it);
        return MHS_OK;
    }
    void Snapshot(std::vector<std::pair<uint64_t,std::string>>& list) {
        std::lock_guard guard(mutex_);
        for (auto& e:entries_) if (!e.faulted) list.emplace_back(e.token,e.action.label);
    }
    uint32_t Invoke(uint64_t token,uint32_t actor) {
        MHS_Action action{};
        {
            std::lock_guard guard(mutex_);
            auto it=std::find_if(entries_.begin(),entries_.end(),[&](auto& e){return e.token==token;});
            if (it==entries_.end()) return MHS_NOT_FOUND;
            if (it->running) return MHS_BUSY;
            if (it->faulted) return MHS_INTERNAL_ERROR;
            it->running=true;
            action=it->action;
        }
        uint32_t result=MHS_OK;
        try { action.run(actor,action.context); } catch (...) { result=MHS_INTERNAL_ERROR; }
        std::lock_guard guard(mutex_);
        for (auto& e:entries_) if (e.token==token) {
            e.running=false;
            e.faulted=result==MHS_INTERNAL_ERROR;
        }
        return result;
    }
};
template<size_t N>
void CopySdkText(char (&out)[N],const std::string& value) {
    auto n=std::min(value.size(),N-1);
    while (n<value.size() && n && (static_cast<unsigned char>(value[n]) & 0xC0)==0x80) --n;
    std::memcpy(out,value.data(),n);
    out[n]=0;
}

inline void QueryCatalog(const metahead_fw::MultiPackRegistry& registry,const MHS_Request& request,MHS_Result& result) {
    result.actor=request.actor;
    if (request.operation==MHS_LIST_PACK) {
        result.total=static_cast<uint32_t>(registry.entries.size());
        if (request.index>=result.total) {result.status=MHS_NOT_FOUND; return;}
        const auto& pack=registry.entries[request.index];
        CopySdkText(result.pack,pack.packId);
        CopySdkText(result.name,pack.displayNameZh);
        result.hair_count=static_cast<uint32_t>(pack.hairs.size());
        result.brow_count=static_cast<uint32_t>(pack.eyebrows.size());
        result.lash_count=static_cast<uint32_t>(pack.eyelashes.size());
        result.beard_count=static_cast<uint32_t>(pack.beards.size());
    } else {
        const auto* pack=registry.FindEntry(request.pack);
        if (!pack) {result.status=MHS_NOT_FOUND; return;}
        const std::vector<metahead_fw::ModularGroomEntry>* categories[]={&pack->hairs,&pack->eyebrows,&pack->eyelashes,&pack->beards};
        const auto& pool=*categories[request.part];
        result.total=static_cast<uint32_t>(pool.size());
        if (request.index>=result.total) {result.status=MHS_NOT_FOUND; return;}
        CopySdkText(result.pack,pack->packId);
        CopySdkText(result.key,pool[request.index].groomKey);
        CopySdkText(result.name,pool[request.index].displayNameZh);
    }
}
inline bool SelectPart(const metahead_fw::MultiPackRegistry& registry,const MHS_Request& request,
    metahead_fw::ActorCustomizationState& state) {
    using namespace metahead_fw;
    if (!state.metaHeadEnabled || request.part>MHS_BEARD) return false;
    constexpr GroomCategory category[]={GroomCategory::kHair,GroomCategory::kEyebrow,GroomCategory::kEyelash,GroomCategory::kBeard};
    const auto* entry=request.key[0] ? registry.FindModularGroom(category[request.part],request.key) : nullptr;
    if (request.key[0] && (!entry || entry->groomKey!=request.key)) return false;
    std::string* keys[]={&state.selectedModularHairKey,&state.selectedModularEyebrowKey,&state.selectedModularEyelashKey,&state.selectedModularBeardKey};
    uint32_t* modes[]={&state.hairMode,&state.eyebrowMode,&state.eyelashMode,&state.beardMode};
    *keys[request.part]=entry ? entry->groomKey : "";
    *modes[request.part]=entry ? 0u : (request.part==MHS_LASH ? 1u : 2u);
    state.SyncHairFlags();
    return true;
}
// The client's callback always runs after the framework's state lock is released.
template<class Enqueue,class Execute>
uint32_t Submit(const MHS_Request* input,MHS_Callback callback,void* user,bool ready,
    std::atomic<unsigned>& pending,Enqueue enqueue,Execute execute) noexcept {
    if (!input || input->size<sizeof(MHS_Request) || !callback || input->operation<MHS_LIST_PACK ||
        input->operation>MHS_SKIN_CHANGED || !std::memchr(input->pack,0,sizeof(input->pack)) ||
        ((input->operation==MHS_LIST_PART || input->operation==MHS_EQUIP) && !metahead_fw::IsSafePackId(input->pack)) ||
        ((input->operation==MHS_LIST_PART || input->operation==MHS_SET_PART) && input->part>MHS_BEARD) ||
        ((input->operation==MHS_SET_PART || input->operation==MHS_SET_EXTERNAL_PART) && !std::memchr(input->key,0,sizeof(input->key))) ||
        (input->operation==MHS_SET_EXTERNAL_PART && (input->part>MHS_BEARD || input->part==MHS_LASH ||
           input->index>0xffffffu || (input->index==0)!=(!input->key[0]))) ||
        (input->operation>=MHS_QUERY_ACTOR && !input->actor)) return MHS_BAD_ARGUMENT;
    if (!ready) return MHS_NOT_READY;
    if (pending.fetch_add(1)>=64u) {--pending; return MHS_BUSY;}
    try {
        enqueue([request=*input,callback,user,execute,&pending] {
            MHS_Result result{};
            result.size=sizeof(result);
            result.actor=request.actor;
            try { execute(request,result); }
            catch (...) {result.status=MHS_INTERNAL_ERROR;}
            --pending;
            try { callback(&result,user); }
            catch (...) {}
        });
    } catch (...) {--pending; return MHS_INTERNAL_ERROR;}
    return MHS_OK;
}
}
