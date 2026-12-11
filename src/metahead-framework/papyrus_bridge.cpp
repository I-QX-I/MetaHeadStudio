#include "papyrus_bridge.h"
#include "papyrus_results.h"
#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <chrono>
#include <charconv>

namespace metahead_script {
namespace {
constexpr auto scriptName = "MetaHeadStudio";
const std::atomic<uint64_t>* currentSession;
SubmitForSession submitForSession;
Results results;

struct Pending { uint64_t session; int32_t ticket; };

void OnCompleted(const MHS_Result* value, void* context) noexcept {
    std::unique_ptr<Pending> pending(static_cast<Pending*>(context));
    if (!value || currentSession->load() != pending->session || value->status == MHS_SAVE_CHANGED) return;
    results.Complete(pending->session, pending->ticket, *value);
    if (auto* events = SKSE::GetModCallbackEventSource()) {
        char ticket[16]{};
        std::to_chars(ticket, ticket + sizeof(ticket) - 1, pending->ticket);
        SKSE::ModCallbackEvent event{
            RE::BSFixedString("MetaHeadStudio_RequestComplete"), RE::BSFixedString(ticket),
            static_cast<float>(value->status), nullptr};
        events->SendEvent(&event);
    }
}

int32_t Version(RE::StaticFunctionTag*) { return 1; }
std::string SessionId(RE::StaticFunctionTag*) {
    static const auto processStart = std::chrono::system_clock::now().time_since_epoch().count();
    return std::to_string(processStart) + "." + std::to_string(currentSession->load());
}
int32_t Capabilities(RE::StaticFunctionTag*) {
    return MHS_CAP_ORIGINAL_FACE_PARTS | MHS_CAP_EXPLICIT_HAIR_FIT | MHS_CAP_SKIN_CHANGED;
}

int32_t Submit(RE::StaticFunctionTag*, int32_t operation, int32_t actor, RE::BSFixedString pack,
               int32_t part, RE::BSFixedString key, int32_t index) {
    const auto session = currentSession->load();
    MHS_Request request{};
    if (index < 0 || part < 0 || pack.size() >= sizeof(request.pack) || key.size() >= sizeof(request.key))
        return -static_cast<int32_t>(MHS_BAD_ARGUMENT);
    request.size = sizeof(request);
    request.operation = static_cast<uint32_t>(operation);
    request.actor = static_cast<uint32_t>(actor);
    request.part = static_cast<uint32_t>(part);
    request.index = static_cast<uint32_t>(index);
    if (!pack.empty()) std::memcpy(request.pack, pack.c_str(), pack.size());
    if (!key.empty()) std::memcpy(request.key, key.c_str(), key.size());
    const auto ticket = results.NewTicket();
    auto* pending = new (std::nothrow) Pending{session, ticket};
    if (!pending) return -static_cast<int32_t>(MHS_INTERNAL_ERROR);
    const auto status = submitForSession(&request, OnCompleted, pending, session);
    if (status != MHS_OK) {
        delete pending;
        return -static_cast<int32_t>(status);
    }
    return ticket;
}

std::vector<std::string> ReadResult(RE::StaticFunctionTag*, int32_t ticket) {
    auto value = results.Find(currentSession->load(), ticket);
    if (!value) return {};
    return {std::to_string(value->status), std::to_string(static_cast<int32_t>(value->actor)),
        value->pack, value->key, value->name, std::to_string(value->total), std::to_string(value->assigned),
        std::to_string(value->geometry_active), std::to_string(value->material_active)};
}

bool Bind(RE::BSScript::IVirtualMachine* vm) {
    if (!vm) return false;
    vm->RegisterFunction("GetVersion", scriptName, Version);
    vm->RegisterFunction("GetSessionId", scriptName, SessionId);
    vm->RegisterFunction("GetCapabilities", scriptName, Capabilities);
    vm->RegisterFunction("Submit", scriptName, Submit);
    vm->RegisterFunction("ReadResult", scriptName, ReadResult);
    return true;
}
}

bool Install(const std::atomic<uint64_t>& session, SubmitForSession submit) {
    currentSession = &session;
    submitForSession = submit;
    const auto* papyrus = SKSE::GetPapyrusInterface();
    return papyrus && papyrus->Register(Bind);
}
}
