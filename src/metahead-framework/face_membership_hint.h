#pragma once
#include <cstdint>

namespace metahead_fw {

// Negative lookup for face callbacks. A collision only sends the caller to its
// existing locked pointer/owner check. No pointers are dereferenced by this filter.
constexpr std::uint64_t FaceAddressBit(std::uintptr_t address) noexcept {
    return address ? std::uint64_t{1} << (((address>>4) ^ (address>>11) ^ (address>>18)) & 63u) : 0;
}

template<class Slots,class Address> std::uint64_t FaceMembershipBits(const Slots& slots,Address address) noexcept {
    std::uint64_t bits=0;
    for (const auto& slot:slots) bits|=FaceAddressBit(address(slot));
    return bits;
}

}
