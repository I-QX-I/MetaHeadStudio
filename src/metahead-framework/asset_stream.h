#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <vector>

namespace metahead_fw {

enum class AssetRead { complete, empty, error, tooLarge };
inline constexpr std::size_t assetReadBlock = 256u * 1024u;
inline constexpr std::size_t assetReadLimit = 128u * 1024u * 1024u;

// Count bytes actually returned by the selected resource provider. Even a successful
// short read may be followed by more data or by a decompression error.
template<class Read, class Consume>
AssetRead visitAssetStream(Read& read, Consume consume, std::size_t limit) {
    try {
        auto block = std::make_unique_for_overwrite<std::uint8_t[]>(assetReadBlock);
        std::size_t total = 0;
        for (;;) {
            std::uint64_t got = 0;
            if (!read(block.get(), assetReadBlock, got)) return AssetRead::error;
            if (!got) return total ? AssetRead::complete : AssetRead::empty;
            if (got > assetReadBlock || got > limit - total) return AssetRead::tooLarge;
            consume(block.get(), static_cast<std::size_t>(got));
            total += static_cast<std::size_t>(got);
        }
    } catch (const std::bad_alloc&) {
        return AssetRead::error;
    }
}

template<class Read>
AssetRead readAssetStream(std::vector<std::uint8_t>& output, std::uint64_t sizeHint,
                          Read read, std::size_t limit = assetReadLimit) {
    output.clear();
    const auto result = visitAssetStream(read, [&](const std::uint8_t* data, std::size_t count) {
        if (output.empty() && count == assetReadBlock && sizeHint > count && sizeHint <= limit) {
            output.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(sizeHint, 8u * 1024u * 1024u)));
        }
        output.insert(output.end(), data, data + count);
    }, limit);
    if (result != AssetRead::complete) output.clear();
    return result;
}

struct AssetInspection {
    std::array<std::uint8_t, 128> header{};
    std::size_t bytes{};

    void append(const std::uint8_t* data, std::size_t count) {
        if (bytes < header.size())
            std::copy_n(data, std::min(count, header.size() - bytes), header.begin() + bytes);
        bytes += count;
    }
};

// For the game's identified loose-file provider only. Check both ends of this same opened
// stream. Archives and third-party providers still read through EOF to validate decompression.
template<class Read, class Seek>
AssetRead inspectLooseAsset(AssetInspection& result, std::uint64_t size, Read read, Seek seek,
                            std::size_t limit = assetReadLimit) {
    result = {};
    if (size > limit) return AssetRead::tooLarge;
    AssetInspection candidate;
    const auto headerSize = std::min<std::uint64_t>(size, candidate.header.size());
    std::uint64_t offset = 0, got = 0;
    while (offset < headerSize) {
        const auto request = headerSize - offset;
        if (!read(candidate.header.data() + offset, static_cast<std::size_t>(request), got) ||
            !got || got > request) return AssetRead::error;
        offset += got;
    }
    std::uint8_t tail{};
    if (size > headerSize && (!seek(size - 1) || !read(&tail, 1, got) || got != 1)) return AssetRead::error;
    if (!read(&tail, 1, got) || got) return AssetRead::error;
    if (!size) return AssetRead::empty;
    candidate.bytes = static_cast<std::size_t>(size);
    result = candidate;
    return AssetRead::complete;
}

template<class Read>
AssetRead inspectAssetStream(AssetInspection& result, Read read, std::size_t limit = assetReadLimit) {
    result = {};
    const auto status = visitAssetStream(read, [&](const std::uint8_t* data, std::size_t count) {
        result.append(data, count);
    }, limit);
    if (status != AssetRead::complete) result = {};
    return status;
}

struct LooseAssetStamp {
    std::uint64_t size{}, modified{};
    bool operator==(const LooseAssetStamp&) const = default;
};

template<class Stat, class Read, class Seek, class Reopen>
AssetRead inspectOpenedAsset(AssetInspection& info, bool knownLoose, Stat stat, Read read, Seek seek,
                             Reopen reopen, std::size_t limit=assetReadLimit) {
    if (knownLoose) {
        if (const auto stamp=stat()) {
            const auto result=inspectLooseAsset(info,stamp->size,read,seek,limit);
            if ((result==AssetRead::complete || result==AssetRead::empty) && stat()==stamp) return result;
            if (!seek(0)) {
                info={};
                return reopen();
            }
        }
    }
    return inspectAssetStream(info,read,limit);
}

} // namespace metahead_fw
