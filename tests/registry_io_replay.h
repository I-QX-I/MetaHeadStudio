#pragma once
#include <chrono>

struct RegistryIoProbe {
    std::filesystem::path data;
    std::uint64_t bytesRead{}, retainedBytes{}, inspectedBytes{};
    unsigned fullFiles{}, inspectedFiles{};

    template<class Receive>
    bool visit(const std::string& key, Receive receive) {
        const auto path=data/key;
        struct File { HANDLE h; ~File(){if (h!=INVALID_HANDLE_VALUE) CloseHandle(h);} };
        File file{CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
        if (file.h==INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.h,&size) || size.QuadPart<0) return false;
        auto read = [&](std::uint8_t* dst, std::size_t count, std::uint64_t& got) {
            DWORD readBytes{};
            const bool ok=ReadFile(file.h,dst,static_cast<DWORD>(count),&readBytes,nullptr)!=FALSE;
            got=readBytes;
            bytesRead += got;
            return ok;
        };
        auto seek=[&](std::uint64_t offset) {
            LARGE_INTEGER position{};
            position.QuadPart=static_cast<LONGLONG>(offset);
            return SetFilePointerEx(file.h,position,nullptr,FILE_BEGIN)!=FALSE;
        };
        auto stat=[&]() -> std::optional<metahead_fw::LooseAssetStamp> {
            BY_HANDLE_FILE_INFORMATION current{};
            if (!GetFileInformationByHandle(file.h,&current)) return {};
            return metahead_fw::LooseAssetStamp{(std::uint64_t(current.nFileSizeHigh)<<32)|current.nFileSizeLow,
                (std::uint64_t(current.ftLastWriteTime.dwHighDateTime)<<32)|current.ftLastWriteTime.dwLowDateTime};
        };
        return receive(read, static_cast<std::uint64_t>(size.QuadPart),seek,stat) == metahead_fw::AssetRead::complete;
    }

    bool full(const std::string& key, std::vector<std::uint8_t>& out) {
        out.clear();
        ++fullFiles;
        const bool ok = visit(key, [&](auto& read, auto hint, auto&,auto&) { return metahead_fw::readAssetStream(out,hint,read); });
        retainedBytes += out.size();
        return ok;
    }

    bool inspect(const std::string& key, metahead_fw::AssetInspection& out, bool loose=false) {
        out = {};
        ++inspectedFiles;
        const bool ok = visit(key, [&](auto& read, auto, auto& seek,auto& stat) {
            return metahead_fw::inspectOpenedAsset(out,loose,stat,read,seek,[&] {
                const bool retried=visit(key,[&](auto& fresh,auto,auto&,auto&){ return metahead_fw::inspectAssetStream(out,fresh); });
                return retried ? metahead_fw::AssetRead::complete : metahead_fw::AssetRead::error;
            });
        });
        inspectedBytes += out.bytes;
        retainedBytes += std::min(out.bytes,out.header.size());
        return ok;
    }
};

inline int checkRegistryIo(const fs::path& data) {
    using Registry = metahead_fw::MultiPackRegistry;
    std::vector<double> samples[3];
    double first[3]{};
    RegistryIoProbe stats[3]{{data},{data},{data}};
    std::vector<std::string> baseline;
    for (unsigned round = 0; round < 8; ++round) {
        for (unsigned slot = 0; slot < 3; ++slot) {
            const unsigned mode = (slot + round) % 3;
            RegistryIoProbe io{data};
            Registry registry;
            Registry::VirtualInspectorFn inspect;
            if (mode) inspect = [&](auto& path, auto& result) { return io.inspect(path,result,mode==2); };
            std::string err;
            auto start = Clock::now();
            check(registry.InitializeFromVFS([&](auto& path,auto& bytes) { return io.full(path,bytes); },
                err,data / "SKSE/Plugins/MetaHeadPacks",inspect),err);
            double ms = std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            std::vector<std::string> values = registry.rejectedPackWarnings;
            for (const auto& e : registry.entries) values.push_back(e.packId+" "+e.faceNifSha256+" "+e.author+" "+e.authorZh);
            check(!registry.entries.empty(),"Expected installed release heads in registry I/O replay");
            if (!round && !slot) baseline = values;
            check(values == baseline,"Admission changed across registry I/O modes");
            if (round) samples[mode].push_back(ms); else first[mode]=ms;
            stats[mode] = io;
        }
    }
    check(stats[0].bytesRead == stats[1].bytesRead && stats[1].retainedBytes < stats[0].retainedBytes &&
          stats[1].inspectedFiles > 0 && stats[1].inspectedBytes==stats[2].inspectedBytes &&
          stats[1].retainedBytes==stats[2].retainedBytes && stats[2].bytesRead<stats[1].bytesRead,
          "Registry providers disagreed on admission, asset dimensions or retained headers");
    const char* labels[]{"full","streamed","loose"};
    for (unsigned i=0; i<3; ++i) {
        std::sort(samples[i].begin(),samples[i].end());
        auto& io=stats[i];
        std::cout << (i ? "," : "{") << "\"" << labels[i] << "\":{" << "\"first_ms\":" << first[i] << ","
                  << "\"bytes_read\":" << io.bytesRead << ",\"bytes_retained_or_copied\":" << io.retainedBytes
                  << ",\"files_read_in_full\":" << io.fullFiles << ",\"files_inspected\":" << io.inspectedFiles
                  << ",\"ms_samples_sorted\":[";
        for (std::size_t j=0;j<samples[i].size();++j) std::cout << (j ? "," : "") << samples[i][j];
        std::cout << "],\"median_ms\":" << samples[i][samples[i].size()/2] << "}";
    }
    std::cout << "}\n";
    return 0;
}
