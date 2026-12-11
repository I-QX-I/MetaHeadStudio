#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace metahead {
// Native events preserve short taps. Windows state polling fills gaps while
// a modal UI or gamepad-to-keyboard input mode suppresses native delivery.
struct StudioPadButtons {
    std::uint16_t held = 0;
    std::array<std::uint64_t,4> repeatAt{};
    template<class Send>
    void button(unsigned code, bool down, std::uint64_t now, Send&& send) {
        if (!code || code > 0x8000 || (code & (code-1))) return;
        const bool changed = down != ((held & code) != 0);
        if (down) held |= static_cast<std::uint16_t>(code);
        else held &= ~static_cast<std::uint16_t>(code);
        if (changed) send(code,down);
        if (code > 8) return;
        const auto i = code==1 ? 0 : code==2 ? 1 : code==4 ? 2 : 3;
        if (changed || !down) repeatAt[i] = down ? now+320 : 0;
        else if (now >= repeatAt[i]) { send(code,true); repeatAt[i]=now+85; }
    }
    template<class Send>
    void sample(std::uint16_t buttons,std::uint64_t now,Send&& send) {
        for (unsigned bit=1;bit<=0x8000;bit<<=1)
            if ((held|buttons)&bit) button(bit,(buttons&bit)!=0,now,send);
    }
    static float axis(float v,float dz=.18f) {
        if (!std::isfinite(v) || std::abs(v)<=dz) return 0.f;
        return std::copysign(std::min(1.f,(std::abs(v)-dz)/(1.f-dz)),v);
    }
};
}
