#pragma once

#include "../src/metahead-framework/gameplay_frame_window.h"
#include "../src/metahead-framework/framework_state.h"
#include <stdexcept>

inline int checkGameplayFrameWindow() {
    metahead::GameplayFrameWindow window;
    auto sample = [&](unsigned heads, double dt) { return window.sample(true, 1, 3, heads, dt); };
    sample(0, 6);
    sample(0, 12);
    sample(8, 2);
    window.sample(false, 1, 3, 8, 10);
    sample(8, 6);
    sample(8, 12);
    window.sample(true, 1, 4, 8, 6);
    window.sample(true, 1, 4, 8, 12);
    window.sample(true, 2, 4, 8, 6);
    window.sample(true, 2, 4, 8, 12);
    if (sample(8, 8)) throw std::runtime_error("Gameplay samples crossed a context boundary");
    for (unsigned i = 0; i < 960; ++i) {
        if (sample(8, 0.015625)) {
            if (i != 959) throw std::runtime_error("Unexpected gameplay window duration");
        } else if (i == 959) throw std::runtime_error("Missing gameplay summary");
    }
    for (unsigned i = 0; i < 19; ++i) sample(8, 0.020);
    const auto summary = sample(8, 15.0);
    if (!summary || summary->p50UpperMs != 20 || summary->p95UpperMs != 20 ||
        summary->p99UpperMs != 15000 || summary->longestMs != 15000 ||
        summary->over50Ms != 1 || summary->frames != 20) throw std::runtime_error("Long frame lost or percentile miscomputed");
    const metahead::CrowdWork sampleWork{100,250,75,2,1,8,1};
    window.sample(true,1,3,8,4,sampleWork);
    window.sample(false,1,3,8,4,sampleWork);
    window.sample(true,1,3,8,4,sampleWork);
    window.sample(true,1,3,8,7.5,sampleWork);
    const auto scoped=window.sample(true,1,3,8,7.5,sampleWork);
    if (!scoped || scoped->work.syncNs!=200 || scoped->work.nativeFaceNs!=500 || scoped->work.pluginFaceNs!=150 ||
        scoped->work.syncs!=4 || scoped->work.mountedHits!=2 || scoped->work.facePasses!=16 || scoped->work.skinComposes!=2)
        throw std::runtime_error("Crowd instrumentation crossed a pause or lost a pass");

    metahead::GameplayFrameWindow studio(2.0);
    studio.sample(true, 1, 1, 0, 20.0);  // The first paint after opening has no preceding frame.
    studio.sample(true, 1, 1, 0, 1.5);
    studio.sample(false, 1, 1, 0, 10.0);
    studio.sample(true, 2, 1, 0, 8.0);   // Refocus begins a new interval.
    for (int i=0; i<112; ++i)
        if (studio.sample(true,2,1,0,0.015625)) throw std::runtime_error("Short Studio window crossed sessions");
    const auto shortWindow=studio.sample(true,2,1,0,0.3189);
    if (!shortWindow || shortWindow->frames!=113 || shortWindow->over50Ms!=1 ||
        std::abs(shortWindow->longestMs-318.9)>0.001)
        throw std::runtime_error("Long Studio frame missing from short session");

    metahead_fw::StudioSnapshotCadence cadence;
    metahead_fw::StudioSnapshotCadence::Revision rev{};
    unsigned fullSnapshots=0;
    for (unsigned t=0; t<1000; t+=4) fullSnapshots+=cadence.due(t,rev,false);
    if (fullSnapshots!=10) throw std::runtime_error("Unchanged actor UI rebuilt at draw frequency");
    ++rev.actor;
    if (!cadence.due(997,rev,false)) throw std::runtime_error("Target switch delayed");
    ++rev.state;
    if (!cadence.due(998,rev,false)) throw std::runtime_error("Appearance edit delayed");
    ++rev.headReply;
    if (!cadence.due(999,rev,false)) throw std::runtime_error("Head action result delayed");
    ++rev.light;
    if (!cadence.due(1000,rev,false) || cadence.due(1001,rev,false) || !cadence.due(1001,rev,true))
        throw std::runtime_error("Light or explicit snapshot refresh lost");
    return 0;
}
