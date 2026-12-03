#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace OptiDeJitter
{
constexpr size_t kMinWindow = 5;
constexpr size_t kMaxWindow = 15;
constexpr uint64_t kOutlierThresholdNs = 250'000'000ULL; // 250 ms (shader hitch / loading screen)

class MedianIntervalFilter
{
    std::array<uint64_t, kMaxWindow> _ring {};
    size_t _count = 0;
    size_t _cursor = 0;

  public:
    void Reset()
    {
        _count = 0;
        _cursor = 0;
    }

    // Computes a median-smoothed target frame interval in nanoseconds without adding extra frame latency.
    uint64_t NextTargetNs(uint64_t capIntervalNs, uint64_t measuredWorkNs, size_t windowSize)
    {
        if (capIntervalNs == 0)
            return 0;

        const size_t w = std::clamp(windowSize, kMinWindow, kMaxWindow);

        // Discard severe loading/compilation hitches so they never inflate subsequent intervals.
        if (measuredWorkNs > kOutlierThresholdNs)
        {
            Reset();
            return capIntervalNs;
        }

        _ring[_cursor] = measuredWorkNs;
        _cursor = (_cursor + 1) % w;
        if (_count < w)
            ++_count;
        else if (_count > w)
            _count = w;

        std::array<uint64_t, kMaxWindow> sorted {};
        for (size_t i = 0; i < _count; ++i)
            sorted[i] = _ring[i];

        const size_t mid = _count / 2;
        std::nth_element(sorted.begin(), sorted.begin() + mid, sorted.begin() + _count);
        const uint64_t medianWorkNs = sorted[mid];

        // Keep the cap as floor; when natural work jitters slightly above cap, pace smoothly at the median.
        const uint64_t maxSmoothNs = capIntervalNs + (capIntervalNs / 4); // max +25% smoothing ceiling
        const uint64_t smoothed = std::clamp(medianWorkNs, capIntervalNs, maxSmoothNs);
        return smoothed;
    }
};
} // namespace OptiDeJitter
