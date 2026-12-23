#pragma once

#include <Config.h>
#include <State.h>
#include <atomic>
#include <mutex>
#include <unordered_map>

// DLSS only accepts render sizes inside the range its quality mode was created for. When active
// render dimensions exceed or fall outside created bounds (16:9 cutscene -> 21:9/32:9 UltraWide,
// DRS expansion, or 640x360 -> 840x472), recreate DLSS instead of falling back to FSR 2.2.1.
struct DlssCreatedSize
{
    unsigned int width = 0;
    unsigned int height = 0;

    bool ExceedsCreated(unsigned int renderWidth, unsigned int renderHeight) const
    {
        return width != 0 && height != 0 && (renderWidth > width || renderHeight > height);
    }

    // Rejection at the exact created size is not a dimension mismatch, so recreating cannot help.
    bool RejectedBySize(bool evalFailed, unsigned int renderWidth, unsigned int renderHeight) const
    {
        return evalFailed && width != 0 && height != 0 && renderWidth != 0 && renderHeight != 0 &&
               (renderWidth != width || renderHeight != height);
    }
};

// Bounds recreation so a size that keeps moving out of range cannot rebuild DLSS forever.
class SizeRecreateBudget
{
  public:
    static constexpr int MaxRecreates = 4;
    static constexpr int FramesToRefill = 600;

    bool TryUse()
    {
        _goodFrames = 0;
        if (_remaining == 0)
            return false;
        --_remaining;
        return true;
    }

    void OnSuccess()
    {
        if (_remaining != MaxRecreates && ++_goodFrames >= FramesToRefill)
        {
            _remaining = MaxRecreates;
            _goodFrames = 0;
        }
    }

  private:
    int _remaining = MaxRecreates;
    int _goodFrames = 0;
};

namespace DlssSizeRecovery
{
struct HandleState
{
    DlssCreatedSize created {};
    SizeRecreateBudget budget {};
    bool recreatePending = false;
};

struct Store
{
    std::mutex mutex;
    std::unordered_map<unsigned int, HandleState> entries;
};

inline Store& GetStore() { static Store store; return store; }

inline void RecordCreated(unsigned int handleId, unsigned int width, unsigned int height)
{
    if (width == 0 || height == 0)
        return;
    auto& s = GetStore();
    std::lock_guard<std::mutex> lock(s.mutex);
    auto& e = s.entries[handleId];
    e.created = { width, height };
    e.recreatePending = false;
}

inline void OnEvaluateSuccess(unsigned int handleId)
{
    auto& s = GetStore();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (auto it = s.entries.find(handleId); it != s.entries.end())
    {
        it->second.recreatePending = false;
        it->second.budget.OnSuccess();
    }
}

inline bool TryRequestRecreate(unsigned int handleId, unsigned int renderWidth, unsigned int renderHeight)
{
    if (!Config::Instance()->DlssAutoSizeRecovery.value_or_default())
        return false;
    auto& s = GetStore();
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.entries.find(handleId);
    if (it == s.entries.end() || !it->second.created.RejectedBySize(true, renderWidth, renderHeight) ||
        !it->second.budget.TryUse())
        return false;
    it->second.recreatePending = true;
    State::Instance().dlssSizeRecoveryCount.fetch_add(1, std::memory_order_relaxed);
    return true;
}

inline bool ConsumeRecreatePending(unsigned int handleId)
{
    auto& s = GetStore();
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.entries.find(handleId);
    if (it == s.entries.end() || !it->second.recreatePending)
        return false;
    it->second.recreatePending = false;
    return true;
}

inline void Forget(unsigned int handleId) { auto& s = GetStore(); std::lock_guard<std::mutex> l(s.mutex); s.entries.erase(handleId); }
} // namespace DlssSizeRecovery
