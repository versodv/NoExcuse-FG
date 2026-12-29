// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Shared RDNA 2 Experimental INT8 (DP4A / dot4add_i8packed) Weight + Scale Arena Layout.
// Supports TWO distinct opt-in profiles:
//   - RDNA2Int8=1 (staticMode=false): Safe Dynamic INT8 DP4A (per-row/per-pixel dynamic scale, zero OOD clipping)
//   - RDNA2Int8=2 (staticMode=true) : Aggressive Static INT8 DP4A v6 (calibrated per-tensor static scales folded
//                                     into per-OC weight scales -> pure int32 inner loops, ~24 VGPRs, 0 extra barriers)
// Included by:
//   - src/wrapper.cpp (CPU FP16 -> INT8 per-row quantization inside ffxCreateContext)
//   - tools/gen_rdna2_fasternet.cpp (--int8 / --int8-static)
//   - tools/gen_rdna2_conv.cpp (--int8 / --int8-static)
// Guarantees 100% bit-exact offset agreement between CPU quantization and GPU shaders.

#include <cstdint>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <vector>
#include <mutex>
#if defined(__x86_64__) || defined(_M_X64)
#include <smmintrin.h>
#include <cpuid.h>
#endif

namespace rdna2_int8 {

static constexpr uint32_t ORIG_INIT_SIZE      = 10657152u;
static constexpr uint32_t FP16_ISLAND_START   = 10657152u;
static constexpr uint32_t FP16_ISLAND_ORIG    = 10385664u;
static constexpr uint32_t EXTRA_FP16_SIZE     = 524288u;
static constexpr uint32_t BASE_NEW_INIT_SIZE  = ORIG_INIT_SIZE + EXTRA_FP16_SIZE; // 11,181,440 B
static constexpr uint32_t INT8_ARENA_BASE     = 11181568u; // 256-byte aligned right after FP16 island

// Static per-tensor activation ranges (calibrated strictly on Scene 0 Normal SDR;
// clamping to [-127, +127] ensures safe saturation with zero wraparound on OOD inputs).
static constexpr float K_SCALE_RES192   =  3.0f;
static constexpr float K_SCALE_RES128   =  4.0f;
static constexpr float K_SCALE_RES96    = 7.0f;
static constexpr float K_SCALE_RES48    = 5.0f;
static constexpr float K_SCALE_P154_IN  = 48.0f;
static constexpr float K_SCALE_P154_OUT = 24.0f;
static constexpr float K_SCALE_FN48      = 48.0f;
static constexpr float K_SCALE_FN48_H    = 48.0f;
static constexpr float K_SCALE_FN48_DOWN = 48.0f;
static constexpr float K_SCALE_FN48_UP   = 96.0f;
static constexpr float K_SCALE_FN48_UP_H = 96.0f;
static constexpr float K_SCALE_FN64     = 48.0f;
static constexpr float K_SCALE_FN64_H   = 48.0f;
static constexpr float K_SCALE_PLANAR   =  6.0f;

static constexpr uint32_t initFp16Off(uint32_t origOff) {
    return FP16_ISLAND_START + 2u * (origOff - FP16_ISLAND_ORIG);
}

enum TensorKind : uint32_t {
    KIND_TILED_16x16         = 0, // numGroups sequential scale-groups, each tilesPerGroup x 512B FP16 tiles -> 256B INT8 tiles
    KIND_UPSAMPLE_2x2        = 1, // numOc x (numIc x 4 subpixel) strided FP16 -> reordered (oc, sub, ic) 256B INT8 tiles
    KIND_PASS176_STAGE4      = 2, // pass176 Stage 4: 4 sub x 3 pl x 16 rows x 64 contiguous FP16 -> (sub, pl, ic) 256B INT8 tiles
    KIND_UPSAMPLE_2x2_PER_IC = 3, // numOc x 4 subpixel x numIc strided FP16 -> per-(oc, sub, ic) 256B INT8 tile + own 64B scale
};

struct TensorSpec {
    int        passId;
    int        stage;         // 0 for conv passes, 1..4 for FasterNet stages
    TensorKind kind;
    uint32_t   srcFp16Off;
    uint32_t   numGroups;     // number of 16-row scale groups (each scale group = 64 B FP32 scales)
    uint32_t   tilesPerGroup; // number of 16x16 tiles per scale group (each INT8 tile = 256 B)
    uint32_t   numOc;         // used by KIND_UPSAMPLE_2x2* (PER_IC: numGroups == numOc * 4 * numIc, tilesPerGroup == 1)
    float      foldedActScale;// 1.0f for dynamic mode; staticRange/127.0f (or /254.0f for offset-ReLU) folded into weight scale
    uint32_t   srcBiasOff = 0u; // optional FP32 bias offset in InitializerBuffer for zeroPoint-adjusted bias copy
    int32_t    zeroPoint  = 0;  // optional unsigned->signed activation zero-point (127 for Offset-ReLU [-127,+127])
};

struct TensorLayout {
    TensorSpec spec;
    uint32_t   dstWeightOff; // byte offset in InitializerBuffer (256-byte aligned)
    uint32_t   dstScaleOff;  // byte offset in InitializerBuffer (64-byte aligned)
    uint32_t   dstBiasOff;   // optional adjusted FP32 bias offset in InitializerBuffer (64-byte aligned, 0 if unused)
    uint32_t   weightBytes;
    uint32_t   scaleBytes;
    uint32_t   biasBytes;
};

static inline std::vector<TensorSpec> buildTensorSpecs(bool staticMode = false) {
    std::vector<TensorSpec> v;
    v.reserve(128);

    auto sAct = [&](float range) -> float {
        return staticMode ? (range / 127.0f) : 1.0f;
    };

    // 1. FasterNet 48 (8 passes)
    static const struct { int id; uint32_t w0; } kFn48[] = {
        {158, 10385664u}, {160, 10397952u}, {162, 10410240u}, {164, 10422528u},
        {178, 10592384u}, {180, 10604672u}, {182, 10616960u}, {184, 10629248u},
    };
    for (const auto& p : kFn48) {
        const float fnS  = (p.id >= 178) ? K_SCALE_FN48_UP   : K_SCALE_FN48_DOWN;
        const float fnSH = (p.id >= 178) ? K_SCALE_FN48_UP_H : K_SCALE_FN48_H;
        const bool useOffsetRelu = staticMode && (p.id >= 178);
        if (staticMode) {
            v.push_back({p.id, 1, KIND_TILED_16x16, initFp16Off(p.w0),          1u, 9u, 1u, sAct(fnS)});
        } else {
            v.push_back({p.id, 1, KIND_TILED_16x16, initFp16Off(p.w0),          3u, 3u, 1u, 1.0f});
        }
        v.push_back({p.id, 2, KIND_TILED_16x16, initFp16Off(p.w0 + 2432u),  6u, 3u, 6u, sAct(fnS)});
        v.push_back({p.id, 3, KIND_TILED_16x16, initFp16Off(p.w0 + 7424u),  3u, 6u, 3u,
                     useOffsetRelu ? (fnSH / 254.0f) : sAct(fnSH),
                     useOffsetRelu ? (p.w0 + 12032u) : 0u,
                     useOffsetRelu ? 127 : 0});
    }

    // 2. FasterNet 64 (5 passes: 168, 170, 172, 174, 176)
    // Always use Dynamic INT8 layout in both INT8 profiles: avoids HDR/FastMotion clipping
    // while preserving full -24% DP4A speedup over FP16.
    static const struct { int id; uint32_t w0; } kFn64[] = {
        {168, 10447360u}, {170, 10473856u}, {172, 10500352u}, {174, 10526848u},
        {176, 10553344u},
    };
    for (const auto& p : kFn64) {
        v.push_back({p.id, 1, KIND_TILED_16x16, initFp16Off(p.w0),         12u,  3u, 4u, 1.0f});
        v.push_back({p.id, 2, KIND_TILED_16x16, initFp16Off(p.w0 + 9344u),  8u,  4u, 8u, 1.0f});
        v.push_back({p.id, 3, KIND_TILED_16x16, initFp16Off(p.w0 + 18048u), 4u,  8u, 4u, 1.0f});
    }
    // pass176 Stage 4 (2x2 upsample 64->48, dynamic in both INT8 profiles)
    v.push_back({176, 4, KIND_PASS176_STAGE4, initFp16Off(10579840u), 12u, 4u, 3u, 1.0f});

    // 3. Conv / ResBlocks / Upsample / Stride-2 (all 44 passes except pass188 Softmax)
    // Standalone passes
    v.push_back({ 22, 0, KIND_TILED_16x16, 116096u,                staticMode ? 6u  : (6u * 6u * 3u), staticMode ? 54u : 3u,  6u, sAct(K_SCALE_PLANAR)});
    v.push_back({ 24, 0, KIND_TILED_16x16, 282368u,                staticMode ? 12u : (12u * 6u),     staticMode ? 24u : 4u, 12u, sAct(K_SCALE_PLANAR)});
    v.push_back({ 61, 0, KIND_TILED_16x16, 5996032u,               staticMode ? 8u  : (8u * 4u),      staticMode ? 16u : 4u,  8u, sAct(K_SCALE_PLANAR)});
    v.push_back({ 90, 0, KIND_TILED_16x16, 8553856u,               staticMode ? 6u  : (6u * 3u),      staticMode ? 12u : 4u,  6u, sAct(K_SCALE_PLANAR)});
    v.push_back({115, 0, KIND_TILED_16x16, 9964672u,               staticMode ? 2u  : (2u * 2u),      staticMode ?  8u : 4u,  2u, sAct(K_SCALE_PLANAR)});
    v.push_back({145, 0, KIND_UPSAMPLE_2x2, 10337920u,             2u * 4u,                           3u,                     2u, sAct(K_SCALE_RES48)});
    v.push_back({154, 0, KIND_TILED_16x16, 10354560u,              2u * 2u * 3u,                   3u,                     2u, 1.0f}); // dynamic 2-wave 0-BC in both INT8 profiles (RGB+MV range!)
    v.push_back({156, 0, KIND_TILED_16x16, 10373120u,              staticMode ? 3u  : (3u * 2u),      staticMode ?  8u : 4u,  3u, sAct(K_SCALE_P154_OUT)});
    v.push_back({166, 0, KIND_TILED_16x16, initFp16Off(10434816u), staticMode ? 4u  : (4u * 3u),      staticMode ? 12u : 4u,  4u, sAct(K_SCALE_FN48)});
    v.push_back({186, 0, KIND_UPSAMPLE_2x2_PER_IC, initFp16Off(10641536u), 2u * 4u * 3u, 1u, 2u, 1.0f}); // per-plane 16-ch dynamic in both INT8 profiles (1 barrier, 3x finer scale!)

    // kUpsample2x2 (50, 79, 108)
    v.push_back({ 50, 0, KIND_UPSAMPLE_2x2, 5745152u,  6u * 4u, 12u, 6u, 1.0f}); // dynamic in both INT8 profiles
    v.push_back({ 79, 0, KIND_UPSAMPLE_2x2, 8425472u,  4u * 4u,  8u, 4u, sAct(K_SCALE_RES128)});
    v.push_back({108, 0, KIND_UPSAMPLE_2x2, 9921280u,  3u * 4u,  6u, 3u, sAct(K_SCALE_RES96)});

    // kConv32 (4, 6, 12, 14, 117)
    static const struct { int id; uint32_t w0; } kC32[] = {
        {4, 4224u}, {6, 22784u}, {12, 49792u}, {14, 68352u}, {117, 9972992u},
    };
    for (const auto& p : kC32) {
        v.push_back({p.id, 0, KIND_TILED_16x16, p.w0, staticMode ? 2u : (2u * 2u * 3u), staticMode ? 18u : 3u, 2u, sAct(K_SCALE_PLANAR)});
    }

    // kPlanar3x3 (59, 88)
    v.push_back({59, 0, KIND_TILED_16x16, 5922048u, staticMode ? 4u : (4u * 4u * 3u), staticMode ? 36u : 3u, 4u, sAct(K_SCALE_PLANAR)});
    v.push_back({88, 0, KIND_TILED_16x16, 8512128u, 3u * 3u * 3u, 3u, 3u, 1.0f}); // dynamic in both INT8 profiles

    // kStride2 (57, 86, 119)
    v.push_back({ 57, 0, KIND_TILED_16x16, 5905408u, staticMode ? 4u : (4u * 2u), staticMode ? 8u : 4u, 4u, sAct(K_SCALE_PLANAR)});
    v.push_back({ 86, 0, KIND_TILED_16x16, 8499584u, staticMode ? 3u : (3u * 2u), staticMode ? 8u : 4u, 3u, sAct(K_SCALE_PLANAR)});
    v.push_back({119, 0, KIND_TILED_16x16, 9991552u, staticMode ? 3u : (3u * 2u), staticMode ? 8u : 4u, 3u, sAct(K_SCALE_PLANAR)});

    // kRes48 (121..142)
    static const struct { int id; uint32_t w0; } kR48[] = {
        {121, 10004096u}, {124, 10045824u}, {127, 10087552u}, {130, 10129280u},
        {133, 10171008u}, {136, 10212736u}, {139, 10254464u}, {142, 10296192u},
    };
    for (const auto& p : kR48) {
        v.push_back({p.id, 0, KIND_TILED_16x16, p.w0, staticMode ? 3u : (3u * 3u * 3u), staticMode ? 27u : 3u, 3u, sAct(K_SCALE_RES48)});
    }

    // kRes96 (92..106)
    static const struct { int id; uint32_t w0; } kR96[] = {
        { 92, 8591104u}, { 94, 8757376u}, { 96, 8923648u}, { 98, 9089920u},
        {100, 9256192u}, {102, 9422464u}, {104, 9588736u}, {106, 9755008u},
    };
    for (const auto& p : kR96) {
        v.push_back({p.id, 0, KIND_TILED_16x16, p.w0, staticMode ? 6u : (6u * 6u * 3u), staticMode ? 54u : 3u, 6u, sAct(K_SCALE_RES96)});
    }

    // kRes128 (63..77)
    static const struct { int id; uint32_t w0; } kR128[] = {
        {63, 6062080u}, {65, 6357504u}, {67, 6652928u}, {69, 6948352u},
        {71, 7243776u}, {73, 7539200u}, {75, 7834624u}, {77, 8130048u},
    };
    for (const auto& p : kR128) {
        v.push_back({p.id, 0, KIND_TILED_16x16, p.w0, staticMode ? 8u : (8u * 8u * 3u), staticMode ? 72u : 3u, 8u, sAct(K_SCALE_RES128)});
    }

    // kRes192 (26..47: 8x 192->192 3x3 ResBlocks -- highest arithmetic intensity in entire network!)
    static const struct { int id; uint32_t w0; } kR192[] = {
        {26,  430592u}, {29, 1094912u}, {32, 1759232u}, {35, 2423552u},
        {38, 3087872u}, {41, 3752192u}, {44, 4416512u}, {47, 5080832u},
    };
    for (const auto& p : kR192) {
        v.push_back({p.id, 0, KIND_TILED_16x16, p.w0, staticMode ? 12u : (12u * 12u * 3u), staticMode ? 108u : 3u, 12u, sAct(K_SCALE_RES192)});
    }

    return v;
}

static inline uint32_t alignUp(uint32_t v, uint32_t a) {
    return (v + (a - 1u)) & ~(a - 1u);
}

struct ArenaLayout {
    std::vector<TensorLayout> tensors;
    uint32_t totalInitSize = 0;

    const TensorLayout* find(int passId, int stage = 0) const {
        for (const auto& t : tensors) {
            if (t.spec.passId == passId && t.spec.stage == stage) return &t;
        }
        return nullptr;
    }
};

static inline ArenaLayout buildArenaLayout(bool staticMode = false) {
    ArenaLayout out;
    auto specs = buildTensorSpecs(staticMode);
    out.tensors.reserve(specs.size());
    uint32_t cur = INT8_ARENA_BASE;
    for (const auto& s : specs) {
        TensorLayout tl{};
        tl.spec        = s;
        tl.weightBytes = s.numGroups * s.tilesPerGroup * 256u;
        tl.scaleBytes  = s.numGroups * 64u;
        tl.biasBytes   = (s.srcBiasOff != 0u) ? (s.numGroups * 64u) : 0u;
        cur            = alignUp(cur, 256u);
        tl.dstWeightOff = cur;
        cur            += tl.weightBytes;
        cur            = alignUp(cur, 64u);
        tl.dstScaleOff  = cur;
        cur            += tl.scaleBytes;
        if (tl.biasBytes > 0u) {
            cur           = alignUp(cur, 64u);
            tl.dstBiasOff = cur;
            cur          += tl.biasBytes;
        }
        out.tensors.push_back(tl);
    }
    out.totalInitSize = alignUp(cur, 256u);
    return out;
}

static inline uint32_t getTotalInitSize(bool staticMode = false) {
    static const uint32_t kDyn    = buildArenaLayout(false).totalInitSize;
    static const uint32_t kStatic = buildArenaLayout(true).totalInitSize;
    return staticMode ? kStatic : kDyn;
}

// IEEE-754 half (FP16) -> float32 (exact for all normals, subnormals, zero)
static inline float fp16ToFp32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            float v = (float)mant * (1.0f / 16777216.0f);
            return sign ? -v : v;
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static inline int8_t quantSymI8(float w, float invScale) {
    float v = w * invScale;
    if (v >=  127.0f) return  127;
    if (v <= -127.0f) return -127;
    return (int8_t)((int)(v >= 0.0f ? (v + 0.5f) : (v - 0.5f)));
}

// Fast Write-Combined (D3D12_HEAP_TYPE_UPLOAD) -> cached RAM streaming reader.
// Plain memcpy() on WC memory runs at ~17 MB/s (~650 ms for 11 MB); SSE4.1 MOVNTDQA runs at >10 GB/s (~1 ms)!
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("sse4.1")))
static inline void copyFromWcSse41(uint8_t* dst, const uint8_t* src, size_t bytes) {
    size_t i = 0;
    const uintptr_t mis = (uintptr_t)src & 15u;
    if (mis != 0u) {
        size_t head = std::min<size_t>(16u - mis, bytes);
        memcpy(dst, src, head);
        dst += head; src += head; bytes -= head;
    }
    _mm_mfence();
    for (; i + 64u <= bytes; i += 64u) {
        __m128i v0 = _mm_stream_load_si128((__m128i*)(src + i +  0u));
        __m128i v1 = _mm_stream_load_si128((__m128i*)(src + i + 16u));
        __m128i v2 = _mm_stream_load_si128((__m128i*)(src + i + 32u));
        __m128i v3 = _mm_stream_load_si128((__m128i*)(src + i + 48u));
        _mm_storeu_si128((__m128i*)(dst + i +  0u), v0);
        _mm_storeu_si128((__m128i*)(dst + i + 16u), v1);
        _mm_storeu_si128((__m128i*)(dst + i + 32u), v2);
        _mm_storeu_si128((__m128i*)(dst + i + 48u), v3);
    }
    for (; i + 16u <= bytes; i += 16u) {
        __m128i v = _mm_stream_load_si128((__m128i*)(src + i));
        _mm_storeu_si128((__m128i*)(dst + i), v);
    }
    if (i < bytes) memcpy(dst + i, src + i, bytes - i);
}
#endif

static inline void copyFromWriteCombined(uint8_t* dst, const uint8_t* src, size_t bytes) {
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
    static const bool s_hasSse41 = []() {
        unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
        if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
            return (ecx & (1u << 19)) != 0u;
        }
        return false;
    }();
    if (s_hasSse41) {
        copyFromWcSse41(dst, src, bytes);
        return;
    }
#endif
    memcpy(dst, src, bytes);
}

// One-time 256 KB FP16->FP32 LUT (maps NaN/Inf to 0.0f so inner quantization loops are branchless).
static inline const float* getFp16ToFp32Lut() {
    static float s_lut[65536];
    static std::once_flag s_once;
    std::call_once(s_once, []() {
        for (uint32_t i = 0; i < 65536u; ++i) {
            float w = fp16ToFp32((uint16_t)i);
            s_lut[i] = std::isfinite(w) ? w : 0.0f;
        }
    });
    return s_lut;
}

// Quantizes all configured tensors from FP16 regions in `initBuf` [0..BASE_NEW_INIT_SIZE)
// into a cached system-RAM arena, and copies sequentially to `dstArena` (ZERO WC readback!).
static inline bool quantizeAllWeightsToArena(
    const uint8_t* srcInitBuf, bool staticMode,
    uint8_t* dstArena, size_t dstSize,
    uint32_t& outBaseOff, uint32_t& outCopyBytes)
{
    static std::mutex s_cacheMtx;
    static std::vector<uint8_t> s_cachedDyn;
    static std::vector<uint8_t> s_cachedStatic;

    outBaseOff = INT8_ARENA_BASE;
    {
        std::lock_guard<std::mutex> lk(s_cacheMtx);
        const auto& cached = staticMode ? s_cachedStatic : s_cachedDyn;
        if (!cached.empty()) {
            outCopyBytes = (uint32_t)cached.size();
            if (!dstArena || cached.size() > dstSize) return false;
            memcpy(dstArena, cached.data(), cached.size());
            return true;
        }
    }

    if (!srcInitBuf || !dstArena) return false;
    const ArenaLayout layout = buildArenaLayout(staticMode);
    const uint32_t arenaBytes = (layout.totalInitSize > INT8_ARENA_BASE) ? (layout.totalInitSize - INT8_ARENA_BASE) : 0u;
    outCopyBytes = arenaBytes;
    if (arenaBytes == 0u || arenaBytes > dstSize) return false;

    std::vector<uint8_t> sysSrc(BASE_NEW_INIT_SIZE);
    copyFromWriteCombined(sysSrc.data(), srcInitBuf, BASE_NEW_INIT_SIZE);
    std::vector<uint8_t> sysArena(arenaBytes, 0u);
    const float* lut = getFp16ToFp32Lut();

    float rowTmp[2048];

    for (const auto& tl : layout.tensors) {
        const auto& s = tl.spec;
        int8_t* dstW = (int8_t*)(sysArena.data() + (tl.dstWeightOff - INT8_ARENA_BASE));
        float*  dstS = (float*) (sysArena.data() + (tl.dstScaleOff  - INT8_ARENA_BASE));

        if (s.kind == KIND_TILED_16x16) {
            const uint8_t* srcBase = sysSrc.data() + s.srcFp16Off;
            float* dstB = (tl.dstBiasOff != 0u) ? (float*)(sysArena.data() + (tl.dstBiasOff - INT8_ARENA_BASE)) : nullptr;
            for (uint32_t g = 0; g < s.numGroups; ++g) {
                const uint32_t tpg = s.tilesPerGroup;
                const uint8_t* gSrc = srcBase + (g * tpg) * 512u;
                int8_t*        gDst = dstW    + (g * tpg) * 256u;
                float*         gScl = dstS    + g * 16u;
                float*         gBias = dstB ? (dstB + g * 16u) : nullptr;
                const float*   gSrcBias = (s.srcBiasOff != 0u) ? (const float*)(sysSrc.data() + s.srcBiasOff + g * 64u) : nullptr;

                for (uint32_t r = 0; r < 16u; ++r) {
                    float maxAbs = 0.0f;
                    for (uint32_t t = 0; t < tpg; ++t) {
                        const uint16_t* rowFp16 = (const uint16_t*)(gSrc + t * 512u + r * 32u);
                        float* dstRow = rowTmp + t * 16u;
                        for (uint32_t k = 0; k < 16u; ++k) {
                            float w = lut[rowFp16[k]];
                            dstRow[k] = w;
                            float aw = std::fabs(w);
                            if (aw > maxAbs) maxAbs = aw;
                        }
                    }
                    float scale = (maxAbs > 1e-12f) ? (maxAbs / 127.0f) : 0.0f;
                    float invS  = (maxAbs > 1e-12f) ? (127.0f / maxAbs) : 0.0f;
                    gScl[r] = scale * s.foldedActScale;
                    int32_t sumWq = 0;
                    for (uint32_t t = 0; t < tpg; ++t) {
                        int8_t* rowI8 = gDst + t * 256u + r * 16u;
                        const float* srcRow = rowTmp + t * 16u;
                        for (uint32_t k = 0; k < 16u; ++k) {
                            int8_t q = quantSymI8(srcRow[k], invS);
                            rowI8[k] = q;
                            sumWq += (int32_t)q;
                        }
                    }
                    if (gBias && gSrcBias) {
                        float bOrig = gSrcBias[r];
                        if (!std::isfinite(bOrig)) bOrig = 0.0f;
                        gBias[r] = bOrig + (float)s.zeroPoint * gScl[r] * (float)sumWq;
                    }
                }
            }
        } else if (s.kind == KIND_UPSAMPLE_2x2_PER_IC) {
            static const uint32_t kSubOff[4] = {0u, 1024u, 512u, 1536u};
            const uint32_t nOc = s.numOc;
            const uint32_t nIc = s.numGroups / (nOc * 4u);
            const uint8_t* srcBase = sysSrc.data() + s.srcFp16Off;
            for (uint32_t oc = 0; oc < nOc; ++oc) {
                for (uint32_t sub = 0; sub < 4u; ++sub) {
                    for (uint32_t ic = 0; ic < nIc; ++ic) {
                        const uint32_t g = (oc * 4u + sub) * nIc + ic;
                        int8_t* gDst = dstW + g * 256u;
                        float*  gScl = dstS + g * 16u;
                        const uint32_t tileOff = oc * (nIc * 2048u) + ic * 2048u + kSubOff[sub];
                        for (uint32_t r = 0; r < 16u; ++r) {
                            float maxAbs = 0.0f;
                            const uint16_t* rowFp16 = (const uint16_t*)(srcBase + tileOff + r * 32u);
                            for (uint32_t k = 0; k < 16u; ++k) {
                                float w = lut[rowFp16[k]];
                                rowTmp[k] = w;
                                float aw = std::fabs(w);
                                if (aw > maxAbs) maxAbs = aw;
                            }
                            float scale = (maxAbs > 1e-12f) ? (maxAbs / 127.0f) : 0.0f;
                            float invS  = (maxAbs > 1e-12f) ? (127.0f / maxAbs) : 0.0f;
                            gScl[r] = scale * s.foldedActScale;
                            int8_t* rowI8 = gDst + r * 16u;
                            for (uint32_t k = 0; k < 16u; ++k) {
                                rowI8[k] = quantSymI8(rowTmp[k], invS);
                            }
                        }
                    }
                }
            }
        } else if (s.kind == KIND_UPSAMPLE_2x2) {
            static const uint32_t kSubOff[4] = {0u, 1024u, 512u, 1536u};
            const uint32_t nOc = s.numOc;
            const uint32_t nIc = s.tilesPerGroup;
            const uint8_t* srcBase = sysSrc.data() + s.srcFp16Off;
            for (uint32_t oc = 0; oc < nOc; ++oc) {
                for (uint32_t sub = 0; sub < 4u; ++sub) {
                    const uint32_t g = oc * 4u + sub;
                    int8_t* gDst = dstW + (g * nIc) * 256u;
                    float*  gScl = dstS + g * 16u;
                    for (uint32_t r = 0; r < 16u; ++r) {
                        float maxAbs = 0.0f;
                        for (uint32_t ic = 0; ic < nIc; ++ic) {
                            const uint32_t tileOff = oc * (nIc * 2048u) + ic * 2048u + kSubOff[sub];
                            const uint16_t* rowFp16 = (const uint16_t*)(srcBase + tileOff + r * 32u);
                            float* dstRow = rowTmp + ic * 16u;
                            for (uint32_t k = 0; k < 16u; ++k) {
                                float w = lut[rowFp16[k]];
                                dstRow[k] = w;
                                float aw = std::fabs(w);
                                if (aw > maxAbs) maxAbs = aw;
                            }
                        }
                        float scale = (maxAbs > 1e-12f) ? (maxAbs / 127.0f) : 0.0f;
                        float invS  = (maxAbs > 1e-12f) ? (127.0f / maxAbs) : 0.0f;
                        gScl[r] = scale * s.foldedActScale;
                        for (uint32_t ic = 0; ic < nIc; ++ic) {
                            int8_t* rowI8 = gDst + ic * 256u + r * 16u;
                            const float* srcRow = rowTmp + ic * 16u;
                            for (uint32_t k = 0; k < 16u; ++k) {
                                rowI8[k] = quantSymI8(srcRow[k], invS);
                            }
                        }
                    }
                }
            }
        } else if (s.kind == KIND_PASS176_STAGE4) {
            const uint8_t* srcBase = sysSrc.data() + s.srcFp16Off;
            for (uint32_t sy = 0; sy < 2u; ++sy) {
                for (uint32_t sx = 0; sx < 2u; ++sx) {
                    for (uint32_t pl = 0; pl < 3u; ++pl) {
                        const uint32_t g = (sy * 2u + sx) * 3u + pl;
                        const uint8_t* plSrc = srcBase + sy * 12288u + sx * 6144u + pl * 2048u;
                        int8_t* gDst = dstW + (g * 4u) * 256u;
                        float*  gScl = dstS + g * 16u;
                        for (uint32_t r = 0; r < 16u; ++r) {
                            float maxAbs = 0.0f;
                            const uint16_t* rowFp16 = (const uint16_t*)(plSrc + r * 128u);
                            for (uint32_t k = 0; k < 64u; ++k) {
                                float w = lut[rowFp16[k]];
                                rowTmp[k] = w;
                                float aw = std::fabs(w);
                                if (aw > maxAbs) maxAbs = aw;
                            }
                            float scale = (maxAbs > 1e-12f) ? (maxAbs / 127.0f) : 0.0f;
                            float invS  = (maxAbs > 1e-12f) ? (127.0f / maxAbs) : 0.0f;
                            gScl[r] = scale * s.foldedActScale;
                            for (uint32_t ic = 0; ic < 4u; ++ic) {
                                int8_t* rowI8 = gDst + ic * 256u + r * 16u;
                                const float* srcRow = rowTmp + ic * 16u;
                                for (uint32_t k = 0; k < 16u; ++k) {
                                    rowI8[k] = quantSymI8(srcRow[k], invS);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    memcpy(dstArena, sysArena.data(), sysArena.size());
    {
        std::lock_guard<std::mutex> lk(s_cacheMtx);
        auto& cached = staticMode ? s_cachedStatic : s_cachedDyn;
        if (cached.empty()) cached = std::move(sysArena);
    }
    return true;
}

static inline void quantizeAllWeights(uint8_t* initBuf, bool staticMode = false) {
    uint32_t baseOff = 0, copyBytes = 0;
    const uint32_t totSz = getTotalInitSize(staticMode);
    const size_t maxDst  = (totSz > INT8_ARENA_BASE) ? (size_t)(totSz - INT8_ARENA_BASE) : 0u;
    quantizeAllWeightsToArena(initBuf, staticMode, initBuf + INT8_ARENA_BASE, maxDst, baseOff, copyBytes);
}

} // namespace rdna2_int8
