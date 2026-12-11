#pragma once

#include "../src/metahead-framework/runtime_admission.h"
#include "../src/metahead-framework/studio_callbacks.h"
#include "../src/metahead-framework/face_runtime_guard.h"
#include <functional>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace startup_replay {
using namespace metahead::startup;
using Writer = rapidjson::Writer<rapidjson::StringBuffer>;

inline void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

inline const char* profileName(Profile p) {
    switch (p) {
    case Profile::se: return "se";
    case Profile::ae: return "ae";
    case Profile::gog: return "gog";
    case Profile::modern: return "modern";
    case Profile::unsupportedStore: return "unsupported-store";
    case Profile::unsupportedVersion: return "unsupported-version";
    case Profile::editor: return "editor";
    }
    throw std::runtime_error("Unrecognized runtime profile");
}

inline Version unpack(std::uint32_t word) {
    return {static_cast<std::uint16_t>(word >> 24), static_cast<std::uint16_t>((word >> 16) & 255),
            static_cast<std::uint16_t>((word >> 4) & 4095), static_cast<std::uint16_t>(word & 15)};
}

inline Version version(const rapidjson::Value& values) {
    Version result{};
    for (unsigned i=0;i<result.size();++i) result[i]=static_cast<std::uint16_t>(values[i].GetUint());
    return result;
}

inline void facePages(Writer& writer) {
    static const std::uint32_t ordinaryData=47;
    const auto self=reinterpret_cast<std::uintptr_t>(&facePages);
    const auto os=reinterpret_cast<std::uintptr_t>(GetProcAddress(GetModuleHandleW(L"kernel32"),"GetTickCount"));
    const auto data=reinterpret_cast<std::uintptr_t>(&ordinaryData);
    bool game=false;
    require(os && readableGameFaceCode(self,1) && usableSkinDispatch(self),"Main executable code unavailable");
    require(knownSkinOwner(self,game) && game,"Could not identify main executable as the owner");
    require(!readableGameFaceCode(os,1) && usableSkinDispatch(os) && !knownSkinOwner(os,game) && !game,
            "Unrelated loaded dependency admitted as a skin provider");
    require(!readableGameFaceCode(data,1) && !usableSkinDispatch(data) && !knownSkinOwner(data,game),
            "Accepted ordinary data as executable");
    require(!readableGameFaceCode(0,4) && !usableSkinDispatch(0) &&
            !knownSkinOwner(0,game) && !readableGameFaceCode(self,0) &&
            !readableGameFaceCode(self,SIZE_MAX),"Accepted an invalid read extent");
    writer.Key("face_page_guards"); writer.StartObject();
    writer.Key("main_image"); writer.Bool(true);
    writer.Key("unrelated_executable_page_rejected_as_skin_provider"); writer.Bool(true);
    writer.Key("ordinary_data_rejected"); writer.Bool(true);
    writer.Key("null_and_invalid_lengths_rejected"); writer.Bool(true);
    writer.EndObject();
}

inline void callbacks(Writer& output) {
    output.Key("required_services");
    output.StartArray();
    for (unsigned mask=0; mask<16; ++mask) {
        const bool tasks=(mask&1)!=0, saving=(mask&2)!=0, messages=(mask&4)!=0, scene=(mask&8)!=0;
        unsigned preparations=0, commits=0;
        const auto result=activate(tasks,saving,messages,[&] {
            ++preparations;
            return scene;
        },[&] {
            require(preparations==1 && scene,"Registered save callbacks before Studio was ready");
            ++commits;
        });
        const auto expected=!tasks ? Activation::missingTasks : !saving ? Activation::missingSerialization :
            !messages ? Activation::missingMessaging : !scene ? Activation::sceneUnavailable : Activation::started;
        require(result==expected && preparations==static_cast<unsigned>(tasks && saving && messages) &&
                commits==static_cast<unsigned>(mask==15),"Unexpected SKSE admission or persistent registration");
        output.StartObject();
        output.Key("tasks"); output.Bool(tasks);
        output.Key("serialization"); output.Bool(saving);
        output.Key("messaging"); output.Bool(messages);
        output.Key("scene_ready"); output.Bool(scene);
        output.Key("prepare_attempts"); output.Uint(preparations);
        output.Key("save_and_runtime_commits"); output.Uint(commits);
        output.EndObject();
    }
    output.EndArray();
    output.Key("callback_preflight");
    output.StartArray();
    for (unsigned mask=0; mask<16; ++mask) {
        const bool hud=(mask&1)!=0, cursor=(mask&2)!=0, face=(mask&4)!=0, listener=(mask&8)!=0;
        unsigned asked=0, writes=0;
        const auto installed=metahead_fw::InstallStudioCallbacks(hud,cursor,face,[&] {
            ++asked;
            return listener;
        },[&] {
            require(asked==1, "Published a callback before its listener was installed");
            ++writes;
        });
        require(asked==(hud && cursor && face), "Touched the listener with an unusable table");
        require(installed==(mask==15) && writes==static_cast<unsigned>(installed), "Partially installed callbacks");
        output.StartObject();
        output.Key("hud_readable"); output.Bool(hud);
        output.Key("cursor_readable"); output.Bool(cursor);
        output.Key("face_readable"); output.Bool(face);
        output.Key("listener_accepts"); output.Bool(listener);
        output.Key("register_attempts"); output.Uint(asked);
        output.Key("publish_calls"); output.Uint(writes);
        output.EndObject();
    }
    output.EndArray();

    metahead_fw::StudioFrameQueue queue;
    unsigned schedules=0,frames=0;
    std::function<void()> pending;
    const auto schedule=[&](std::function<void()> work) {
        require(!pending, "Two Studio frame tasks queued at once");
        pending=std::move(work);
        ++schedules;
    };
    for (unsigned i=0;i<100;++i) queue.Request(schedule,[&]{++frames;});
    require(schedules==1 && frames==0 && pending, "Input polling did not coalesce pending frames");
    auto run=std::move(pending);
    run();
    require(frames==1, "Did not run the first scheduled frame");
    queue.Request(schedule,[&] {
        ++frames;
        queue.Request(schedule,[&]{++frames;});
    });
    run=std::move(pending);
    run();
    require(schedules==3 && frames==2 && pending, "Dropped or duplicated next-frame input during an active frame");
    run=std::move(pending);
    run();
    require(frames==3 && !pending, "Unexpected work remains after draining");
    output.Key("frame_queue"); output.StartObject();
    output.Key("initial_polls"); output.Uint(100);
    output.Key("initial_tasks"); output.Uint(1);
    output.Key("total_tasks"); output.Uint(schedules);
    output.Key("total_frames"); output.Uint(frames);
    output.Key("pending_at_end"); output.Bool(bool(pending));
    output.EndObject();
    unsigned epoch=1, gameUpdates=0;
    const auto submit=[&] {
        queue.Request(schedule,[&, captured=epoch]{if (captured==epoch) ++gameUpdates;});
    };
    submit();
    ++epoch;
    submit();
    run=std::move(pending); run();
    require(!pending && gameUpdates==0,"Discarded scene frame retained queued state");
    submit();
    run=std::move(pending); run();
    require(gameUpdates==1 && !pending,"New scene lost the frame after discarding the old epoch");
    output.Key("scene_transition"); output.StartObject();
    output.Key("stale_frame_updates"); output.Uint(0);
    output.Key("new_scene_updates"); output.Uint(gameUpdates);
    output.EndObject();

    output.Key("studio_presentation_timing"); output.StartArray();
    for (const unsigned hz : {30u, 60u, 144u}) {
        metahead_fw::StudioFrameQueue portrait;
        unsigned updated = 0;
        std::function<void()> scheduled;
        const auto request = [&] {
            portrait.Request([&](auto task) {
                require(!scheduled, "Duplicate pending actor frame");
                scheduled = std::move(task);
            }, [&]{ ++updated; });
        };
        std::uint64_t now = 1000;
        for (unsigned i = 0; i < hz * 3; ++i) {
            now = 1000 + 1000ull*i/hz;
            // First two seconds have no device events. During the last second
            // input arrives both before and after the queued task drains.
            if (i >= hz * 2 && portrait.NeedsInputFrame(true, now)) request();
            portrait.Presented(now);
            request();
            auto task = std::move(scheduled);
            task();
            if (i >= hz * 2) {
                for (unsigned poll = 0; poll < 12; ++poll)
                    if (portrait.NeedsInputFrame(true, now)) request();
            }
            require(!scheduled && updated == i + 1, "Presentation lost or repeated the actor update");
        }
        require(!portrait.NeedsInputFrame(true, now - 1) && !portrait.NeedsInputFrame(true, now + 99) &&
                portrait.NeedsInputFrame(true, now + 100) && portrait.NeedsInputFrame(false, now),
                "Invisible menu or closed Studio lost input fallback");
        if (portrait.NeedsInputFrame(true, now + 110)) request();
        portrait.Presented(now + 110);
        request();
        auto last = std::move(scheduled);
        last();
        require(!scheduled && updated == hz * 3 + 1, "Restored presentation duplicated a pending fallback");
        output.StartObject(); output.Key("present_hz"); output.Uint(hz);
        output.Key("idle_updates"); output.Uint(hz * 2);
        output.Key("busy_updates"); output.Uint(hz);
        output.Key("fallback_updates"); output.Uint(1); output.EndObject();
    }
    output.EndArray();

    const Version file{1,6,1170,0};
    const auto target=unpack(0x01064920);
    require(profile(target)==Profile::ae && matchesFile(target,file),"Reported Steam 1.6.1170 identity rejected");
    unsigned publications=0, saves=0, calls=0, updates=0;
    std::function<void()> queued;
    const auto accepted=activate(true,true,true,[&] {
        return metahead_fw::InstallStudioCallbacks(true,true,true,[]{return true;},[&]{++publications;});
    },[&]{++saves;});
    require(accepted==Activation::started && publications==1 && saves==1,"Reported case could not activate");
    metahead_fw::StudioFrameQueue reported;
    for (unsigned i=0;i<24;++i) {
        reported.Request([&](auto next){++calls;queued=std::move(next);},[&]{++updates;});
    }
    require(calls==1 && !updates && queued,"Reported case queued excess frame work");
    queued();
    output.Key("steam_1170_scene"); output.StartObject();
    output.Key("packed_runtime"); output.Uint(0x01064920);
    output.Key("skse"); output.String("2.2.6");
    output.Key("scene_publications"); output.Uint(publications);
    output.Key("save_registrations"); output.Uint(saves);
    output.Key("input_polls"); output.Uint(24);
    output.Key("main_thread_updates"); output.Uint(updates);
    output.EndObject();
}

inline int run() {
    const std::string input(std::istreambuf_iterator<char>(std::cin), {});
    rapidjson::Document doc;
    doc.Parse(input.c_str());
    require(!doc.HasParseError() && doc.IsObject() && doc.HasMember("runtimes") && doc.HasMember("databases"),
            "Supply the input matrix from tests/runtime_startup.py");
    rapidjson::StringBuffer buffer;
    Writer out(buffer);
    out.StartObject(); out.Key("runtimes"); out.StartArray();
    for (const auto& row:doc["runtimes"].GetArray()) {
        const auto packed=unpack(row["word"].GetUint());
        const auto file=version(row["file"]);
        const auto resolved=profile(packed,row["editor"].GetBool());
        const auto label=profileName(resolved);
        const auto name=addressLibraryName(file);
        out.StartObject();
        out.Key("case"); out.String(row["case"].GetString());
        out.Key("profile"); out.String(label);
        out.Key("eligible_for_preflight"); out.Bool(admitted(resolved));
        out.Key("file_matches"); out.Bool(matchesFile(packed,file));
        out.Key("library"); out.String(name.c_str());
        out.Key("required_ids"); out.StartArray();
        for (const auto id:sceneEntries(file)) out.Uint64(id);
        out.EndArray(); out.EndObject();
    }
    out.EndArray(); out.Key("databases"); out.StartArray();
    for (const auto& row:doc["databases"].GetArray()) {
        const auto file=version(row["file"]);
        const auto* utf8=reinterpret_cast<const char8_t*>(row["path"].GetString());
        const auto path=std::filesystem::path(std::u8string_view(utf8,row["path"].GetStringLength()));
        const auto ids=sceneEntries(file);
        out.StartObject();
        out.Key("case"); out.String(row["case"].GetString());
        const auto expected=checkAddressLibrary(path,file,ids);
        AddressAvailability available;
        const auto actual=checkAddressLibrary(path,file,ids,nullptr,&available);
        require(expected==actual,"Single-pass availability changed admission");
        if (actual==DatabaseStatus::ready)
            for (auto id:ids) require(available.has(id),"Accepted required entry absent from the in-memory address table");
        else require(available.bits.empty() && !available.portraitLights(),"Failed library published runtime capabilities");
        out.Key("status"); out.String(describe(actual));
        out.EndObject();
    }
    out.EndArray();
    callbacks(out);
    facePages(out);
    out.EndObject();
    std::cout<<buffer.GetString()<<'\n';
    return 0;
}
}
