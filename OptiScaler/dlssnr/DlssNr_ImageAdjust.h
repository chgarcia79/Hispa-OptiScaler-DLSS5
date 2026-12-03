#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace DlssNr::ImageAdjust
{
struct Params
{
    uint32_t width = 0;
    uint32_t height = 0;
    float exposure = 0.0f;    // EV (-2.0 .. +2.0)
    float brightness = 0.0f;  // Offset (-0.5 .. +0.5)
    float contrast = 1.0f;    // Around 0.5 SDR midpoint (0.5 .. 1.5)
    float invGamma = 1.0f;    // 1.0 / gamma (gamma 0.5 .. 2.0)
    float saturation = 1.0f;  // 0.0 .. 2.0
    uint32_t reserved = 0;
};

constexpr bool IsNear(float v, float target)
{
    return (v >= target - 1e-4f) && (v <= target + 1e-4f);
}

inline bool HasActiveImageAdjustments(const Params& p)
{
    return !IsNear(p.exposure, 0.0f) || !IsNear(p.brightness, 0.0f) || !IsNear(p.contrast, 1.0f) ||
           !IsNear(p.invGamma, 1.0f) || !IsNear(p.saturation, 1.0f);
}

template <class ConfigLike>
inline Params ReadFromConfig(const ConfigLike& cfg, uint32_t width, uint32_t height)
{
    Params p;
    p.width = width;
    p.height = height;
    p.exposure = std::clamp(cfg.DlssNrImageExposure.value_or_default(), -2.0f, 2.0f);
    p.brightness = std::clamp(cfg.DlssNrImageBrightness.value_or_default(), -0.5f, 0.5f);
    p.contrast = std::clamp(cfg.DlssNrImageContrast.value_or_default(), 0.5f, 1.5f);
    const float gamma = std::clamp(cfg.DlssNrImageGamma.value_or_default(), 0.5f, 2.0f);
    p.invGamma = (gamma > 1e-4f) ? (1.0f / gamma) : 1.0f;
    p.saturation = std::clamp(cfg.DlssNrImageSaturation.value_or_default(), 0.0f, 2.0f);
    return p;
}
} // namespace DlssNr::ImageAdjust
