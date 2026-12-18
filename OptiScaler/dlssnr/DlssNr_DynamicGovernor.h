#pragma once

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// Dynamic FPS Budget Working-Scale Governor for DLSS 5 Neural Rendering.
// EMA frame-delta smoothing, Frame Generation awareness, and asymmetric drop/climb hysteresis.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>

namespace DlssNr::DynamicGovernor
{

inline constexpr float kEmaAlpha = 0.12f;
inline constexpr float kDropThresholdFactor = 0.97f;
inline constexpr float kClimbThresholdFactor = 1.05f;
inline constexpr float kMinValidDeltaSec = 0.0002f;
inline constexpr float kMaxValidDeltaSec = 0.2500f;

enum class GovernorState : int { Off = 0, Stable = 1, Dropping = 2, Climbing = 3 };

struct Snapshot
{
    float currentScale = 1.0f;
    float measuredFps = 0.0f;
    float holdProgress = 0.0f;
    int state = 0; // 0=Off, 1=Stable, 2=Dropping, 3=Climbing
};

inline float FiniteOr(float value, float fallback) noexcept { return std::isfinite(value) ? value : fallback; }

struct RuntimeState
{
    mutable std::mutex mutex;
    float currentScale = 1.0f;
    float emaDeltaSec = 1.0f / 60.0f;
    float measuredFps = 0.0f;
    float dropTimerSec = 0.0f;
    float climbTimerSec = 0.0f;
    float holdProgress = 0.0f;
    int state = 0;
    bool initialized = false;
    bool hasEma = false;

    static RuntimeState& Instance() noexcept
    {
        static RuntimeState s_instance;
        return s_instance;
    }

    void Reset(float baseScale = 1.0f) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex);
        currentScale = std::clamp(FiniteOr(baseScale, 1.0f), 0.34f, 2.00f);
        measuredFps = 0.0f;
        dropTimerSec = climbTimerSec = holdProgress = 0.0f;
        state = static_cast<int>(GovernorState::Off);
        initialized = hasEma = false;
    }

    Snapshot GetSnapshot() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex);
        return Snapshot { currentScale, measuredFps, holdProgress, state };
    }

    template <class ConfigLike>
    float Tick(const ConfigLike& cfg, double deltaSec, float baseWorkingScale,
               float activeFgMultiplier = 1.0f) noexcept
    {
        const float cleanBase = std::clamp(FiniteOr(baseWorkingScale, 1.0f), 0.34f, 2.00f);
        if (!cfg.DlssNrGovernorEnabled.value_or_default())
        {
            Reset(cleanBase);
            return baseWorkingScale;
        }

        const float targetFps = std::clamp(FiniteOr(cfg.DlssNrGovernorTargetFps.value_or_default(), 95.0f), 30.0f, 240.0f);
        const float minScale = std::clamp(FiniteOr(cfg.DlssNrGovernorMinScale.value_or_default(), 0.55f), 0.34f, 1.00f);
        const float maxScale =
            (std::max)(minScale, std::clamp(FiniteOr(cfg.DlssNrGovernorMaxScale.value_or_default(), 1.00f), 0.50f, 2.00f));
        const float step = std::clamp(FiniteOr(cfg.DlssNrGovernorStep.value_or_default(), 0.05f), 0.01f, 0.15f);
        const float dropHold = std::clamp(FiniteOr(cfg.DlssNrGovernorDropHoldSec.value_or_default(), 1.0f), 0.2f, 5.0f);
        const float climbHold = std::clamp(FiniteOr(cfg.DlssNrGovernorClimbHoldSec.value_or_default(), 3.0f), 0.5f, 10.0f);
        const float fgMult = cfg.DlssNrGovernorFgAware.value_or_default()
                                 ? (std::max)(1.0f, FiniteOr(activeFgMultiplier, 1.0f))
                                 : 1.0f;

        std::lock_guard<std::mutex> lock(mutex);
        currentScale = std::clamp(initialized ? currentScale : cleanBase, minScale, maxScale);
        initialized = true;

        if (!std::isfinite(deltaSec) || deltaSec < static_cast<double>(kMinValidDeltaSec) ||
            deltaSec > static_cast<double>(kMaxValidDeltaSec))
        {
            if (state == static_cast<int>(GovernorState::Off))
                state = static_cast<int>(GovernorState::Stable);
            return currentScale;
        }

        const float dt = static_cast<float>(deltaSec);
        emaDeltaSec = hasEma ? (emaDeltaSec * (1.0f - kEmaAlpha) + dt * kEmaAlpha) : dt;
        hasEma = true;
        measuredFps = (emaDeltaSec > 1e-5f) ? ((1.0f / emaDeltaSec) * fgMult) : 0.0f;

        const float clampedDt = (std::min)(dt, 0.1f);
        if (measuredFps < targetFps * kDropThresholdFactor && currentScale > minScale + 1e-4f)
        {
            dropTimerSec += clampedDt;
            climbTimerSec = (std::max)(0.0f, climbTimerSec - clampedDt * 2.0f);
            state = static_cast<int>(GovernorState::Dropping);
            holdProgress = std::clamp(dropTimerSec / dropHold, 0.0f, 1.0f);
            if (dropTimerSec >= dropHold)
            {
                currentScale = std::clamp(std::round((currentScale - step) * 100.0f) * 0.01f, minScale, maxScale);
                dropTimerSec = holdProgress = 0.0f;
            }
        }
        else if (measuredFps > targetFps * kClimbThresholdFactor && currentScale < maxScale - 1e-4f)
        {
            climbTimerSec += clampedDt;
            dropTimerSec = (std::max)(0.0f, dropTimerSec - clampedDt * 2.0f);
            state = static_cast<int>(GovernorState::Climbing);
            holdProgress = std::clamp(climbTimerSec / climbHold, 0.0f, 1.0f);
            if (climbTimerSec >= climbHold)
            {
                currentScale = std::clamp(std::round((currentScale + step) * 100.0f) * 0.01f, minScale, maxScale);
                climbTimerSec = holdProgress = 0.0f;
            }
        }
        else
        {
            dropTimerSec = (std::max)(0.0f, dropTimerSec - clampedDt * 2.0f);
            climbTimerSec = (std::max)(0.0f, climbTimerSec - clampedDt * 2.0f);
            state = static_cast<int>(GovernorState::Stable);
            holdProgress = std::clamp((std::max)(dropTimerSec / dropHold, climbTimerSec / climbHold), 0.0f, 1.0f);
        }
        return currentScale;
    }
};

inline RuntimeState& Instance() noexcept { return RuntimeState::Instance(); }
inline Snapshot GetSnapshot() noexcept { return RuntimeState::Instance().GetSnapshot(); }
inline void Reset(float baseScale = 1.0f) noexcept { RuntimeState::Instance().Reset(baseScale); }

template <class ConfigLike>
inline float Tick(const ConfigLike& cfg, double deltaSec, float baseWorkingScale,
                  float activeFgMultiplier = 1.0f) noexcept
{
    return RuntimeState::Instance().Tick(cfg, deltaSec, baseWorkingScale, activeFgMultiplier);
}

template <class StateLike> inline void PublishTelemetry(StateLike& state, const Snapshot& snap) noexcept
{
    state.dlssNrGovernorCurrentScale.store(snap.currentScale, std::memory_order_relaxed);
    state.dlssNrGovernorMeasuredFps.store(snap.measuredFps, std::memory_order_relaxed);
    state.dlssNrGovernorHoldProgress.store(snap.holdProgress, std::memory_order_relaxed);
    state.dlssNrGovernorState.store(snap.state, std::memory_order_relaxed);
}

} // namespace DlssNr::DynamicGovernor
