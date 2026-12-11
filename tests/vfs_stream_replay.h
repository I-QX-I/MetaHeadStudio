#pragma once
#include "../src/metahead-framework/asset_stream.h"
#include <initializer_list>
#include <limits>

inline void checkAssetStreamReads() {
    using metahead_fw::AssetRead;
    struct Step { std::size_t bytes; bool ok; };
    constexpr std::size_t block = 256u * 1024u;
    auto replay = [](std::initializer_list<Step> steps, std::uint64_t hint, std::size_t limit,
                     AssetRead expected, std::size_t expectedBytes) {
        auto current = steps.begin();
        std::size_t position = 0;
        std::vector<std::uint8_t> bytes{0xff}; // callers may reuse a previous result
        auto read = [&](std::uint8_t* buffer, std::size_t request, std::uint64_t& got) {
                check(current != steps.end(), "VFS read continued after a terminal result");
                const Step step = *current++;
                for (std::size_t i = 0; i < std::min(request, step.bytes); ++i)
                    buffer[i] = static_cast<std::uint8_t>((position + i) % 251);
                position += step.bytes;
                got = step.bytes;
                return step.ok;
            };
        auto result = metahead_fw::readAssetStream(bytes, hint, read, limit);
        check(current == steps.end() && result == expected, "Full byte stream did not reach expected status");
        current = steps.begin();
        position = 0;
        metahead_fw::AssetInspection info;
        info.bytes = 55;
        auto inspected = metahead_fw::inspectAssetStream(info, read, limit);
        check(inspected == expected && info.bytes == expectedBytes &&
              std::equal(bytes.begin(), bytes.begin() + std::min(bytes.size(), info.header.size()), info.header.begin()),
              "Header-only retention changed the complete-stream validation");
        check(current == steps.end() && result == expected && bytes.size() == expectedBytes,
              "VFS completion, byte count or error recovery mismatch");
        for (std::size_t i = 0; i < bytes.size(); ++i)
            if (bytes[i] != static_cast<std::uint8_t>(i % 251))
                check(false, "VFS successful read lost or reordered bytes");
    };
    replay({{2,true},{1,true},{3,true},{0,true}}, 3, 12, AssetRead::complete, 6);
    replay({{0,true}}, 100, 12, AssetRead::empty, 0);
    replay({{3,true},{2,false}}, 5, 12, AssetRead::error, 0);
    replay({{3,true},{0,false}}, 3, 12, AssetRead::error, 0);
    replay({{4,false}}, 4, 12, AssetRead::error, 0);
    replay({{3,true},{2,true},{0,true}}, 100, 5, AssetRead::complete, 5);
    replay({{3,true},{3,true}}, 6, 5, AssetRead::tooLarge, 0);
    replay({{block+1,true}}, 0, 2*block, AssetRead::tooLarge, 0);
    replay({{60,true},{90,true},{13,true},{0,true}}, 163, 163, AssetRead::complete, 163);
    replay({{128,true},{3,false}}, 131, 131, AssetRead::error, 0);
    auto loose = [&](std::size_t actual,std::uint64_t reported,bool allowSeek) {
        std::size_t position=0,transferred=0;
        auto read=[&](std::uint8_t* dst,std::size_t count,std::uint64_t& got) {
            got=std::min({count,actual-position,std::size_t(19)});
            for (std::size_t i=0;i<got;++i) dst[i]=static_cast<std::uint8_t>((position+i)%251);
            position+=got; transferred+=got;
            return true;
        };
        auto seek=[&](std::uint64_t at) {
            if (!allowSeek || at>=actual) return false;
            position=static_cast<std::size_t>(at); return true;
        };
        metahead_fw::AssetInspection info;
        const auto result=metahead_fw::inspectLooseAsset(info,reported,read,seek,100000);
        if (result==AssetRead::complete) {
            check(info.bytes==actual && transferred<=129,"Loose resource verification read beyond its two samples");
            for (std::size_t i=0;i<std::min(actual,info.header.size());++i)
                check(info.header[i]==i%251,"Wrong header from fragmented loose stream");
        } else check(info.bytes==0,"Partial loose resource accepted");
        return result;
    };
    check(loose(14,14,true)==AssetRead::complete && loose(4096,4096,true)==AssetRead::complete &&
          loose(0,0,true)==AssetRead::empty && loose(4,0,true)==AssetRead::error &&
          loose(4096,4077,true)==AssetRead::error && loose(4096,4111,true)==AssetRead::error &&
          loose(4096,4096,false)==AssetRead::error && loose(4096,100001,true)==AssetRead::tooLarge,
          "Loose resource extent, end-of-file or limit check failed");
    // Replace the same virtual name between opens, mutate in place between the two stats,
    // and deny seek. Each case must return the current generation or a clean failure.
    for (unsigned scenario=0;scenario<5;++scenario) {
        std::vector<std::uint8_t> file(2048,42);
        std::uint64_t cursor=0,calls=0,transferred=0,opens=0;
        auto stat=[&]() -> std::optional<metahead_fw::LooseAssetStamp> {
            ++calls;
            if (scenario==1 && calls==2) file[0]=77;
            return metahead_fw::LooseAssetStamp{file.size(),scenario==1 ? calls : 1};
        };
        auto read=[&](std::uint8_t* dst,std::size_t count,std::uint64_t& got) {
            got=std::min<std::uint64_t>({count,128,file.size()-cursor});
            if (scenario==3 && cursor==384) return false;
            std::copy_n(file.data()+cursor,got,dst); cursor+=got; transferred+=got;
            return true;
        };
        auto seek=[&](std::uint64_t at) { if (scenario==2) return false; cursor=at; return true; };
        metahead_fw::AssetInspection out;
        auto reopen=[&]{++opens;cursor=0;file[0]=99;return metahead_fw::inspectAssetStream(out,read);};
        auto run=[&]{return metahead_fw::inspectOpenedAsset(out,scenario<3,stat,read,seek,reopen);};
        const auto result=run();
        if (scenario==3) {
            check(result==AssetRead::error && out.bytes==0 && calls==0,"Archive late decoding failure was ignored");
            continue;
        }
        check(result==AssetRead::complete && out.bytes==file.size() && out.header[0]==file[0],
              "Changing or wrapped resource returned a stale header");
        check((scenario==0 ? transferred==129 : transferred>=file.size()) && opens==(scenario==2),
              "Loose resource fallback did not visit its complete active provider");
        if (scenario==0) {
            cursor=0;file.assign(831,17);
            check(run()==AssetRead::complete && out.header[0]==17 && out.bytes==831,"Same virtual path reused stale metadata");
        }
    }
    for (auto hint : {std::uint64_t{0}, std::uint64_t{7}, std::uint64_t{2*block},
                      std::numeric_limits<std::uint64_t>::max()})
        replay({{block,true},{2,true},{0,true}}, hint, 2*block, AssetRead::complete, block+2);
    std::vector<std::uint8_t> bytes;
    for (std::size_t size : {0u,63u,64u,4095u,4096u,65539u}) {
        std::vector<std::uint8_t> positions(size);
        for (std::size_t i=0;i<size;++i) positions[i]=static_cast<std::uint8_t>(i%251);
        check(metahead::DigestAssetBytes(positions.data(),size)==metahead::Sha256::DigestBytes(positions.data(),size),
              "Game asset digest differs from the portable SHA-256");
    }
    unsigned calls = 0;
    const auto result = metahead_fw::readAssetStream(bytes, 0,
        [&](std::uint8_t* buffer, std::size_t, std::uint64_t& got) {
            if (++calls == 2) throw std::bad_alloc{};
            buffer[0] = 1;
            got = 1;
            return true;
        });
    check(result == AssetRead::error && bytes.empty() && calls == 2, "VFS allocation failure left partial bytes");
}
