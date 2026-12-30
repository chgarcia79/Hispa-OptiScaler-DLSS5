#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

// Post-SR / Finished-Picture swapchain resize, queue-ordering, submit-age and scaled-extent policies.
// 1. ResizeWait: ResizeBuffers waits only for NR's own submitted composition work (done > ready), never for the game
//    to reset producer command lists that only write NR-owned scratch surfaces (issue #73).
// 2. ComposeInputReady: When producer and consumer share the same D3D12 queue, submission order guarantees writes run
//    before NR reads even while the game keeps its command list open across frames.
// 3. FinishedStale: Capture age counts from ExecuteCommandLists submission, not recording, with +1 present slack when
//    a frame-generation library (e.g. XeFG) presents from its own worker thread while generating 0 frames.
// 4. FinishedSize: Allows Post-SR NR when the game renders below swapchain size with matching aspect ratio.
namespace DlssNr
{
namespace ResizeWait
{
enum class Action
{
    None,          // nothing composed, or NR's composition has finished
    WaitForFence,  // NR composition submitted and still running on GPU
    DeviceRemoved, // fence reports UINT64_MAX; device removal is not completion
};

inline bool Composed(uint64_t ready, uint64_t done) noexcept { return done > ready; }

inline Action For(uint64_t ready, uint64_t done, uint64_t completed) noexcept
{
    if (!Composed(ready, done))
        return Action::None;
    if (completed == UINT64_MAX)
        return Action::DeviceRemoved;
    return completed >= done ? Action::None : Action::WaitForFence;
}
} // namespace ResizeWait

inline bool ComposeInputReady(bool finished, bool orderedOnQueue, bool compositionDone) noexcept
{
    return finished || (orderedOnQueue && compositionDone);
}

inline uint64_t FinishedPresentWindow(uint32_t presentsPerGameFrame) noexcept
{
    return presentsPerGameFrame <= 1u ? 1ull : (2ull * presentsPerGameFrame - 1ull);
}

inline bool FinishedStale(uint64_t epoch, uint64_t submitEpoch, uint32_t presentsPerGameFrame,
                          bool latePresenter = false) noexcept
{
    const uint64_t slack = (latePresenter && presentsPerGameFrame <= 1u) ? 1ull : 0ull;
    return epoch < submitEpoch || (epoch - submitEpoch) > (FinishedPresentWindow(presentsPerGameFrame) + slack);
}

namespace FinishedSize
{
struct Extent
{
    uint32_t width = 0;
    uint32_t height = 0;
};

enum class Match
{
    Different,
    Same,
    Scaled
};

inline Match Classify(Extent output, Extent picture) noexcept
{
    if (output.width == 0 || output.height == 0 || picture.width == 0 || picture.height == 0)
        return Match::Different;
    if (output.width == picture.width && output.height == picture.height)
        return Match::Same;

    const int64_t lhs = static_cast<int64_t>(output.width) * static_cast<int64_t>(picture.height);
    const int64_t rhs = static_cast<int64_t>(picture.width) * static_cast<int64_t>(output.height);
    const int64_t diff = lhs >= rhs ? (lhs - rhs) : (rhs - lhs);
    const int64_t tol = static_cast<int64_t>((std::max)(output.height, picture.height)) * 2LL;
    return diff <= tol ? Match::Scaled : Match::Different;
}

class MismatchStreak
{
  public:
    static constexpr unsigned kPresents = 8;

    bool Mismatch() noexcept
    {
        _count = (std::min)(_count + 1u, kPresents);
        return _count == kPresents;
    }

    void Same() noexcept { _count = 0; }

  private:
    unsigned _count = 0;
};

inline bool Usable(Match match, bool lasting, bool mainWindow, bool savedEdit) noexcept
{
    return match == Match::Same || (match == Match::Scaled && lasting && mainWindow && !savedEdit);
}
} // namespace FinishedSize
} // namespace DlssNr
