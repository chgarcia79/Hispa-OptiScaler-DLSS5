#pragma once

#include "reflex2/types.h"

#include <array>
#include <cstdint>

namespace reflex2
{

struct FgPresentPhase
{
    uint32_t multiplier = 1;
    uint32_t subIndex = 0;
    float phaseT = 1.0f;
    bool isGenerated = false;
    bool isSteady = false;
    bool overflow = false;
    int32_t frameOffset = 0;
    uint64_t targetEarlierUs = 0;
};

struct FgWarpGateInput
{
    bool fgActive = false;
    bool autoSensitivity = true;
    bool yawTrusted = false;
    bool pitchTrusted = false;
    bool liveMouse = false;
    uint32_t fgMultiplier = 1;
    // Unscaled requested warp angle magnitude (before gate scale & cap clamping) and active FG edge cap.
    float requestedAngleDeg = 0.0f;
    float maxAngleDeg = 0.0f;
    // Age of the camera anchor relative to presentation time (ms).
    float anchorAgeMs = 0.0f;
};

struct FgWarpGateResult
{
    float warpScale = 1.0f;
    float trustScale = 1.0f;
    float capScale = 1.0f;
    float ageScale = 1.0f;
    WarpPauseReason pauseReason = WarpPauseReason::None;
    bool shouldSkip = false;
};

// Smoothly maps camera anchor age (ms) to a [0, 1] warp weight (1.0 <= 85ms, smoothstep fade to 0.0 at >= 135ms).
float computeFgAnchorAgeScale(float anchorAgeMs);

// Combines normalized [0, 1] trust, cap-pinning, and anchor-age factors into a single warp weight.
float computeFgWarpScale(float trustScale, float capScale, float ageScale);

// Stateful smooth FG warp gate that ramps warp weight smoothly over ~5 base frames when trust crosses
// its threshold and fades smoothly when EMA-smoothed camera anchor age exceeds ~85-135ms.
// Cap saturation is handled monotonically by CameraTracker::softCapAngleDeg rather than dropping capScale_ to 0.
class FgWarpGateSmoother
{
  public:
    static constexpr float kRampBaseFrames = 5.0f;
    static constexpr float kAgeFadeStartMs = 85.0f;
    static constexpr float kAgeFadeEndMs = 135.0f;
    static constexpr float kCapPinHighRatio = 0.92f;
    static constexpr float kCapPinLowRatio = 0.80f;

    void reset();
    FgWarpGateResult evaluate(const FgWarpGateInput& input);
    float currentScale() const { return lastScale_; }

  private:
    bool fgInitialized_ = false;
    float trustScale_ = 0.0f;
    float capScale_ = 1.0f;
    float ageScale_ = 1.0f;
    float smoothedAgeMs_ = 0.0f;
    float lastScale_ = 1.0f;
};

// Detects 1x..6x (including fractional/dynamic) Frame Generation cadence from repeated camera frameIds
// across consecutive Present calls and computes normalized interpolation phase t.
class FgCadenceTracker
{
  public:
    static constexpr uint32_t kMaxMultiplier = 6;
    static constexpr uint64_t kGapResetUs = 250000;
    static constexpr size_t kRecentCycleWindow = 4;

    void reset();

    FgPresentPhase observePresent(uint32_t latestCameraFrameId, uint64_t timestampUs,
                                  FgTimingMode timingMode = FgTimingMode::Auto, bool hostFgActive = false);

    uint32_t confirmedMultiplier() const { return confirmedMult_; }
    float effectiveMultiplier() const { return effectiveMult_; }
    bool isFractionalCadence() const { return fractionalMode_; }
    uint64_t baseFrameIntervalUs() const { return baseFrameUs_; }
    uint64_t cycleSpanUs() const { return cycleSpanUs_; }

  private:
    void pushRecentCompleted(uint32_t completedCount);
    bool recentWindowIsFractional(uint32_t& outLow, uint32_t& outHigh, float& outAvg) const;

    bool initialized_ = false;
    bool hasMeasuredBaseFrame_ = false;
    uint32_t currentFrameId_ = 0;
    uint32_t cycleCount_ = 0;
    uint64_t lastPresentUs_ = 0;
    uint64_t lastFrameStartUs_ = 0;
    uint64_t baseFrameUs_ = 16667;
    uint64_t cycleSpanUs_ = 0;

    uint32_t pendingMult_ = 1;
    uint32_t pendingMatchStreak_ = 0;
    uint32_t confirmedMult_ = 1;
    float effectiveMult_ = 1.0f;
    bool fractionalMode_ = false;
    uint32_t fracLow_ = 1;
    uint32_t fracHigh_ = 1;
    uint32_t steadyCycles_ = 0;
    uint32_t singleFrameDropStreak_ = 0;
    bool continuousValid_ = false;
    int32_t continuousStep_ = 0;
    uint32_t realignStreak_ = 0;

    std::array<uint32_t, kRecentCycleWindow> recentCounts_ {};
    size_t recentNext_ = 0;
    size_t recentCount_ = 0;
};

// Interpolates camera pose at phase t in [0, 1] between consecutive rendered frames
// while preserving basis orthogonality and handedness.
CameraConstants interpolateCamera(const CameraConstants& prevCam, const CameraConstants& curCam, float t);

} // namespace reflex2
