#include "pch.h"
#include "ll_util.h"

#include <Config.h>
#include <Logger.h>
#include <State.h>

void tonvss(NvAPI_ShortString nvss, std::string str)
{
    str.resize(NVAPI_SHORT_STRING_MAX - 1);
    strcpy(nvss, str.c_str());
}

namespace LowLatencyUtil
{
bool XellPreInputSleepTracker::OnSleep(uint64_t id)
{
    _sleepId.store(id, std::memory_order_relaxed);
    _preInputActive.store(false, std::memory_order_relaxed);
    State::Instance().xellNrFgPreInputSleepActive.store(false, std::memory_order_relaxed);

    if (_sleptId.load(std::memory_order_relaxed) != id)
        return true;

    _sleptId.store(0, std::memory_order_relaxed);
    return false;
}

void XellPreInputSleepTracker::OnSimulationEnd(uint64_t id) { _simEndId.store(id, std::memory_order_relaxed); }

void XellPreInputSleepTracker::OnPresentStart(uint64_t id, uint32_t threadId)
{
    _presentId.store(id, std::memory_order_relaxed);
    _presentThread.store(threadId, std::memory_order_relaxed);
}

bool XellPreInputSleepTracker::OnInputSample(uint64_t id, uint32_t threadId)
{
    NoteCount(id);
    _inputId.store(id, std::memory_order_relaxed);
    _inputThread.store(threadId, std::memory_order_relaxed);

    if (!Needed(id) || id <= _simId.load(std::memory_order_relaxed) ||
        threadId != _simThread.load(std::memory_order_relaxed) ||
        _ordered.load(std::memory_order_relaxed) < kOrderedFrames ||
        _sleptId.load(std::memory_order_relaxed) == id)
    {
        return false;
    }

    if (!LastFrameLeft(threadId))
        return false;

    _sleptId.store(id, std::memory_order_relaxed);
    _preInputActive.store(true, std::memory_order_relaxed);
    return true;
}

bool XellPreInputSleepTracker::OnSimulationStart(uint64_t id, uint32_t threadId)
{
    NoteCount(id);
    const bool ordered = (_inputId.load(std::memory_order_relaxed) == id) &&
                         (_inputThread.load(std::memory_order_relaxed) == threadId);
    const uint32_t frames = _ordered.load(std::memory_order_relaxed);
    _ordered.store(!ordered ? 0u : (frames < kOrderedFrames ? frames + 1u : frames), std::memory_order_relaxed);
    _simId.store(id, std::memory_order_relaxed);
    _simThread.store(threadId, std::memory_order_relaxed);

    if (!Needed(id) || _sleptId.load(std::memory_order_relaxed) == id)
        return false;

    _sleptId.store(id, std::memory_order_relaxed);
    return true;
}

uint64_t XellPreInputSleepTracker::SimulationId() const { return _simId.load(std::memory_order_relaxed); }

bool XellPreInputSleepTracker::IsPreInputSleepActive() const { return _preInputActive.load(std::memory_order_relaxed); }

void XellPreInputSleepTracker::Reset()
{
    _sleepId.store(0, std::memory_order_relaxed);
    _simId.store(0, std::memory_order_relaxed);
    _simEndId.store(0, std::memory_order_relaxed);
    _inputId.store(0, std::memory_order_relaxed);
    _presentId.store(0, std::memory_order_relaxed);
    _sleptId.store(0, std::memory_order_relaxed);
    _simThread.store(0, std::memory_order_relaxed);
    _inputThread.store(0, std::memory_order_relaxed);
    _presentThread.store(0, std::memory_order_relaxed);
    _ordered.store(0, std::memory_order_relaxed);
    _preInputActive.store(false, std::memory_order_relaxed);
    State::Instance().xellNrFgPreInputSleepActive.store(false, std::memory_order_relaxed);
}

void XellPreInputSleepTracker::NoteCount(uint64_t id)
{
    const uint64_t lastSleep = _sleepId.load(std::memory_order_relaxed);
    if (id + kOtherCount < lastSleep)
        _sleepId.store(0, std::memory_order_relaxed);
}

bool XellPreInputSleepTracker::Needed(uint64_t id) const
{
    return _sleepId.load(std::memory_order_relaxed) + kFramesWithoutSleep < id;
}

bool XellPreInputSleepTracker::LastFrameLeft(uint32_t threadId) const
{
    const uint64_t simId = _simId.load(std::memory_order_relaxed);
    const uint64_t simEndId = _simEndId.load(std::memory_order_relaxed);
    const bool sendsEnds = simEndId != 0 && (simEndId + kFramesWithoutSleep >= simId);
    if (sendsEnds && simEndId < simId)
        return false;
    return _presentThread.load(std::memory_order_relaxed) != threadId ||
           _presentId.load(std::memory_order_relaxed) >= simId;
}

XellPreInputSleepTracker& GlobalXellPreInputTracker()
{
    static XellPreInputSleepTracker tracker;
    return tracker;
}

bool IsNrAndFgActive()
{
    auto* cfg = Config::Instance();
    const auto& st = State::Instance();
    const bool nrActive =
        (cfg != nullptr && cfg->DlssNrEnabled.value_or_default()) ||
        st.dlssNrActiveOutputWidth.load(std::memory_order_relaxed) > 0;
    const bool fgActive =
        st.activeFgOutput != FGOutput::NoFG && (cfg != nullptr && cfg->FGEnabled.value_or_default());
    return nrActive && fgActive;
}

bool ShouldKeepAutoLowLatencyActive()
{
    auto* cfg = Config::Instance();
    const bool autoMode = (cfg != nullptr && cfg->LowLatencyOutput.value_or_default() == LowLatencyMode::Auto);
    return autoMode && (IsNrAndFgActive() || GlobalXellPreInputTracker().IsPreInputSleepActive());
}

bool EvaluateNrFgPreInputSleep(uint64_t frameId, uint32_t threadId)
{
    auto& st = State::Instance();
    auto* cfg = Config::Instance();
    const bool nrFgActive = IsNrAndFgActive();
    const bool xellInUse = (st.activeFgOutput == FGOutput::XeFG) ||
                           (cfg != nullptr && cfg->LowLatencyOutput.value_or_default() == LowLatencyMode::XeLL) ||
                           ShouldKeepAutoLowLatencyActive();

    if (!nrFgActive || !xellInUse)
    {
        st.xellNrFgPreInputSleepActive.store(false, std::memory_order_relaxed);
        return false;
    }

    auto& tracker = GlobalXellPreInputTracker();
    tracker.OnPresentStart(frameId > 0 ? frameId - 1 : 0, threadId);

    const bool sleepAtInput = tracker.OnInputSample(frameId, threadId);
    const bool sleepAtSim = !sleepAtInput && tracker.OnSimulationStart(frameId, threadId);
    const bool shouldSleep = sleepAtInput || sleepAtSim;

    if (shouldSleep)
    {
        st.xellNrFgPreInputSleepActive.store(true, std::memory_order_relaxed);

        static std::atomic<bool> s_loggedOnce { false };
        if (!s_loggedOnce.exchange(true, std::memory_order_relaxed))
        {
            LOG_INFO("XeLL NR+FG pre-input sleep active: game marks frames without calling Sleep; keeping Auto low "
                     "latency active");
        }
    }

    return shouldSleep;
}

void NotifyGameSleep(uint64_t frameId) { GlobalXellPreInputTracker().OnSleep(frameId); }

void ResetNrFgPreInputSleep() { GlobalXellPreInputTracker().Reset(); }
} // namespace LowLatencyUtil
