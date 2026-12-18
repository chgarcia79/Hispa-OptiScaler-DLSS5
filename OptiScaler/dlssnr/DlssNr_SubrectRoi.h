#pragma once

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// Hardware NGX Subrect ROI cropping for DLSS 5 Neural Rendering.
// Evaluates only the active outer foveated / ultrawide region directly inside NGX parameters.

#include <nvsdk_ngx_params.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace DlssNr::SubrectRoi
{

inline constexpr uint32_t kMinSubrectDim = 64u;

enum class Placement : int { AutoPreAndPostSr = 0, PostSrOnly = 1, PreSrOnly = 2 };

struct RoiRect
{
    uint32_t baseX = 0u;
    uint32_t baseY = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    float savedPct = 0.0f;
    bool active = false;
};

inline bool ShouldRunAtStage(int placement, bool isPreSr) noexcept
{
    const int clamped = std::clamp(placement, 0, 2);
    if (clamped == static_cast<int>(Placement::PostSrOnly))
        return !isPreSr;
    if (clamped == static_cast<int>(Placement::PreSrOnly))
        return isPreSr;
    return true;
}

inline std::atomic<bool>& TouchedFlag() noexcept
{
    static std::atomic<bool> s_touched { false };
    return s_touched;
}

inline RoiRect ComputeFromOuterNorm(float left, float top, float right, float bottom, uint32_t fullW,
                                    uint32_t fullH) noexcept
{
    if (fullW < kMinSubrectDim || fullH < kMinSubrectDim)
        return RoiRect { 0u, 0u, fullW, fullH, 0.0f, false };

    const float l = std::clamp(std::isfinite(left) ? left : 0.0f, 0.0f, 1.0f);
    const float t = std::clamp(std::isfinite(top) ? top : 0.0f, 0.0f, 1.0f);
    const float r = std::clamp(std::isfinite(right) ? right : 1.0f, l, 1.0f);
    const float b = std::clamp(std::isfinite(bottom) ? bottom : 1.0f, t, 1.0f);

    const uint32_t evenFullW = fullW & ~1u;
    const uint32_t evenFullH = fullH & ~1u;

    uint32_t x0 = (std::min)(static_cast<uint32_t>(std::lround(l * static_cast<float>(fullW))) & ~1u,
                             evenFullW - kMinSubrectDim);
    uint32_t y0 = (std::min)(static_cast<uint32_t>(std::lround(t * static_cast<float>(fullH))) & ~1u,
                             evenFullH - kMinSubrectDim);
    const uint32_t x1 =
        (std::min)(static_cast<uint32_t>((std::lround(r * static_cast<float>(fullW)) + 1L) & ~1L), evenFullW);
    const uint32_t y1 =
        (std::min)(static_cast<uint32_t>((std::lround(b * static_cast<float>(fullH)) + 1L) & ~1L), evenFullH);

    uint32_t w = (x1 > x0) ? ((x1 - x0) & ~1u) : 0u;
    uint32_t h = (y1 > y0) ? ((y1 - y0) & ~1u) : 0u;
    if (w < kMinSubrectDim)
    {
        w = kMinSubrectDim;
        x0 = (std::min)(x0, evenFullW - kMinSubrectDim);
    }
    if (h < kMinSubrectDim)
    {
        h = kMinSubrectDim;
        y0 = (std::min)(y0, evenFullH - kMinSubrectDim);
    }

    const float fullPixels = static_cast<float>((std::max)(1ull, static_cast<uint64_t>(fullW) * fullH));
    const float roiPixels = static_cast<float>(static_cast<uint64_t>(w) * h);
    const float savedPct = std::clamp(100.0f * (1.0f - roiPixels / fullPixels), 0.0f, 100.0f);
    const bool active = (w < evenFullW || h < evenFullH) && savedPct > 0.01f;

    return RoiRect { x0, y0, w, h, savedPct, active };
}

inline void ScaleAxisRange(uint32_t c0, uint32_t c1, uint32_t srcExtent, uint32_t dstExtent, uint32_t& outBase,
                           uint32_t& outLen) noexcept
{
    if (srcExtent == 0u || dstExtent == 0u)
    {
        outBase = outLen = 0u;
        return;
    }
    const uint32_t a = static_cast<uint32_t>((static_cast<uint64_t>(c0) * dstExtent) / srcExtent);
    const uint32_t b = (std::min)(dstExtent, static_cast<uint32_t>((static_cast<uint64_t>(c1) * dstExtent) / srcExtent));
    outBase = a;
    outLen = (b > a) ? (b - a) : 0u;
}

inline void SetNgxSubrect(NVSDK_NGX_Parameter* p, const char* kX, const char* kY, const char* kW, const char* kH,
                          uint32_t x, uint32_t y, uint32_t w, uint32_t h) noexcept
{
    p->Set(kX, static_cast<unsigned int>(x));
    p->Set(kY, static_cast<unsigned int>(y));
    p->Set(kW, static_cast<unsigned int>(w));
    p->Set(kH, static_cast<unsigned int>(h));
}

inline bool RestoreFullSubrects(NVSDK_NGX_Parameter* params, uint32_t colorW, uint32_t colorH, uint32_t depthW = 0u,
                                uint32_t depthH = 0u, uint32_t mvecW = 0u, uint32_t mvecH = 0u,
                                bool force = false) noexcept
{
    if (!params || (!TouchedFlag().exchange(false, std::memory_order_acq_rel) && !force))
        return false;

    if (colorW > 0u && colorH > 0u)
    {
        SetNgxSubrect(params, "DLSSNR.ColorSubrectBaseX", "DLSSNR.ColorSubrectBaseY", "DLSSNR.ColorSubrectWidth",
                      "DLSSNR.ColorSubrectHeight", 0u, 0u, colorW, colorH);
        SetNgxSubrect(params, "DLSSNR.OutputSubrectBaseX", "DLSSNR.OutputSubrectBaseY", "DLSSNR.OutputSubrectWidth",
                      "DLSSNR.OutputSubrectHeight", 0u, 0u, colorW, colorH);
    }
    if (depthW > 0u && depthH > 0u)
        SetNgxSubrect(params, "DLSSNR.DepthSubrectBaseX", "DLSSNR.DepthSubrectBaseY", "DLSSNR.DepthSubrectWidth",
                      "DLSSNR.DepthSubrectHeight", 0u, 0u, depthW, depthH);
    if (mvecW > 0u && mvecH > 0u)
        SetNgxSubrect(params, "DLSSNR.MVecSubrectBaseX", "DLSSNR.MVecSubrectBaseY", "DLSSNR.MVecSubrectWidth",
                      "DLSSNR.MVecSubrectHeight", 0u, 0u, mvecW, mvecH);
    return true;
}

inline bool ApplyToNgxParameters(NVSDK_NGX_Parameter* params, const RoiRect& roi, uint32_t colorW, uint32_t colorH,
                                 uint32_t depthW = 0u, uint32_t depthH = 0u, uint32_t mvecW = 0u,
                                 uint32_t mvecH = 0u) noexcept
{
    if (!params || colorW == 0u || colorH == 0u)
        return false;
    if (!roi.active || roi.width == 0u || roi.height == 0u)
    {
        RestoreFullSubrects(params, colorW, colorH, depthW, depthH, mvecW, mvecH);
        return false;
    }

    SetNgxSubrect(params, "DLSSNR.ColorSubrectBaseX", "DLSSNR.ColorSubrectBaseY", "DLSSNR.ColorSubrectWidth",
                  "DLSSNR.ColorSubrectHeight", roi.baseX, roi.baseY, roi.width, roi.height);
    SetNgxSubrect(params, "DLSSNR.OutputSubrectBaseX", "DLSSNR.OutputSubrectBaseY", "DLSSNR.OutputSubrectWidth",
                  "DLSSNR.OutputSubrectHeight", roi.baseX, roi.baseY, roi.width, roi.height);

    const uint32_t x1 = (std::min)(colorW, roi.baseX + roi.width);
    const uint32_t y1 = (std::min)(colorH, roi.baseY + roi.height);
    if (depthW > 0u && depthH > 0u)
    {
        uint32_t dx = 0u, dw = 0u, dy = 0u, dh = 0u;
        ScaleAxisRange(roi.baseX, x1, colorW, depthW, dx, dw);
        ScaleAxisRange(roi.baseY, y1, colorH, depthH, dy, dh);
        SetNgxSubrect(params, "DLSSNR.DepthSubrectBaseX", "DLSSNR.DepthSubrectBaseY", "DLSSNR.DepthSubrectWidth",
                      "DLSSNR.DepthSubrectHeight", dx, dy, dw, dh);
    }
    if (mvecW > 0u && mvecH > 0u)
    {
        uint32_t mx = 0u, mw = 0u, my = 0u, mh = 0u;
        ScaleAxisRange(roi.baseX, x1, colorW, mvecW, mx, mw);
        ScaleAxisRange(roi.baseY, y1, colorH, mvecH, my, mh);
        SetNgxSubrect(params, "DLSSNR.MVecSubrectBaseX", "DLSSNR.MVecSubrectBaseY", "DLSSNR.MVecSubrectWidth",
                      "DLSSNR.MVecSubrectHeight", mx, my, mw, mh);
    }

    TouchedFlag().store(true, std::memory_order_release);
    return true;
}

template <class StateLike> inline void PublishTelemetry(StateLike& state, const RoiRect& roi) noexcept
{
    state.dlssNrSubrectRoiWidth.store(roi.active ? roi.width : 0u, std::memory_order_relaxed);
    state.dlssNrSubrectRoiHeight.store(roi.active ? roi.height : 0u, std::memory_order_relaxed);
    state.dlssNrSubrectSavedPct.store(roi.active ? roi.savedPct : 0.0f, std::memory_order_relaxed);
}

} // namespace DlssNr::SubrectRoi
