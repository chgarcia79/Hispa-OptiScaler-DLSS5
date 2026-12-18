#pragma once

// 3-Zone Dual Foveation working-grid math for DLSS 5 Neural Rendering (Pre-SR & Post-SR).
// Per axis: Center% + Contour% + EdgeOff% = 100% (Center% >= 10%, Contour% <= 100% - Center%).

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace DlssNr::Foveation3Zone
{

inline constexpr float kMinCenterPct = 10.0f;
inline constexpr float kMinSavingPct = 5.0f;
inline constexpr float kBaseAspect16x9 = 16.0f / 9.0f;

enum class Preset : int { Custom = 0, Balanced = 1, Racing = 2, Aggressive = 3 };
enum class ShowZonesMode : int { Off = 0, WhileOsdOpen = 1, Always = 2 };
enum class BypassReason : uint8_t { None = 0, Disabled, PreSrActive, PostSrDisabled, SavingUnder5Percent };

struct Rect
{
    float left = 0.0f, top = 0.0f, right = 1.0f, bottom = 1.0f;
    float Width() const { return (std::max)(0.0f, right - left); }
    float Height() const { return (std::max)(0.0f, bottom - top); }
    float Area() const { return Width() * Height(); }
};

struct Settings
{
    bool enabled = false, autoAspect = true;
    int preset = 0, showZones = 0, placement = 0; // placement: 0=Auto Pre&Post-SR, 1=Post-SR Only, 2=Pre-SR Only
    float centerX = 50.0f, centerY = 50.0f;
    float contourX = 25.0f, contourY = 25.0f;
    float contourScale = 50.0f, edgeFade = 10.0f;
    float offsetX = 0.0f, offsetY = 0.0f;

    bool operator==(const Settings& o) const
    {
        return enabled == o.enabled && preset == o.preset && autoAspect == o.autoAspect && placement == o.placement &&
               centerX == o.centerX && centerY == o.centerY && contourX == o.contourX && contourY == o.contourY &&
               contourScale == o.contourScale && edgeFade == o.edgeFade && offsetX == o.offsetX &&
               offsetY == o.offsetY && showZones == o.showZones;
    }
    bool operator!=(const Settings& o) const { return !(*this == o); }
};

inline float FiniteOr(float value, float fallback) { return std::isfinite(value) ? value : fallback; }

inline float ComputeAspect(uint32_t outW, uint32_t outH)
{
    return (outW > 0u && outH > 0u) ? (static_cast<float>(outW) / static_cast<float>(outH)) : kBaseAspect16x9;
}

inline float AspectWidthScale(uint32_t outW, uint32_t outH, bool autoAspect)
{
    const float aspect = ComputeAspect(outW, outH);
    return (autoAspect && aspect > kBaseAspect16x9) ? std::clamp(kBaseAspect16x9 / aspect, 0.25f, 1.0f) : 1.0f;
}

inline float MaxOffsetPercent(float centerPct)
{
    return (std::max)(0.0f, (100.0f - std::clamp(FiniteOr(centerPct, 50.0f), kMinCenterPct, 100.0f)) * 0.5f);
}

inline Settings EnforceInvariants(Settings s)
{
    s.preset = std::clamp(s.preset, 0, 3);
    s.showZones = std::clamp(s.showZones, 0, 2);
    s.placement = std::clamp(s.placement, 0, 2);
    s.centerX = std::clamp(FiniteOr(s.centerX, 50.0f), kMinCenterPct, 100.0f);
    s.centerY = std::clamp(FiniteOr(s.centerY, 50.0f), kMinCenterPct, 100.0f);
    s.contourX = std::clamp(FiniteOr(s.contourX, 25.0f), 0.0f, 100.0f - s.centerX);
    s.contourY = std::clamp(FiniteOr(s.contourY, 25.0f), 0.0f, 100.0f - s.centerY);
    s.contourScale = std::clamp(FiniteOr(s.contourScale, 50.0f), 25.0f, 100.0f);
    s.edgeFade = std::clamp(FiniteOr(s.edgeFade, 10.0f), 0.0f, 50.0f);
    s.offsetX = std::clamp(FiniteOr(s.offsetX, 0.0f), -MaxOffsetPercent(s.centerX), MaxOffsetPercent(s.centerX));
    s.offsetY = std::clamp(FiniteOr(s.offsetY, 0.0f), -MaxOffsetPercent(s.centerY), MaxOffsetPercent(s.centerY));
    return s;
}

inline Settings MakePresetSettings(Preset preset, uint32_t outW, uint32_t outH, bool autoAspect,
                                   const Settings& base = {})
{
    Settings s = base;
    s.preset = static_cast<int>(preset);
    s.autoAspect = autoAspect;
    const float ws = AspectWidthScale(outW, outH, autoAspect);
    if (preset == Preset::Balanced)
    {
        s.centerX = 50.0f * ws; s.centerY = 50.0f; s.contourX = 25.0f * ws; s.contourY = 25.0f;
        s.contourScale = 50.0f; s.edgeFade = 10.0f; s.offsetX = 0.0f; s.offsetY = 0.0f;
    }
    else if (preset == Preset::Racing)
    {
        s.centerX = 56.0f * ws; s.centerY = 44.0f; s.contourX = 24.0f * ws; s.contourY = 24.0f;
        s.contourScale = 50.0f; s.edgeFade = 12.0f; s.offsetX = 0.0f; s.offsetY = 12.0f;
    }
    else if (preset == Preset::Aggressive)
    {
        s.centerX = 36.0f * ws; s.centerY = 36.0f; s.contourX = 20.0f * ws; s.contourY = 20.0f;
        s.contourScale = 40.0f; s.edgeFade = 10.0f; s.offsetX = 0.0f; s.offsetY = 0.0f;
    }
    return EnforceInvariants(s);
}

template <class ConfigLike> Settings ReadSettings(const ConfigLike& cfg)
{
    Settings s;
    s.enabled = cfg.DlssNrFoveation3Zone.value_or_default();
    s.preset = static_cast<int>(cfg.DlssNrFoveationPreset.value_or_default());
    s.autoAspect = cfg.DlssNrFoveationAutoAspect.value_or_default();
    s.centerX = cfg.DlssNrFoveationCenterX.value_or_default(); s.centerY = cfg.DlssNrFoveationCenterY.value_or_default();
    s.contourX = cfg.DlssNrFoveationContourX.value_or_default(); s.contourY = cfg.DlssNrFoveationContourY.value_or_default();
    s.contourScale = cfg.DlssNrFoveationContourScale.value_or_default();
    s.edgeFade = cfg.DlssNrFoveationEdgeFade.value_or_default();
    s.offsetX = cfg.DlssNrFoveationOffsetX.value_or_default(); s.offsetY = cfg.DlssNrFoveationOffsetY.value_or_default();
    s.showZones = static_cast<int>(cfg.DlssNrFoveationShowZones.value_or_default());
    if constexpr (requires { cfg.DlssNrFoveationPlacement; })
        s.placement = static_cast<int>(cfg.DlssNrFoveationPlacement.value_or_default());
    return EnforceInvariants(s);
}

template <class ConfigLike> void ApplyPresetToConfig(ConfigLike& cfg, Preset preset, uint32_t outW, uint32_t outH)
{
    const Settings s = MakePresetSettings(preset, outW, outH, cfg.DlssNrFoveationAutoAspect.value_or_default(),
                                          ReadSettings(cfg));
    cfg.DlssNrFoveationPreset = s.preset;
    cfg.DlssNrFoveationCenterX = s.centerX; cfg.DlssNrFoveationCenterY = s.centerY;
    cfg.DlssNrFoveationContourX = s.contourX; cfg.DlssNrFoveationContourY = s.contourY;
    cfg.DlssNrFoveationContourScale = s.contourScale; cfg.DlssNrFoveationEdgeFade = s.edgeFade;
    cfg.DlssNrFoveationOffsetX = s.offsetX; cfg.DlssNrFoveationOffsetY = s.offsetY;
}

struct Evaluation
{
    Settings effective {};
    float aspect = kBaseAspect16x9, edgeOffX = 25.0f, edgeOffY = 25.0f;
    Rect centerRect {}, activeOuterRect {};
    float centerArea = 1.0f, contourArea = 0.0f, edgeOffArea = 0.0f;
    float activePixelRatio = 1.0f, savedPercent = 0.0f, speedupFactor = 1.0f;
    uint32_t workingW = 0, workingH = 0;
    bool shouldBypass = true;
    BypassReason bypassReason = BypassReason::Disabled;
};

inline void ComputeAxisBounds(float centerPct, float contourPct, float offsetPct, float& c0, float& c1, float& m0,
                              float& m1)
{
    const float cExt = std::clamp(centerPct * 0.01f, 0.10f, 1.0f);
    const float mExt = std::clamp((centerPct + contourPct) * 0.01f, cExt, 1.0f);
    const float cMid = std::clamp(0.5f + offsetPct * 0.01f, 0.5f * cExt, 1.0f - 0.5f * cExt);
    c0 = cMid - 0.5f * cExt; c1 = c0 + cExt;
    m0 = cMid - 0.5f * mExt; m1 = m0 + mExt;
    if (m0 < 0.0f) { m1 -= m0; m0 = 0.0f; }
    if (m1 > 1.0f) { m0 -= (m1 - 1.0f); m1 = 1.0f; }
    m0 = std::clamp(m0, 0.0f, 1.0f); m1 = std::clamp(m1, m0, 1.0f);
}

inline Evaluation Evaluate(const Settings& raw, uint32_t outW, uint32_t outH, bool runBeforeSR)
{
    Evaluation e;
    e.aspect = ComputeAspect(outW, outH);
    const Settings clean = EnforceInvariants(raw);
    e.effective = (clean.preset != 0)
                      ? MakePresetSettings(static_cast<Preset>(clean.preset), outW, outH, clean.autoAspect, clean)
                      : clean;
    const Settings& s = e.effective;
    e.edgeOffX = (std::max)(0.0f, 100.0f - s.centerX - s.contourX);
    e.edgeOffY = (std::max)(0.0f, 100.0f - s.centerY - s.contourY);
    ComputeAxisBounds(s.centerX, s.contourX, s.offsetX, e.centerRect.left, e.centerRect.right, e.activeOuterRect.left, e.activeOuterRect.right);
    ComputeAxisBounds(s.centerY, s.contourY, s.offsetY, e.centerRect.top, e.centerRect.bottom, e.activeOuterRect.top, e.activeOuterRect.bottom);
    e.centerArea = e.centerRect.Area();
    e.contourArea = (std::max)(0.0f, e.activeOuterRect.Area() - e.centerArea);
    e.edgeOffArea = (std::max)(0.0f, 1.0f - e.activeOuterRect.Area());
    const float cs = s.contourScale * 0.01f;
    e.activePixelRatio = std::clamp(e.centerArea + e.contourArea * (cs * cs), 0.0f, 1.0f);
    e.savedPercent = (std::max)(0.0f, (1.0f - e.activePixelRatio) * 100.0f);
    e.speedupFactor = 1.0f / (std::max)(0.05f, e.activePixelRatio);
    e.workingW = outW > 0u ? (std::max)(16u, static_cast<uint32_t>(std::lround(outW * std::clamp((s.centerX + s.contourX * cs) * 0.01f, 0.10f, 1.0f)))) : 0u;
    e.workingH = outH > 0u ? (std::max)(16u, static_cast<uint32_t>(std::lround(outH * std::clamp((s.centerY + s.contourY * cs) * 0.01f, 0.10f, 1.0f)))) : 0u;
    const bool stageBlocked = (runBeforeSR && s.placement == 1) || (!runBeforeSR && s.placement == 2);
    e.bypassReason = !s.enabled ? BypassReason::Disabled
                                : stageBlocked ? (runBeforeSR ? BypassReason::PreSrActive : BypassReason::PostSrDisabled)
                                : (e.savedPercent < kMinSavingPct) ? BypassReason::SavingUnder5Percent : BypassReason::None;
    e.shouldBypass = (e.bypassReason != BypassReason::None);
    return e;
}

template <class ConfigLike>
Evaluation EvaluateConfig(const ConfigLike& cfg, uint32_t outW, uint32_t outH, bool runBeforeSR)
{
    return Evaluate(ReadSettings(cfg), outW, outH, runBeforeSR);
}

} // namespace DlssNr::Foveation3Zone
