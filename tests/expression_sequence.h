#pragma once

inline void checkExpressionSequence() {
    agy_m3::CanonicalGeometryPack pack;
    pack.header.anticlipRatios[0] = .75f;
    pack.header.anticlipRatios[1] = .45f;
    std::array<float,17> emotion{}, modifier{};
    std::array<float,16> speech{};
    auto apply = [&] { return agy_m3::SoftClampCompoundExpressions(pack,
        emotion.data(), 17, modifier.data(), 17, speech.data(), 16); };
    float lastJaw = 0.f, lastBrow = 0.f, lastSquint = 0.f;
    emotion[10] = .85f;
    emotion[4] = 1.f;
    emotion[16] = .3f;
    for (int step=0; step<=1000; ++step) {
        const float t = step / 1000.f;
        modifier = {}; speech = {};
        modifier[6] = t; modifier[12] = t;
        speech[0] = t; speech[1] = t;
        apply();
        const float jaw = .65f * speech[0] + speech[1];
        check(jaw >= lastJaw - 1e-5f && jaw <= lastJaw + .0017f && jaw + .45f * emotion[16] <= 1.18002f,
              "Speech jaw reversed or jumped across the overdrive threshold");
        check(modifier[6] >= lastBrow - 1e-5f && modifier[12] >= lastSquint - 1e-5f,
              "Compound brow or squint reversed as its input rose");
        lastJaw = jaw; lastBrow = modifier[6]; lastSquint = modifier[12];
    }
    emotion = {}; modifier = {}; speech = {};
    for (int step=0; step<=100; ++step) {
        const float seal = step / 100.f;
        speech[2] = seal; speech[0] = 1.f - seal;
        apply();
        check(std::abs(speech[0] - (1.f-seal)) < 1e-6f && speech[2] == seal,
              "Normal vowel to B/M/P crossfade changed");
    }
    speech.fill(.8f); speech[2] = 1.f; apply();
    for (int i=0; i<16; ++i) check(speech[i] == (i==2 ? 1.f : 0.f), "Held bilabial failed to seal");
    speech = {}; emotion[10] = .5f;
    modifier[0] = 1.f; modifier[1] = 1.f; modifier[8] = .9f;
    apply(); const auto held = modifier;
    for (int frame=0; frame<144; ++frame) apply();
    check(modifier == held, "Held eye expression or gaze accumulated scene-pass corrections");
    modifier = {}; emotion = {};
    check(!apply(), "Facial animation failed to return to neutral");
}
