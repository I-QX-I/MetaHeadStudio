#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace metahead {
enum class PortraitPause { Waiting, Editing, HandOff, Lost };

inline PortraitPause CheckPortraitPause(bool onStack, unsigned pauseCount, bool alreadyAcquired,
                                       std::uint64_t waitMs) noexcept {
    if (pauseCount > (onStack ? 1u : 0u)) return PortraitPause::HandOff;
    if (onStack && pauseCount == 1) return PortraitPause::Editing;
    return alreadyAcquired || waitMs > 1000 ? PortraitPause::Lost : PortraitPause::Waiting;
}

// A skinned vertex is drawn as liveJoint * bind * vertex. Cancel the provider's
// actual pose at draw time, even if it republished the previous pose after animation.
template<class Transform>
Transform PortraitHairBind(const Transform& inverseLive, const Transform& desired, const Transform& original) {
    return inverseLive * desired * original;
}

template<class Transform>
Transform PortraitJointFromBind(const Transform& meshToHead,const Transform& boneToMesh) {
    return meshToHead * boneToMesh;
}

// NiMatrix3::MakeRotation uses the opposite sign to the usual column-vector
// Rodrigues formulation. Turn the rest vector toward the simulated tip.
inline float PortraitHairSwingAngle(float crossLength,float dot) noexcept {
    return -std::min(.45f,std::atan2(crossLength,dot));
}

// Exact underdamped spring response to a stationary target over one frame.
struct HairSpringStep {
    float position, velocity, acceleration, decay;
    explicit HairSpringStep(float dt) {
        constexpr float omega = 14.f, damping = 7.f;
        const float frequency = std::sqrt(omega*omega - damping*damping);
        const float t = std::clamp(dt, 0.f, .25f);
        const float envelope = std::exp(-damping*t);
        const float sine = envelope*std::sin(frequency*t)/frequency;
        const float cosine = envelope*std::cos(frequency*t);
        position = cosine + damping*sine;
        velocity = sine;
        acceleration = -omega*omega*sine;
        decay = cosine - damping*sine;
    }
    template<class T> void Follow(T& point,T& speed,const T& target) const {
        const auto offset = point-target;
        point = target + offset*position + speed*velocity;
        speed = offset*acceleration + speed*decay;
    }
};

struct PortraitChannel {
    std::array<float, 64> before{}, applied{};
    std::uint32_t count = 0;
    const float* storage = nullptr;

    void Restore(float* values, std::uint32_t size) const noexcept {
        if (values != storage || size != count || size > before.size()) return;
        for (std::size_t i=0; i<size; ++i)
            if (values[i] == applied[i]) values[i] = before[i];
    }
};
}
