#pragma once

#include "reflex2/types.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace reflex2
{

// Lock-free single-producer / multi-snapshot ring buffer of timestamped raw mouse deltas.
class MouseDeltaRing
{
  public:
    static constexpr size_t kCapacity = 2048;

    void clear()
    {
        writeSeq_.store(0, std::memory_order_release);
        totalX_.store(0, std::memory_order_release);
        totalY_.store(0, std::memory_order_release);
        travelX_.store(0, std::memory_order_release);
        travelY_.store(0, std::memory_order_release);
        consumedSeqClear();
        for (auto& slot : slots_)
        {
            slot.seq.store(0, std::memory_order_relaxed);
            slot.dx.store(0, std::memory_order_relaxed);
            slot.dy.store(0, std::memory_order_relaxed);
            slot.timestampUs.store(0, std::memory_order_relaxed);
            slot.totalX.store(0, std::memory_order_relaxed);
            slot.totalY.store(0, std::memory_order_relaxed);
            slot.travelX.store(0, std::memory_order_relaxed);
            slot.travelY.store(0, std::memory_order_relaxed);
        }
    }

    uint64_t push(int32_t dx, int32_t dy, uint64_t timestampUs)
    {
        if (dx == 0 && dy == 0)
            return writeSeq_.load(std::memory_order_acquire);

        const int64_t newTotalX = totalX_.fetch_add(dx, std::memory_order_relaxed) + dx;
        const int64_t newTotalY = totalY_.fetch_add(dy, std::memory_order_relaxed) + dy;
        const uint64_t absDx = static_cast<uint64_t>(dx < 0 ? -static_cast<int64_t>(dx) : static_cast<int64_t>(dx));
        const uint64_t absDy = static_cast<uint64_t>(dy < 0 ? -static_cast<int64_t>(dy) : static_cast<int64_t>(dy));
        const uint64_t newTravelX = travelX_.fetch_add(absDx, std::memory_order_relaxed) + absDx;
        const uint64_t newTravelY = travelY_.fetch_add(absDy, std::memory_order_relaxed) + absDy;
        const uint64_t seq = writeSeq_.load(std::memory_order_relaxed) + 1;
        Slot& slot = slots_[seq % kCapacity];
        slot.seq.store(0, std::memory_order_relaxed); // mark slot in-flight before payload stores
        std::atomic_thread_fence(std::memory_order_release);
        slot.dx.store(dx, std::memory_order_relaxed);
        slot.dy.store(dy, std::memory_order_relaxed);
        slot.timestampUs.store(timestampUs, std::memory_order_relaxed);
        slot.totalX.store(newTotalX, std::memory_order_relaxed);
        slot.totalY.store(newTotalY, std::memory_order_relaxed);
        slot.travelX.store(newTravelX, std::memory_order_relaxed);
        slot.travelY.store(newTravelY, std::memory_order_relaxed);
        slot.seq.store(seq, std::memory_order_release);
        writeSeq_.store(seq, std::memory_order_release);
        return seq;
    }

    uint64_t currentSeq() const { return writeSeq_.load(std::memory_order_acquire); }

    void currentTotals(int64_t& outX, int64_t& outY) const
    {
        uint64_t tx = 0;
        uint64_t ty = 0;
        currentTotalsAndTravel(outX, outY, tx, ty);
    }

    void markConsumed(uint64_t seq, int64_t leadTotalX = 0, int64_t leadTotalY = 0)
    {
        std::scoped_lock lock(consumedWriteMutex_);
        if (seq == 0)
        {
            beginConsumedWrite();
            consumed_.leadX.store(leadTotalX, std::memory_order_relaxed);
            consumed_.leadY.store(leadTotalY, std::memory_order_relaxed);
            endConsumedWrite();
            return;
        }

        const uint64_t prev = consumed_.seq.load(std::memory_order_relaxed);
        if (seq < prev)
            return;

        if (seq == prev)
        {
            beginConsumedWrite();
            consumed_.leadX.store(leadTotalX, std::memory_order_relaxed);
            consumed_.leadY.store(leadTotalY, std::memory_order_relaxed);
            endConsumedWrite();
            return;
        }

        MouseSample sample {};
        const bool haveSample = tryReadSlot(seq, sample);

        beginConsumedWrite();
        consumed_.seq.store(seq, std::memory_order_relaxed);
        consumed_.leadX.store(leadTotalX, std::memory_order_relaxed);
        consumed_.leadY.store(leadTotalY, std::memory_order_relaxed);
        if (haveSample)
        {
            consumed_.fallbackSeq.store(seq, std::memory_order_relaxed);
            consumed_.totalX.store(sample.totalX, std::memory_order_relaxed);
            consumed_.totalY.store(sample.totalY, std::memory_order_relaxed);
            consumed_.travelX.store(sample.travelX, std::memory_order_relaxed);
            consumed_.travelY.store(sample.travelY, std::memory_order_relaxed);
        }
        endConsumedWrite();
    }

    void consumedLead(int64_t& outLeadX, int64_t& outLeadY) const
    {
        const ConsumedSnapshot cs = readConsumedState();
        outLeadX = cs.leadX;
        outLeadY = cs.leadY;
    }

    void consumedTravelAndLeadSnapshot(uint64_t& outSeq, int64_t& outTotalX, int64_t& outTotalY, uint64_t& outTravelX,
                                       uint64_t& outTravelY, int64_t& outLeadX, int64_t& outLeadY) const
    {
        const ConsumedSnapshot cs = readConsumedState();
        outLeadX = cs.leadX;
        outLeadY = cs.leadY;
        if (cs.seq == 0)
        {
            outSeq = 0;
            outTotalX = 0;
            outTotalY = 0;
            outTravelX = 0;
            outTravelY = 0;
            return;
        }

        MouseSample sample {};
        if (tryReadSlot(cs.seq, sample))
        {
            outSeq = cs.seq;
            outTotalX = sample.totalX;
            outTotalY = sample.totalY;
            outTravelX = sample.travelX;
            outTravelY = sample.travelY;
            return;
        }

        outSeq = cs.fallbackSeq;
        outTotalX = cs.totalX;
        outTotalY = cs.totalY;
        outTravelX = cs.travelX;
        outTravelY = cs.travelY;
    }

    void consumedTravelSnapshot(uint64_t& outSeq, int64_t& outX, int64_t& outY, uint64_t& outTravelX,
                                uint64_t& outTravelY) const
    {
        int64_t leadX = 0;
        int64_t leadY = 0;
        consumedTravelAndLeadSnapshot(outSeq, outX, outY, outTravelX, outTravelY, leadX, leadY);
    }

    void currentTotalsAndTravel(int64_t& outX, int64_t& outY, uint64_t& outTravelX, uint64_t& outTravelY) const
    {
        MouseSample sample {};
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const uint64_t latestSeq = writeSeq_.load(std::memory_order_acquire);
            if (latestSeq == 0)
            {
                outX = 0;
                outY = 0;
                outTravelX = 0;
                outTravelY = 0;
                return;
            }
            if (tryReadSlot(latestSeq, sample))
            {
                outX = sample.totalX;
                outY = sample.totalY;
                outTravelX = sample.travelX;
                outTravelY = sample.travelY;
                return;
            }
        }

        outX = totalX_.load(std::memory_order_acquire);
        outY = totalY_.load(std::memory_order_acquire);
        outTravelX = travelX_.load(std::memory_order_acquire);
        outTravelY = travelY_.load(std::memory_order_acquire);
    }

    // Copies up to maxCount newest-first samples for Draw Ahead velocity/braking estimation.
    size_t latestSamples(MouseSample* outBuf, size_t maxCount) const
    {
        if (!outBuf || maxCount == 0u)
            return 0u;
        const uint64_t latestSeq = writeSeq_.load(std::memory_order_acquire);
        if (latestSeq == 0u)
            return 0u;
        const uint64_t avail = latestSeq < kCapacity ? latestSeq : kCapacity;
        const uint64_t firstSeq = latestSeq - avail + 1u;
        size_t written = 0u;
        for (uint64_t seq = latestSeq; seq >= firstSeq && written < maxCount; --seq)
        {
            MouseSample sample {};
            if (!tryReadSlot(seq, sample))
                continue;
            outBuf[written++] = sample;
            if (seq == firstSeq)
                break;
        }
        return written;
    }

    void consumedSnapshot(uint64_t& outSeq, int64_t& outX, int64_t& outY) const
    {
        uint64_t tx = 0;
        uint64_t ty = 0;
        consumedTravelSnapshot(outSeq, outX, outY, tx, ty);
    }

    // Returns cumulative mouse totals at or before targetUs, never rewinding before minSeq.
    // When minSeq == 0 and all retained samples are newer than targetUs, reconstructs the total
    // immediately before the oldest sample.
    bool totalsAndTravelAt(uint64_t targetUs, uint64_t minSeq, int64_t& outX, int64_t& outY, uint64_t& outTravelX,
                           uint64_t& outTravelY) const
    {
        outX = 0;
        outY = 0;
        outTravelX = 0;
        outTravelY = 0;
        const uint64_t latestSeq = writeSeq_.load(std::memory_order_acquire);
        if (latestSeq == 0)
            return true;

        const uint64_t count = latestSeq < kCapacity ? latestSeq : kCapacity;
        const uint64_t firstSeq = latestSeq - count + 1;
        const uint64_t stopSeq = (minSeq > firstSeq) ? minSeq : firstSeq;
        if (stopSeq > latestSeq)
        {
            if (minSeq > 0)
            {
                readConsumedFallback(outX, outY, outTravelX, outTravelY);
                return true;
            }
            return false;
        }

        bool haveOldest = false;
        MouseSample oldest {};

        for (uint64_t seq = latestSeq; seq >= stopSeq; --seq)
        {
            MouseSample sample {};
            if (!tryReadSlot(seq, sample))
                continue;

            oldest = sample;
            haveOldest = true;
            if (sample.timestampUs <= targetUs)
            {
                outX = sample.totalX;
                outY = sample.totalY;
                outTravelX = sample.travelX;
                outTravelY = sample.travelY;
                return true;
            }
            if (seq == stopSeq)
                break;
        }

        if (minSeq > 0 && haveOldest)
        {
            outX = oldest.totalX;
            outY = oldest.totalY;
            outTravelX = oldest.travelX;
            outTravelY = oldest.travelY;
            return true;
        }
        if (haveOldest)
        {
            const uint64_t absDx = static_cast<uint64_t>(oldest.dx < 0 ? -static_cast<int64_t>(oldest.dx)
                                                                       : static_cast<int64_t>(oldest.dx));
            const uint64_t absDy = static_cast<uint64_t>(oldest.dy < 0 ? -static_cast<int64_t>(oldest.dy)
                                                                       : static_cast<int64_t>(oldest.dy));
            outX = oldest.totalX - oldest.dx;
            outY = oldest.totalY - oldest.dy;
            outTravelX = (oldest.travelX >= absDx) ? (oldest.travelX - absDx) : 0u;
            outTravelY = (oldest.travelY >= absDy) ? (oldest.travelY - absDy) : 0u;
            return true;
        }
        if (minSeq > 0)
        {
            readConsumedFallback(outX, outY, outTravelX, outTravelY);
            return true;
        }
        return false;
    }

    bool totalsAt(uint64_t targetUs, uint64_t minSeq, int64_t& outX, int64_t& outY) const
    {
        uint64_t tx = 0;
        uint64_t ty = 0;
        return totalsAndTravelAt(targetUs, minSeq, outX, outY, tx, ty);
    }

    bool totalsAt(uint64_t targetUs, int64_t& outX, int64_t& outY) const { return totalsAt(targetUs, 0, outX, outY); }

    void sumSince(uint64_t sinceUs, int32_t& outDx, int32_t& outDy) const
    {
        sumRange(sinceUs, UINT64_MAX, outDx, outDy);
    }

    void sumRange(uint64_t fromUsExclusive, uint64_t toUsInclusive, int32_t& outDx, int32_t& outDy) const
    {
        outDx = 0;
        outDy = 0;
        const uint64_t latestSeq = writeSeq_.load(std::memory_order_acquire);
        if (latestSeq == 0)
            return;

        const uint64_t count = latestSeq < kCapacity ? latestSeq : kCapacity;
        const uint64_t firstSeq = latestSeq - count + 1;

        int64_t sumX = 0;
        int64_t sumY = 0;
        for (uint64_t seq = latestSeq; seq >= firstSeq; --seq)
        {
            MouseSample sample {};
            if (!tryReadSlot(seq, sample))
                continue;

            if (sample.timestampUs <= fromUsExclusive)
                break;
            if (sample.timestampUs <= toUsInclusive)
            {
                sumX += sample.dx;
                sumY += sample.dy;
            }
            if (seq == firstSeq)
                break;
        }
        outDx = static_cast<int32_t>(sumX);
        outDy = static_cast<int32_t>(sumY);
    }

    uint64_t latestTimestampUs() const
    {
        MouseSample sample {};
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const uint64_t latestSeq = writeSeq_.load(std::memory_order_acquire);
            if (latestSeq == 0)
                return 0;
            if (tryReadSlot(latestSeq, sample))
                return sample.timestampUs;
        }
        return 0;
    }

  private:
    struct Slot
    {
        std::atomic<uint64_t> seq { 0 };
        std::atomic<int32_t> dx { 0 };
        std::atomic<int32_t> dy { 0 };
        std::atomic<uint64_t> timestampUs { 0 };
        std::atomic<int64_t> totalX { 0 };
        std::atomic<int64_t> totalY { 0 };
        std::atomic<uint64_t> travelX { 0 };
        std::atomic<uint64_t> travelY { 0 };
    };

    bool tryReadSlot(uint64_t seq, MouseSample& out) const
    {
        if (seq == 0)
            return false;

        const Slot& slot = slots_[seq % kCapacity];
        if (slot.seq.load(std::memory_order_acquire) != seq)
            return false;

        MouseSample sample {};
        sample.dx = slot.dx.load(std::memory_order_relaxed);
        sample.dy = slot.dy.load(std::memory_order_relaxed);
        sample.timestampUs = slot.timestampUs.load(std::memory_order_relaxed);
        sample.totalX = slot.totalX.load(std::memory_order_relaxed);
        sample.totalY = slot.totalY.load(std::memory_order_relaxed);
        sample.travelX = slot.travelX.load(std::memory_order_relaxed);
        sample.travelY = slot.travelY.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.seq.load(std::memory_order_relaxed) != seq)
            return false;

        out = sample;
        return true;
    }

    struct ConsumedSnapshot
    {
        uint64_t seq = 0;
        uint64_t fallbackSeq = 0;
        int64_t totalX = 0;
        int64_t totalY = 0;
        uint64_t travelX = 0;
        uint64_t travelY = 0;
        int64_t leadX = 0;
        int64_t leadY = 0;
    };

    struct ConsumedState
    {
        std::atomic<uint64_t> gen { 0 }; // even = stable, odd = write in progress
        std::atomic<uint64_t> seq { 0 };
        std::atomic<uint64_t> fallbackSeq { 0 };
        std::atomic<int64_t> totalX { 0 };
        std::atomic<int64_t> totalY { 0 };
        std::atomic<uint64_t> travelX { 0 };
        std::atomic<uint64_t> travelY { 0 };
        std::atomic<int64_t> leadX { 0 };
        std::atomic<int64_t> leadY { 0 };
    };

    void beginConsumedWrite()
    {
        const uint64_t g = consumed_.gen.load(std::memory_order_relaxed);
        consumed_.gen.store(g + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
    }

    void endConsumedWrite()
    {
        const uint64_t g = consumed_.gen.load(std::memory_order_relaxed);
        consumed_.gen.store(g + 1u, std::memory_order_release);
    }

    void consumedSeqClear()
    {
        std::scoped_lock lock(consumedWriteMutex_);
        beginConsumedWrite();
        consumed_.seq.store(0, std::memory_order_relaxed);
        consumed_.fallbackSeq.store(0, std::memory_order_relaxed);
        consumed_.totalX.store(0, std::memory_order_relaxed);
        consumed_.totalY.store(0, std::memory_order_relaxed);
        consumed_.travelX.store(0, std::memory_order_relaxed);
        consumed_.travelY.store(0, std::memory_order_relaxed);
        consumed_.leadX.store(0, std::memory_order_relaxed);
        consumed_.leadY.store(0, std::memory_order_relaxed);
        endConsumedWrite();
    }

    ConsumedSnapshot readConsumedState() const
    {
        ConsumedSnapshot out {};
        for (int attempt = 0;; ++attempt)
        {
            const uint64_t g1 = consumed_.gen.load(std::memory_order_acquire);
            if ((g1 & 1u) != 0u)
            {
                if (attempt >= 32)
                    std::this_thread::yield();
                continue;
            }

            out.seq = consumed_.seq.load(std::memory_order_relaxed);
            out.fallbackSeq = consumed_.fallbackSeq.load(std::memory_order_relaxed);
            out.totalX = consumed_.totalX.load(std::memory_order_relaxed);
            out.totalY = consumed_.totalY.load(std::memory_order_relaxed);
            out.travelX = consumed_.travelX.load(std::memory_order_relaxed);
            out.travelY = consumed_.travelY.load(std::memory_order_relaxed);
            out.leadX = consumed_.leadX.load(std::memory_order_relaxed);
            out.leadY = consumed_.leadY.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (consumed_.gen.load(std::memory_order_relaxed) == g1)
                return out;

            if (attempt >= 32)
                std::this_thread::yield();
        }
    }

    void readConsumedFallback(int64_t& outX, int64_t& outY, uint64_t& outTravelX, uint64_t& outTravelY) const
    {
        const ConsumedSnapshot cs = readConsumedState();
        outX = cs.totalX;
        outY = cs.totalY;
        outTravelX = cs.travelX;
        outTravelY = cs.travelY;
    }

    std::atomic<uint64_t> writeSeq_ { 0 };
    std::atomic<int64_t> totalX_ { 0 };
    std::atomic<int64_t> totalY_ { 0 };
    std::atomic<uint64_t> travelX_ { 0 };
    std::atomic<uint64_t> travelY_ { 0 };
    mutable std::mutex consumedWriteMutex_;
    ConsumedState consumed_ {};
    std::array<Slot, kCapacity> slots_ {};
};

// Lightweight Win32 Raw Input reader (RIDEV_INPUTSINK on a message-only window).
// On non-Windows platforms, start() cleanly returns false and ring() remains usable in tests.
class RawMouseInput
{
  public:
    RawMouseInput() = default;
    ~RawMouseInput();

    RawMouseInput(const RawMouseInput&) = delete;
    RawMouseInput& operator=(const RawMouseInput&) = delete;

    bool start();
    void stop();
    bool isRunning() const { return running_.load(std::memory_order_acquire); }

    static uint64_t ticksToUs(int64_t ticks, int64_t freq)
    {
        if (ticks <= 0 || freq <= 0)
            return 0;
        const uint64_t t = static_cast<uint64_t>(ticks);
        const uint64_t hz = static_cast<uint64_t>(freq);
        const uint64_t secs = t / hz;
        const uint64_t rem = t % hz;
        return secs * 1000000ull + (rem * 1000000ull) / hz;
    }

    static uint64_t nowUs();
    MouseDeltaRing& ring() { return *ring_; }
    const MouseDeltaRing& ring() const { return *ring_; }

  private:
    std::shared_ptr<MouseDeltaRing> ring_ = std::make_shared<MouseDeltaRing>();
    std::atomic<bool> running_ { false };
    void* threadCtx_ = nullptr;
    void* threadHandle_ = nullptr;
    unsigned long threadId_ = 0;
};

} // namespace reflex2
