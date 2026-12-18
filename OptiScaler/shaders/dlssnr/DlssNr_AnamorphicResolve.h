#pragma once

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// Asymmetric / Anamorphic X/Y working-resolution planner, zero-copy In-Place UAV
// resolve eligibility, and depth-aware bilateral silhouette edge weighting for DLSS 5 NR.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace DlssNr::AnamorphicResolve
{

inline constexpr float kMinScale = 0.34f;
inline constexpr float kMaxScale = 2.00f;
inline constexpr uint32_t kMinWorkDim = 64u;
inline constexpr uint32_t kDefaultBytesPerPixel = 8u;
inline constexpr float kMinDepthThreshold = 0.001f;
inline constexpr float kMaxDepthThreshold = 0.050f;
inline constexpr float kDefaultDepthThreshold = 0.008f;
inline constexpr float kDefaultDepthStrength = 0.65f;

struct Plan
{
    uint32_t nativeW = 0u;
    uint32_t nativeH = 0u;
    uint32_t workW = kMinWorkDim;
    uint32_t workH = kMinWorkDim;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    float mvScaleFactorX = 1.0f;
    float mvScaleFactorY = 1.0f;
    bool anamorphicEnabled = false;
    bool lockAspectRatio = false;
    bool isScaled = false;
    bool canInPlaceResolve = false;
    float savedVramMb = 0.0f;
    bool depthSilhouetteEnabled = true;
    float depthSilhouetteStrength = kDefaultDepthStrength;
    float depthEdgeThreshold = kDefaultDepthThreshold;

    constexpr bool IsScalingActive() const noexcept { return isScaled; }
};

inline float FiniteOr(float value, float fallback) noexcept
{
    return std::isfinite(value) ? value : fallback;
}

inline float ClampScale(float scale, float fallback = 1.0f) noexcept
{
    return std::clamp(FiniteOr(scale, fallback), kMinScale, kMaxScale);
}

inline uint32_t AlignEvenWorkDim(uint32_t nativeDim, float scale) noexcept
{
    if (nativeDim == 0u)
        return kMinWorkDim;

    if (std::fabs(scale - 1.0f) < 0.002f)
        return (std::max)(kMinWorkDim, nativeDim & ~1u);

    const long rounded = std::lround(static_cast<double>(nativeDim) * static_cast<double>(scale));
    const uint32_t clamped = rounded > 0L ? static_cast<uint32_t>(rounded) : kMinWorkDim;
    return (std::max)(kMinWorkDim, clamped & ~1u);
}

// Bilateral depth silhouette weight in [1.0 - strength, 1.0]: preserves sharp foreground
// geometric silhouettes by attenuating low-resolution neural radiance bleed across depth discontinuities.
inline float ComputeBilateralDepthWeight(float centerDepth, float sampleDepth, float threshold,
                                         float strength) noexcept
{
    const float cleanStrength = std::clamp(FiniteOr(strength, kDefaultDepthStrength), 0.0f, 1.0f);
    if (cleanStrength <= 0.0f || !std::isfinite(centerDepth) || !std::isfinite(sampleDepth))
        return 1.0f;

    const float cleanThreshold =
        std::clamp(FiniteOr(threshold, kDefaultDepthThreshold), kMinDepthThreshold, kMaxDepthThreshold);
    const float maxDepth = (std::max)(std::fabs(centerDepth), std::fabs(sampleDepth));
    const float relDiff = std::fabs(centerDepth - sampleDepth) / (maxDepth + 1e-4f);
    if (relDiff <= cleanThreshold)
        return 1.0f;

    const float span = (std::max)(1e-4f, cleanThreshold * 3.0f);
    const float falloff = std::clamp(1.0f - (relDiff - cleanThreshold) / span, 0.0f, 1.0f);
    return std::clamp(1.0f - cleanStrength * (1.0f - falloff), 0.0f, 1.0f);
}

template <class ConfigLike>
inline Plan Evaluate(const ConfigLike& cfg, uint32_t nativeW, uint32_t nativeH, float governedBaseScale,
                     bool outputSupportsUav, uint32_t bytesPerPixel = kDefaultBytesPerPixel) noexcept
{
    Plan plan;
    plan.nativeW = nativeW;
    plan.nativeH = nativeH;

    const float baseScale = ClampScale(governedBaseScale, 1.0f);
    plan.anamorphicEnabled = cfg.DlssNrAnamorphicEnabled.value_or_default();
    plan.lockAspectRatio = cfg.DlssNrLockAspectRatio.value_or_default();

    bool governorActive = false;
    if constexpr (requires { cfg.DlssNrGovernorEnabled; })
        governorActive = cfg.DlssNrGovernorEnabled.value_or_default();

    if (plan.anamorphicEnabled)
    {
        float sx = ClampScale(cfg.DlssNrScaleX.value_or_default(), 1.0f);
        float sy = plan.lockAspectRatio ? sx : ClampScale(cfg.DlssNrScaleY.value_or_default(), 1.0f);
        if (governorActive)
        {
            sx = ClampScale(sx * baseScale, sx);
            sy = ClampScale(sy * baseScale, sy);
        }
        plan.scaleX = sx;
        plan.scaleY = sy;
    }
    else
    {
        plan.scaleX = baseScale;
        plan.scaleY = baseScale;
    }

    plan.workW = AlignEvenWorkDim(nativeW, plan.scaleX);
    plan.workH = AlignEvenWorkDim(nativeH, plan.scaleY);
    plan.isScaled = (nativeW > 0u && nativeH > 0u) && (plan.workW != nativeW || plan.workH != nativeH);

    plan.mvScaleFactorX = nativeW > 0u ? (static_cast<float>(plan.workW) / static_cast<float>(nativeW)) : 1.0f;
    plan.mvScaleFactorY = nativeH > 0u ? (static_cast<float>(plan.workH) / static_cast<float>(nativeH)) : 1.0f;

    plan.canInPlaceResolve = cfg.DlssNrInPlaceResolveEnabled.value_or_default() && outputSupportsUav &&
                             (plan.workW == nativeW && plan.workH == nativeH ? true : outputSupportsUav);

    if (plan.canInPlaceResolve && nativeW > 0u && nativeH > 0u && bytesPerPixel > 0u)
    {
        const double savedBytes =
            static_cast<double>(nativeW) * static_cast<double>(nativeH) * static_cast<double>(bytesPerPixel) * 2.0;
        plan.savedVramMb = static_cast<float>(savedBytes / (1024.0 * 1024.0));
    }

    plan.depthSilhouetteEnabled = cfg.DlssNrDepthSilhouetteEnabled.value_or_default();
    plan.depthSilhouetteStrength =
        std::clamp(FiniteOr(cfg.DlssNrDepthSilhouetteStrength.value_or_default(), kDefaultDepthStrength), 0.0f, 1.0f);
    plan.depthEdgeThreshold = std::clamp(
        FiniteOr(cfg.DlssNrDepthEdgeThreshold.value_or_default(), kDefaultDepthThreshold), kMinDepthThreshold,
        kMaxDepthThreshold);

    return plan;
}

template <class StateLike> inline void PublishTelemetry(StateLike& state, const Plan& plan) noexcept
{
    state.dlssNrEffectiveScaleX.store(plan.mvScaleFactorX, std::memory_order_relaxed);
    state.dlssNrEffectiveScaleY.store(plan.mvScaleFactorY, std::memory_order_relaxed);
    state.dlssNrInPlaceSavedVramMb.store(plan.savedVramMb, std::memory_order_relaxed);
    state.dlssNrInPlaceActive.store(plan.canInPlaceResolve, std::memory_order_relaxed);
}

} // namespace DlssNr::AnamorphicResolve
