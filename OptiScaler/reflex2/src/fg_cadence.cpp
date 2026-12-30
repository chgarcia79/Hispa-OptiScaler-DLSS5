#include "pch.h"
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "reflex2/fg_cadence.h"

#include "reflex2/math.h"

#include <algorithm>
#include <cmath>

namespace reflex2
{

namespace
{

Vec3 lerpVec3(const Vec3& a, const Vec3& b, float t)
{
    return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
}

uint64_t rescaleSpanUs(uint64_t spanUs, uint32_t fromMult, uint32_t toMult)
{
    if (spanUs == 0ull || toMult <= 1u)
        return 0ull;
    if (fromMult <= 1u || fromMult == toMult)
        return std::min<uint64_t>(spanUs, 100000ull);
    const uint64_t scaled = (spanUs * static_cast<uint64_t>(toMult - 1u)) / static_cast<uint64_t>(fromMult - 1u);
    return std::min<uint64_t>(scaled, 100000ull);
}

} // namespace

float computeFgAnchorAgeScale(float anchorAgeMs)
{
    if (!std::isfinite(anchorAgeMs) || anchorAgeMs <= FgWarpGateSmoother::kAgeFadeStartMs)
        return 1.0f;
    if (anchorAgeMs >= FgWarpGateSmoother::kAgeFadeEndMs)
        return 0.0f;
    const float t = (anchorAgeMs - FgWarpGateSmoother::kAgeFadeStartMs) /
                    (FgWarpGateSmoother::kAgeFadeEndMs - FgWarpGateSmoother::kAgeFadeStartMs);
    const float smooth = t * t * (3.0f - 2.0f * t);
    return std::clamp(1.0f - smooth, 0.0f, 1.0f);
}

float computeFgWarpScale(float trustScale, float capScale, float ageScale)
{
    const float t = std::isfinite(trustScale) ? std::clamp(trustScale, 0.0f, 1.0f) : 0.0f;
    const float c = std::isfinite(capScale) ? std::clamp(capScale, 0.0f, 1.0f) : 0.0f;
    const float a = std::isfinite(ageScale) ? std::clamp(ageScale, 0.0f, 1.0f) : 0.0f;
    return std::clamp(t * c * a, 0.0f, 1.0f);
}

void FgWarpGateSmoother::reset()
{
    fgInitialized_ = false;
    trustScale_ = 0.0f;
    capScale_ = 1.0f;
    ageScale_ = 1.0f;
    smoothedAgeMs_ = 0.0f;
    lastScale_ = 1.0f;
}

FgWarpGateResult FgWarpGateSmoother::evaluate(const FgWarpGateInput& input)
{
    FgWarpGateResult res {};
    if (!input.fgActive)
    {
        fgInitialized_ = false;
        const bool axesReady = !input.autoSensitivity || (input.yawTrusted && input.pitchTrusted);
        trustScale_ = axesReady ? 1.0f : 0.0f;
        capScale_ = 1.0f;
        ageScale_ = 1.0f;
        smoothedAgeMs_ = 0.0f;
        lastScale_ = 1.0f;
        return res;
    }

    const float safeAge = (std::isfinite(input.anchorAgeMs) && input.anchorAgeMs > 0.0f) ? input.anchorAgeMs : 0.0f;

    if (!input.liveMouse)
    {
        if (!fgInitialized_)
        {
            smoothedAgeMs_ = safeAge;
            ageScale_ = computeFgAnchorAgeScale(smoothedAgeMs_);
        }
        fgInitialized_ = true;
        trustScale_ = 0.0f;
        lastScale_ = 0.0f;
        res.warpScale = 0.0f;
        res.trustScale = 0.0f;
        res.capScale = capScale_;
        res.ageScale = ageScale_;
        res.pauseReason = WarpPauseReason::NoLiveMouse;
        res.shouldSkip = true;
        return res;
    }

    const bool axesReady = !input.autoSensitivity || (input.yawTrusted && input.pitchTrusted);
    const float mult = static_cast<float>(std::clamp(input.fgMultiplier, 1u, FgCadenceTracker::kMaxMultiplier));
    const float rampStep = 1.0f / (kRampBaseFrames * mult);

    if (!fgInitialized_)
    {
        fgInitialized_ = true;
        trustScale_ = axesReady ? 1.0f : 0.0f;
        capScale_ = 1.0f;
        smoothedAgeMs_ = safeAge;
        ageScale_ = computeFgAnchorAgeScale(smoothedAgeMs_);
    }
    else
    {
        if (axesReady)
            trustScale_ = std::min(1.0f, trustScale_ + rampStep);
        else
            trustScale_ = std::max(0.0f, trustScale_ - rampStep);

        const float ageAlpha = 1.0f / (4.0f * mult);
        smoothedAgeMs_ += ageAlpha * (safeAge - smoothedAgeMs_);
    }

    // Keep capScale_ at 1.0: monotonic soft-knee saturation in CameraTracker bounds edge
    // displacement smoothly without negative-slope oscillation or disabling Latewarp on turns.
    (void) input.requestedAngleDeg;
    (void) input.maxAngleDeg;
    capScale_ = 1.0f;

    const float targetAgeScale = computeFgAnchorAgeScale(smoothedAgeMs_);
    if (targetAgeScale < ageScale_)
        ageScale_ = std::max(targetAgeScale, ageScale_ - rampStep);
    else
        ageScale_ = std::min(targetAgeScale, ageScale_ + rampStep);

    const float combined = computeFgWarpScale(trustScale_, capScale_, ageScale_);
    lastScale_ = combined;

    res.warpScale = combined;
    res.trustScale = trustScale_;
    res.capScale = capScale_;
    res.ageScale = ageScale_;
    if (combined <= 1e-4f)
    {
        res.warpScale = 0.0f;
        res.shouldSkip = true;
        if (!axesReady && trustScale_ <= 1e-4f)
            res.pauseReason = WarpPauseReason::CalibratingSensitivity;
    }
    return res;
}

void FgCadenceTracker::reset()
{
    initialized_ = false;
    hasMeasuredBaseFrame_ = false;
    currentFrameId_ = 0;
    cycleCount_ = 0;
    lastPresentUs_ = 0;
    lastFrameStartUs_ = 0;
    baseFrameUs_ = 16667;
    cycleSpanUs_ = 0;
    pendingMult_ = 1;
    pendingMatchStreak_ = 0;
    confirmedMult_ = 1;
    effectiveMult_ = 1.0f;
    fractionalMode_ = false;
    fracLow_ = 1;
    fracHigh_ = 1;
    steadyCycles_ = 0;
    singleFrameDropStreak_ = 0;
    continuousValid_ = false;
    continuousStep_ = 0;
    realignStreak_ = 0;
    recentCounts_.fill(0u);
    recentNext_ = 0;
    recentCount_ = 0;
}

void FgCadenceTracker::pushRecentCompleted(uint32_t completedCount)
{
    recentCounts_[recentNext_] = completedCount;
    recentNext_ = (recentNext_ + 1u) % kRecentCycleWindow;
    if (recentCount_ < kRecentCycleWindow)
        ++recentCount_;
}

bool FgCadenceTracker::recentWindowIsFractional(uint32_t& outLow, uint32_t& outHigh, float& outAvg) const
{
    if (recentCount_ < 2u)
        return false;

    uint32_t minVal = kMaxMultiplier + 1u;
    uint32_t maxVal = 0u;
    uint32_t sum = 0u;
    for (size_t i = 0; i < recentCount_; ++i)
    {
        const uint32_t v = recentCounts_[i];
        if (v < 2u)
            return false;
        minVal = std::min(minVal, v);
        maxVal = std::max(maxVal, v);
        sum += v;
    }

    if (maxVal != minVal + 1u)
        return false;

    outLow = minVal;
    outHigh = maxVal;
    outAvg = static_cast<float>(sum) / static_cast<float>(recentCount_);
    return true;
}

FgPresentPhase FgCadenceTracker::observePresent(uint32_t latestCameraFrameId, uint64_t timestampUs,
                                                FgTimingMode timingMode, bool hostFgActive)
{
    if (!initialized_ ||
        (lastPresentUs_ != 0 && timestampUs > lastPresentUs_ && (timestampUs - lastPresentUs_) > kGapResetUs))
    {
        reset();
        initialized_ = true;
        currentFrameId_ = latestCameraFrameId;
        cycleCount_ = 1;
        lastPresentUs_ = timestampUs;
        lastFrameStartUs_ = timestampUs;
        return FgPresentPhase { 1u, 0u, 1.0f, false, false, false, 0, 0u };
    }

    const uint64_t prevPresentUs = lastPresentUs_;
    const uint64_t dt = (timestampUs > prevPresentUs) ? (timestampUs - prevPresentUs) : 0ull;
    const bool newFrame = (latestCameraFrameId != currentFrameId_);
    const int32_t frameAdvance = newFrame ? static_cast<int32_t>(latestCameraFrameId - currentFrameId_) : 0;
    uint32_t completedCount = 0;
    uint64_t measuredSpanUs = 0ull;
    uint64_t measuredFrameDtUs = 0ull;
    lastPresentUs_ = timestampUs;

    if (newFrame)
    {
        if (cycleCount_ > 1u && prevPresentUs >= lastFrameStartUs_)
        {
            measuredSpanUs = std::clamp<uint64_t>(prevPresentUs - lastFrameStartUs_, 0ull, 100000ull);
            cycleSpanUs_ = (cycleSpanUs_ == 0ull) ? measuredSpanUs : (cycleSpanUs_ * 3ull + measuredSpanUs) / 4ull;
        }
        if (lastFrameStartUs_ != 0 && timestampUs > lastFrameStartUs_)
        {
            measuredFrameDtUs = std::clamp<uint64_t>(timestampUs - lastFrameStartUs_, 2000ull, 100000ull);
            if (!hasMeasuredBaseFrame_)
            {
                baseFrameUs_ = measuredFrameDtUs;
                hasMeasuredBaseFrame_ = true;
            }
            else
            {
                baseFrameUs_ = (baseFrameUs_ * 3ull + measuredFrameDtUs) / 4ull;
            }
        }
        lastFrameStartUs_ = timestampUs;
        completedCount = std::clamp(cycleCount_, 1u, kMaxMultiplier);
        pushRecentCompleted(completedCount);
        if (fractionalMode_)
        {
            if (completedCount >= fracLow_ && completedCount <= fracHigh_)
                steadyCycles_ = std::min(steadyCycles_ + 1u, 1000u);
            else
                steadyCycles_ = 0u;
        }
        else if (completedCount == confirmedMult_)
        {
            steadyCycles_ = std::min(steadyCycles_ + 1u, 1000u);
        }
        else
        {
            steadyCycles_ = 0u;
        }
    }
    else
    {
        if (cycleCount_ < kMaxMultiplier + 2u)
            ++cycleCount_;
    }

    // Advance the continuous spaced-present tracker BEFORE potentially changing confirmedMult_,
    // so back-to-back marker jitter (e.g. 4,6 followed by 6,4 at fixed 5x) never falsely switches M.
    uint64_t idealSpanUs = 0;
    bool spacedCadence = false;
    if (confirmedMult_ >= 2u && !fractionalMode_)
    {
        idealSpanUs =
            (baseFrameUs_ * static_cast<uint64_t>(confirmedMult_ - 1u)) / static_cast<uint64_t>(confirmedMult_);
        const uint64_t subDt = std::max<uint64_t>(baseFrameUs_ / static_cast<uint64_t>(confirmedMult_), 250ull);
        if (timingMode == FgTimingMode::Original)
            spacedCadence = false;
        else if (timingMode == FgTimingMode::Spaced)
            spacedCadence = true;
        else
            spacedCadence = (cycleSpanUs_ * 2ull >= idealSpanUs);
        const bool evenDelivery = spacedCadence && (dt * 3ull >= subDt * 2ull) && (dt * 2ull <= subDt * 3ull);

        if (timingMode == FgTimingMode::Original)
        {
            continuousValid_ = false;
            continuousStep_ = 0;
            realignStreak_ = 0;
        }
        else if (continuousValid_)
        {
            if (evenDelivery && (frameAdvance == 0 || frameAdvance == 1))
            {
                continuousStep_ += (frameAdvance == 1) ? (1 - static_cast<int32_t>(confirmedMult_)) : 1;
                if (continuousStep_ < 0 || continuousStep_ > static_cast<int32_t>(confirmedMult_ + 1u))
                {
                    // Detect clean upward multiplier step change (e.g. 40@3x -> 30@4x at fixed refresh):
                    // previous cycle already had pendingMult_ > confirmedMult_ and current cycle reached it too.
                    if (!newFrame && continuousStep_ > static_cast<int32_t>(confirmedMult_ + 1u) &&
                        pendingMult_ > confirmedMult_ && pendingMatchStreak_ >= 1u && cycleCount_ == pendingMult_ &&
                        cycleCount_ <= kMaxMultiplier)
                    {
                        const uint32_t oldMult = confirmedMult_;
                        confirmedMult_ = cycleCount_;
                        effectiveMult_ = static_cast<float>(confirmedMult_);
                        fractionalMode_ = false;
                        steadyCycles_ = 2u;
                        cycleSpanUs_ = (timestampUs >= lastFrameStartUs_)
                                           ? std::clamp<uint64_t>(timestampUs - lastFrameStartUs_, 0ull, 100000ull)
                                           : rescaleSpanUs(cycleSpanUs_, oldMult, confirmedMult_);
                        if (dt > 0ull)
                        {
                            baseFrameUs_ =
                                std::clamp<uint64_t>(dt * static_cast<uint64_t>(confirmedMult_), 2000ull, 100000ull);
                            hasMeasuredBaseFrame_ = true;
                        }
                        continuousStep_ = static_cast<int32_t>(confirmedMult_);
                        realignStreak_ = 0;
                    }
                    else
                    {
                        continuousValid_ = false;
                        continuousStep_ = 0;
                        realignStreak_ = 0;
                    }
                }
                else if (newFrame)
                {
                    if (completedCount == confirmedMult_ && continuousStep_ != 1)
                    {
                        if (++realignStreak_ >= 6u)
                        {
                            continuousStep_ = 1;
                            realignStreak_ = 0;
                        }
                    }
                    else
                    {
                        realignStreak_ = 0;
                    }
                }
            }
            else
            {
                continuousValid_ = false;
                continuousStep_ = 0;
                realignStreak_ = 0;
            }
        }
    }

    if (newFrame)
    {
        if (!continuousValid_)
        {
            if (completedCount == 1u)
            {
                if (confirmedMult_ != 1u)
                {
                    ++singleFrameDropStreak_;
                    const uint32_t dropThreshold = hostFgActive ? 6u : 3u;
                    if (singleFrameDropStreak_ >= dropThreshold)
                    {
                        cycleSpanUs_ = 0ull;
                        continuousValid_ = false;
                        continuousStep_ = 0;
                        realignStreak_ = 0;
                        confirmedMult_ = 1u;
                        effectiveMult_ = 1.0f;
                        fractionalMode_ = false;
                        fracLow_ = 1u;
                        fracHigh_ = 1u;
                        pendingMult_ = 1u;
                        pendingMatchStreak_ = 0;
                        singleFrameDropStreak_ = 0;
                    }
                }
                else
                {
                    confirmedMult_ = 1u;
                    effectiveMult_ = 1.0f;
                    fractionalMode_ = false;
                    fracLow_ = 1u;
                    fracHigh_ = 1u;
                    pendingMult_ = 1u;
                    pendingMatchStreak_ = 0;
                    singleFrameDropStreak_ = 0;
                }
            }
            else
            {
                singleFrameDropStreak_ = 0;
                if (completedCount == pendingMult_)
                    ++pendingMatchStreak_;
                else
                {
                    pendingMult_ = completedCount;
                    pendingMatchStreak_ = 1;
                }

                uint32_t fracLow = 0;
                uint32_t fracHigh = 0;
                float fracAvg = 1.0f;
                const bool windowFrac = recentWindowIsFractional(fracLow, fracHigh, fracAvg);

                // Count how many entries in the recent window equal low vs high.
                uint32_t lowHits = 0;
                uint32_t highHits = 0;
                if (windowFrac)
                {
                    for (size_t i = 0; i < recentCount_; ++i)
                    {
                        if (recentCounts_[i] == fracLow)
                            ++lowHits;
                        else if (recentCounts_[i] == fracHigh)
                            ++highHits;
                    }
                }

                if (pendingMatchStreak_ >= 2 && (!fractionalMode_ || pendingMatchStreak_ >= 3))
                {
                    const uint32_t oldMult = confirmedMult_;
                    if (confirmedMult_ != pendingMult_ || fractionalMode_)
                    {
                        steadyCycles_ = (oldMult >= 2u) ? 2u : 1u;
                        if (measuredSpanUs > 0ull)
                            cycleSpanUs_ = rescaleSpanUs(measuredSpanUs, completedCount, pendingMult_);
                        else
                            cycleSpanUs_ = rescaleSpanUs(cycleSpanUs_, oldMult, pendingMult_);
                        if (measuredFrameDtUs > 0ull && completedCount == pendingMult_)
                            baseFrameUs_ = measuredFrameDtUs;
                        continuousValid_ = false;
                        continuousStep_ = 0;
                        realignStreak_ = 0;
                    }
                    confirmedMult_ = pendingMult_;
                    effectiveMult_ = static_cast<float>(pendingMult_);
                    fractionalMode_ = false;
                    fracLow_ = pendingMult_;
                    fracHigh_ = pendingMult_;
                }
                else if (fractionalMode_)
                {
                    if (windowFrac)
                    {
                        const uint32_t oldMult = confirmedMult_;
                        fracLow_ = fracLow;
                        fracHigh_ = fracHigh;
                        confirmedMult_ = fracHigh;
                        effectiveMult_ = fracAvg;
                        if (confirmedMult_ != oldMult)
                        {
                            if (measuredSpanUs > 0ull)
                                cycleSpanUs_ = measuredSpanUs;
                            else
                                cycleSpanUs_ = rescaleSpanUs(cycleSpanUs_, oldMult, confirmedMult_);
                        }
                    }
                    else if (recentCount_ >= 2u)
                    {
                        // Smoothly shift fractional band when Dynamic MFG ramps across adjacent pairs (e.g. 2,3 -> 4).
                        const uint32_t prevIdx = (recentNext_ + kRecentCycleWindow - 2u) % kRecentCycleWindow;
                        const uint32_t prevCount = recentCounts_[prevIdx];
                        if (prevCount >= 2u && completedCount >= 2u &&
                            ((prevCount + 1u == completedCount) || (completedCount + 1u == prevCount)))
                        {
                            fracLow_ = std::min(prevCount, completedCount);
                            fracHigh_ = std::max(prevCount, completedCount);
                            confirmedMult_ = fracHigh_;
                            effectiveMult_ = 0.5f * static_cast<float>(fracLow_ + fracHigh_);
                            steadyCycles_ = std::max(steadyCycles_, 1u);
                        }
                    }
                }
                else if (windowFrac && ((confirmedMult_ == 1u) || (lowHits >= 2u && highHits >= 2u)))
                {
                    // Enter fractional FG mode:
                    // - Immediately from 1x after two adjacent FG cycles (e.g. 3,4 or 2,3).
                    // - From locked integer FG only once genuine alternation is confirmed (2+ of each),
                    //   so a single dropped cycle on fixed 4x still resets isSteady cleanly.
                    const uint32_t oldMult = confirmedMult_;
                    fractionalMode_ = true;
                    fracLow_ = fracLow;
                    fracHigh_ = fracHigh;
                    confirmedMult_ = fracHigh;
                    effectiveMult_ = fracAvg;
                    steadyCycles_ = (oldMult == 1u) ? 1u : 2u;
                    if (measuredSpanUs > 0ull)
                        cycleSpanUs_ = measuredSpanUs;
                    else if (oldMult >= 2u)
                        cycleSpanUs_ = rescaleSpanUs(cycleSpanUs_, oldMult, confirmedMult_);
                    continuousValid_ = false;
                    continuousStep_ = 0;
                    realignStreak_ = 0;
                }
            }
        }
        else
        {
            singleFrameDropStreak_ = 0;
            if (completedCount == confirmedMult_ || continuousStep_ == 1)
            {
                pendingMult_ = confirmedMult_;
                pendingMatchStreak_ = 0;
            }
            else if (completedCount >= 2u)
            {
                // Preserve non-realigned mismatch count so sustained multiplier steps (e.g. 3x -> 4x or 4x -> 3x)
                // switch immediately instead of forgetting the first mismatched cycle.
                if (completedCount == pendingMult_)
                    ++pendingMatchStreak_;
                else
                {
                    pendingMult_ = completedCount;
                    pendingMatchStreak_ = 1;
                }

                // Also detect sustained fractional alternation (e.g. 40@3x -> 35@3.5x) while continuousValid_ is
                // active.
                uint32_t fracLow = 0;
                uint32_t fracHigh = 0;
                float fracAvg = 1.0f;
                if (recentWindowIsFractional(fracLow, fracHigh, fracAvg))
                {
                    uint32_t lowHits = 0;
                    uint32_t highHits = 0;
                    for (size_t i = 0; i < recentCount_; ++i)
                    {
                        if (recentCounts_[i] == fracLow)
                            ++lowHits;
                        else if (recentCounts_[i] == fracHigh)
                            ++highHits;
                    }
                    if (lowHits >= 2u && highHits >= 2u)
                    {
                        fractionalMode_ = true;
                        fracLow_ = fracLow;
                        fracHigh_ = fracHigh;
                        confirmedMult_ = fracHigh;
                        effectiveMult_ = fracAvg;
                        steadyCycles_ = 2u;
                        if (measuredSpanUs > 0ull)
                            cycleSpanUs_ = measuredSpanUs;
                        continuousValid_ = false;
                        continuousStep_ = 0;
                        realignStreak_ = 0;
                    }
                }
                else if (pendingMatchStreak_ >= 2u && pendingMult_ != confirmedMult_)
                {
                    const uint32_t oldMult = confirmedMult_;
                    confirmedMult_ = pendingMult_;
                    effectiveMult_ = static_cast<float>(confirmedMult_);
                    fractionalMode_ = false;
                    steadyCycles_ = 2u;
                    if (measuredSpanUs > 0ull)
                        cycleSpanUs_ = rescaleSpanUs(measuredSpanUs, completedCount, confirmedMult_);
                    else
                        cycleSpanUs_ = rescaleSpanUs(cycleSpanUs_, oldMult, confirmedMult_);
                    if (measuredFrameDtUs > 0ull && completedCount == confirmedMult_)
                        baseFrameUs_ = measuredFrameDtUs;
                    continuousValid_ = false;
                    continuousStep_ = 0;
                    realignStreak_ = 0;
                }
            }
        }

        currentFrameId_ = latestCameraFrameId;
        cycleCount_ = 1;
    }

    if (confirmedMult_ <= 1u)
    {
        const bool overflow = (cycleCount_ > confirmedMult_);
        const bool isSteady = (steadyCycles_ >= 2u) && !overflow;
        return FgPresentPhase { 1u, 0u, 1.0f, false, isSteady, overflow, 0, 0u };
    }

    const float spanMult = fractionalMode_ ? std::max(effectiveMult_, 2.0f) : static_cast<float>(confirmedMult_);
    idealSpanUs = static_cast<uint64_t>(std::llround(
        static_cast<double>(baseFrameUs_) * static_cast<double>(spanMult - 1.0f) / static_cast<double>(spanMult)));
    if (timingMode == FgTimingMode::Original)
        spacedCadence = false;
    else if (timingMode == FgTimingMode::Spaced)
        spacedCadence = true;
    else
        spacedCadence = (cycleSpanUs_ * 2ull >= idealSpanUs);

    if (!fractionalMode_ && !continuousValid_ && spacedCadence && newFrame && steadyCycles_ >= 2u)
    {
        continuousValid_ = true;
        continuousStep_ = 1;
        realignStreak_ = 0;
    }

    uint32_t subIndex = 0;
    float phaseT = 1.0f;
    bool isGenerated = false;
    bool isSteady = false;
    bool overflow = false;
    int32_t frameOffset = 0;

    if (continuousValid_ && !fractionalMode_)
    {
        overflow = false;
        isSteady = true;
        const int32_t m = static_cast<int32_t>(confirmedMult_);
        if (continuousStep_ == 0)
        {
            frameOffset = -1;
            subIndex = confirmedMult_ - 1u;
            phaseT = 1.0f;
            isGenerated = false;
        }
        else if (continuousStep_ <= m)
        {
            frameOffset = 0;
            subIndex = static_cast<uint32_t>(continuousStep_ - 1);
            phaseT = static_cast<float>(continuousStep_) / static_cast<float>(confirmedMult_);
            isGenerated = (continuousStep_ < m);
        }
        else
        {
            frameOffset = 1;
            subIndex = 0u;
            phaseT = 1.0f / static_cast<float>(confirmedMult_);
            isGenerated = true;
        }
    }
    else if (fractionalMode_)
    {
        overflow = (cycleCount_ > confirmedMult_);
        isSteady = (steadyCycles_ >= 2u) && !overflow;
        frameOffset = 0;
        subIndex = std::min(cycleCount_ - 1u, confirmedMult_ - 1u);
        phaseT = std::clamp(static_cast<float>(subIndex + 1u) / std::max(effectiveMult_, 2.0f), 0.0f, 1.0f);
        isGenerated = (subIndex + 1u) < confirmedMult_ && phaseT < 0.999f;
    }
    else
    {
        overflow = (cycleCount_ > confirmedMult_);
        isSteady = (steadyCycles_ >= 2u) && !overflow;
        frameOffset = 0;
        subIndex = std::min(cycleCount_ - 1u, confirmedMult_ - 1u);
        phaseT = std::clamp(static_cast<float>(subIndex + 1u) / static_cast<float>(confirmedMult_), 0.0f, 1.0f);
        isGenerated = (subIndex + 1u) < confirmedMult_;
    }

    uint64_t targetEarlierUs = 0ull;
    if (isGenerated)
    {
        if (timingMode == FgTimingMode::Spaced)
        {
            targetEarlierUs = 0ull;
        }
        else
        {
            const uint64_t unspacedSpanUs = (timingMode == FgTimingMode::Original)
                                                ? idealSpanUs
                                                : (idealSpanUs - std::min(cycleSpanUs_, idealSpanUs));
            targetEarlierUs = (unspacedSpanUs * static_cast<uint64_t>(confirmedMult_ - 1u - subIndex)) /
                              static_cast<uint64_t>(confirmedMult_ - 1u);
        }
    }

    return FgPresentPhase { confirmedMult_, subIndex, phaseT,      isGenerated,
                            isSteady,       overflow, frameOffset, targetEarlierUs };
}

CameraConstants interpolateCamera(const CameraConstants& prevCam, const CameraConstants& curCam, float t)
{
    const float alpha = std::clamp(t, 0.0f, 1.0f);
    if (!prevCam.valid || alpha >= 1.0f - 1e-5f)
        return curCam;
    if (!curCam.valid || alpha <= 1e-5f)
        return prevCam;

    CameraConstants out = curCam;
    out.pos = lerpVec3(prevCam.pos, curCam.pos, alpha);

    Vec3 fwd = math::vec3Normalize(lerpVec3(prevCam.fwd, curCam.fwd, alpha));
    Vec3 right = lerpVec3(prevCam.right, curCam.right, alpha);
    Vec3 up = lerpVec3(prevCam.up, curCam.up, alpha);

    if (math::vec3Length(fwd) < 0.1f)
        return curCam;

    right = math::vec3Normalize(math::vec3Sub(right, math::vec3Scale(fwd, math::vec3Dot(right, fwd))));
    up = math::vec3Normalize(math::vec3Sub(math::vec3Sub(up, math::vec3Scale(fwd, math::vec3Dot(up, fwd))),
                                           math::vec3Scale(right, math::vec3Dot(up, right))));

    if (math::vec3Length(right) < 0.1f || math::vec3Length(up) < 0.1f)
        return curCam;

    out.fwd = fwd;
    out.right = right;
    out.up = up;
    out.worldToView =
        math::buildWorldToView(out.pos, out.right, out.up, out.fwd, math::isRightHandedViewToClip(out.viewToClip));
    if (curCam.timestampUs >= prevCam.timestampUs)
    {
        out.timestampUs =
            prevCam.timestampUs + static_cast<uint64_t>(static_cast<double>(curCam.timestampUs - prevCam.timestampUs) *
                                                        static_cast<double>(alpha));
    }
    else
    {
        out.timestampUs =
            curCam.timestampUs + static_cast<uint64_t>(static_cast<double>(prevCam.timestampUs - curCam.timestampUs) *
                                                       static_cast<double>(1.0f - alpha));
    }
    return out;
}

} // namespace reflex2
