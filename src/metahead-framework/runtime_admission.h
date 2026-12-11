#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace metahead::startup {
using Version=std::array<std::uint16_t,4>;
enum class Profile { se,ae,gog,modern,unsupportedStore,unsupportedVersion,editor };
constexpr Profile profile(Version v,bool isEditor=false) noexcept {
    if (isEditor) return Profile::editor;
    if (v[0]!=1) return Profile::unsupportedVersion;
    if (v[3]>1 || (v[1]==6 && v[2]==678)) return Profile::unsupportedStore;
    if (v[1]==5 && v[2]>=97 && v[3]==0) return Profile::se;
    if (v[1]==6 && v[2]>=317) {
        // SKSE's packed fourth nibble is a storefront discriminator. Two GOG
        // releases reuse the executable's ordinary file-version suffix zero.
        if (v[2]==659 || v[2]==1179) return v[3]==1 ? Profile::gog : Profile::unsupportedStore;
        if (v[3]==1) return Profile::unsupportedStore;
        return Profile::ae;
    }
    if (v[1]==7 && (v[2]==99 || v[2]==104) && v[3]==0) return Profile::modern;
    return Profile::unsupportedVersion;
}
constexpr bool admitted(Profile p) noexcept {
    return p==Profile::se || p==Profile::ae || p==Profile::gog || p==Profile::modern;
}
constexpr bool matchesFile(Version packed,Version file) noexcept {
    return std::equal(packed.begin(),packed.begin()+3,file.begin());
}

enum class Activation { started,missingTasks,missingSerialization,missingMessaging,sceneUnavailable };
template<class InstallScene,class Commit>
Activation activate(bool tasks,bool serialization,bool messaging,InstallScene installScene,Commit commit) {
    if (!tasks) return Activation::missingTasks;
    if (!serialization) return Activation::missingSerialization;
    if (!messaging) return Activation::missingMessaging;
    if (!installScene()) return Activation::sceneUnavailable;
    commit();
    return Activation::started;
}
inline std::string addressLibraryName(Version file) {
    std::string name=file[1]<6 ? "version-" : "versionlib-";
    for (std::size_t i=0;i<file.size();++i) {
        if (i) name+='-';
        name+=std::to_string(file[i]);
    }
    return name+".bin";
}

// Public CommonLib identifiers for the input manager, HUD, cursor, FaceGen
// node and the three character assembly services used by both runtime paths.
constexpr std::array<std::uint64_t,7> sceneEntries(Version file) {
    return file[1]==5 ? std::array<std::uint64_t,7>{516574,268816,268567,252410,26466,514182,26259} :
                        std::array<std::uint64_t,7>{402776,215362,215246,200333,27061,400331,26838};
}

enum class DatabaseStatus { ready,missing,unreadable,wrongFormat,wrongVersion,malformed,missingEntries };
constexpr const char* describe(DatabaseStatus s) {
    switch (s) {
    case DatabaseStatus::ready:return "ready";
    case DatabaseStatus::missing:return "missing";
    case DatabaseStatus::unreadable:return "unreadable";
    case DatabaseStatus::wrongFormat:return "wrong-format";
    case DatabaseStatus::wrongVersion:return "wrong-file-version";
    case DatabaseStatus::malformed:return "invalid-or-truncated";
    case DatabaseStatus::missingEntries:return "missing-required-entries";
    }
    return "unknown";
}

// Check the distribution file before CommonLib initializes its fatal-on-error
// singleton. This reads only file metadata and entry presence. It never
// publishes addresses or writes to the game. COM/SKSE objects are not needed.
constexpr std::uint64_t textureSetService(Version version) {return version[1]==5 ? 99886u : 107172u;}
struct AddressAvailability {
    // The highest optional CommonLib ID the framework queries is the SE graphics frame counter.
    static constexpr std::uint64_t lastId = 524998;
    Version version{};
    std::vector<std::uint64_t> bits;

    bool has(std::uint64_t id) const noexcept {
        return id / 64 < bits.size() && (bits[id / 64] & (std::uint64_t{1} << (id % 64))) != 0;
    }
    bool portraitLights() const noexcept {
        const auto ids = version[1] == 5 ? std::array{513211u,69583u,17224u,99692u,99693u,99698u}
                                         : std::array{390951u,70967u,17626u,106326u,106327u,106332u};
        return std::ranges::all_of(ids, [this](auto id){ return has(id); });
    }
};
// Published before any SKSE callbacks. No subsequent asset request reopens the database.
inline AddressAvailability installedServices;
inline DatabaseStatus checkAddressLibrary(const std::filesystem::path& path,Version file,
                                          std::span<const std::uint64_t> required={},bool* receiverFactory=nullptr,
                                          AddressAvailability* services=nullptr) {
    if (receiverFactory) *receiverFactory=false;
    if (services) *services = {};
    const auto factoryId=textureSetService(file);
    std::error_code ec;
    const auto size=std::filesystem::file_size(path,ec);
    if (ec) return ec==std::errc::no_such_file_or_directory ? DatabaseStatus::missing : DatabaseStatus::unreadable;
    if (size<32 || size>64u*1024u*1024u) return DatabaseStatus::malformed;
    std::ifstream input(path,std::ios::binary);
    if (!input) return DatabaseStatus::unreadable;
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(size));
    if (!input.read(reinterpret_cast<char*>(raw.data()),static_cast<std::streamsize>(raw.size()))) return DatabaseStatus::unreadable;
    auto word=[&](std::size_t pos) {std::uint32_t v=0;std::memcpy(&v,raw.data()+pos,4);return v;};
    const auto format=word(0);
    if (format!=(file[1]<6 ? 1u : file[1]==6 ? 2u : 5u)) return DatabaseStatus::wrongFormat;
    for (unsigned i=0;i<4;++i) if (word(4+4*i)!=file[i]) return DatabaseStatus::wrongVersion;
    AddressAvailability foundServices;
    if (services) {
        foundServices.version = file;
        foundServices.bits.resize(AddressAvailability::lastId / 64 + 1);
    }
    auto mark = [&](std::uint64_t id) {
        if (id <= AddressAvailability::lastId) foundServices.bits[id / 64] |= std::uint64_t{1} << (id % 64);
    };
    if (format==5) {
        if (size<96 || word(84)!=8 || word(88)!=0) return DatabaseStatus::malformed;
        const auto count=word(92);
        if (!count || size!=96+4ull*count) return DatabaseStatus::malformed;
        for (auto id:required)
            if (id>=count || !word(96+static_cast<std::size_t>(id)*4)) return DatabaseStatus::missingEntries;
        if (services) {
            const auto checked = std::min<std::uint64_t>(count, AddressAvailability::lastId + 1);
            for (std::uint64_t id=0; id<checked; ++id) if (word(96+static_cast<std::size_t>(id)*4)) mark(id);
            *services = std::move(foundServices);
        }
        if (receiverFactory && factoryId<count) *receiverFactory=word(96+static_cast<std::size_t>(factoryId)*4)!=0;
        return DatabaseStatus::ready;
    }
    const auto nameLength=word(20);
    if (!nameLength || nameLength>4096 || size<32ull+nameLength) return DatabaseStatus::malformed;
    if (word(24+nameLength)!=8) return DatabaseStatus::malformed;
    const auto count=word(28+nameLength);
    std::size_t pos=32+nameLength;
    if (!count || count>size-pos) return DatabaseStatus::malformed;
    std::vector<bool> found(required.size());
    const bool indexed = services && std::ranges::all_of(required, [](auto id){ return id <= AddressAvailability::lastId; });
    std::uint64_t id=0;
    constexpr std::array<std::uint8_t,8> widths{8,0,1,1,2,2,2,4};
    for (std::uint32_t i=0;i<count;++i) {
        if (pos>=size) return DatabaseStatus::malformed;
        const auto tag=raw[pos++];
        const auto encoding=tag&15;
        if (encoding>=widths.size()) return DatabaseStatus::malformed;
        const auto idSize=widths[encoding], offsetSize=widths[(tag>>4)&7];
        if (idSize+offsetSize>size-pos) return DatabaseStatus::malformed;
        std::uint64_t value=0;
        std::memcpy(&value,raw.data()+pos,idSize);
        if (encoding==1 || encoding==2 || encoding==4) {
            const auto increment=encoding==1 ? 1u : value;
            if (UINT64_MAX-id<increment) return DatabaseStatus::malformed;
            id+=increment;
        } else if (encoding==3 || encoding==5) {
            if (id<value) return DatabaseStatus::malformed;
            id-=value;
        } else id=value;
        if (services) mark(id);
        if (!indexed) for (std::size_t k=0;k<required.size();++k) if (id==required[k]) found[k]=true;
        if (receiverFactory && id==factoryId) *receiverFactory=true;
        pos+=idSize+offsetSize;
    }
    if (pos!=size) return DatabaseStatus::malformed;
    const bool ready = indexed ? std::ranges::all_of(required,[&](auto id){return foundServices.has(id);})
                               : std::ranges::find(found,false)==found.end();
    if (ready && services) *services = std::move(foundServices);
    return ready ? DatabaseStatus::ready : DatabaseStatus::missingEntries;
}
}

