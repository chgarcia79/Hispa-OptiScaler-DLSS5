#pragma once

#include "reflex2/math.h"
#include "reflex2/types.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace reflex2
{

inline constexpr uint64_t kSnapshotFallbackMaxAgeUs = 100000ull; // ~100 ms max age for fallback snapshot slots
inline constexpr uint32_t kSnapshotFallbackMaxFrameDist = 1u;    // within 1 frame of targetFrameId

inline uint32_t frameIdDistance(uint32_t a, uint32_t b) { return (a >= b) ? (a - b) : (b - a); }

inline bool isSnapshotExactFresh(bool valid, uint32_t snapFrameId, uint32_t targetFrameId, uint64_t snapTimestampUs,
                                 uint64_t nowUs, uint64_t maxAgeUs = kStreamlineFreshWindowUs)
{
    return valid && snapFrameId == targetFrameId && isTimestampFreshUs(true, snapTimestampUs, nowUs, maxAgeUs);
}

inline bool isSnapshotFallbackFresh(bool valid, uint32_t snapFrameId, uint32_t targetFrameId, uint64_t snapTimestampUs,
                                    uint64_t nowUs, uint64_t maxAgeUs = kSnapshotFallbackMaxAgeUs,
                                    uint32_t maxFrameDist = kSnapshotFallbackMaxFrameDist)
{
    return valid && frameIdDistance(snapFrameId, targetFrameId) <= maxFrameDist &&
           isTimestampFreshUs(true, snapTimestampUs, nowUs, maxAgeUs);
}

inline bool isLiveDepthEligible(bool useUniversalPath, uint32_t fgMultiplier, bool hostFgActive, bool hasResource,
                                bool persistent, bool hasTaggedFrameId, uint32_t taggedFrameId, uint32_t targetFrameId,
                                uint32_t lifecycle, uint32_t validUntilPresentLifecycle, bool safeLiveCopyState,
                                bool usableLiveDepthResource)
{
    if (useUniversalPath || fgMultiplier != 1u || hostFgActive || !hasResource)
        return false;
    if (lifecycle != validUntilPresentLifecycle || !safeLiveCopyState || !usableLiveDepthResource)
        return false;
    return persistent || (hasTaggedFrameId && taggedFrameId == targetFrameId);
}

inline bool shouldSnapshotHudlessEarly(bool useHudless, uint32_t hudlessLifecycle, uint32_t validUntilPresentLifecycle)
{
    return useHudless && hudlessLifecycle != validUntilPresentLifecycle;
}

inline bool shouldExpireTaggedHudless(bool persistent, bool hasTaggedFrameId, uint32_t taggedFrameId,
                                      uint32_t targetFrameId, uint32_t maxFrames = 8u)
{
    return !persistent && hasTaggedFrameId && targetFrameId > taggedFrameId &&
           (targetFrameId - taggedFrameId) > maxFrames;
}

inline bool isSnapshotSlotInFlight(uint64_t slotFenceValue, uint64_t completedFence, bool deviceRemoved)
{
    return slotFenceValue != 0ull && (deviceRemoved || completedFence < slotFenceValue);
}

struct LegacyTagResolution
{
    uint32_t snapFrameId = 0;
    bool stampNow = false;
    bool markPending = false;
    bool markPersistent = false;
};

// Resolves the frame ID for slSetTag / slSetTagForFrame.
// Legacy slSetTag (explicitFrameId == 0) never overwrites an already-snapshotted slot of
// latestCamFrameId; instead it marks the tag pending for the next constants/evaluate frame.
// One-time eValidUntilPresent tags with explicitFrameId == 0 are marked persistent.
inline LegacyTagResolution resolveLegacyTagFrame(uint32_t explicitFrameId, uint32_t lifecycle,
                                                 uint32_t validUntilPresentLifecycle, bool hasLatestCam,
                                                 uint32_t latestCamFrameId, bool latestSlotAlreadySnapshotted)
{
    LegacyTagResolution res {};
    if (explicitFrameId != 0u)
    {
        res.snapFrameId = explicitFrameId;
        res.stampNow = true;
        return res;
    }

    res.markPersistent = (lifecycle == validUntilPresentLifecycle);
    if (!hasLatestCam || latestCamFrameId == 0u || latestSlotAlreadySnapshotted)
    {
        res.markPending = true;
        return res;
    }

    res.snapFrameId = latestCamFrameId;
    res.stampNow = true;
    return res;
}

struct UpscalerFrameState
{
    CameraConstants cam {};
    bool rawDepthInverted = true;
    uint64_t anchorUs = 0;
    int64_t anchorMouseX = 0;
    int64_t anchorMouseY = 0;
    uint64_t anchorMouseSeq = 0;
    uint64_t anchorTravelX = 0;
    uint64_t anchorTravelY = 0;
    int64_t anchorLeadX = 0;
    int64_t anchorLeadY = 0;
    int32_t deltaConsumedX = 0;
    int32_t deltaConsumedY = 0;
    bool hasAnchor = false;
    bool presented = false;
    bool valid = false;
};

template <size_t N>
inline bool hasFreshUpscalerFrame(const UpscalerFrameState (&ring)[N], uint64_t nowUs,
                                  uint64_t maxAgeUs = kStreamlineFreshWindowUs)
{
    for (size_t i = 0; i < N; ++i)
    {
        if (ring[i].valid && ring[i].cam.valid && isTimestampFreshUs(true, ring[i].cam.timestampUs, nowUs, maxAgeUs))
            return true;
    }
    return false;
}

// Selects the matching Universal-mode UpscalerFrameState slot for Present(presentFrameId).
// - When presentFrameId matches a fresh slot exactly, returns that slot so pipelined frame N+1
//   never clobbers Present N.
// - Otherwise falls through to FIFO (oldest unpresented fresh slot), then lastSlot/newest fresh
//   with outAlreadyPresented = true. This preserves N vs N+1 pipelining while remaining resilient
//   to splash/menu frame-counter offsets (e.g. DX11 evalCounter vs swapchain _frameCounter) and
//   Universal 2x/4x FG where Present increments on generated frames.
template <size_t N>
inline int selectUpscalerFrameSlot(const UpscalerFrameState (&ring)[N], int lastSlot, uint32_t presentFrameId,
                                   uint64_t nowUs, bool& outExactMatch, bool& outAlreadyPresented,
                                   uint64_t maxAgeUs = kStreamlineFreshWindowUs)
{
    outExactMatch = false;
    outAlreadyPresented = false;

    const auto isFresh = [&](size_t idx) -> bool
    {
        return idx < N && ring[idx].valid && ring[idx].cam.valid &&
               isTimestampFreshUs(true, ring[idx].cam.timestampUs, nowUs, maxAgeUs);
    };

    if (!hasFreshUpscalerFrame(ring, nowUs, maxAgeUs))
        return -1;

    if (presentFrameId != 0u)
    {
        const size_t exactIdx = static_cast<size_t>(presentFrameId % static_cast<uint32_t>(N));
        if (isFresh(exactIdx) && ring[exactIdx].cam.frameId == presentFrameId)
        {
            outExactMatch = true;
            outAlreadyPresented = ring[exactIdx].presented;
            return static_cast<int>(exactIdx);
        }
    }

    int oldestUnpresented = -1;
    for (size_t i = 0; i < N; ++i)
    {
        if (!isFresh(i) || ring[i].presented)
            continue;
        if (oldestUnpresented < 0)
        {
            oldestUnpresented = static_cast<int>(i);
        }
        else
        {
            const UpscalerFrameState& cand = ring[i];
            const UpscalerFrameState& best = ring[oldestUnpresented];
            if (cand.cam.timestampUs < best.cam.timestampUs ||
                (cand.cam.timestampUs == best.cam.timestampUs && cand.cam.frameId < best.cam.frameId))
            {
                oldestUnpresented = static_cast<int>(i);
            }
        }
    }
    if (oldestUnpresented >= 0)
        return oldestUnpresented;

    if (lastSlot >= 0 && isFresh(static_cast<size_t>(lastSlot)))
    {
        outAlreadyPresented = ring[lastSlot].presented;
        return lastSlot;
    }

    int newestFresh = -1;
    for (size_t i = 0; i < N; ++i)
    {
        if (!isFresh(i))
            continue;
        if (newestFresh < 0 || ring[i].cam.timestampUs > ring[newestFresh].cam.timestampUs)
            newestFresh = static_cast<int>(i);
    }
    if (newestFresh >= 0)
        outAlreadyPresented = ring[newestFresh].presented;
    return newestFresh;
}

inline bool shouldSkipUniversalFgPresent(bool hostFgActive, uint32_t fgMultiplier, bool isGenerated, bool isSteady,
                                         bool overflow, bool alreadyPresented)
{
    if (overflow || isGenerated)
        return true;
    const bool fgActive = hostFgActive || (fgMultiplier > 1u);
    if (!fgActive)
        return false;
    if (alreadyPresented)
        return true;
    // When host FG is active in Universal mode, never warp before cadence locks onto steady FG.
    if (hostFgActive && (fgMultiplier <= 1u || !isSteady))
        return true;
    return false;
}

struct ShiftedTargetResult
{
    uint32_t targetFrameId = 0;
    bool shouldSkip = false;
};

inline ShiftedTargetResult resolveShiftedTargetFrameId(uint32_t effectiveFrameId, int32_t frameOffset)
{
    if (frameOffset == 0)
        return { effectiveFrameId, false };
    if (frameOffset < 0)
    {
        if (effectiveFrameId == 0u)
            return { effectiveFrameId, true };
        return { effectiveFrameId - 1u, false };
    }
    return { effectiveFrameId + 1u, false };
}

inline constexpr double kReversalMinTravelCounts = 24.0;
inline constexpr double kReversalDeadzoneCounts = 12.0;

// Computes reversal scale comparing physical net mouse displacement against physical mouse travel.
// Comparing like-for-like physical totals avoids falsely tripping reversalScale on unidirectional
// turns when Draw Ahead lead is active.
inline float computePhysicalReversalScale(int64_t targetX, int64_t targetY, uint64_t targetTravelX,
                                          uint64_t targetTravelY, int64_t anchorPhysicalX, int64_t anchorPhysicalY,
                                          uint64_t anchorTravelX, uint64_t anchorTravelY)
{
    if (targetTravelX < anchorTravelX || targetTravelY < anchorTravelY)
        return 1.0f;
    const double trvMag = std::hypot(static_cast<double>(targetTravelX - anchorTravelX),
                                     static_cast<double>(targetTravelY - anchorTravelY));
    if (trvMag <= kReversalMinTravelCounts)
        return 1.0f;
    const double physNetMag =
        std::hypot(static_cast<double>(targetX - anchorPhysicalX), static_cast<double>(targetY - anchorPhysicalY));
    if (trvMag > physNetMag + kReversalDeadzoneCounts)
        return std::clamp(static_cast<float>(physNetMag / (std::max) (1.0, trvMag)), 0.35f, 1.0f);
    return 1.0f;
}

inline float smoothReversalScale(float prevScale, float rawScale)
{
    const float prev = std::isfinite(prevScale) ? std::clamp(prevScale, 0.35f, 1.0f) : 1.0f;
    const float raw = std::isfinite(rawScale) ? std::clamp(rawScale, 0.35f, 1.0f) : 1.0f;
    if (raw < prev)
    {
        constexpr float kDecayAlpha = 0.35f; // fast-ish decay on real whips, prevents 1.00 -> 0.35 single-frame snap
        return std::clamp(prev * (1.0f - kDecayAlpha) + raw * kDecayAlpha, 0.35f, 1.0f);
    }
    constexpr float kRecoverAlpha = 0.18f; // gentle recovery
    const float next = prev * (1.0f - kRecoverAlpha) + raw * kRecoverAlpha;
    return (next >= 0.995f && raw >= 0.999f) ? 1.0f : std::clamp(next, 0.35f, 1.0f);
}

inline WarpConfig buildEffectiveWarpConfig(const WarpConfig& baseCfg, const CameraConstants& sourceCam, bool fgActive,
                                           float fgScale, uint32_t padPxForCap = 0u, uint32_t widthForCap = 0u,
                                           bool mirrorPadActive = false)
{
    WarpConfig eff = baseCfg;
    eff.latencyReduction = std::clamp(baseCfg.latencyReduction, 0.0f, 1.0f) * std::clamp(fgScale, 0.0f, 1.0f);
    if (fgActive)
    {
        float userScaledCap = std::clamp(baseCfg.maxAngleDeg, 0.5f, 45.0f);
        if (baseCfg.fovScaledMaxAngle && std::isfinite(sourceCam.viewToClip.m[0]) &&
            std::fabs(sourceCam.viewToClip.m[0]) > 1e-4f)
        {
            const float hFovDeg = 2.0f * math::radToDeg(std::atan(1.0f / std::fabs(sourceCam.viewToClip.m[0])));
            userScaledCap *= std::clamp(hFovDeg / 90.0f, 0.4f, 1.0f);
        }

        const float tanX = (std::isfinite(sourceCam.viewToClip.m[0]) && std::fabs(sourceCam.viewToClip.m[0]) > 1e-4f)
                               ? (1.0f / std::fabs(sourceCam.viewToClip.m[0]))
                               : (std::tan(sourceCam.fovYRad * 0.5f) * sourceCam.aspectRatio);
        const float tanY = (std::isfinite(sourceCam.viewToClip.m[5]) && std::fabs(sourceCam.viewToClip.m[5]) > 1e-4f)
                               ? (1.0f / std::fabs(sourceCam.viewToClip.m[5]))
                               : std::tan(sourceCam.fovYRad * 0.5f);
        const float padBonus =
            (mirrorPadActive && widthForCap > 0u)
                ? (std::min) (0.06f, static_cast<float>(padPxForCap) / static_cast<float>(widthForCap))
                : 0.0f;
        const float edgeFraction = 0.06f + 0.5f * std::clamp(baseCfg.overscanZoomIn, 0.0f, 0.25f) + padBonus;
        const float fgEdgeCapDeg =
            (std::min) (math::edgeBudgetAngleDeg(tanX, edgeFraction), math::edgeBudgetAngleDeg(tanY, edgeFraction));
        if (fgEdgeCapDeg > 0.5f && fgEdgeCapDeg < userScaledCap)
        {
            eff.maxAngleDeg = fgEdgeCapDeg;
            eff.fovScaledMaxAngle = false;
        }
    }
    return eff;
}

inline int32_t roundHalfCountSum(int32_t a, int32_t b)
{
    const int64_t sum = static_cast<int64_t>(a) + static_cast<int64_t>(b);
    const int64_t rounded = (sum >= 0) ? ((sum + 1) / 2) : ((sum - 1) / 2);
    return static_cast<int32_t>(std::clamp<int64_t>(rounded,
                                                    static_cast<int64_t>((std::numeric_limits<int32_t>::min)()),
                                                    static_cast<int64_t>((std::numeric_limits<int32_t>::max)())));
}

struct CalibrationCountPair
{
    int32_t dx = 0;
    int32_t dy = 0;
};

inline CalibrationCountPair selectPhaseCalibrationCounts(InputAnchorPhase phase, int32_t dStartX, int32_t dStartY,
                                                         bool hasStart, int32_t dEndX, int32_t dEndY, bool hasEnd,
                                                         int32_t dPrevStartX, int32_t dPrevStartY, bool hasPrevStart,
                                                         int32_t dPrev2StartX, int32_t dPrev2StartY, bool hasPrev2Start,
                                                         int32_t arrivedDx, int32_t arrivedDy)
{
    if (phase == InputAnchorPhase::SimEnd && hasEnd)
        return { dEndX, dEndY };
    if (phase == InputAnchorPhase::PrevSimStart && hasPrevStart)
        return { dPrevStartX, dPrevStartY };
    if (phase == InputAnchorPhase::PrevMidSimStart)
    {
        if (hasPrevStart && hasPrev2Start)
            return { roundHalfCountSum(dPrevStartX, dPrev2StartX), roundHalfCountSum(dPrevStartY, dPrev2StartY) };
        if (hasPrevStart)
            return { dPrevStartX, dPrevStartY };
    }
    if (phase == InputAnchorPhase::Prev2SimStart)
    {
        if (hasPrev2Start)
            return { dPrev2StartX, dPrev2StartY };
        if (hasPrevStart)
            return { dPrevStartX, dPrevStartY };
    }
    if (hasStart)
        return { dStartX, dStartY };
    return { arrivedDx, arrivedDy };
}

inline float smoothDrawAheadReachSec(float prevReachSec, float anchorAgeMs, bool fgActive)
{
    const float sampleSec = std::isfinite(anchorAgeMs) ? std::clamp(anchorAgeMs * 0.001f, 0.0f, 0.20f) : 0.0f;
    if (!std::isfinite(prevReachSec) || prevReachSec <= 1e-4f)
        return sampleSec;
    const float alpha = fgActive ? 0.12f : 0.25f;
    return std::clamp(prevReachSec * (1.0f - alpha) + sampleSec * alpha, 0.0f, 0.20f);
}

inline constexpr float kMaxAutoOrbitPivotMeters = 5.0f;
inline constexpr float kMaxAutoOrbitLateralMeters = 1.2f;

struct OrbitPivotParams
{
    float orbitMeters = 0.0f;
    float lateralMeters = 0.0f;
};

// Resolves 3rd-person orbit pivot distance and lateral offset.
// Manual thirdPersonPivotMeters (> 0.35m) is honoured under both 1x and FG regardless of charMaskActive.
// Auto-estimated pivot distance is bounded to kMaxAutoOrbitPivotMeters so walking+turning spikes never
// over-translate foreground geometry on small turns.
inline OrbitPivotParams resolveOrbitPivot(const WarpConfig& cfg, bool useUniversalPath, uint32_t pivotSampleCount,
                                          float estimatedPivotDist, float estimatedPivotLateral)
{
    OrbitPivotParams out {};
    if (std::isfinite(cfg.thirdPersonPivotMeters) && cfg.thirdPersonPivotMeters > 0.35f)
    {
        out.orbitMeters = cfg.thirdPersonPivotMeters;
    }
    else if (cfg.thirdPersonCharMask && !useUniversalPath && pivotSampleCount >= 5u &&
             std::isfinite(estimatedPivotDist) && estimatedPivotDist > 0.35f)
    {
        out.orbitMeters = (std::min) (estimatedPivotDist, kMaxAutoOrbitPivotMeters);
    }

    if (out.orbitMeters > 0.0f && !useUniversalPath && std::isfinite(estimatedPivotLateral))
        out.lateralMeters = std::clamp(estimatedPivotLateral, -kMaxAutoOrbitLateralMeters, kMaxAutoOrbitLateralMeters);
    return out;
}

// Smoothly blends per-present orbit pivot distance and lateral offset to prevent foreground eye-offset
// jumps during dynamic third-person camera boom changes (walk/cover/ADS transitions).
inline OrbitPivotParams smoothOrbitPivot(const OrbitPivotParams& prev, const OrbitPivotParams& target, bool fgActive)
{
    if (!std::isfinite(target.orbitMeters) || target.orbitMeters <= 1e-4f)
    {
        if (!std::isfinite(prev.orbitMeters) || prev.orbitMeters <= 0.05f)
            return {};
        const float decay = fgActive ? 0.90f : 0.85f;
        OrbitPivotParams out {};
        out.orbitMeters = prev.orbitMeters * decay;
        out.lateralMeters = std::isfinite(prev.lateralMeters) ? prev.lateralMeters * decay : 0.0f;
        if (out.orbitMeters <= 0.05f)
            return {};
        return out;
    }

    const float tgtLat = std::isfinite(target.lateralMeters) ? target.lateralMeters : 0.0f;
    if (!std::isfinite(prev.orbitMeters) || prev.orbitMeters <= 1e-4f)
        return { target.orbitMeters, tgtLat };

    const float prevLat = std::isfinite(prev.lateralMeters) ? prev.lateralMeters : 0.0f;
    const float alpha = fgActive ? 0.08f : 0.12f;
    return {
        prev.orbitMeters * (1.0f - alpha) + target.orbitMeters * alpha,
        prevLat * (1.0f - alpha) + tgtLat * alpha,
    };
}

} // namespace reflex2
