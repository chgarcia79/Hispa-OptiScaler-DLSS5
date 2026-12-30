#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace xefg
{
// Dynamic MFG multiplier controller with V-Sync refresh-rate step-down trial and exponential backoff (up to 10 min).
// Under V-Sync, driver/DXGI present waits throttle the game's base frame rate to refreshHz / (count + 1), hiding the
// true GPU headroom so `(baseFps * count) >= target` can never be met after a single dip to 3X+. When held at the
// display refresh rate (and not by OptiScaler's own FPS limiter, whose sleep is fully known), a step down (never to 1X)
// is probed after 15 s on a 60 s trial; an early or swinging failure backs off up to kMaxDownBackoffMs (10 minutes).
class DynamicCountPolicy
{
  public:
    static constexpr uint64_t kMinStepGapMs = 1000;
    static constexpr uint64_t kMinBackoffMs = 3000;
    static constexpr uint64_t kMaxDownBackoffMs = 600000; // 10 minutes
    static constexpr uint64_t kCapProbeMs = 15000;        // 15 s before V-Sync refresh-rate step-down probe
    static constexpr uint64_t kPostUpBlockMs = 20000;     // 20 s hold after a needed step up
    static constexpr uint64_t kDownHoldsMs = 10000;       // up within 10 s of down = failed step down
    static constexpr uint64_t kTrialStandsMs = 60000;     // V-Sync probe counts as held only after 60 s
    static constexpr uint64_t kCheckMs = 1500;
    static constexpr float kLighterRatio = 1.08f;

    struct Sample
    {
        uint64_t nowMs = 0;
        float baseFrameMs = 0.0f;
        float targetFps = 0.0f;
        float refreshFps = 0.0f;
        float limitFps = 0.0f;
        int currentCount = 1; // interpolated frames (1 = 2X .. 5 = 6X)
        int maxCount = 1;
    };

    int Update(const Sample& s)
    {
        const int maxC = std::clamp(s.maxCount, 1, kMaxCount);
        const int cur = std::clamp(s.currentCount, 1, maxC);
        if (cur > s.maxCount) { _lastChangeMs = s.nowMs; _checkActive = false; return maxC; }
        if (s.baseFrameMs <= 0.1f || s.targetFps <= 1.0f) return cur;
        if (_lastChangeMs == 0) { _lastChangeMs = s.nowMs; return cur; }

        for (int from = 2; from <= kMaxCount; ++from)
        {
            auto& st = _steps[from];
            if (st.trialSinceMs > 0 && s.nowMs >= st.trialSinceMs + kTrialStandsMs)
            {
                st.trialSinceMs = 0;
                ClearIfRelevant(from, st.trialBeforeFps);
            }
        }

        const float baseFps = 1000.0f / s.baseFrameMs;
        const float curOutFps = baseFps * static_cast<float>(cur + 1);
        const uint64_t sinceChange = s.nowMs >= _lastChangeMs ? (s.nowMs - _lastChangeMs) : 0;

        if (_checkActive)
        {
            if (++_checkFrames <= 3) return cur;
            if (curOutFps < s.targetFps * 0.90f && _checkWasDown && cur < maxC)
            {
                NoteFailedDown(cur + 1, s.nowMs, curOutFps < s.targetFps * 0.85f, _checkBeforeFps);
                _checkActive = false;
                _lastChangeMs = s.nowMs;
                return cur + 1;
            }
            if (sinceChange >= kCheckMs)
            {
                if (_checkWasDown && _steps[cur + 1].trialSinceMs == 0)
                    ClearIfRelevant(cur + 1, _checkBeforeFps);
                else if (!_checkWasDown && curOutFps > _checkBeforeFps * 1.03f)
                    _steps[cur].blockedUntilMs = (std::max)(_steps[cur].blockedUntilMs, s.nowMs + kPostUpBlockMs);
                _checkActive = false;
            }
            return cur;
        }

        if (sinceChange < kMinStepGapMs) return cur;

        if (curOutFps < s.targetFps * 0.95f && cur < maxC)
        {
            if (_lastDownMs > 0 && s.nowMs < _lastDownMs + kDownHoldsMs && _lastDownFrom == cur + 1)
                NoteFailedDown(cur + 1, s.nowMs, false, _lastDownBeforeFps);
            else if (_steps[cur + 1].trialSinceMs > 0)
                NoteFailedDown(cur + 1, s.nowMs, false, _steps[cur + 1].trialBeforeFps);
            return Commit(cur + 1, s.nowMs, false, curOutFps);
        }

        if (cur <= 1) return cur; // Never step down to 1X (0 interpolated frames)

        auto& down = _steps[cur];
        const bool blocked = s.nowMs < down.blockedUntilMs || sinceChange < down.backoffMs ||
                             (down.failFps > 0.0f && curOutFps <= down.failFps * kLighterRatio);
        if (blocked) { _tryHoldSinceMs = 0; return cur; }

        const auto atCap = [&](float cap) { return cap > 1.0f && curOutFps >= cap * 0.96f && curOutFps <= cap * 1.05f; };
        const bool headroomDown = (baseFps * static_cast<float>(cur)) >= s.targetFps * 1.05f;
        const bool vsyncProbe = !headroomDown && atCap(s.refreshFps) && !atCap(s.limitFps) && sinceChange >= kCapProbeMs;

        if (!headroomDown && !vsyncProbe) { _tryHoldSinceMs = 0; return cur; }
        if (_tryHoldSinceMs == 0) _tryHoldSinceMs = s.nowMs;
        if (vsyncProbe && (s.nowMs - _tryHoldSinceMs) < (std::min)(down.backoffMs, kMinBackoffMs)) return cur;

        if (vsyncProbe) { down.trialSinceMs = s.nowMs; down.trialBeforeFps = curOutFps; }
        _lastDownMs = s.nowMs;
        _lastDownFrom = cur;
        _lastDownBeforeFps = curOutFps;
        return Commit(cur - 1, s.nowMs, true, curOutFps);
    }

    void Reset() { _steps = {}; _lastChangeMs = _lastDownMs = _tryHoldSinceMs = 0; _checkActive = false; }

  private:
    static constexpr int kMaxCount = 5;
    struct StepState { uint64_t backoffMs = kMinBackoffMs, blockedUntilMs = 0, trialSinceMs = 0; float failFps = 0.0f, trialBeforeFps = 0.0f; };

    void ClearIfRelevant(int from, float beforeFps)
    {
        auto& st = _steps[from];
        if (st.failFps <= 0.0f || beforeFps <= st.failFps * kLighterRatio) st = {};
    }

    void NoteFailedDown(int from, uint64_t nowMs, bool farShort, float fromFps)
    {
        auto& st = _steps[std::clamp(from, 0, kMaxCount)];
        st.backoffMs = (std::min)(st.backoffMs * (farShort ? 4ULL : 2ULL), kMaxDownBackoffMs);
        st.blockedUntilMs = nowMs + st.backoffMs;
        st.failFps = fromFps;
        st.trialSinceMs = 0;
        _lastDownMs = 0;
    }

    int Commit(int next, uint64_t nowMs, bool isDown, float beforeFps)
    {
        _lastChangeMs = nowMs; _tryHoldSinceMs = 0; _checkActive = true; _checkFrames = 0;
        _checkWasDown = isDown; _checkBeforeFps = beforeFps; return next;
    }

    std::array<StepState, kMaxCount + 1> _steps {};
    uint64_t _lastChangeMs = 0, _lastDownMs = 0, _tryHoldSinceMs = 0;
    int _lastDownFrom = 0, _checkFrames = 0;
    float _lastDownBeforeFps = 0.0f, _checkBeforeFps = 0.0f;
    bool _checkActive = false, _checkWasDown = false;
};
} // namespace xefg
