#pragma once
#include "sha256.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")
#endif

namespace metahead {

// The face identity and fitted mesh cache use the same SHA-256 on every machine.
inline std::string DigestAssetBytes(const std::uint8_t* data, std::size_t size) {
#ifdef _WIN32
    if (size >= 4096 && size <= UINT32_MAX) {
        std::array<BYTE, 32> digest{};
        DWORD length = static_cast<DWORD>(digest.size());
        if (CryptHashCertificate2(L"SHA256", 0, nullptr, data, static_cast<DWORD>(size),
                                  digest.data(), &length) && length == digest.size()) {
            constexpr char hex[] = "0123456789abcdef";
            std::string key(digest.size() * 2, '0');
            for (std::size_t i = 0; i < digest.size(); ++i) {
                key[i * 2] = hex[digest[i] >> 4];
                key[i * 2 + 1] = hex[digest[i] & 15];
            }
            return key;
        }
    }
#endif
    return Sha256::DigestBytes(data, size);
}

} // namespace metahead
