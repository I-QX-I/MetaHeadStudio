#pragma once
#include "fixtures/actor_sync_schedule_36.h"

template<class Schedule>
auto measureCrowdQueue(std::size_t n,bool sparse) {
    using Cause=typename Schedule::Cause;
    using Id=typename Schedule::Id;
    Schedule q;
    std::vector<Id> actors;
    for (Id i=1;i<=n;++i) actors.push_back(i);
    std::uint64_t clock=1000, digest=14695981039346656037ull;
    unsigned count=0;
    auto consume=[&] {
        auto w=q.take(clock++);
        if (!w) return false;
        digest=(digest ^ (std::uint64_t(w->id)<<8 | std::uint64_t(w->cause)<<1 | std::uint64_t(w->force)))*1099511628211ull;
        ++count;
        return true;
    };
    q.reconcile(actors,1,clock);
    if (sparse) while (consume()) {}
    const auto start=Clock::now();
    if (sparse) {
        for (unsigned frame=0;frame<16000;++frame) {
            const auto actor=actors[std::size_t(frame*37u)%n];
            q.event(actor,frame%3 ? Cause::NodeUpdate : Cause::Equip);
            q.event(actor,Cause::ReceiverMaterial);
            check(consume(),"Missing an event for a loaded actor");
        }
    } else {
        for (Id i=1;i<=n;i+=3) q.event(i,Cause::NodeUpdate);
        for (Id i=3;i<=n;i+=11) q.remove(i);
        while (consume()) {}
    }
    const auto us=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
    return std::tuple{digest,count,us};
}

inline int checkCrowdQueueScale() {
    std::cout << "{\"rows\":[";
    bool first=true;
    for (unsigned n:{8u,64u,256u,1024u,2048u}) for(bool sparse:{false,true}) {
        std::vector<double> samples[2];
        std::uint64_t hash{},events{};
        for (unsigned round=0;round<12;++round) {
            for (unsigned j=0;j<2;++j) {
                unsigned v=(round+j)%2;
                auto [digest,count,t]=v ? measureCrowdQueue<metahead_fw::ActorSyncSchedule>(n,sparse)
                                         : measureCrowdQueue<baseline_36::ActorSyncSchedule>(n,sparse);
                if (!round&&!j) {hash=digest;events=count;}
                check(digest==hash && count==events,"Oldest-first / priority / actor isolation changed");
                samples[v].push_back(t);
            }
        }
        for (auto& sample:samples) std::sort(sample.begin(),sample.end());
        std::cout<<(first ? "" : ",")<<"{\"loaded\":"<<n<<",\"sparse\":"<<(sparse ? "true":"false")
            <<",\"sequence\":"<<hash<<",\"events\":"<<events
            <<",\"old_median_us\":"<<samples[0][6]<<",\"old_p95_us\":"<<samples[0].back()
            <<",\"new_median_us\":"<<samples[1][6]<<",\"new_p95_us\":"<<samples[1].back()<<"}";
        first=false;
    }
    std::cout<<"]}\n"; return 0;
}
