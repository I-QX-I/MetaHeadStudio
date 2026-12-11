#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include <rapidjson/document.h>

namespace metahead_fw {
inline constexpr char kResourceSchema[] = "metahead-pack/7";
inline constexpr char kResourceCarrier[] = "MetaHeadStudioParts.esp";
inline constexpr std::uint32_t kResourceFirst = 0x800;
inline constexpr std::uint32_t kResourceCapacity = 0x800;
// Cap private records per single pack so one manifest cannot monopolize the
// shared 2,048-record pool (official heads use ~36-37 records).
inline constexpr std::uint32_t kMaxPackResourceParts = 256u;
// Sculpt bind tables store a node name in a 32-byte field with a terminator.
inline constexpr std::size_t kMaxSculptNodeName = 31;

// CON, PRN, AUX, NUL, COM1-9 and LPT1-9 name devices on Windows. A pack ID or
// node name that equals one would turn the built mesh path into a device path.
inline bool IsWindowsReservedName(std::string_view name) noexcept {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    if (name.size() != 3 && name.size() != 4) return false;
    std::string n;
    for (char c : name) n.push_back(lower(c));
    if (n == "con" || n == "prn" || n == "aux" || n == "nul") return true;
    return n.size() == 4 && (n.starts_with("com") || n.starts_with("lpt")) && n[3] >= '1' && n[3] <= '9';
}

struct ResourcePart {
    std::uint32_t key{}, kind{};
    std::string node;
    bool morph{}, extra{};
    std::vector<std::uint32_t> children;
};
using ResourceGraph = std::map<std::uint32_t, ResourcePart>;
using ResourceSlots = std::map<std::uint32_t, std::uint32_t>;

struct ResourcePartRequest {
    const std::string& owner;
    const std::string& gender;
    const ResourceGraph& graph;
    std::uint32_t root;
};

struct ResourceBinding {
    std::uint32_t slot{},kind{};
    std::uint8_t flags{};
    std::string node, mesh, morph;
    std::vector<std::uint32_t> children;
};

inline std::vector<ResourceBinding> ResourceBindings(const std::string& pack, const std::string& gender,
    const ResourceGraph& graph,const ResourceSlots& additions,const ResourceSlots& existing) {
    std::vector<ResourceBinding> rows;
    rows.reserve(additions.size());
    for (const auto& [key,slot]:additions) {
        const auto& part=graph.at(key);
        auto& b=rows.emplace_back();
        b.slot=slot;
        b.kind=part.kind;
        b.flags=static_cast<std::uint8_t>((gender=="male" ? 2 : 4) | (part.extra ? 8 : 0));
        b.node=part.node;
        const auto base="MetaHeadPacks\\"+pack+"\\"+part.node;
        b.mesh=base+".nif";
        if (part.morph) b.morph=base+".tri";
        for (auto child:part.children) {
            const auto next=additions.find(child);
            b.children.push_back(next!=additions.end() ? next->second : existing.at(child));
        }
    }
    return rows;
}

inline bool VisitResourceParts(const ResourceGraph& graph, std::uint32_t key,
                               std::set<std::uint32_t>& path, std::set<std::uint32_t>& seen) {
    auto it = graph.find(key);
    if (it == graph.end() || path.contains(key) || path.size() > 8) return false;
    if (!seen.insert(key).second) return true;
    if (seen.size() > 120) return false;
    path.insert(key);
    for (auto child : it->second.children)
        if (!VisitResourceParts(graph, child, path, seen)) return false;
    path.erase(key);
    return true;
}

inline bool ParseResourceGraph(const rapidjson::Value& manifest, ResourceGraph& graph) {
    if (!manifest.HasMember("resource_parts") || !manifest["resource_parts"].IsArray()) return false;
    const auto rows = manifest["resource_parts"].GetArray();
    if (rows.Empty() || rows.Size() > kMaxPackResourceParts) return false;
    std::set<std::string> names;
    for (const auto& item : rows) {
        if (!item.IsObject() || !item.HasMember("key") || !item["key"].IsUint() ||
            !item.HasMember("kind") || !item["kind"].IsUint() || !item.HasMember("node") ||
            !item["node"].IsString() || !item.HasMember("morph") || !item["morph"].IsBool() ||
            !item.HasMember("extra") || !item["extra"].IsArray()) return false;
        ResourcePart part;
        part.key=item["key"].GetUint();
        part.kind=item["kind"].GetUint();
        part.node.assign(item["node"].GetString(),item["node"].GetStringLength());
        part.morph=item["morph"].GetBool();
        if (!part.key || part.key>0xffffff || part.kind>6 || part.node.empty() || part.node.size()>63 ||
            IsWindowsReservedName(part.node)) return false;
        std::string lower;
        for (char c : part.node) {
            if (!((c>='A' && c<='Z') || (c>='a' && c<='z') || (c>='0'&&c<='9') || c=='_' || c=='-')) return false;
            lower += c>='A' && c<='Z' ? static_cast<char>(c-'A'+'a') : c;
        }
        if (!names.insert(lower).second) return false;
        std::set<std::uint32_t> children;
        for (const auto& child : item["extra"].GetArray()) {
            if (!child.IsUint() || !children.insert(child.GetUint()).second) return false;
            part.children.push_back(child.GetUint());
        }
        if (!graph.emplace(part.key,std::move(part)).second) return false;
    }
    for (const auto& [key,part] : graph) {
        std::set<std::uint32_t> path, seen;
        if (!VisitResourceParts(graph,key,path,seen)) return false;
        for (auto child : part.children) graph.at(child).extra=true;
    }
    return true;
}

inline bool ResourceRootMatches(const ResourceGraph& graph, std::uint32_t key, std::uint32_t kind,
                                const std::vector<std::string>& nodes, bool includeRoot=false, bool exact=false) {
    auto part=graph.find(key);
    if (part==graph.end() || part->second.kind!=kind) return false;
    std::set<std::uint32_t> path, seen;
    if (!VisitResourceParts(graph,key,path,seen)) return false;
    std::set<std::string> reachable;
    for (auto k : seen) reachable.insert(graph.at(k).node);
    if (includeRoot && std::find(nodes.begin(),nodes.end(),part->second.node)==nodes.end()) return false;
    if (exact && reachable.size()!=nodes.size()) return false;
    return std::all_of(nodes.begin(),nodes.end(),[&](const auto& name){ return reachable.contains(name); });
}

// A process-local reservation. Package IDs and private keys are re-resolved on every launch.
// A failed preflight consumes no slots and never mutates an already active package.
class ResourcePartPool {
public:
    template<class PrepareAndBind>
    bool Materialize(const std::vector<ResourcePartRequest>& requests, std::uint32_t& needed, PrepareAndBind bind) {
        std::map<std::string,ResourceSlots> pending;
        std::vector<const ResourcePartRequest*> owners;
        needed=0;
        for (const auto& request:requests) {
            if (Slot(request.owner,request.root)) continue;
            auto [group,first]=pending.try_emplace(request.owner);
            if (first) owners.push_back(&request);
            if (group->second.contains(request.root)) continue;
            std::set<std::uint32_t> path, reachable;
            if (!VisitResourceParts(request.graph,request.root,path,reachable)) return false;
            for (auto key:reachable) {
                if (!Slot(request.owner,key) && group->second.try_emplace(key,0).second) ++needed;
            }
        }
        if (!needed) return true;
        if (needed>kResourceCapacity-used_) return false;
        auto next=kResourceFirst+used_;
        std::vector<ResourceBinding> records;
        records.reserve(needed);
        const ResourceSlots empty;
        for (const auto* owner:owners) {
            auto& slots=pending.at(owner->owner);
            for (auto& [key,slot]:slots) slot=next++;
            const auto previous=packs_.find(owner->owner);
            auto rows=ResourceBindings(owner->owner,owner->gender,owner->graph,slots,
                                       previous==packs_.end() ? empty : previous->second);
            for (auto& row:rows) records.push_back(std::move(row));
        }
        // All owners and their extra parts are prepared together. Node transfers
        // after the engine commits require no new allocations.
        if (!bind(records)) return false;
        for (auto& [owner,slots]:pending) {
            const auto previous=packs_.find(owner);
            if (previous!=packs_.end()) previous->second.merge(slots);
        }
        packs_.merge(pending);
        used_+=needed;
        return true;
    }
    std::uint32_t Slot(const std::string& pack,std::uint32_t key) const {
        auto it=packs_.find(pack);
        if (it==packs_.end()) return 0;
        auto slot=it->second.find(key);
        return slot==it->second.end() ? 0 : slot->second;
    }
    std::uint32_t Used() const {return used_;}
private:
    std::map<std::string,ResourceSlots> packs_;
    std::uint32_t used_{};
};
}
