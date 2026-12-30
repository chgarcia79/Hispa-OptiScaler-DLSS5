#pragma once

#include <d3d12.h>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

// Bounded, value-checked D3D12 fence waits and stuck-resource parking for the D3D11-on-D3D12 and Vulkan-on-D3D12
// bridges. A hung GPU or an unsignalled interop fence must never freeze the game thread: all waits check the fence's
// completed value after every wake (because a reused auto-reset event can retain a pending registration from an earlier
// timed-out wait), and undrained GPU objects at teardown are parked until their fence completes (up to ParkCapMs).
namespace BridgeWait
{
constexpr uint32_t LateMs = 1000;
constexpr uint32_t StuckMs = 5000;
constexpr uint32_t ParkCapMs = 60000;
constexpr uint32_t MaxAbortedWaits = 3;

inline bool Reach(ID3D12Fence* fence, HANDLE event, uint64_t value, uint32_t timeoutMs)
{
    if (fence == nullptr)
        return true;

    if (fence->GetCompletedValue() >= value)
        return true;

    if (event == nullptr || fence->SetEventOnCompletion(value, event) != S_OK)
        return fence->GetCompletedValue() >= value;

    const auto start = GetTickCount64();
    while (fence->GetCompletedValue() < value)
    {
        const auto spent = GetTickCount64() - start;
        if (spent >= timeoutMs || WaitForSingleObject(event, static_cast<DWORD>(timeoutMs - spent)) != WAIT_OBJECT_0)
            return fence->GetCompletedValue() >= value;
    }

    return true;
}

inline bool InitWork(ID3D12Fence* fence, HANDLE event, uint64_t value, uint32_t timeoutMs, bool& stuck)
{
    const bool reached = Reach(fence, event, value, timeoutMs);
    stuck = stuck || !reached;
    return reached;
}

inline bool Inited(bool stuck, bool featureInited) { return !stuck && featureInited; }

struct Late
{
    bool stuck = false;
    bool aborted = false;
};

template <typename Wait, typename Abort> Late WaitForLateUpscale(uint32_t& abortedWaits, Wait wait, Abort abort)
{
    Late late;
    if (wait(LateMs))
        return late;

    late.aborted = abort() > 0;
    if (late.aborted && ++abortedWaits >= MaxAbortedWaits)
    {
        late.stuck = true;
        return late;
    }

    late.stuck = !wait(late.aborted ? LateMs : StuckMs);
    return late;
}

class Parked
{
  public:
    struct PollResult
    {
        size_t freed = 0;
        size_t leaked = 0;
    };

    void Park(ID3D12Fence* fence, uint64_t value, std::function<void()> free, uint64_t now = GetTickCount64())
    {
        if (fence == nullptr)
            return;

        std::lock_guard lock(_mutex);
        fence->AddRef();
        _entries.push_back({ fence, value, now + ParkCapMs, std::move(free) });
    }

    PollResult Poll(uint64_t now = GetTickCount64())
    {
        std::vector<Entry> ready;
        std::vector<ID3D12Fence*> givenUp;
        PollResult res;

        {
            std::lock_guard lock(_mutex);
            std::erase_if(_entries,
                          [&](Entry& entry)
                          {
                              if (entry.fence->GetCompletedValue() >= entry.value)
                              {
                                  ready.push_back(std::move(entry));
                                  return true;
                              }
                              if (now < entry.deadline)
                                  return false;

                              givenUp.push_back(entry.fence);
                              res.leaked++;
                              return true;
                          });
        }

        for (auto* fence : givenUp)
            fence->Release();

        for (auto& entry : ready)
        {
            if (entry.free)
                entry.free();
            entry.fence->Release();
        }

        res.freed = ready.size();
        return res;
    }

  private:
    struct Entry
    {
        ID3D12Fence* fence = nullptr;
        uint64_t value = 0;
        uint64_t deadline = 0;
        std::function<void()> free;
    };

    std::mutex _mutex;
    std::vector<Entry> _entries;
};

inline Parked& ParkedObjects()
{
    static Parked parked;
    return parked;
}

template <typename Feature> std::function<void()> DeleteOnOwnThread(Feature* feature, ID3D12Device* device = nullptr)
{
    return [feature, device]()
    {
        std::thread(
            [feature, device]()
            {
                delete feature;
                if (device != nullptr)
                    device->Release();
            })
            .detach();
    };
}
} // namespace BridgeWait
