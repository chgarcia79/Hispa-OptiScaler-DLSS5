#pragma once

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// Direct DLSS SR Enlargement planner with Martin Roberts R2 quasi-random sub-pixel micro-jitter
// for DLSS 5 Neural Rendering working-grid upscaling.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace DlssNr::DirectSrEnlarger
{

inline constexpr float kMinDirectSrScale = 0.34f;
inline constexpr float kDefaultSharpness = 0.65f;
inline constexpr float kDefaultNativeDetail = 0.25f;
inline constexpr uint64_t kR2FrameWrap = 16777216ull;

enum class Mode : int
{
    DirectDlssSr = 0,
    BicubicBilateral = 1,
    Off = 2
};

enum class SrQualityPreset : int
{
    Dlaa = 0,
    Quality = 1,
    Balanced = 2,
    Performance = 3
};

struct Evaluation
{
    Mode mode = Mode::BicubicBilateral;
    bool needsEnlargement = false;
    bool active = false;
    bool useDirectDlssSr = false;
    int srQualityPreset = 1;     // 0=DLAA, 1=Quality, 2=Balanced, 3=Performance
    int ngxPerfQualityValue = 2; // NVSDK_NGX_PerfQuality_Value (5=DLAA, 2=MaxQuality, 1=Balanced, 0=MaxPerf)
    float sharpness = kDefaultSharpness;
    float nativeDetail = kDefaultNativeDetail;
    bool jitterEnabled = false;
    float jitterX = 0.0f;
    float jitterY = 0.0f;
};

inline float ClampUnit(float value, float fallback) noexcept
{
    return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
}

inline Mode SanitizeMode(int rawMode) noexcept
{
    if (rawMode == static_cast<int>(Mode::DirectDlssSr))
        return Mode::DirectDlssSr;
    if (rawMode == static_cast<int>(Mode::Off))
        return Mode::Off;
    return Mode::BicubicBilateral;
}

inline int ToNgxPerfQualityValue(int srQualityPreset) noexcept
{
    switch (std::clamp(srQualityPreset, 0, 3))
    {
    case 0:
        return 5; // NVSDK_NGX_PerfQuality_Value_DLAA
    case 1:
        return 2; // NVSDK_NGX_PerfQuality_Value_MaxQuality
    case 2:
        return 1; // NVSDK_NGX_PerfQuality_Value_Balanced
    default:
        return 0; // NVSDK_NGX_PerfQuality_Value_MaxPerf
    }
}

// Plastic-constant R2 low-discrepancy sub-pixel sequence (g = 1.32471795724f), mapped to [-0.5f, +0.5f].
inline void ComputeR2Jitter(uint64_t frameIndex, bool enabled, float& outJx, float& outJy) noexcept
{
    if (!enabled)
    {
        outJx = 0.0f;
        outJy = 0.0f;
        return;
    }

    constexpr float g = 1.32471795724f;
    constexpr float a1 = 1.0f / g;
    constexpr float a2 = 1.0f / (g * g);

    const double n = static_cast<double>((frameIndex % kR2FrameWrap) + 1ull);
    const double sx = 0.5 + n * static_cast<double>(a1);
    const double sy = 0.5 + n * static_cast<double>(a2);
    const double fx = sx - std::floor(sx);
    const double fy = sy - std::floor(sy);

    outJx = std::clamp(static_cast<float>(fx - 0.5), -0.5f, 0.5f);
    outJy = std::clamp(static_cast<float>(fy - 0.5), -0.5f, 0.5f);
}

template <class ConfigLike>
inline Evaluation Evaluate(const ConfigLike& cfg, uint32_t workW, uint32_t workH, uint32_t outW, uint32_t outH,
                           uint64_t frameIdx) noexcept
{
    Evaluation eval;
    eval.mode = SanitizeMode(static_cast<int>(cfg.DlssNrSuperiorMode.value_or_default()));
    eval.srQualityPreset = std::clamp(static_cast<int>(cfg.DlssNrSuperiorDirectSrPerf.value_or_default()), 0, 3);
    eval.ngxPerfQualityValue = ToNgxPerfQualityValue(eval.srQualityPreset);
    eval.sharpness = ClampUnit(cfg.DlssNrSuperiorDirectSrSharpness.value_or_default(), kDefaultSharpness);
    eval.nativeDetail = ClampUnit(cfg.DlssNrSuperiorNativeDetail.value_or_default(), kDefaultNativeDetail);

    const bool validExtents = (workW > 0u && workH > 0u && outW > 0u && outH > 0u);
    eval.needsEnlargement = validExtents && (workW < outW || workH < outH);
    eval.active = eval.needsEnlargement && (eval.mode != Mode::Off);

    if (eval.needsEnlargement && eval.mode == Mode::DirectDlssSr)
    {
        const float minAxisScale = (std::min)(static_cast<float>(workW) / static_cast<float>(outW),
                                              static_cast<float>(workH) / static_cast<float>(outH));
        eval.useDirectDlssSr = (minAxisScale >= kMinDirectSrScale);
    }

    eval.jitterEnabled = eval.useDirectDlssSr && cfg.DlssNrSuperiorJitter.value_or_default();
    ComputeR2Jitter(frameIdx, eval.jitterEnabled, eval.jitterX, eval.jitterY);

    return eval;
}

} // namespace DlssNr::DirectSrEnlarger
