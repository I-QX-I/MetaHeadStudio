#pragma once
// ============================================================================
// AGY-M2 D3D11 Compute Shader Suite (Shader Model 5.0 / cs_5_0)
//   1. SniffBodyStatsCS      : Zero-readback GPU OKLab / Specular / Soft stats
//   2. BuildBodyLowFreqCS    : 128x128 linear-light low-frequency body shading
//   3. ComposeHeadMips0CS    : OKLab skin transfer + BrowAtlas (4 styles + RGB)
//                              + VanillaFaceUV tattoo projection + Builtin decals
//                              + Body [Ovl*] cross-neck tattoo bridge
//                              + Quaternion _msn->Tangent neck normal transport
//                              + Flag-adaptive (_s.r / _n.a) gloss seam bridge
//   4. DownsampleMipCS       : Linear-light RGB & vector-normalized Normal mips
//   5. CompressBC7Mode6CS    : Real-time 128-bit BC7 Mode-6 hardware compressor
// ============================================================================

namespace agy_m2 {

static constexpr const char* kAgyM2ComputeHlsl = R"HLSL(
cbuffer ComposeCB : register(b0)
{
    uint   texSize;            // 2048
    uint   neckYStart;         // 1746
    uint   neckRows;           // 302
    uint   bodyRoiCount;       // 4096

    float  metaLMed;
    float  metaAMed;
    float  metaBMed;
    float  metaLIqr;

    float3 metaSoftMed;
    uint   bodyFlags;          // bit0: reserved, bit1: bodyIsMSN, bit2: hasBodySpec, bit3: hasBodySk

    float3 actorTintRGB;       // [0..1]^3 from BSLightingShaderMaterialFacegenTint::tintColor
    uint   browStyle;          // 0..3 (0 = DiaoChan Classic Willow Brow)

    float3 browTintRGB;        // [0..1]^3 (1,1,1 = native brow pigment; or custom RGB tint)
    float  browTintStrength;   // 0.0 = native pigment, 1.0 = custom browTintRGB

    float  browOpacity;        // default 1.0 (0.0 = pure browless!)
    float  lipGlossBoost;      // default 1.0 (0.4 = matte velvet, 1.8 = wet lip gloss)
    uint   builtinDecalIdx;    // 0 = None, 1 = Huadian+TearMole, 2 = Warpaint, 3 = Crescent+Mark
    float  builtinDecalAlpha;  // default 1.0 when builtinDecalIdx > 0

    uint   numBodyOverlays;    // 0..4 active Body [Ovl*] tattoos
    uint   numFaceOverlays;    // 0..4 active Face [Ovl*] vanilla-UV tattoos
    float  bodyTatFeather;     // default 0.55 (how far up the neck body tattoos feather)
    float  skinLightnessBias;  // default 0.0 (optional OKLab dL fine-tune)

    float4 bodyOvlTintAlpha[4]; // rgb = overlay tint, a = opacity * isSRGB_sign (a<0 means SRGB srv)
    float4 faceOvlTintAlpha[4]; // rgb = overlay tint, a = opacity * isSRGB_sign
    float4 bodyOvlGlow[4];      // xyz = emissiveGlow, w = isFaceGenRGBTint (>0.5)
    float4 faceOvlGlow[4];      // xyz = emissiveGlow, w = isFaceGenRGBTint (>0.5)

    // v1.5.0 Decoupled Clean Bare Skin + 4-Layer Pore-Preserving GPU Fine Makeup
    float3 lipTintRGB;
    float  lipTintStrength;     // 0.0 = natural bare lip, >0 = satin/velvet lip tint (`CanMakeupTex.r`)
    float3 eyeshadowRGB;
    float  eyeshadowStrength;   // 0.0 = clean retouched bare eyelid, >0 = soft orbital eyeshadow (`CanMakeupTex.g`)
    float3 eyelinerRGB;
    float  eyelinerStrength;    // 0.0 = none, >0 = crisp lash-root tightliner (`CanMakeupTex.b`)
    float3 blushRGB;
    float  blushStrength;       // 0.0 = none, >0 = airy malar/apple-cheek blush (`CanMakeupTex.a`)

    // v2.0.2 Universal Body-UV Collar & Torso ROI Remapper (`CBBE/3BA/HIMBO/Vanilla` = `(1,1,0,0)`; auto-adapts `UNP/BHUNP/UBE/SAM`!)
    float4 bodyUvScaleOffset;

    // v2.2 Multi-Style Makeup, 3D Sculpted Contour/Highlight & 4-Slot Custom Makeup Interface (`0.00 .. 3.00`)
    uint4  makeupStylePack;     // x=lipStyle, y=eyeshadowStyle, z=eyelinerStyle, w=blushStyle (0..3)
    float3 noseContourRGB;
    float  noseContourStrength; // 0..3.0 (`MakeupContourAtlas2Tex.r` — 鼻梁与山根阴影)
    float3 faceContourRGB;
    float  faceContourStrength; // 0..3.0 (`MakeupContourAtlas2Tex.g` — 颧骨与下颌侧影)
    float3 underEyeRGB;
    float  underEyeStrength;    // 0..3.0 (`MakeupContourAtlas2Tex.b` — 卧蚕与眼睑下至)
    float3 highlightRGB;
    float  highlightStrength;   // 0..3.0 (`MakeupContourAtlas2Tex.a` — 面部立体高光)
    float  highlightGloss;      // 0..2.0 specular lift on highlight zones
    float  eyeshadowShimmer;    // 0..2.0 satin/pearl shimmer lift on eyeshadow zones
    uint   numCustomLayers;     // 0..4 active custom makeup slots
    float  lowerLinerWeight;
    float4 customSlotTintStrength[4]; // rgb = slot tintRGB, a = strength * isSRGB_sign (a<0 means SRGB srv)
    float4 customSlotModeGloss[4];    // blend mode, gloss boost, active flag, reserved
    float4 receiverRim[64];           // Receiver collar normals in the authored tangent frame.
    float4 nativeFaceUv;
};

float2 RemapBodyUV(float2 canonUV)
{
    return canonUV * bodyUvScaleOffset.xy + bodyUvScaleOffset.zw;
}

cbuffer MipAndBC7CB : register(b1)
{
    uint srcWidth;
    uint srcHeight;
    uint dstWidth;
    uint dstHeight;
    uint isNormalMap;   // 1 = vector-normalize RGB + average A; 0 = sRGB->Linear->sRGB box filter
    uint bc7BlocksX;
    uint bc7BlocksY;
    float hairMaskLod;
};

struct BodyStatsGPU
{
    float Lb_med;
    float ab_med;
    float bb_med;
    float Lb_iqr;
    float bs_p50;
    float bs_p90;
    float sk_med_r;
    float sk_med_g;
    float sk_med_b;
    float k_L;
    float skin_spec_scale;
    float k_C;
    float meta_neck_L;
    float meta_neck_a;
    float meta_neck_b;
    float meta_gloss_med;
    float meta_neck_sk_r;
    float meta_neck_sk_g;
    float meta_neck_sk_b;
    float pad0;
};

SamplerState SampLinearWrap  : register(s0);
SamplerState SampLinearClamp : register(s1);

// --- Color Space Helpers ---
float3 SrgbToLinear(float3 c)
{
    c = saturate(c);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return (c <= 0.04045) ? lo : hi;
}

float3 LinearToSrgb(float3 c)
{
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, 1e-12), 1.0 / 2.4) - 0.055;
    return (c <= 0.0031308) ? lo : hi;
}

float CbrtPos(float x)
{
    return (x > 1e-12) ? pow(x, 1.0 / 3.0) : 0.0;
}

float3 LinearRgbToOklab(float3 rgb)
{
    float l = max(0.4122214708 * rgb.r + 0.5363325363 * rgb.g + 0.0514459929 * rgb.b, 0.0);
    float m = max(0.2119034982 * rgb.r + 0.6806995451 * rgb.g + 0.1073969566 * rgb.b, 0.0);
    float s = max(0.0883024619 * rgb.r + 0.2817188376 * rgb.g + 0.6299787005 * rgb.b, 0.0);
    float l_ = CbrtPos(l);
    float m_ = CbrtPos(m);
    float s_ = CbrtPos(s);
    return float3(
        0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_,
        1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_,
        0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_
    );
}

float3 OklabToLinearRgb(float3 lab)
{
    float l_ = lab.x + 0.3963377774 * lab.y + 0.2158037573 * lab.z;
    float m_ = lab.x - 0.1055613458 * lab.y - 0.0638541728 * lab.z;
    float s_ = lab.x - 0.0894841775 * lab.y - 1.2914855480 * lab.z;
    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;
    return saturate(float3(
        +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
        -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
        -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s
    ));
}

// Exact analytical inverse of Skyrim Lighting.hlsl GetFacegenBaseColor curve:
// The game subtracts (2*T*x)*x after forming 2*T*x. The mapping stays monotone on [0,1].
float3 EvalFaceGenPreScale(float3 rawSrgb, float3 T)
{
    return rawSrgb * rawSrgb + 2.0 * T * rawSrgb * (1.0 - rawSrgb);
}

float3 InvertFaceGenPreScale(float3 Z, float3 T)
{
    Z = saturate(Z);
    float3 disc = max(T * T + (1.0 - 2.0 * T) * Z, 0.0);
    return saturate(Z / max(T + sqrt(disc), 1e-8));
}

float3 QuatRotate(float4 q, float3 v)
{
    float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

// Reoriented Normal Mapping (Barre-Brisebois & Hill 2012): preserves full micro-pore normal
// detail across curved neck ridges and grazing angles without flattening or darkening!
float3 ReorientNormalTS(float3 nBase, float3 nDetail)
{
    float3 t = float3(nBase.xy, nBase.z + 1.0);
    float3 u = float3(-nDetail.xy, nDetail.z);
    return normalize(t * dot(t, u) - u * max(t.z, 1e-4));
}

// ============================================================================
// Kernel 1: SniffBodyStatsCS (1 group of 256 threads, zero CPU readback!)
// ============================================================================
Texture2D<float4>        BodyDiffTex     : register(t0);
Texture2D<float4>        BodyNormTex     : register(t1);
Texture2D<float4>        BodySpecTex     : register(t2);
Texture2D<float4>        BodySoftTex     : register(t3);
StructuredBuffer<float2> BodyRoiUVBuf    : register(t4);
Texture2D<float4>        CanAlbedoTex    : register(t5);
Texture2D<float4>        CanNormGlossTex : register(t9);
Texture2D<float4>        CanSoftTex      : register(t10);
StructuredBuffer<float2> TopFaceUVBuf    : register(t17);
StructuredBuffer<float2> TopBodyUVBuf    : register(t18);
StructuredBuffer<float2> BotBodyUVBuf    : register(t19);

// The face is drawn through a BC7_UNORM view. Match the value presented by the
// body's draw view (including its hardware sRGB decode). The output encoder
// reverses this conversion when writing the UNORM face, including at the rim.
float3 SampleBodyDiffLin(float2 uv)
{
    return SrgbToLinear(BodyDiffTex.SampleLevel(SampLinearWrap, uv, 0.0).rgb);
}

RWStructuredBuffer<BodyStatsGPU> OutStatsBuf : register(u0);

groupshared float gs_L[256];
groupshared float gs_a[256];
groupshared float gs_b[256];
groupshared float gs_spec[256];
groupshared float3 gs_sk[256];

void BitonicSortStats256(uint tid)
{
    for (uint k = 2; k <= 256; k <<= 1) {
        for (uint j = k >> 1; j > 0; j >>= 1) {
            uint ixj = tid ^ j;
            if (ixj > tid) {
                bool asc = ((tid & k) == 0);
                if ((gs_L[tid] > gs_L[ixj]) == asc)       { float t = gs_L[tid]; gs_L[tid] = gs_L[ixj]; gs_L[ixj] = t; }
                if ((gs_a[tid] > gs_a[ixj]) == asc)       { float t = gs_a[tid]; gs_a[tid] = gs_a[ixj]; gs_a[ixj] = t; }
                if ((gs_b[tid] > gs_b[ixj]) == asc)       { float t = gs_b[tid]; gs_b[tid] = gs_b[ixj]; gs_b[ixj] = t; }
                if ((gs_spec[tid] > gs_spec[ixj]) == asc) { float t = gs_spec[tid]; gs_spec[tid] = gs_spec[ixj]; gs_spec[ixj] = t; }
                if ((gs_sk[tid].r > gs_sk[ixj].r) == asc) { float t = gs_sk[tid].r; gs_sk[tid].r = gs_sk[ixj].r; gs_sk[ixj].r = t; }
                if ((gs_sk[tid].g > gs_sk[ixj].g) == asc) { float t = gs_sk[tid].g; gs_sk[tid].g = gs_sk[ixj].g; gs_sk[ixj].g = t; }
                if ((gs_sk[tid].b > gs_sk[ixj].b) == asc) { float t = gs_sk[tid].b; gs_sk[tid].b = gs_sk[ixj].b; gs_sk[ixj].b = t; }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}

[numthreads(256, 1, 1)]
void SniffBodyStatsCS(uint3 dtid : SV_DispatchThreadID)
{
    uint tid = dtid.x;
    bool isMSN        = (bodyFlags & 2u) != 0u;
    bool hasSpec      = (bodyFlags & 4u) != 0u;
    bool hasSk        = (bodyFlags & 8u) != 0u;
    bool extendedSkin = (bodyFlags & 128u) != 0u;

    // Pass A: sample slightly inside the receiving body collar across 256 sectors.
    // The median rejects local pigmentation and narrow collar markings.
    float3 accLin = 0.0;
    float  accSpec = 0.0;
    float3 accSk = 0.0;
    uint stride = max(bodyRoiCount / 256u, 1u);
    uint nTap = min(stride, 16u);
    for (uint s = 0; s < nTap; ++s) {
        uint idx = min(tid * stride + s, bodyRoiCount - 1u);
        uint col = min((tid * nTap + s) * texSize / (256u * nTap), texSize - 1u);
        float2 rimUV = BotBodyUVBuf[col];
        float2 inward = TopBodyUVBuf[col] - rimUV;
        float2 skinUV = rimUV + inward * (0.12 + 0.20 * ((tid % 5u) / 4.0));
        bool haveCollar = dot(inward, inward) > 1e-10 && all(isfinite(skinUV));
        float2 uv = RemapBodyUV(haveCollar ? skinUV : BodyRoiUVBuf[idx]);
        accLin += SampleBodyDiffLin(uv);

        float g255 = 3.0;
        if (isMSN) {
            if (hasSpec) g255 = BodySpecTex.SampleLevel(SampLinearWrap, uv, 0.0).r * 255.0;
        } else {
            g255 = BodyNormTex.SampleLevel(SampLinearWrap, uv, 0.0).a * 255.0;
        }
        accSpec += g255;

        float3 skVal = hasSk ? BodySoftTex.SampleLevel(SampLinearWrap, uv, 0.0).rgb : float3(0.35, 0.15, 0.12);
        accSk += skVal;
    }
    accLin /= float(nTap);
    accSpec /= float(nTap);
    accSk /= float(nTap);

    float3 lab = LinearRgbToOklab(accLin);
    gs_L[tid] = lab.x;
    gs_a[tid] = lab.y;
    gs_b[tid] = lab.z;
    gs_spec[tid] = accSpec;
    gs_sk[tid] = accSk;
    GroupMemoryBarrierWithGroupSync();

    BitonicSortStats256(tid);

    BodyStatsGPU st = (BodyStatsGPU)0;
    if (tid == 0) {
        st.Lb_med   = 0.5 * (gs_L[127] + gs_L[128]);
        st.ab_med   = 0.5 * (gs_a[127] + gs_a[128]);
        st.bb_med   = 0.5 * (gs_b[127] + gs_b[128]);
        st.Lb_iqr   = max(gs_L[192] - gs_L[64], 1e-4);
        st.bs_p50   = 0.5 * (gs_spec[127] + gs_spec[128]);
        st.bs_p90   = gs_spec[230];
        st.sk_med_r = 0.5 * (gs_sk[127].r + gs_sk[128].r);
        st.sk_med_g = 0.5 * (gs_sk[127].g + gs_sk[128].g);
        st.sk_med_b = 0.5 * (gs_sk[127].b + gs_sk[128].b);
    }
    GroupMemoryBarrierWithGroupSync();

    // Pass B: measure this head pack's own canonical neck skin OKLab, glossiness
    // and subsurface (_sk) medians around 360 degrees so every pack (MetaHuman, DCC,
    // static OBJ, legacy pack/6) calibrates directly against the receiver body.
    float3 metaNeckLin = 0.0;
    float  metaGloss   = 0.0;
    float3 metaSk      = 0.0;
    float  neckRowV    = (float(min(neckYStart + 8u, texSize - 1u)) + 0.5) / float(texSize);
    for (uint s = 0u; s < 4u; ++s) {
        uint col = min((tid * 4u + s) * texSize / 1024u, texSize - 1u);
        float2 sampleUV = extendedSkin
            ? float2((float(col) + 0.5) / float(texSize), neckRowV)
            : TopFaceUVBuf[col];
        metaNeckLin += SrgbToLinear(CanAlbedoTex.SampleLevel(SampLinearClamp, sampleUV, 0.0).rgb);
        metaGloss   += CanNormGlossTex.SampleLevel(SampLinearClamp, sampleUV, 0.0).a * 255.0;
        metaSk      += CanSoftTex.SampleLevel(SampLinearClamp, sampleUV, 0.0).rgb;
    }
    float3 metaNeckLab = LinearRgbToOklab(metaNeckLin * 0.25);
    gs_L[tid]    = metaNeckLab.x;
    gs_a[tid]    = metaNeckLab.y;
    gs_b[tid]    = metaNeckLab.z;
    gs_spec[tid] = metaGloss * 0.25;
    gs_sk[tid]   = metaSk * 0.25;
    GroupMemoryBarrierWithGroupSync();

    BitonicSortStats256(tid);

    if (tid == 0) {
        st.meta_neck_L    = 0.5 * (gs_L[127] + gs_L[128]);
        st.meta_neck_a    = 0.5 * (gs_a[127] + gs_a[128]);
        st.meta_neck_b    = 0.5 * (gs_b[127] + gs_b[128]);
        st.meta_gloss_med = 0.5 * (gs_spec[127] + gs_spec[128]);
        st.meta_neck_sk_r = 0.5 * (gs_sk[127].r + gs_sk[128].r);
        st.meta_neck_sk_g = 0.5 * (gs_sk[127].g + gs_sk[128].g);
        st.meta_neck_sk_b = 0.5 * (gs_sk[127].b + gs_sk[128].b);

        float l_ratio = st.Lb_med / max(metaLMed, 0.05);
        float c_ratio = clamp(st.Lb_iqr / max(metaLIqr, 1e-4), 0.75, 1.30);
        st.k_L = clamp(0.70 * l_ratio + 0.30 * c_ratio, 0.40, 1.35);

        float bodyC = sqrt(st.ab_med * st.ab_med + st.bb_med * st.bb_med);
        float metaC = sqrt(metaAMed * metaAMed + metaBMed * metaBMed);
        st.k_C = clamp(bodyC / max(metaC, 0.012), 0.25, 1.15);

        float bodyGlossTarget = clamp(0.70 * st.bs_p50 + 0.30 * st.bs_p90, 0.0, 96.0);
        st.skin_spec_scale = clamp(bodyGlossTarget / max(st.meta_gloss_med, 1.0), 0.0, 4.0);
        st.pad0 = 0.0;
        OutStatsBuf[0] = st;
    }
}

// ============================================================================
// Kernel 2: BuildBodyLowFreqCS (128x128 smooth linear-light body diffuse)
// ============================================================================
RWTexture2D<float4> OutBodyLowTex : register(u0);

[numthreads(8, 8, 1)]
void BuildBodyLowFreqCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= 128 || dtid.y >= 128) return;
    float2 baseUV = (float2(dtid.xy) + 0.5) / 128.0;
    float2 stepUV = 1.0 / 512.0;
    float3 sumLin = 0.0;
    [unroll]
    for (int dy = -2; dy <= 2; ++dy) {
        [unroll]
        for (int dx = -2; dx <= 2; ++dx) {
            float2 uv = baseUV + float2(dx, dy) * stepUV;
            sumLin += SampleBodyDiffLin(uv);
        }
    }
    OutBodyLowTex[dtid.xy] = float4(sumLin / 25.0, 1.0);
}

// ============================================================================
// Kernel 3: ComposeHeadMips0CS (2048x2048 Full Multi-Layer Synthesis)
// ============================================================================
// t5 (CanAlbedoTex), t9 (CanNormGlossTex), t10 (CanSoftTex), t17 (TopFaceUVBuf) declared above.
Texture2D<float4>               BrowAtlasTex     : register(t6);
Texture2D<float4>               BuiltinDecalTex  : register(t7);
Texture2D<float4>               CanMakeupTex     : register(t8);
Texture2D<float4>               VanillaUVMapTex  : register(t11);
Texture2D<float4>               NativeFaceGloss  : register(t34);
Texture2D<float4>               NativeFaceSoft   : register(t35);
Texture2D<uint>                 ChartGutterTex   : register(t12);
Texture2D<float4>               NeckUVWWeightTex : register(t13); // UNORM4: body_u, body_v, qt_low, qt_high
Texture2D<float4>               NeckQuatTex      : register(t14); // SNORM4: qx, qy, qz, qw
Texture2D<float4>               BodyLowFreqTex   : register(t15);
StructuredBuffer<BodyStatsGPU>  InStatsBuf       : register(t16);

Texture2D<float4>               BodyOvlTex0      : register(t20);
Texture2D<float4>               BodyOvlTex1      : register(t21);
Texture2D<float4>               BodyOvlTex2      : register(t22);
Texture2D<float4>               BodyOvlTex3      : register(t23);
Texture2D<float4>               FaceOvlTex0      : register(t24);
Texture2D<float4>               FaceOvlTex1      : register(t25);
Texture2D<float4>               FaceOvlTex2      : register(t26);
Texture2D<float4>               FaceOvlTex3      : register(t27);
Texture2D<float4>               MakeupStylesTex1 : register(t28);
Texture2D<float4>               MakeupContourTex : register(t29);
Texture2D<float4>               CustomMakeupTex0 : register(t30);
Texture2D<float4>               CustomMakeupTex1 : register(t31);
Texture2D<float4>               CustomMakeupTex2 : register(t32);
Texture2D<float4>               CustomMakeupTex3 : register(t33);

RWTexture2D<unorm float4>       OutBaseMip0      : register(u0);
RWTexture2D<unorm float4>       OutNormMip0      : register(u1);
RWTexture2D<unorm float4>       OutSoftMip0      : register(u2);

float PickFloat4Channel(float4 v, uint idx)
{
    uint c = idx & 3u;
    return (c == 0u) ? v.r : ((c == 1u) ? v.g : ((c == 2u) ? v.b : v.a));
}

void ApplyCustomMakeupSlot(
    Texture2D<float4> tex,
    float2 metaUV,
    float4 tintStrength,
    float4 modeGloss,
    float neckCustomGuard,
    float expScale,
    float poreMod,
    inout float3 outLin,
    inout float extraGloss255)
{
    if (modeGloss.z < 0.5 || neckCustomGuard <= 1e-4) return;
    float strength = abs(tintStrength.a);
    if (strength <= 1e-4) return;
    bool isSrgb = (tintStrength.a < 0.0);
    float4 smp = tex.SampleLevel(SampLinearClamp, metaUV, 0.0);
    float maskA = saturate(smp.a) * neckCustomGuard;
    if (maskA <= 1e-4) return;

    float3 srcSrgb = isSrgb ? LinearToSrgb(saturate(smp.rgb)) : saturate(smp.rgb);
    float  mode = modeGloss.x;
    float  effA = 1.0 - exp(-1.25 * maskA * strength);

    if (mode > 2.5) {
        // Mode 3: 珠光提亮 (Pearl / Shimmer Screen Highlight)
        float3 tintedSrgb = saturate(srcSrgb * saturate(tintStrength.rgb));
        float3 hlAdd = SrgbToLinear(tintedSrgb) * (expScale * 0.68 * poreMod);
        outLin = saturate(outLin + hlAdd * effA);
        extraGloss255 += 24.0 * clamp(modeGloss.y, 0.0, 2.5) * saturate(maskA * strength);
    } else if (mode > 1.5) {
        // Mode 2: 修容叠底 (Pore-Preserving Shadow / Contour Multiply)
        float3 tintedSrgb = saturate(tintStrength.rgb);
        float3 shadRef = SrgbToLinear(tintedSrgb) * (expScale * 1.12 * poreMod);
        float3 contourTarget = lerp(outLin * 0.40, min(shadRef, outLin * 0.74), 0.56);
        outLin = lerp(outLin, contourTarget, saturate(effA * 0.94));
        extraGloss255 += 8.0 * clamp(modeGloss.y, -1.0, 2.0) * saturate(maskA * strength);
    } else {
        // Mode 0: 单色遮罩 (Alpha Mask + Studio Picker Color — works even if artist painted black/white brush!)
        // Mode 1: 全彩直混 (Full-Color RGBA * Tint)
        float3 tintedSrgb = (mode > 0.5) ? saturate(srcSrgb * saturate(tintStrength.rgb)) : saturate(tintStrength.rgb);
        float  pigLuma = dot(tintedSrgb, float3(0.299, 0.587, 0.114));
        float3 pigLin  = SrgbToLinear(tintedSrgb) * (expScale * 1.15 * poreMod);
        if (pigLuma < 0.25) {
            pigLin = min(pigLin, outLin * (0.42 + 1.20 * pigLuma));
        }
        float3 glazed = lerp(saturate(outLin * 0.48 + pigLin * 0.58), pigLin, 0.72);
        outLin = lerp(outLin, glazed, saturate(effA * 0.96));
        extraGloss255 += 18.0 * clamp(modeGloss.y, -1.0, 2.5) * saturate(maskA * strength);
    }
}

void AccumTattooOver(inout float4 premultAccum, float3 straightRgb, float alpha)
{
    float a = saturate(alpha);
    premultAccum.rgb = premultAccum.rgb * (1.0 - a) + straightRgb * a;
    premultAccum.a   = saturate(premultAccum.a + a * (1.0 - premultAccum.a));
}

float4 SampleOverlayHelper(Texture2D<float4> tex, float2 uv, float4 cfg, float4 glowMode, bool wrapMode)
{
    float op = abs(cfg.a);
    if (op <= 1e-4) return float4(0, 0, 0, 0);
    bool isSrgb = (cfg.a < 0.0);
    float4 smp = wrapMode ? tex.SampleLevel(SampLinearWrap, uv, 0.0) : tex.SampleLevel(SampLinearClamp, uv, 0.0);
    float3 srgbCol = isSrgb ? LinearToSrgb(smp.rgb) : saturate(smp.rgb);
    float3 col;
    if (glowMode.w > 0.5) {
        // Exact Skyrim Lighting.hlsl GetFacegenRGBTintBaseColor(srgbCol, cfg.rgb)
        float3 tint = saturate(cfg.rgb);
        float3 t = tint * srgbCol * 2.0;
        t = t - t * srgbCol;
        col = saturate(float3(1.01171875, 0.99609375, 1.01171875) * (srgbCol * srgbCol + t));
    } else {
        col = saturate(srgbCol * cfg.rgb);
    }
    col = saturate(col + glowMode.xyz);
    return float4(col, saturate(smp.a * op));
}

float LookupCutYAndCol(int x, out uint cutColOut)
{
    float targetU = (float(x) + 0.5) / float(texSize);
    uint last = texSize - 1u;
    bool ascending = (TopFaceUVBuf[last].x >= TopFaceUVBuf[0].x);
    uint lo = 0u;
    uint hi = last;
    [unroll]
    for (uint it = 0u; it < 11u; ++it) {
        uint mid = (lo + hi) >> 1u;
        float mu = TopFaceUVBuf[mid].x;
        bool goRight = ascending ? (mu < targetU) : (mu > targetU);
        if (goRight) lo = mid; else hi = mid;
    }
    float2 uv0 = TopFaceUVBuf[lo];
    float2 uv1 = TopFaceUVBuf[hi];
    float du = uv1.x - uv0.x;
    float t = (abs(du) > 1e-6) ? saturate((targetU - uv0.x) / du) : 0.0;
    cutColOut = min(uint(round(lerp(float(lo), float(hi), t))), last);
    return lerp(uv0.y, uv1.y, t) * float(texSize);
}

float LookupCutY(int x)
{
    uint dummyCol = 0u;
    return LookupCutYAndCol(x, dummyCol);
}

float SampleBodyGloss255(float2 uv, bool isMSN, bool hasSpec)
{
    if (isMSN) {
        return hasSpec ? (BodySpecTex.SampleLevel(SampLinearWrap, uv, 0.0).r * 255.0) : 3.0;
    }
    return BodyNormTex.SampleLevel(SampLinearWrap, uv, 0.0).a * 255.0;
}

// Reconstruct a broad collar field from regularly spaced skin samples. Sampling the
// fine body map at each output column stretches a single pore from rim to jaw.
void CollarFieldIndices(uint col, out uint left, out uint right, out float blend)
{
    uint stride = max(1u, texSize / 64u);
    left = (col / stride) * stride;
    right = (left + stride) % texSize;
    blend = float(col - left) / float(stride);
}

float2 OutwardSkinUV(uint col, float distance)
{
    return lerp(RemapBodyUV(BotBodyUVBuf[col]), RemapBodyUV(TopBodyUVBuf[col]), distance);
}

void SampleOutwardCollarAll(uint col, float fromRim, bool isMSN, bool hasSpec, bool hasSk,
                            float3 fallbackSoft, out float3 outLin, out float outGloss, out float3 outSoft)
{
    uint left, right;
    float blend;
    CollarFieldIndices(col, left, right, blend);
    uint halfSample = max(1u, texSize / 256u);
    float distance = lerp(0.045, 0.18, fromRim);
    float3 broadLin = 0.0, broadSoft = 0.0;
    float broadGloss = 0.0;
    [unroll]
    for (uint i = 0; i < 4; ++i) {
        uint node = (i < 2) ? left : right;
        bool outer = (i & 1u) != 0u;
        uint sampleCol = (node + (outer ? halfSample : texSize - halfSample)) % texSize;
        float2 uv = OutwardSkinUV(sampleCol, distance * (outer ? 1.25 : 0.75));
        float weight = 0.5 * ((i < 2) ? 1.0 - blend : blend);
        broadLin += weight * SampleBodyDiffLin(uv);
        broadGloss += weight * SampleBodyGloss255(uv, isMSN, hasSpec);
        if (hasSk) broadSoft += weight * BodySoftTex.SampleLevel(SampLinearWrap, uv, 0).rgb;
    }
    float2 rim = RemapBodyUV(BotBodyUVBuf[col]);
    float fade = smoothstep(0.0, 0.075, fromRim);
    outLin = lerp(SampleBodyDiffLin(rim), broadLin, fade);
    outGloss = lerp(SampleBodyGloss255(rim, isMSN, hasSpec), broadGloss, fade);
    outSoft = hasSk ? lerp(BodySoftTex.SampleLevel(SampLinearWrap, rim, 0).rgb, broadSoft, fade) : fallbackSoft;
}

float3 SampleChartSafeBroadLin(int2 px, bool isNeckChart, float3 centerLin)
{
    static const int2 kOff[12] = {
        int2(-16,   0), int2( 16,   0), int2(  0, -16), int2(  0,  16),
        int2(-34, -18), int2( 34, -18), int2(-34,  18), int2( 34,  18),
        int2(-56,   0), int2( 56,   0), int2(  0, -48), int2(  0,  48)
    };
    int2 hi = int2(int(texSize) - 1, int(texSize) - 1);
    float3 sumLin = centerLin * 1.5;
    float  wSum   = 1.5;
    [unroll]
    for (int i = 0; i < 12; ++i) {
        int2 q = clamp(px + kOff[i], int2(0, 0), hi);
        uint gq = ChartGutterTex.Load(int3(q, 0));
        uint kq = (gq >> 22u) & 3u;
        if (kq != 0u) {
            int2 src = int2(gq & 2047u, (gq >> 11u) & 2047u);
            bool sameChart = ((src.y >= int(neckYStart)) == isNeckChart);
            if (sameChart && !isNeckChart) {
                sameChart = (float(src.y) <= LookupCutY(src.x) - 2.0);
            }
            if (sameChart) {
                sumLin += SrgbToLinear(CanAlbedoTex.Load(int3(src, 0)).rgb);
                wSum   += 1.0;
            }
        }
    }
    return sumLin / wSum;
}

float3 EvalAdaptedFacePoint(int2 px, BodyStatsGPU st, out float wLipOut, out float extraGloss255Out, out float distAboveCutOut, out float3 faceLowLinOut, out uint cutColumn)
{
    extraGloss255Out = 0.0;
    float3 albSrgb = CanAlbedoTex.Load(int3(px, 0)).rgb;
    float4 mk      = CanMakeupTex.Load(int3(px, 0));
    float  wLipBare = mk.r;
    float  wLip    = mk.r;
    float  wShadow = mk.g;
    float  wLiner  = mk.b;
    float  wBlush  = mk.a;

    bool hasAtlas1 = (bodyFlags & 16u) != 0u;
    bool hasAtlas2 = (bodyFlags & 32u) != 0u;
    bool inFaceBox = (px.x >= 256 && px.x < 1792 && px.y >= 256 && px.y < 1664);
    float2 faceBoxUV = float2((float(px.x - 256) + 0.5) / 1536.0, (float(px.y - 256) + 0.5) / 1408.0);

    uint lipStyleIdx   = makeupStylePack.x & 3u;
    uint esStyleIdx    = makeupStylePack.y & 3u;
    uint linerStyleIdx = makeupStylePack.z & 3u;
    uint blushStyleIdx = makeupStylePack.w & 3u;

    if (hasAtlas1) {
        if (esStyleIdx > 0u) {
            wShadow = inFaceBox ? PickFloat4Channel(MakeupStylesTex1.SampleLevel(SampLinearClamp, float2(0.0, 0.0) + faceBoxUV * 0.5, 0.0), esStyleIdx) : 0.0;
        }
        if (linerStyleIdx > 0u) {
            float4 ink = inFaceBox ? MakeupStylesTex1.SampleLevel(SampLinearClamp, float2(0.5, 0.0) + faceBoxUV * 0.5, 0.0) : 0.0;
            wLiner = linerStyleIdx == 2u ? lerp(ink.r, ink.b, lowerLinerWeight) : PickFloat4Channel(ink, linerStyleIdx);
        }
        if (lipStyleIdx > 0u) {
            wLip = inFaceBox ? PickFloat4Channel(MakeupStylesTex1.SampleLevel(SampLinearClamp, float2(0.0, 0.5) + faceBoxUV * 0.5, 0.0), lipStyleIdx) : 0.0;
        }
        if (blushStyleIdx > 0u) {
            wBlush = inFaceBox ? PickFloat4Channel(MakeupStylesTex1.SampleLevel(SampLinearClamp, float2(0.5, 0.5) + faceBoxUV * 0.5, 0.0), blushStyleIdx) : 0.0;
        }
    }
    // A compressed channel can leak one code value into the lip mask's neighbours.
    // Keep deliberately faint eye gradients outside the lip region intact.
    if (wLipBare > 0.01) {
        if (wShadow <= 1.01 / 255.0) wShadow = 0.0;
        if (wLiner <= 1.01 / 255.0) wLiner = 0.0;
    }
    wLipOut = max(wLipBare, wLip * saturate(lipTintStrength));

    float3 origLin   = SrgbToLinear(albSrgb);
    float3 labOrig   = LinearRgbToOklab(origLin);

    bool   isNeckChart  = (px.y >= int(neckYStart));
    cutColumn = uint(px.x);
    float distAboveCut = 0.0;
    if (!isNeckChart) distAboveCut = max(0.0, LookupCutYAndCol(px.x, cutColumn) - float(px.y));
    distAboveCutOut     = distAboveCut;
    float  neckAnchorW  = 1.0 - smoothstep(0.0, 340.0, distAboveCut);
    float  neckCleanW   = (1.0 - smoothstep(0.0, 310.0, distAboveCut)) * (1.0 - wLipBare);

    float3 refLAB = lerp(float3(metaLMed, metaAMed, metaBMed),
                         float3(st.meta_neck_L, st.meta_neck_a, st.meta_neck_b),
                         neckAnchorW);
    float3 labEff    = labOrig;
    float3 labLowEff = labOrig;
    if (neckCleanW > 1e-4) {
        float3 broadLin = SampleChartSafeBroadLin(px, isNeckChart, origLin);
        float3 labBroad = LinearRgbToOklab(broadLin);
        float3 labFine  = labOrig - labBroad;
        float  damp     = 1.0 - 0.92 * neckCleanW;
        labLowEff       = refLAB + (labBroad - refLAB) * damp;
        labEff          = labLowEff + labFine;
    }

    float  dL        = labEff.x - refLAB.x;
    float  da        = labEff.y - refLAB.y;
    float  db        = labEff.z - refLAB.z;
    float  L_baseAdj = clamp(st.Lb_med + skinLightnessBias, 0.04, 0.98);

    // 1. Clean Pore-Rich Bare Skin Adaptation (chroma-proportional + cut-continuous neck anchoring; zero olive/submental band!)
    float  L_skin    = clamp(L_baseAdj + st.k_L * dL, 0.02, 0.99);
    float  a_skin    = st.ab_med + st.k_C * da;
    float  b_skin    = st.bb_med + st.k_C * db;
    float3 labLowOut = float3(clamp(L_baseAdj + st.k_L * (labLowEff.x - refLAB.x), 0.02, 0.99),
                              st.ab_med + st.k_C * (labLowEff.y - refLAB.y),
                              st.bb_med + st.k_C * (labLowEff.z - refLAB.z));

    // Natural healthy bare-lip vermilion translucency even when `lipTintStrength == 0` ("[纯净素颜]")
    float  lipChroma  = lerp(st.k_C, 1.0, 0.50);
    float  lipRatio   = clamp(labOrig.x / max(metaLMed, 0.1), 0.50, 0.98);
    float3 labBareLip = float3(clamp(0.45 * labOrig.x + 0.55 * (L_baseAdj * lipRatio), 0.08, 0.92),
                               st.ab_med + 1.10 * lipChroma * (labOrig.y - metaAMed),
                               st.bb_med + 1.06 * lipChroma * (labOrig.z - metaBMed));
    float3 labOut = lerp(float3(L_skin, a_skin, b_skin), labBareLip, wLipBare);
    if ((bodyFlags & 64u) != 0u) {
        labOut = labOrig;
        labOut.x = clamp(labOut.x + skinLightnessBias, 0.02, 0.99);
        labLowOut = labLowEff;
        labLowOut.x = clamp(labLowOut.x + skinLightnessBias, 0.02, 0.99);
    }
    float3 outLin = OklabToLinearRgb(labOut);
    faceLowLinOut = OklabToLinearRgb(labLowOut);

    // 2. Decoupled Multi-Zone Pore-Preserving Parametric GPU Makeup (`0.00 .. 3.00` full range + 3D Contour/Highlight)
    float poreMod  = clamp(labOrig.x / max(metaLMed, 0.12), 0.80, 1.18);
    float skinLuma = max(dot(outLin, float3(0.2126, 0.7152, 0.0722)), 0.02);
    float expScale = clamp(skinLuma * 1.90, 0.06, 0.52);

    // 2.0 3D Sculpted Nose Bridge / Cheek-Jaw / Under-Eye Contour & Pearl Highlight (`MakeupContourTex` RGBA, `0.00 .. 4.00` range)
    if (hasAtlas2 && inFaceBox && (noseContourStrength > 1e-3 || faceContourStrength > 1e-3 || underEyeStrength > 1e-3 || highlightStrength > 1e-3)) {
        float4 ct = MakeupContourTex.SampleLevel(SampLinearClamp, faceBoxUV, 0.0);
        float lipShield = 1.0 - wLipBare;
        if (noseContourStrength > 1e-3 && ct.r > 1e-3) {
            float effN = 1.0 - exp(-1.25 * ct.r * noseContourStrength * lipShield);
            float deepN = clamp(0.42 - 0.08 * max(noseContourStrength - 1.0, 0.0), 0.16, 0.42);
            float3 nRef = SrgbToLinear(saturate(noseContourRGB)) * (expScale * 1.05 * poreMod);
            float3 nTarget = lerp(outLin * deepN, min(nRef, outLin * 0.72), 0.50);
            outLin = lerp(outLin, nTarget, saturate(effN * 0.96));
        }
        if (faceContourStrength > 1e-3 && ct.g > 1e-3) {
            float effF = 1.0 - exp(-1.22 * ct.g * faceContourStrength * lipShield);
            float deepF = clamp(0.40 - 0.08 * max(faceContourStrength - 1.0, 0.0), 0.15, 0.40);
            float3 fRef = SrgbToLinear(saturate(faceContourRGB)) * (expScale * 1.05 * poreMod);
            float3 fTarget = lerp(outLin * deepF, min(fRef, outLin * 0.70), 0.50);
            outLin = lerp(outLin, fTarget, saturate(effF * 0.96));
        }
        if (underEyeStrength > 1e-3 && ct.b > 1e-3) {
            float effU = 1.0 - exp(-1.28 * ct.b * underEyeStrength * lipShield);
            float deepU = clamp(0.44 - 0.08 * max(underEyeStrength - 1.0, 0.0), 0.18, 0.44);
            float3 uRef = SrgbToLinear(saturate(underEyeRGB)) * (expScale * 1.04 * poreMod);
            float3 uTarget = lerp(outLin * deepU, min(uRef, outLin * 0.74), 0.54);
            outLin = lerp(outLin, uTarget, saturate(effU * 0.95));
        }
        if (highlightStrength > 1e-3 && ct.a > 1e-3) {
            float effH = 1.0 - exp(-1.12 * ct.a * highlightStrength);
            float hlBoost = 0.62 + 0.14 * clamp(highlightStrength - 1.0, 0.0, 3.0);
            float3 hAdd = SrgbToLinear(saturate(highlightRGB)) * (expScale * hlBoost * poreMod);
            outLin = saturate(outLin + hAdd * effH);
            extraGloss255Out += 24.0 * clamp(highlightGloss, 0.0, 3.0) * saturate(ct.a * highlightStrength);
        }
    }

    // 2a. Soft Cheek Blush (`0.00 .. 4.00`)
    if (wBlush > 1e-3 && blushStrength > 1e-3) {
        float  effBlush = 1.0 - exp(-1.15 * wBlush * blushStrength * (1.0 - wLipBare));
        float  satMix   = clamp(0.58 + 0.12 * max(blushStrength - 1.0, 0.0), 0.58, 0.92);
        float3 blushPig = SrgbToLinear(saturate(blushRGB)) * (expScale * 1.15 * poreMod);
        float3 glazed   = lerp(saturate(outLin * 0.64 + blushPig * 0.48), blushPig, satMix);
        outLin = lerp(outLin, glazed, saturate(effBlush * 0.97));
    }

    // 2b. Multi-Style Orbital Eyeshadow (`0.00 .. 4.00` + Satin/Pearl Shimmer)
    if (wShadow > 1e-3 && eyeshadowStrength > 1e-3) {
        float  effShad = 1.0 - exp(-1.25 * wShadow * eyeshadowStrength * (1.0 - wLipBare));
        float  satMix  = clamp(0.60 + 0.12 * max(eyeshadowStrength - 1.0, 0.0), 0.60, 0.94);
        float3 shadPig = SrgbToLinear(saturate(eyeshadowRGB)) * (expScale * 1.08 * poreMod);
        float3 glazed  = lerp(saturate(outLin * 0.52 + shadPig * 0.50), shadPig, satMix);
        outLin = lerp(outLin, glazed, saturate(effShad * 0.97));
        if (eyeshadowShimmer > 1e-3) {
            extraGloss255Out += 20.0 * clamp(eyeshadowShimmer, 0.0, 3.0) * saturate(wShadow * eyeshadowStrength);
        }
    }

    // 2c. Multi-Style Eyeliner (`0.00 .. 4.00`, supports dark ink AND bright white/gold/colored graphic liners!)
    if (wLiner > 1e-3 && eyelinerStrength > 1e-3) {
        float  effLiner  = 1.0 - exp(-1.75 * wLiner * eyelinerStrength * (1.0 - wLipBare));
        float  linerLuma = dot(saturate(eyelinerRGB), float3(0.299, 0.587, 0.114));
        float  darkScale = clamp(0.38 - 0.07 * max(eyelinerStrength - 1.0, 0.0), 0.12, 0.38);
        float3 rawLinPig = SrgbToLinear(saturate(eyelinerRGB)) * (expScale * (0.98 + 0.28 * linerLuma) * poreMod);
        float3 linerPig  = (linerLuma < 0.35) ? min(rawLinPig, outLin * (darkScale + 0.68 * linerLuma)) : rawLinPig;
        outLin = lerp(outLin, linerPig, saturate(effLiner * 0.99));
    }

    // 2d. Multi-Style Crease-Preserving Lip Tint (`0.00 .. 4.00`)
    if (wLip > 1e-3 && lipTintStrength > 1e-3) {
        float  effLip    = 1.0 - exp(-1.55 * wLip * lipTintStrength);
        float  lipCrease = clamp(labOrig.x / max(metaLMed * 0.86, 0.10), 0.74, 1.18);
        float  richBoost = 1.10 + 0.08 * clamp(lipTintStrength - 1.0, 0.0, 3.0);
        float3 lipPig    = saturate(SrgbToLinear(saturate(lipTintRGB)) * (expScale * richBoost * lipCrease));
        outLin = lerp(outLin, lipPig, saturate(effLip * 0.98));
    }

    // 2e. 4-Layer Custom User Makeup Interface (`CustomMakeupTex0..3` over 2048x2048 Meta-UV, collar-seam safe!)
    if (numCustomLayers > 0u && px.y < int(neckYStart) + 24) {
        float2 cMetaUV = (float2(px) + 0.5) / float(texSize);
        float  neckCustomGuard = 1.0 - smoothstep(float(neckYStart) - 96.0, float(neckYStart) + 8.0, float(px.y));
        ApplyCustomMakeupSlot(CustomMakeupTex0, cMetaUV, customSlotTintStrength[0], customSlotModeGloss[0], neckCustomGuard, expScale, poreMod, outLin, extraGloss255Out);
        if (numCustomLayers > 1u) {
            ApplyCustomMakeupSlot(CustomMakeupTex1, cMetaUV, customSlotTintStrength[1], customSlotModeGloss[1], neckCustomGuard, expScale, poreMod, outLin, extraGloss255Out);
        }
        if (numCustomLayers > 2u) {
            ApplyCustomMakeupSlot(CustomMakeupTex2, cMetaUV, customSlotTintStrength[2], customSlotModeGloss[2], neckCustomGuard, expScale, poreMod, outLin, extraGloss255Out);
        }
        if (numCustomLayers > 3u) {
            ApplyCustomMakeupSlot(CustomMakeupTex3, cMetaUV, customSlotTintStrength[3], customSlotModeGloss[3], neckCustomGuard, expScale, poreMod, outLin, extraGloss255Out);
        }
    }

    // 3. BrowAtlas composition over Meta UV box x=[512..1536), y=[512..768)
    if (browOpacity > 1e-3 && px.x >= 512 && px.x < 1536 && px.y >= 512 && px.y < 768) {
        uint styleClamped = min(browStyle, 3u);
        int2 browPx = int2(px.x - 512, int(styleClamped) * 256 + (px.y - 512));
        float4 browSample = BrowAtlasTex.Load(int3(browPx, 0));
        float  bAlpha = saturate(browSample.a * browOpacity);
        if (bAlpha > 1e-3) {
            float3 nativePigLin = SrgbToLinear(browSample.rgb);
            // Adapt native brow darkness so brows never look chalky on very dark skin
            float3 darkCapLin = outLin * 0.65;
            nativePigLin = min(nativePigLin, darkCapLin);
            float3 customPigLin = SrgbToLinear(saturate(browTintRGB)) * 0.35;
            float peakTint=max(browTintRGB.r,max(browTintRGB.g,browTintRGB.b));
            customPigLin=lerp(min(customPigLin,outLin*.68),customPigLin,smoothstep(.72,.92,peakTint));
            float3 finalPigLin = lerp(nativePigLin, customPigLin, saturate(browTintStrength));
            outLin = lerp(outLin, finalPigLin, bAlpha);
        }
    }
    // The game applies actor tint after sampling the new face. Compensate
    // here so the authored colour is retained, including in the neck blend.
    if ((bodyFlags & 64u) != 0u) {
        outLin = SrgbToLinear(InvertFaceGenPreScale(LinearToSrgb(outLin), saturate(actorTintRGB)));
        faceLowLinOut = SrgbToLinear(InvertFaceGenPreScale(LinearToSrgb(faceLowLinOut), saturate(actorTintRGB)));
    }
    return outLin;
}

float3 EvalTopFaceBilinear(float2 uv, BodyStatsGPU st)
{
    float2 p = uv * float(texSize) - 0.5;
    int2 p0 = int2(floor(p));
    float2 f = p - float2(p0);
    int2 c00 = clamp(p0, int2(0, 0), int2(int(texSize) - 1, int(texSize) - 1));
    int2 c10 = clamp(p0 + int2(1, 0), int2(0, 0), int2(int(texSize) - 1, int(texSize) - 1));
    int2 c01 = clamp(p0 + int2(0, 1), int2(0, 0), int2(int(texSize) - 1, int(texSize) - 1));
    int2 c11 = clamp(p0 + int2(1, 1), int2(0, 0), int2(int(texSize) - 1, int(texSize) - 1));
    float dummyL, dummyG, dummyD;
    float3 dummyLow;
    uint unusedCutColumn;
    float3 v00 = EvalAdaptedFacePoint(c00, st, dummyL, dummyG, dummyD, dummyLow, unusedCutColumn);
    float3 v10 = EvalAdaptedFacePoint(c10, st, dummyL, dummyG, dummyD, dummyLow, unusedCutColumn);
    float3 v01 = EvalAdaptedFacePoint(c01, st, dummyL, dummyG, dummyD, dummyLow, unusedCutColumn);
    float3 v11 = EvalAdaptedFacePoint(c11, st, dummyL, dummyG, dummyD, dummyLow, unusedCutColumn);
    return lerp(lerp(v00, v10, f.x), lerp(v01, v11, f.x), f.y);
}

float3 SampleNeckSurface(int2 p, float3 centre)
{
    p.x = (p.x + int(texSize)) % int(texSize);
    float4 packed = NeckQuatTex.Load(int3(p, 0));
    float magnitude = length(packed);
    if (magnitude <= 0.25) return centre;
    float hand = magnitude < 0.75 ? -1.0 : 1.0;
    float3 neighbour = QuatRotate(packed / magnitude, float3(0, 0, hand));
    return dot(centre, neighbour) > 0.75 ? neighbour : centre;
}

float3 SmoothNapeLighting(int2 p, float h, float4 frame, float hand, float3 authored, float3 detailedNormal)
{
    float3 surface = QuatRotate(frame, float3(0, 0, hand));
    // Limit the filter to the posterior neck walls. The throat, midline and
    // upward-facing shoulder carry different anatomical relief.
    float weight = smoothstep(0.0, 0.10, h) * (1.0 - smoothstep(0.36, 0.59, h))
                 * smoothstep(-0.08, 0.30, -surface.y) * smoothstep(0.22, 0.65, abs(surface.x))
                 * (1.0 - smoothstep(0.36, 0.72, abs(surface.z)));
    [branch] if (weight <= 0.0001) return detailedNormal;
    int dx = max(1, int(round(0.03 * texSize)));
    int dy = min(int(round(0.08 * (neckRows - 1))), min(p.y, int(neckRows) - 1 - p.y));
    float3 average = normalize(SampleNeckSurface(p + int2(-dx,-dy), surface)
                             + SampleNeckSurface(p + int2( dx,-dy), surface)
                             + SampleNeckSurface(p + int2(-dx, dy), surface)
                             + SampleNeckSurface(p + int2( dx, dy), surface));
    // Rotate the underlying surface direction, keeping the detailed skin
    // normal relative to it. Bound the unit-vector displacement to four degrees.
    float3 delta = average - surface;
    float3 target = normalize(surface + delta * (weight * min(1.0, 0.0698 / max(length(delta), 1e-6))));
    float3 local = QuatRotate(float4(-frame.xyz, frame.w), target);
    local.z *= hand;
    float3 axis = float3(-local.y, local.x, 0.0);
    float3 turn = cross(axis, detailedNormal);
    float3 corrected = normalize(detailedNormal + turn + cross(axis, turn) / (1.0 + local.z));
    // Keep a recipient's existing response when its slope differs appreciably
    // from the author's skin. Allow a small correction on otherwise flat skin.
    float cone = min(dot(detailedNormal, authored), 0.998629535f); // cos(3 degrees)
    float cosine = dot(corrected, authored);
    if (cosine >= cone) return corrected;
    float3 tangent = corrected - authored * cosine;
    float tangentLength = length(tangent);
    return tangentLength > 1e-5
        ? authored * cone + tangent * (sqrt(saturate(1.0 - cone * cone)) / tangentLength)
        : detailedNormal;
}

[numthreads(8, 8, 1)]
void ComposeHeadMips0CS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= texSize || dtid.y >= texSize) return;

    uint gCode = ChartGutterTex.Load(int3(dtid.xy, 0));
    uint kind = (gCode >> 22u) & 3u;
    // At V=1 a wrapping renderer filters across the top edge. Extend the bottom
    // skin only into unoccupied padding that is closer to the rim than to the face.
    if (dtid.y < neckYStart && (kind == 3u || kind == 0u)) {
        int2 nearest = int2(gCode & 2047u, (gCode >> 11u) & 2047u);
        float2 offset = float2(nearest - int2(dtid.xy));
        float across = float(dtid.y + 1u);
        if ((kind == 0u && dtid.y < 4u) || (kind == 3u && across * across < dot(offset, offset))) {
            uint bottom = ChartGutterTex.Load(int3(dtid.x, texSize - 1u, 0));
            if (((bottom >> 22u) & 3u) == 2u) {
                gCode = bottom;
                kind = 2u;
            }
        }
    }
    if (kind == 0u) {
        OutBaseMip0[dtid.xy] = float4(0, 0, 0, 1);
        OutNormMip0[dtid.xy] = float4(0.5, 0.5, 1.0, 0.0);
        OutSoftMip0[dtid.xy] = float4(0, 0, 0, 1);
        return;
    }

    // Single-pass exact UV gutter source-pixel redirection (zero distance limit)!
    int2 px = int2(gCode & 2047u, (gCode >> 11u) & 2047u);

    bool isMSN    = (bodyFlags & 2u) != 0u;
    bool hasSpec  = (bodyFlags & 4u) != 0u;
    bool hasSk    = (bodyFlags & 8u) != 0u;

    BodyStatsGPU st = InStatsBuf[0];
    float wLip = 0.0;
    float extraMakeupGloss255 = 0.0;
    float distAboveCut = 0.0;
    float3 faceLowLin = 0.0;
    uint sampleCol;
    float3 faceLin = EvalAdaptedFacePoint(px, st, wLip, extraMakeupGloss255, distAboveCut, faceLowLin, sampleCol);

    float4 canNG = CanNormGlossTex.Load(int3(px, 0));
    float3 outNormTS = normalize(canNG.rgb * 2.0 - 1.0);
    float  baseGloss255 = canNG.a * 255.0;
    float  lipCoverage = smoothstep(0.015, 0.88, wLip);
    float  faceOnlyW  = smoothstep(0.0, 280.0, distAboveCut);
    float  neckUniformW = (1.0 - faceOnlyW) * (1.0 - lipCoverage);
    // Neutralize regional lower-neck/jawline gloss patches & dark crescents across ALL renderers (Vanilla/ENB/CS)
    float  glossEff   = lerp(baseGloss255, st.meta_gloss_med, 0.85 * neckUniformW);
    float  glossRatio = glossEff / max(st.meta_gloss_med, 1.0);
    float  skinGloss  = clamp(glossEff * st.skin_spec_scale + faceOnlyW * max(glossRatio - 1.0, 0.0) * 2.5, 0.0, 96.0);
    float  lipBase    = clamp(baseGloss255 * (1.0 + 0.28 * (st.skin_spec_scale - 1.0)), 12.0, 104.0);
    float  finish     = clamp(lipGlossBoost, 0.1, 3.5);
    float  lipGloss   = (finish <= 1.0)
        ? lerp(3.0, lipBase, (finish - 0.1) / 0.9)
        : lerp(lipBase, 148.0, (finish - 1.0) / 2.5);
    float  outGloss255 = clamp(lerp(skinGloss, lipGloss, lipCoverage) + extraMakeupGloss255, 0.0, 220.0);

    // A wet film smooths the shortest lip-normal detail, preserving the broad
    // lip shape and folds. This also affects specular lobes on skin renderers
    // that take their roughness from a separate material extension.
    float smoothFilm = lipCoverage * smoothstep(1.0, 3.5, finish);
    if (smoothFilm > 0.001) {
        int2 hi = int2(texSize - 1, texSize - 1);
        float3 average = 2.0 * canNG.rgb;
        average += CanNormGlossTex.Load(int3(clamp(px+int2(-4,-3),int2(0,0),hi),0)).rgb;
        average += CanNormGlossTex.Load(int3(clamp(px+int2( 4,-3),int2(0,0),hi),0)).rgb;
        average += CanNormGlossTex.Load(int3(clamp(px+int2(-4, 3),int2(0,0),hi),0)).rgb;
        average += CanNormGlossTex.Load(int3(clamp(px+int2( 4, 3),int2(0,0),hi),0)).rgb;
        outNormTS = normalize(lerp(outNormTS, normalize(average / 3.0 - 1.0), smoothFilm * 0.74));
    }

    // Neck-calibrated subsurface (_sk): matches receiver body _sk 1:1 seamlessly across the neck
    // and submental zone without regional steps, while keeping natural cheek warmth and ear translucency.
    float3 canSk      = CanSoftTex.Load(int3(px, 0)).rgb;
    float3 metaNeckSk = max(float3(st.meta_neck_sk_r, st.meta_neck_sk_g, st.meta_neck_sk_b), 0.015);
    float3 bodySkMed  = float3(st.sk_med_r, st.sk_med_g, st.sk_med_b);
    float3 relSk      = canSk / metaNeckSk;
    float3 modSkRaw   = clamp(1.0 + 0.30 * (relSk - 1.0), 0.78, 1.70);
    // Preserve warm translucent ear cartilage even when V2 neck cut hugs directly beneath the earlobe
    float  earPinnaW  = smoothstep(2.0, 3.2, relSk.r);
    float3 modSk      = lerp(modSkRaw, float3(1.0, 1.0, 1.0), 0.85 * neckUniformW * (1.0 - earPinnaW));
    // Older standard atlases painted cartilage in UV space across the rear chart.
    // Use this recipient's finish in that region, including when it has no native face maps.
    if ((bodyFlags & 16384u) && px.y < int(neckYStart)) {
        float coverage = VanillaUVMapTex.SampleLevel(SampLinearClamp,(float2(px)+0.5)/float(texSize),0).a;
        modSk = lerp(float3(1,1,1),modSk,coverage);
    }
    float3 outSoft    = saturate(bodySkMed * modSk);

    // Transport the original actor's optical channels through the same correspondence as face overlays.
    // The collar still converges to the torso. Artist pigment, pores and the makeup gloss control are separate.
    if ((bodyFlags & 3072u) != 0u && px.y < int(neckYStart)) {
        float4 mapped = VanillaUVMapTex.SampleLevel(SampLinearClamp, (float2(px) + 0.5) / float(texSize), 0);
        float coverage = (bodyFlags & 8192u) ? mapped.a : 1.0;
        float weight = coverage * smoothstep(0.0, 1.0, mapped.b) * smoothstep(0.0, 96.0, distAboveCut);
        float2 sourceUv = mapped.rg * nativeFaceUv.xy + nativeFaceUv.zw;
        if (weight > 0.0 && (bodyFlags & 1024u)) {
            float4 source = NativeFaceGloss.SampleLevel(SampLinearWrap, sourceUv, 0);
            float gloss = (bodyFlags & 4096u) ? source.a : source.r;
            // Keep the relative finish chosen by the author/player on the lips.
            float lipDelta = (lipGloss - lipBase) * lipCoverage;
            outGloss255 = lerp(outGloss255, clamp(255.0 * gloss + lipDelta + extraMakeupGloss255, 0.0, 255.0), weight);
        }
        if (weight > 0.0 && (bodyFlags & 2048u))
            outSoft = lerp(outSoft, NativeFaceSoft.SampleLevel(SampLinearWrap, sourceUv, 0).rgb, weight);
    }

    // Single unified outward collar lookup (shared by above-cut sub-jaw transition AND extended neck -> fast FXC & GPU!)
    bool   extendedSkinGlobal = (bodyFlags & 128u) != 0u;
    float  outwardFromRim     = (px.y >= int(neckYStart))
        ? ((texSize - 1u - uint(px.y)) / float(max(neckRows - 1u, 1u)))
        : 1.0;
    float  wAboveBody         = (extendedSkinGlobal && px.y < int(neckYStart))
        ? (0.44 * (1.0 - smoothstep(0.0, 420.0, distAboveCut)) * (1.0 - lipCoverage))
        : 0.0;
    bool   needOutwardCollar  = extendedSkinGlobal && ((px.y >= int(neckYStart)) || (wAboveBody > 1e-4));
    float3 sharedOutLin       = faceLowLin;
    float  sharedOutGloss     = outGloss255;
    float3 sharedOutSoft      = outSoft;
    if (needOutwardCollar) {
        SampleOutwardCollarAll(sampleCol, outwardFromRim, isMSN, hasSpec, hasSk, outSoft,
                               sharedOutLin, sharedOutGloss, sharedOutSoft);
    }
    if (wAboveBody > 1e-4) {
        faceLin     = saturate(faceLin + (sharedOutLin - faceLowLin) * wAboveBody);
        outGloss255 = clamp(lerp(outGloss255, sharedOutGloss, wAboveBody), 0.0, 220.0);
        outSoft     = saturate(lerp(outSoft, sharedOutSoft, wAboveBody * (1.0 - earPinnaW)));
    }

    float2 metaUV = (float2(px) + 0.5) / float(texSize);

    // --- Pure Face Tattoo & Decal Layering (in exact Premultiplied Porter-Duff Tint-Compensated Space) ---
    float4 tattooPremultAccum = float4(0, 0, 0, 0);
    if (px.y < int(neckYStart)) {
        // 1. Skyrim RaceMenu Face [Ovl*] Vanilla-UV Projection
        if (numFaceOverlays > 0u) {
            float4 vProj = VanillaUVMapTex.SampleLevel(SampLinearClamp, metaUV, 0.0);
            float  vConf = vProj.b;
            if (vConf > 1e-3) {
                float2 vanUV = vProj.rg;
                float4 ov0 = SampleOverlayHelper(FaceOvlTex0, vanUV, faceOvlTintAlpha[0], faceOvlGlow[0], false);
                AccumTattooOver(tattooPremultAccum, ov0.rgb, ov0.a * vConf);
                if (numFaceOverlays > 1u) {
                    float4 ov1 = SampleOverlayHelper(FaceOvlTex1, vanUV, faceOvlTintAlpha[1], faceOvlGlow[1], false);
                    AccumTattooOver(tattooPremultAccum, ov1.rgb, ov1.a * vConf);
                }
                if (numFaceOverlays > 2u) {
                    float4 ov2 = SampleOverlayHelper(FaceOvlTex2, vanUV, faceOvlTintAlpha[2], faceOvlGlow[2], false);
                    AccumTattooOver(tattooPremultAccum, ov2.rgb, ov2.a * vConf);
                }
                if (numFaceOverlays > 3u) {
                    float4 ov3 = SampleOverlayHelper(FaceOvlTex3, vanUV, faceOvlTintAlpha[3], faceOvlGlow[3], false);
                    AccumTattooOver(tattooPremultAccum, ov3.rgb, ov3.a * vConf);
                }
            }
        }
        // 2. Builtin High-Res Native Meta-UV Decal (box x=[256..1792), y=[256..1664) — covers forehead, cheeks, lips, chin & full jawline/stubble!)
        if (builtinDecalIdx > 0u && builtinDecalIdx <= 3u && px.x >= 256 && px.x < 1792 && px.y >= 256 && px.y < 1664) {
            float2 boxUV = float2((float(px.x - 256) + 0.5) / 1536.0, (float(px.y - 256) + 0.5) / 1408.0);
            float2 quadOff = float2((builtinDecalIdx & 1u) ? 0.5 : 0.0, (builtinDecalIdx >= 2u) ? 0.5 : 0.0);
            float4 dec = BuiltinDecalTex.SampleLevel(SampLinearClamp, quadOff + boxUV * 0.5, 0.0);
            float  da = saturate(dec.a * builtinDecalAlpha);
            AccumTattooOver(tattooPremultAccum, dec.rgb, da);
        }
    }

    // --- Neck Seam Bridge (y >= neckYStart) ---
    if (px.y >= int(neckYStart)) {
        int nyRel = px.y - int(neckYStart);
        float4 qRaw = NeckQuatTex.Load(int3(px.x, nyRel, 0));
        float  qLen = length(qRaw);
        if (qLen > 0.25) {
            float4 uvw = NeckUVWWeightTex.Load(int3(px.x, nyRel, 0));
            float2 bodyUV = RemapBodyUV(uvw.rg);
            float  qtLow  = uvw.b;
            float  qtHigh = uvw.a;

            if (px.y == int(texSize) - 1) {
                bodyUV = RemapBodyUV(BotBodyUVBuf[px.x]);
                qtLow  = 0.0;
                qtHigh = 0.0;
            }

            // Strictly outward-only C1 Diffuse Bridge (0% UV-hole contamination + 3x extended transition + crisp skin pores!)
            bool extendedSkin   = (bodyFlags & 128u) != 0u;
            bool customCollarUv = (bodyFlags & 256u) != 0u;
            float fromRim = (texSize - 1u - uint(px.y)) / float(max(neckRows - 1u, 1u));
            float2 rimC = RemapBodyUV(BotBodyUVBuf[px.x]);
            float2 topC   = RemapBodyUV(TopBodyUVBuf[px.x]);
            if (customCollarUv && px.y != int(texSize) - 1) {
                bodyUV = lerp(rimC, topC, clamp(fromRim * 0.25, 0.0, 0.25));
            }
            float horizSmooth = extendedSkin ? smoothstep(0.0, 0.08, fromRim) : 0.0;
            float  wFaceTone   = extendedSkin ? 0.56 * smoothstep(0.0, 1.0, fromRim) : qtLow;

            float3 bLinRim = SampleBodyDiffLin(rimC);
            if (px.y == int(texSize) - 1) {
                faceLin = bLinRim;
            } else if (extendedSkin) {
                // Strictly outward multi-tap low-frequency collar tone (0% UV-hole bleed!)
                float3 bLowCollar = sharedOutLin;

                // Continue across the body chart at its own local texel density. The
                // measured strip can be narrower than the fitted neck. Fade the
                // donor grain before reaching its far edge instead of stretching it.
                uint previous = (uint(px.x) + texSize - 1u) % texSize;
                uint following = (uint(px.x) + 1u) % texSize;
                float2 before = rimC - RemapBodyUV(BotBodyUVBuf[previous]);
                float2 after = RemapBodyUV(BotBodyUVBuf[following]) - rimC;
                float stepUV = min(length(before - round(before)), length(after - round(after)));
                float band = length(topC - rimC);
                float bodyDistance = fromRim * float(neckRows - 1u) * stepUV;
                float fraction = bodyDistance / max(band, 1.e-6);
                float sourceFade = smoothstep(0.15, 0.85, fraction);
                float2 safePoreUV = lerp(rimC, topC, saturate(fraction));
                float3 bLinPore   = SampleBodyDiffLin(safePoreUV);
                float2 dUV = float2(3.0 / float(texSize), 3.0 / float(texSize));
                float3 bMidTap = 0.25 * (
                    SampleBodyDiffLin(safePoreUV + float2(-dUV.x, -dUV.y)) +
                    SampleBodyDiffLin(safePoreUV + float2( dUV.x, -dUV.y)) +
                    SampleBodyDiffLin(safePoreUV + float2(-dUV.x,  dUV.y)) +
                    SampleBodyDiffLin(safePoreUV + float2( dUV.x,  dUV.y))
                );
                float3 bFineHF = bLinPore - bMidTap;
                float3 bMid    = bMidTap - bLowCollar;

                // 3-Band Multi-Scale Frequency-Separated Pyramid Blend matching the face-side above `cutY` to 0.000!
                int2 hiPx = int2(int(texSize) - 1, int(texSize) - 1);
                float3 mTap =
                    SrgbToLinear(CanAlbedoTex.Load(int3(clamp(px + int2(-6, -4), int2(0, 0), hiPx), 0)).rgb) +
                    SrgbToLinear(CanAlbedoTex.Load(int3(clamp(px + int2( 6, -4), int2(0, 0), hiPx), 0)).rgb) +
                    SrgbToLinear(CanAlbedoTex.Load(int3(clamp(px + int2(-6,  4), int2(0, 0), hiPx), 0)).rgb) +
                    SrgbToLinear(CanAlbedoTex.Load(int3(clamp(px + int2( 6,  4), int2(0, 0), hiPx), 0)).rgb);
                float3 canRawLin = SrgbToLinear(CanAlbedoTex.Load(int3(px, 0)).rgb);
                float3 metaHF    = (canRawLin - mTap * 0.25) * st.k_L;
                float3 metaMid   = (faceLin - faceLowLin) - metaHF;

                // Continue the wearer's skin frequencies over the neck. At the rim their
                // sum equals the sampled torso; at the top the authored pores take over.
                float midMix = max(sourceFade, smoothstep(0.0, 0.90, fromRim));
                float detailMix = max(sourceFade, smoothstep(0.0, 0.75, fromRim));
                faceLin = saturate(
                    lerp(bLowCollar, faceLowLin, wFaceTone) +
                    lerp(bMid, metaMid, midMix) +
                    lerp(bFineHF, metaHF, detailMix)
                );
            } else {
                float3 bLinPore   = SampleBodyDiffLin(bodyUV);
                float3 bLowPore   = BodyLowFreqTex.SampleLevel(SampLinearWrap, bodyUV, 0.0).rgb;
                float3 bHF        = bLinPore - bLowPore;
                float3 topBodyLow = BodyLowFreqTex.SampleLevel(SampLinearWrap, topC, 0.0).rgb;
                float3 topFaceLin = EvalTopFaceBilinear(TopFaceUVBuf[px.x], st);
                float dummyNbGloss = 0.0;
                float dummyNbDist = 0.0;
                float3 dummyNbLow = 0.0;
                uint unusedCutColumn;
                float3 faceNeighbor = EvalAdaptedFacePoint(clamp(px + int2(2, -2), int2(0, 0), int2(2047, 2047)), st, wLip, dummyNbGloss, dummyNbDist, dummyNbLow, unusedCutColumn);
                float3 metaHF = (faceLin - faceNeighbor) * 0.5;
                faceLin = saturate(bLowPore + qtLow * (topFaceLin - topBodyLow) + (1.0 - qtHigh) * bHF + qtHigh * metaHF);
            }

            // Cross-Neck Body [Ovl*] Tattoo Bridge!
            // Un-reflect across BotBodyUVBuf[px.x] so tattoos continuing past the CBBE neck-hole boundary (v < 0.5835)
            // climb monotonically up the MetaHead throat with C1 continuity and zero mirror-kink!
            if (numBodyOverlays > 0u) {
                float neckTatW = 1.0 - smoothstep(0.0, max(bodyTatFeather, 0.05), qtLow);
                if (neckTatW > 1e-3) {
                    float2 seamUV = RemapBodyUV(BotBodyUVBuf[px.x]);
                    // Exact C0/C1 continuation across BotBodyUVBuf[px.x] with damped lateral 26-vertex hole pinch:
                    // At px.y == 2047, bodyUV == seamUV ==> tatUV == seamUV (0.000 pixel jump across collar seam!)
                    float2 tatUV  = customCollarUv
                        ? bodyUV
                        : float2(seamUV.x + 0.35 * (seamUV.x - bodyUV.x), 2.0 * seamUV.y - bodyUV.y);

                    float4 bov0 = SampleOverlayHelper(BodyOvlTex0, tatUV, bodyOvlTintAlpha[0], bodyOvlGlow[0], true);
                    AccumTattooOver(tattooPremultAccum, bov0.rgb, bov0.a * neckTatW);

                    if (numBodyOverlays > 1u) {
                        float4 bov1 = SampleOverlayHelper(BodyOvlTex1, tatUV, bodyOvlTintAlpha[1], bodyOvlGlow[1], true);
                        AccumTattooOver(tattooPremultAccum, bov1.rgb, bov1.a * neckTatW);
                    }
                    if (numBodyOverlays > 2u) {
                        float4 bov2 = SampleOverlayHelper(BodyOvlTex2, tatUV, bodyOvlTintAlpha[2], bodyOvlGlow[2], true);
                        AccumTattooOver(tattooPremultAccum, bov2.rgb, bov2.a * neckTatW);
                    }
                    if (numBodyOverlays > 3u) {
                        float4 bov3 = SampleOverlayHelper(BodyOvlTex3, tatUV, bodyOvlTintAlpha[3], bodyOvlGlow[3], true);
                        AccumTattooOver(tattooPremultAccum, bov3.rgb, bov3.a * neckTatW);
                    }
                }
            }

            // O(3) Handedness-Exact Quaternion _msn <-> Tangent Neck Normal Transport!
            float  sHand = (qLen < 0.75) ? -1.0 : 1.0;
            float4 qM = qRaw / qLen;
            float3 authoredNormalTS = outNormTS;
            float3 metaWorldN = normalize(QuatRotate(qM, float3(outNormTS.x, outNormTS.y, outNormTS.z * sHand)));
            float3 bNormSample = BodyNormTex.SampleLevel(SampLinearWrap, bodyUV, 0.0).rgb * 2.0 - 1.0;
            // The body's painted normals describe its own shoulder and collar geometry.
            // Keep matching the exact rim; let the fitted throat supply its own shape above it.
            float headNormalWeight = ((bodyFlags & 128u) != 0u) ? smoothstep(0.0, 0.16, qtLow) : qtLow;
            if (isMSN) {
                float3 bodyWorldN = normalize(float3(bNormSample.x, bNormSample.z, bNormSample.y));
                float3 rotAxis = cross(bodyWorldN, metaWorldN);
                float  sinA = length(rotAxis);
                float  cosA = clamp(dot(bodyWorldN, metaWorldN), -1.0, 1.0);
                float  ang = atan2(sinA, cosA) * headNormalWeight;
                float3 ax = (sinA > 1e-6) ? (rotAxis / sinA) : float3(0, 0, 1);
                float  ca = cos(ang);
                float  sa = sin(ang);
                float3 desiredWorldN = normalize(bodyWorldN * ca + cross(ax, bodyWorldN) * sa + ax * (dot(ax, bodyWorldN) * (1.0 - ca)));
                // Continue the body's collar normal smoothly around ALL 360 degrees relative to
                // the fitted throat/nape. Carrying only the rim angular offset preserves sculpted
                // sternocleidomastoid relief and avoids both a 1cm front-neck snap and shoulder folds.
                if ((bodyFlags & 128u) != 0u) {
                    int2 rim = int2(px.x, int(neckRows) - 1);
                    float4 rimRaw = NeckQuatTex.Load(int3(rim, 0));
                    float rimLen = length(rimRaw);
                    if (rimLen > 0.25) {
                        float4 rimQ = rimRaw / rimLen;
                        float rimHand = rimLen < 0.75 ? -1.0 : 1.0;
                        float3 rimSurface = normalize(QuatRotate(rimQ, float3(0, 0, rimHand)));
                        float rear = smoothstep(0.10, 0.65, -rimSurface.y);
                        float2 rimUV = RemapBodyUV(BotBodyUVBuf[px.x]);
                        float3 receiverRimExact = normalize(BodyNormTex.SampleLevel(SampLinearWrap, rimUV, 0.0).rbg * 2.0 - 1.0);
                        uint left, right;
                        float blend;
                        CollarFieldIndices(uint(px.x), left, right, blend);
                        float3 nLeft = BodyNormTex.SampleLevel(SampLinearWrap, RemapBodyUV(BotBodyUVBuf[left]), 0).rbg;
                        float3 nRight = BodyNormTex.SampleLevel(SampLinearWrap, RemapBodyUV(BotBodyUVBuf[right]), 0).rbg;
                        float3 receiverRimSmooth = lerp(nLeft, nRight, blend) * 2.0 - 1.0;
                        float3 receiverRim = normalize(lerp(receiverRimExact, receiverRimSmooth, horizSmooth));
                        int2 rimPixel = int2(px.x, int(texSize) - 1);
                        float3 rimTS = normalize(CanNormGlossTex.Load(int3(rimPixel, 0)).rgb * 2.0 - 1.0);
                        float3 headRim = normalize(QuatRotate(rimQ, float3(rimTS.xy, rimTS.z * rimHand)));
                        float3 axis = cross(headRim, receiverRim);
                        float sine = length(axis);
                        float cosine = clamp(dot(headRim, receiverRim), -1.0, 1.0);
                        if (px.y == int(texSize) - 1) {
                            desiredWorldN = receiverRimExact;
                        } else if (sine > 1e-5 || cosine > 0.0) {
                            axis /= max(sine, 1e-5);
                            float h = float(int(neckRows) - 1 - nyRel) / max(1.0, float(neckRows - 1u));
                            float decayH = lerp(0.80, 0.94, rear);
                            // A steep receiver shoulder normal belongs at the join. Carrying its full
                            // tilt up the flank paints a hollow onto a smooth, differently shaped neck.
                            // Compress only the reach of large corrections, continuously around the rim.
                            float u = saturate(h / decayH);
                            float mismatch = smoothstep(0.00244, 0.03407, 1.0 - cosine); // about 4 to 15 degrees
                            float localU = u + 2.0 * mismatch * u * (1.0 - u) * (1.0 - u);
                            // Once the underlying neck has turned away from the shoulder,
                            // carrying the shoulder's rotation would shade that bend twice.
                            // Use the surface frame, independent of painted pore detail.
                            float3 localSurface = QuatRotate(qM, float3(0, 0, sHand));
                            float bend = smoothstep(0.0, 0.134, 1.0 - dot(rimSurface, localSurface));
                            localU += bend * localU * (1.0 - localU);
                            float angle = atan2(sine, cosine) * (1.0 - smoothstep(0.0, 1.0, localU));
                            float sn, cs;
                            sincos(angle, sn, cs);
                            desiredWorldN = normalize(metaWorldN * cs + cross(axis, metaWorldN) * sn +
                                                      axis * dot(axis, metaWorldN) * (1.0 - cs));
                        }
                    }
                }
                float4 qConj = float4(-qM.xyz, qM.w);
                float3 rotBack = QuatRotate(qConj, desiredWorldN);
                outNormTS = normalize(float3(rotBack.x, rotBack.y, rotBack.z * sHand));
            } else {
                // RNM (Reoriented Normal Mapping) detail-preserving tangent-space bridge for non-MSN body skins!
                float3 bNormTS = normalize(bNormSample);
                float3 baseMix = normalize(lerp(bNormTS, float3(0.0, 0.0, 1.0), headNormalWeight));
                float3 poreDetail = normalize(lerp(float3(0.0, 0.0, 1.0), outNormTS, headNormalWeight));
                outNormTS = ReorientNormalTS(baseMix, poreDetail);
            }
            if (extendedSkin) outNormTS = SmoothNapeLighting(int2(px.x, nyRel), fromRim, qM, sHand, authoredNormalTS, outNormTS);

            // The private mesh carries the receiver's low-frequency collar direction for
            // renderers that use vertex normals when wet. Express the dry normal in that frame.
            if ((bodyFlags & 512u) != 0u && fromRim < 0.60) {
                float sector = (float(px.x) + 0.5) * (64.0 / float(texSize)) - 0.5;
                int first = int(floor(sector));
                float3 n = normalize(lerp(receiverRim[first & 63].xyz, receiverRim[(first + 1) & 63].xyz, frac(sector)));
                n = normalize(lerp(n, float3(0,0,1), smoothstep(0.0, 0.60, fromRim)));
                float4 inverseTilt = normalize(float4(n.y, -n.x, 0, 1 + n.z));
                outNormTS = QuatRotate(inverseTilt, outNormTS);
            }

            // Flag-Adaptive Specular Glossiness Seam Bridge (strictly outward collar sampling + C1 extended fade!)
            if (extendedSkin) {
                outGloss255 = (px.y == int(texSize) - 1) ? sharedOutGloss : lerp(sharedOutGloss, skinGloss, wFaceTone);
                outSoft     = (px.y == int(texSize) - 1) ? sharedOutSoft  : lerp(sharedOutSoft, outSoft, wFaceTone);
            } else {
                float bodyG255Rim = SampleBodyGloss255(rimC, isMSN, hasSpec);
                float bodyG255    = SampleBodyGloss255(bodyUV, isMSN, hasSpec);
                outGloss255 = (px.y == int(texSize) - 1) ? bodyG255Rim : lerp(bodyG255, skinGloss, qtLow);

                float3 bodySkRim = hasSk ? BodySoftTex.SampleLevel(SampLinearWrap, rimC, 0.0).rgb : outSoft;
                float3 bodySk    = hasSk ? BodySoftTex.SampleLevel(SampLinearWrap, bodyUV, 0.0).rgb : outSoft;
                outSoft = (px.y == int(texSize) - 1) ? bodySkRim : lerp(bodySk, outSoft, qtLow);
            }
        }
    }

    float3 outBaseSrgb = LinearToSrgb(faceLin);

    // Apply tint-invariant tattoo composite (exact Porter-Duff premultiplied over in Z-space -> zero dark halo & 0.00 seam delta!)
    if (tattooPremultAccum.a > 1e-4) {
        float3 T = saturate(actorTintRGB);
        float3 zSkin = EvalFaceGenPreScale(outBaseSrgb, T);
        float3 zMix  = zSkin * (1.0 - tattooPremultAccum.a) + tattooPremultAccum.rgb;
        outBaseSrgb  = InvertFaceGenPreScale(zMix, T);
    }

    OutBaseMip0[dtid.xy] = float4(saturate(outBaseSrgb), 1.0);
    OutNormMip0[dtid.xy] = float4(saturate(outNormTS * 0.5 + 0.5), saturate(outGloss255 / 255.0));
    OutSoftMip0[dtid.xy] = float4(saturate(outSoft), 1.0);
}

// ============================================================================
// Kernel 4: DownsampleMipCS (Linear-light RGB or Vector-Renormalized Normal)
// ============================================================================
cbuffer GroomEyeCB : register(b2)
{
    uint   geWidth;
    uint   geHeight;
    uint   geFlags;          // bit0: srcIsSRGB, bit1: hasAttrTex (groom) / customEyeColor (eye), bit2: isSoftGroom, bit3: isScalpCap, bit4: head hair fibers
    float  geRootDarkening;  // Brows allow 0..2. Hair and beard controls supply 0..1.

    float3 geTargetSrgb;     // Target hair/beard sRGB pigment or eye iris tint
    float  geSilverRatio;    // 0.0 .. 1.0 strand-by-strand silver keratin ratio

    float  geStrandVar;      // 0.0 .. 1.0 per-strand micro-sheen variation (default 0.24)
    float  geEyeBrightness;  // 0.50 .. 2.20 live iris exposure multiplier (default 1.0)
    float  geScleraGuard;    // Soft knee ceiling so eye whites stay natural pearl-ivory
    float  geScleraBright;   // 0.55 .. 1.45 live sclera brightness multiplier (default 1.0)
};

float HeadHairCoverage(float coverage, float root, float seed, bool hasAttributes)
{
    const float tint = dot(geTargetSrgb, float3(.2126, .7152, .0722));
    const float silver = geSilverRatio > .001 ? smoothstep(.984-geSilverRatio, 1.016-geSilverRatio, seed) : 0;
    const float light = smoothstep(.115, .34, lerp(tint, .69, silver));
    const float body = hasAttributes ? 1-smoothstep(.78, 1., root) : smoothstep(.04, .42, coverage);
    return coverage + coverage * (1-coverage) * light * (.33 + .64*body);
}

Texture2D<float4> HairMaskSource : register(t1);
Texture2D<float4> HairMaskAttributes : register(t2);
Texture2D<float4>         InPrevMipTex  : register(t0);
RWTexture2D<unorm float4> OutNextMipTex : register(u0);

[numthreads(8, 8, 1)]
void DownsampleMipCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dstWidth || dtid.y >= dstHeight) return;
    int2 s0 = int2(dtid.xy) * 2;
    int2 maxS = int2(int(srcWidth) - 1, int(srcHeight) - 1);
    float4 c00 = InPrevMipTex.Load(int3(min(s0 + int2(0, 0), maxS), 0));
    float4 c10 = InPrevMipTex.Load(int3(min(s0 + int2(1, 0), maxS), 0));
    float4 c01 = InPrevMipTex.Load(int3(min(s0 + int2(0, 1), maxS), 0));
    float4 c11 = InPrevMipTex.Load(int3(min(s0 + int2(1, 1), maxS), 0));

    if (isNormalMap == 1u) {
        float3 nSum = (c00.rgb * 2.0 - 1.0) + (c10.rgb * 2.0 - 1.0) + (c01.rgb * 2.0 - 1.0) + (c11.rgb * 2.0 - 1.0);
        float  lenN = length(nSum);
        float3 nAvg = (lenN > 1e-5) ? (nSum / lenN) : float3(0, 0, 1);
        float  gAvg = 0.25 * (c00.a + c10.a + c01.a + c11.a);
        OutNextMipTex[dtid.xy] = float4(saturate(nAvg * 0.5 + 0.5), saturate(gAvg));
    } else if (isNormalMap == 2u || isNormalMap == 4u) {
        // Optical-coverage-preserving & alpha-weighted pigment downsample for 1-px UE5 hair fibers (`0x1200` AlphaTest)!
        float w00 = max(c00.a, 0.003), w10 = max(c10.a, 0.003), w01 = max(c01.a, 0.003), w11 = max(c11.a, 0.003);
        float wSum = w00 + w10 + w01 + w11;
        float3 linAvg = (w00 * SrgbToLinear(c00.rgb) + w10 * SrgbToLinear(c10.rgb) +
                         w01 * SrgbToLinear(c01.rgb) + w11 * SrgbToLinear(c11.rgb)) / wSum;
        float  aAvg   = 0.25 * (c00.a + c10.a + c01.a + c11.a);
        float  aMax   = max(max(c00.a, c10.a), max(c01.a, c11.a));
        float  aOut   = saturate((0.74 * aAvg + 0.26 * aMax) * 1.012);
        if (isNormalMap == 4u) {
            // Tint and shadow use the same authored cutout at this footprint.
            // A truncated or single-mip atlas continues with area filtering.
            aOut = aAvg;
            if (hairMaskLod >= 0) {
                float2 uv = (float2(dtid.xy) + .5) / float2(dstWidth, dstHeight);
                float4 src = HairMaskSource.SampleLevel(SampLinearClamp, uv, hairMaskLod);
                bool hasAttr = (geFlags & 2u) != 0u;
                float3 rgb = (geFlags & 1u) ? LinearToSrgb(src.rgb) : src.rgb;
                float root = 0;
                float seed = frac(rgb.r * 29 + rgb.b * 13);
                if (hasAttr) {
                    uint aw, ah;
                    HairMaskAttributes.GetDimensions(aw, ah);
                    float lod = max(0., log2(max(float(aw)/dstWidth, float(ah)/dstHeight)));
                    float4 attr = HairMaskAttributes.SampleLevel(SampLinearClamp, uv, lod);
                    root = saturate(attr.g);
                    seed = saturate(attr.b);
                }
                aOut = saturate(HeadHairCoverage(src.a, root, seed, hasAttr) * geEyeBrightness);
            }
        }
        OutNextMipTex[dtid.xy] = float4(LinearToSrgb(linAvg), aOut);
    } else if (isNormalMap == 3u) {
        // Integral-conserving Porter-Duff downsample for `0x10ED` (`SrcAlpha, InvSrcAlpha`) soft eyebrows & beards:
        // alpha-weighted linear RGB (`0` gutter bleed) + exact box-average alpha (`0` angle/mip popping!).
        float w00 = max(c00.a, 0.002), w10 = max(c10.a, 0.002), w01 = max(c01.a, 0.002), w11 = max(c11.a, 0.002);
        float wSum = w00 + w10 + w01 + w11;
        float3 linAvg = (w00 * SrgbToLinear(c00.rgb) + w10 * SrgbToLinear(c10.rgb) +
                         w01 * SrgbToLinear(c01.rgb) + w11 * SrgbToLinear(c11.rgb)) / wSum;
        float  aOut   = 0.25 * (c00.a + c10.a + c01.a + c11.a);
        OutNextMipTex[dtid.xy] = float4(LinearToSrgb(linAvg), aOut);
    } else {
        float3 linAvg = 0.25 * (SrgbToLinear(c00.rgb) + SrgbToLinear(c10.rgb) + SrgbToLinear(c01.rgb) + SrgbToLinear(c11.rgb));
        float  aAvg   = 0.25 * (c00.a + c10.a + c01.a + c11.a);
        OutNextMipTex[dtid.xy] = float4(LinearToSrgb(linAvg), aAvg);
    }
}

// ============================================================================
// Kernel 5: CompressBC7Mode6CS (Real-Time Hardware BC7 Mode-6 Encoder)
//   Packs each 4x4 texel block into 128-bit uint4:
//   [6:0]   = 0x40 (Mode 6)
//   [62:7]  = R0,R1, G0,G1, B0,B1, A0,A1 (7 bits each)
//   [64:63] = P0, P1 (shared LSB per endpoint -> full 8-bit endpoint precision!)
//   [67:65] = index[0] (3 bits, anchor MSB == 0 enforced via swap)
//   [127:68]= index[1..15] (4 bits each)
// ============================================================================
Texture2D<float4>   InUncompMipTex : register(t0);
RWTexture2D<uint4>  OutBC7Blocks   : register(u0);

void PutBits128(inout uint4 w, inout uint bitPos, uint val, uint numBits)
{
    uint mask = (numBits == 32u) ? 0xffffffffu : ((1u << numBits) - 1u);
    val &= mask;
    uint wordIdx = bitPos >> 5u;
    uint bitOff  = bitPos & 31u;

    if (wordIdx == 0u) {
        w.x |= (val << bitOff);
        if (bitOff + numBits > 32u) w.y |= (val >> (32u - bitOff));
    } else if (wordIdx == 1u) {
        w.y |= (val << bitOff);
        if (bitOff + numBits > 32u) w.z |= (val >> (32u - bitOff));
    } else if (wordIdx == 2u) {
        w.z |= (val << bitOff);
        if (bitOff + numBits > 32u) w.w |= (val >> (32u - bitOff));
    } else {
        w.w |= (val << bitOff);
    }
    bitPos += numBits;
}

[numthreads(8, 8, 1)]
void CompressBC7Mode6CS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= bc7BlocksX || dtid.y >= bc7BlocksY) return;

    int2 basePx = int2(dtid.xy) * 4;
    int2 maxPx  = int2(int(srcWidth) - 1, int(srcHeight) - 1);

    float4 px[16];
    float4 cMin = 255.0;
    float4 cMax = 0.0;
    float4 mean = 0.0;

    [unroll]
    for (int i = 0; i < 16; ++i) {
        int2 coord = min(basePx + int2(i & 3, i >> 2), maxPx);
        float4 v = round(saturate(InUncompMipTex.Load(int3(coord, 0))) * 255.0);
        if (isNormalMap == 3u) v = float4(v.aaa,255.0);
        px[i] = v;
        cMin = min(cMin, v);
        cMax = max(cMax, v);
        mean += v;
    }
    mean *= (1.0 / 16.0);

    // 4D power-iteration principal axis (3 iterations) for crisp diagonal/normal correlation!
    float4 axis = cMax - cMin;
    float axisLen2 = dot(axis, axis);
    float4 e0f = cMin;
    float4 e1f = cMax;

    if (axisLen2 > 1e-3) {
        axis *= rsqrt(axisLen2);
        [unroll]
        for (int it = 0; it < 3; ++it) {
            float4 cov = 0.0;
            [unroll]
            for (int i = 0; i < 16; ++i) {
                float4 d = px[i] - mean;
                cov += d * dot(d, axis);
            }
            float cl2 = dot(cov, cov);
            if (cl2 > 1e-5) axis = cov * rsqrt(cl2);
        }
        float tLo = 1e9;
        float tHi = -1e9;
        [unroll]
        for (int i = 0; i < 16; ++i) {
            float t = dot(px[i] - mean, axis);
            tLo = min(tLo, t);
            tHi = max(tHi, t);
        }
        // Subtle 1/32 inset reduces quantization MSE on smooth skin gradients
        float span = tHi - tLo;
        tLo += span * (1.0 / 32.0);
        tHi -= span * (1.0 / 32.0);
        e0f = clamp(mean + axis * tLo, 0.0, 255.0);
        e1f = clamp(mean + axis * tHi, 0.0, 255.0);
    }

    // Choose shared P-bits P0, P1 in {0, 1} minimizing endpoint rounding error
    uint4 E0_best = 0, E1_best = 0;
    uint  P0_best = 0, P1_best = 0;
    float bestErr0 = 1e9, bestErr1 = 1e9;
    [unroll]
    for (uint p = 0; p < 2u; ++p) {
        float4 q0 = clamp(round((e0f - float(p)) * 0.5), 0.0, 127.0);
        float4 rec0 = q0 * 2.0 + float(p);
        float4 d0 = rec0 - e0f;
        float err0 = dot(d0, d0);
        if (err0 < bestErr0) { bestErr0 = err0; E0_best = uint4(q0); P0_best = p; }

        float4 q1 = clamp(round((e1f - float(p)) * 0.5), 0.0, 127.0);
        float4 rec1 = q1 * 2.0 + float(p);
        float4 d1 = rec1 - e1f;
        float err1 = dot(d1, d1);
        if (err1 < bestErr1) { bestErr1 = err1; E1_best = uint4(q1); P1_best = p; }
    }

    float4 recE0 = float4(E0_best * 2u + P0_best);
    float4 recE1 = float4(E1_best * 2u + P1_best);
    float4 seg   = recE1 - recE0;
    float  seg2  = dot(seg, seg);

    uint idx[16];
    if (seg2 < 1e-4) {
        [unroll]
        for (int i = 0; i < 16; ++i) idx[i] = 0u;
    } else {
        float invSeg2 = 1.0 / seg2;
        [unroll]
        for (int i = 0; i < 16; ++i) {
            float t = saturate(dot(px[i] - recE0, seg) * invSeg2);
            idx[i] = uint(clamp(round(t * 15.0), 0.0, 15.0));
        }
    }

    // Enforce BC7 Mode-6 anchor index[0] MSB == 0 (< 8)
    if (idx[0] >= 8u) {
        uint4 tmpE = E0_best; E0_best = E1_best; E1_best = tmpE;
        uint  tmpP = P0_best; P0_best = P1_best; P1_best = tmpP;
        [unroll]
        for (int i = 0; i < 16; ++i) idx[i] = 15u - idx[i];
    }

    uint4 packed = uint4(0u, 0u, 0u, 0u);
    uint bitPos = 0u;
    PutBits128(packed, bitPos, 0x40u, 7u); // Mode 6
    PutBits128(packed, bitPos, E0_best.r, 7u); PutBits128(packed, bitPos, E1_best.r, 7u);
    PutBits128(packed, bitPos, E0_best.g, 7u); PutBits128(packed, bitPos, E1_best.g, 7u);
    PutBits128(packed, bitPos, E0_best.b, 7u); PutBits128(packed, bitPos, E1_best.b, 7u);
    PutBits128(packed, bitPos, E0_best.a, 7u); PutBits128(packed, bitPos, E1_best.a, 7u);
    PutBits128(packed, bitPos, P0_best, 1u);   PutBits128(packed, bitPos, P1_best, 1u);
    PutBits128(packed, bitPos, idx[0], 3u);
    [unroll]
    for (int i = 1; i < 16; ++i) {
        PutBits128(packed, bitPos, idx[i], 4u);
    }

    OutBC7Blocks[dtid.xy] = packed;
}

// ============================================================================
// Kernel 6: ComposeTorsoOverlayDemoCS (2048x2048 Tint-Invariant Torso Tattoo)
// Applies BodyOvlTex0 onto BodyDiffTex with exact FaceGenRGBTint pre-inversion
// so cross-neck tattoos render seamlessly across BOTH torso & MetaHead neck!
// ============================================================================
[numthreads(8, 8, 1)]
void ComposeTorsoOverlayDemoCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= texSize || dtid.y >= texSize) return;
    float2 uv = (float2(dtid.xy) + 0.5) / float(texSize);
    float3 bRaw = BodyDiffTex.SampleLevel(SampLinearWrap, uv, 0.0).rgb;
    float3 outSrgb = saturate(bRaw);

    if (numBodyOverlays > 0u) {
        float4 bov0 = SampleOverlayHelper(BodyOvlTex0, uv, bodyOvlTintAlpha[0], bodyOvlGlow[0], true);
        if (bov0.a > 1e-4) {
            float3 T = saturate(actorTintRGB);
            float3 zSkin = EvalFaceGenPreScale(outSrgb, T);
            float3 zTat  = bov0.rgb;
            float3 zMix  = lerp(zSkin, zTat, bov0.a);
            outSrgb      = InvertFaceGenPreScale(zMix, T);
        }
    }
    OutBaseMip0[dtid.xy] = float4(saturate(outSrgb), 1.0);
}

// ============================================================================
// Kernel 7 & 8: Next-Gen UE5 Physical Melanin Strand Groom & Eye Optical Suite
//   - ComposeGroomFiberCS : Beer-Lambert Physical Melanin + RootU Follicle AO
//                           + Per-Strand Seed Variation + Silver Keratin Fibers
//   - ComposeEyeIrisCS    : Limbal-Preserving Iris Exposure & Natural Ivory Sclera
// ============================================================================
Texture2D<float4> InGroomOrEyeSrcTex  : register(t0);
Texture2D<float4> InGroomAttrTex      : register(t1);
RWTexture2D<float4> OutGroomOrEyeMip0 : register(u0);

[numthreads(8, 8, 1)]
void ComposeGroomFiberCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= geWidth || dtid.y >= geHeight) return;
    bool srcSrgb = (geFlags & 1u) != 0u;
    bool hasAttr = (geFlags & 2u) != 0u;
    bool isSoftGroom = (geFlags & 4u) != 0u;
    bool isScalpCap = (geFlags & 8u) != 0u;
    float alphaScale = (geEyeBrightness > 0.01) ? clamp(geEyeBrightness, 0.05, 3.50) : 1.0;

    float2 uv = (float2(dtid.xy) + 0.5) / float2(float(geWidth), float(geHeight));
    float4 src = InGroomOrEyeSrcTex.SampleLevel(SampLinearClamp, uv, 0.0);
    float3 srcRgbSrgb = srcSrgb ? LinearToSrgb(saturate(src.rgb)) : saturate(src.rgb);
    float  cov = saturate(src.a);

    if (isScalpCap) {
        // Scalp overlays (`ScalpDiffuse.dds`) carry pre-darkened RGB (~0.12 luma) and high alpha (~0.85)
        // without a strand attribute map. Never run strand rootU/lumaMod absorption on them (which crushes
        // them to near-black) and keep alpha sheer so the actor's live GPU-matched head skin shows naturally
        // through the crown and hair part while softly tinting hair-root depth.
        float3 pigSrgb = clamp(geTargetSrgb, 0.06, 0.98);
        float3 pigLin  = clamp(SrgbToLinear(pigSrgb) * 2.25 + 0.025, 0.035, 0.97);
        float3 sigmaA  = -log(pigLin);
        float  dScalp  = lerp(0.72, 0.96, 0.50 * saturate(geRootDarkening));
        float3 scalpLin = exp(-sigmaA * dScalp);
        if (geSilverRatio > 0.001) {
            float3 silverLin = SrgbToLinear(float3(0.76, 0.78, 0.81));
            scalpLin = lerp(scalpLin, silverLin, saturate(geSilverRatio) * 0.72);
        }
        scalpLin *= lerp(0.96, 1.04, cov);
        float outAlpha = clamp(cov * 0.38 * alphaScale, 0.0, 0.36);
        OutGroomOrEyeMip0[dtid.xy] = float4(LinearToSrgb(saturate(scalpLin)), outAlpha);
        return;
    }

    float rootU = saturate((dot(srcRgbSrgb, float3(0.3333, 0.3333, 0.3334)) - 0.36) * 2.1);
    float seed  = frac(srcRgbSrgb.r * 29.0 + srcRgbSrgb.b * 13.0);
    if (hasAttr) {
        float4 att = InGroomAttrTex.SampleLevel(SampLinearClamp, uv, 0.0);
        rootU = saturate(att.g);
        seed  = saturate(att.b);
    }

    // Chiang / UE5 Beer-Lambert physical hair optical absorption
    float3 pigSrgb = clamp(geTargetSrgb, 0.03, 0.98);
    float3 pigLin  = clamp(SrgbToLinear(pigSrgb) * 2.25 + 0.008, 0.010, 0.97);
    float3 sigmaA  = -log(pigLin);

    float lumaMod = clamp(dot(srcRgbSrgb, float3(0.299, 0.587, 0.114)) / 0.643, 0.60, 1.40);
    float dCore   = lerp(0.72, 1.26, isSoftGroom ? saturate(cov * 2.2) : cov);
    if ((geFlags & 16u) != 0u)
        dCore = lerp(1.08, 1.20, smoothstep(.10, .80, cov));
    float dRoot   = lerp(1.0 + 1.05 * saturate(geRootDarkening), 0.72, pow(saturate(rootU), 0.85));
    float dSeed   = clamp(1.0 - geStrandVar * (seed - 0.5) * 1.15, 0.58, 1.48);
    float dOpt    = clamp((1.30 - 0.42 * lumaMod) * dCore * dRoot * dSeed, 0.38, 1.85);
    // Retain the legacy response through 1. Above it, deepen the proximal part only.
    // Optional attributes encode follicle-to-tip distance in G. Standard brow strips run along +V.
    float alongBrow = hasAttr ? rootU : uv.y;
    dOpt += max(geRootDarkening - 1.0, 0.0) * (1.0 - smoothstep(0.05, 0.85, alongBrow));

    float  sheen  = lerp(0.95, 1.07, sin(saturate(rootU) * 3.14159265));
    float3 fibLin = exp(-sigmaA * dOpt) * sheen;

    // True UE5 strand-by-strand silver/white keratin fibers via per-strand Seed!
    if (geSilverRatio > 0.001) {
        float thr = 1.0 - saturate(geSilverRatio);
        float wSilver = smoothstep(thr - 0.016, thr + 0.016, seed);
        float3 silverLin = SrgbToLinear(float3(0.83, 0.85, 0.88)) * lerp(0.68, 1.04, rootU) * clamp(lumaMod, 0.82, 1.14);
        fibLin = lerp(fibLin, silverLin, wSilver);
    }

    // Increase coverage in pigmented head-hair fibers without painting empty atlas texels.
    // A borrowed style can lack a follicle-to-tip map. In that case preserve faint feathered edges.
    if ((geFlags & 16u) != 0u) {
        cov = HeadHairCoverage(cov,rootU,seed,hasAttr);
    }
    float maxSoftAlpha = lerp(0.92, 0.99, saturate((alphaScale - 1.0) / 1.5));
    float outAlpha = isSoftGroom ? clamp(cov * alphaScale, 0.0, maxSoftAlpha) : clamp(cov * alphaScale, 0.0, 1.0);
    OutGroomOrEyeMip0[dtid.xy] = float4(LinearToSrgb(saturate(fibLin)), outAlpha);
}

[numthreads(8, 8, 1)]
void ComposeEyeIrisCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= geWidth || dtid.y >= geHeight) return;
    bool srcSrgb = (geFlags & 1u) != 0u;
    bool customEyeColor = (geFlags & 2u) != 0u;

    float2 uv = (float2(dtid.xy) + 0.5) / float2(float(geWidth), float(geHeight));
    float4 src = InGroomOrEyeSrcTex.SampleLevel(SampLinearClamp, uv, 0.0);
    float3 colLin = srcSrgb ? saturate(src.rgb) : SrgbToLinear(saturate(src.rgb));

    // Radial iris vs sclera region (`center = (0.500, 0.500)`, `r_iris ~ 348/2048 = 0.170`)
    float rEye = length(uv - float2(0.500, 0.500));
    float wIris = 1.0 - smoothstep(0.156, 0.184, rEye);
    float wPupil = 1.0 - smoothstep(0.040, 0.052, rEye);
    float wStroma = saturate(wIris * (1.0 - wPupil));

    // Optional live OKLab fiber-preserving iris pigment transfer (keeps velvet-black pupil,
    // matched-hue dark limbal ring, MetaHuman radial stroma fibers, and untouched pearl-ivory sclera)
    if (customEyeColor && wStroma > 0.0005) {
        float srcY = dot(colLin, float3(0.2126, 0.7152, 0.0722));
        float wPupilSafe = smoothstep(0.048, 0.064, rEye) * smoothstep(0.004, 0.018, srcY);
        float wScleraSafe = 1.0 - smoothstep(0.158, 0.174, rEye);
        float wColor = saturate(wPupilSafe * wScleraSafe);
        if (wColor > 0.0005) {
            float3 srcLab = LinearRgbToOklab(colLin);
            float3 tgtLin = SrgbToLinear(clamp(geTargetSrgb, 0.02, 0.98));
            float3 tgtLab = LinearRgbToOklab(tgtLin);

            float limbalW = smoothstep(0.136, 0.162, rEye);
            float collaretteW = 1.0 - smoothstep(0.058, 0.095, rEye);
            float fiberRel = clamp(srcLab.x / 0.36, 0.22, 1.75);

            float baseL = clamp(tgtLab.x * 0.84, 0.10, 0.84);
            float outL = clamp(baseL * pow(fiberRel, 0.78) * (1.0 - 0.36 * limbalW) * (1.0 - 0.10 * collaretteW), 0.02, 0.90);
            float chromaScale = clamp(outL / max(tgtLab.x, 0.05), 0.30, 1.15)
                              * lerp(0.72, 1.08, saturate((fiberRel - 0.55) / 0.85))
                              * (1.0 - 0.38 * limbalW);
            float3 outRecolLin = OklabToLinearRgb(float3(outL, tgtLab.y * chromaScale, tgtLab.z * chromaScale));
            colLin = lerp(colLin, outRecolLin, wColor);
        }
    }

    // Boost iris stroma luminously while keeping pupil deep velvet-black & sclera clear limpid pearl-ivory!
    float irisGain = clamp(geEyeBrightness, 0.45, 2.20);
    float scleraMul = (geScleraBright > 0.05) ? clamp(geScleraBright, 0.55, 1.45) : 1.0;
    float scleraGain = scleraMul * lerp(1.0, irisGain, 0.08);
    float3 outLin = colLin * (scleraGain * (1.0-wIris) + irisGain*wStroma + (wIris-wStroma));

    // Clear soft-shoulder sclera guard: prevents chalk-white glare while keeping sclera clean & limpid!
    float maxCeil = clamp(geScleraGuard * scleraMul, 0.28, 0.90);
    float knee = max(0.18, maxCeil - 0.10);
    float3 over = max(outLin - knee, 0.0);
    float  span = max(maxCeil - knee, 0.05);
    float3 softSclera = min(outLin, knee) + (span * over) / (over + span);
    outLin = lerp(softSclera, outLin, wIris);

    OutGroomOrEyeMip0[dtid.xy] = float4(LinearToSrgb(saturate(outLin)), src.a);
}
)HLSL";

} // namespace agy_m2
