#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <excpt.h>
#include <mutex>
#include <thread>

// One start of OptiScaler's own Streamline at a time: loading sl.interposer, slInit, and handing over the device.
// Its mutex guards only ownership state and is never held while the start runs (slInit spawns threads and devices that
// re-enter our hooks). Nested calls on the starting thread return BusySameThread at once; other threads either return
// BusyOtherThread or wait up to kBoundedWait for the target flag. Hardware faults mark the gate dead unless continued.
class StreamlineStartGate
{
  public:
    static constexpr std::chrono::milliseconds kNoWait { 0 };
    static constexpr std::chrono::milliseconds kBoundedWait { 5000 };

    enum class Result { Acquired, BusySameThread, BusyOtherThread, Dead };
    enum class Outcome { Ready, Failed, BusySameThread, BusyOtherThread, Dead };
    enum class Api { None, D3D11, D3D12, Vulkan };

    class Entry
    {
      public:
        Entry(StreamlineStartGate* gate, Result result) : _gate(gate), _result(result) {}
        Entry(const Entry&) = delete;
        Entry& operator=(const Entry&) = delete;
        ~Entry()
        {
            if (_gate != nullptr)
                _gate->Leave();
        }
        Result result() const { return _result; }

      private:
        StreamlineStartGate* _gate;
        Result _result;
    };

    Entry Enter(std::chrono::milliseconds wait = kNoWait)
    {
        std::unique_lock lock(_mutex);
        if (IsDead())
            return Entry(nullptr, Result::Dead);
        const auto self = std::this_thread::get_id();
        if (_owner == self)
            return Entry(nullptr, Result::BusySameThread);
        if (!WaitFor(lock, wait, [this] { return IsFree(); }))
            return Entry(nullptr, Result::BusyOtherThread);
        if (IsDead())
            return Entry(nullptr, Result::Dead);
        _owner = self;
        return Entry(this, Result::Acquired);
    }

    bool WaitIdle(const std::atomic_bool& ready, std::chrono::milliseconds wait)
    {
        std::unique_lock lock(_mutex);
        return _owner == std::this_thread::get_id() ||
               WaitFor(lock, wait, [this, &ready] { return ready.load(std::memory_order_acquire) || IsFree(); });
    }

    void Publish(std::atomic_bool& ready)
    {
        {
            std::lock_guard lock(_mutex);
            ready.store(true, std::memory_order_release);
        }
        _changed.notify_all();
    }

    template <typename Start> Outcome StartOnce(std::atomic_bool& ready, std::chrono::milliseconds wait, Start&& start)
    {
        if (ready.load(std::memory_order_acquire))
            return Outcome::Ready;
        std::unique_lock lock(_mutex);
        const auto self = std::this_thread::get_id();
        const bool nested = (_owner == self);
        if (!nested)
            WaitFor(lock, wait, [this, &ready] { return ready.load(std::memory_order_acquire) || IsFree(); });
        if (ready.load(std::memory_order_acquire))
            return Outcome::Ready;
        if (IsDead())
            return Outcome::Dead;
        if (nested)
            return Outcome::BusySameThread;
        if (!IsFree())
            return Outcome::BusyOtherThread;
        _owner = self;
        lock.unlock();

        const Entry entry(this, Result::Acquired);
        if (!RunNotingFaults(start))
            return Outcome::Failed;
        Publish(ready);
        return Outcome::Ready;
    }

    template <typename Init> bool InitOnce(Api api, Init&& init)
    {
        if (_initedFor != Api::None)
            return _initedFor == api;
        if (!init())
            return false;
        _initedFor = api;
        return true;
    }

    Api InitedFor() const { return _initedFor; }
    void MarkDead() { { std::lock_guard lock(_mutex); _dead = true; } _changed.notify_all(); }
    bool IsDead() const { return _dead || _faulted; }

  private:
    bool IsFree() const { return IsDead() || _owner == std::thread::id {}; }

    template <typename Pred> bool WaitFor(std::unique_lock<std::mutex>& lock, std::chrono::milliseconds wait, Pred done)
    {
        return done() || (wait > kNoWait && _changed.wait_for(lock, wait, done));
    }

    template <typename Start> __declspec(noinline) bool RunNotingFaults(Start& start)
    {
        __try { const bool ok = start(); if (_faulted) LiftFault(); return ok; }
        __except (NoteFault(_exception_code())) { return false; }
    }

    int NoteFault(unsigned long code)
    {
        if ((code & 0xF0000000) == 0xC0000000)
        {
            { std::lock_guard lock(_mutex); _faulted = true; }
            _changed.notify_all();
        }
        return 0; // EXCEPTION_CONTINUE_SEARCH
    }

    void LiftFault() { std::lock_guard lock(_mutex); _faulted = false; }
    void Leave() { { std::lock_guard lock(_mutex); _owner = std::thread::id {}; } _changed.notify_all(); }

    std::mutex _mutex;
    std::condition_variable _changed;
    std::thread::id _owner;
    std::atomic_bool _dead { false };
    std::atomic_bool _faulted { false };
    Api _initedFor = Api::None;
};
