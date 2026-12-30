#pragma once

// Deferred GPU-safe retirement queue backed by ID3D12Fence (adapted from janblade PR #277 for HispaOptiScaler v1.0.4-dev9).
// Ensures parked nvngx_dlssnr features and scratch ID3D12Resources are only released once fence->GetCompletedValue() >= retireFenceValue
// AND at least kFrames submission epochs have elapsed, preventing UAF device hangs under Frame Generation / UE5 / RE Engine.

#include <dlssnr/DlssNr_ResizeWaitPolicy.h>

#include <d3d12.h>
#include <cstdint>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace DlssNr::Retire
{
constexpr int kFrames = 32;
constexpr int kStuckFrames = 600;
constexpr uint64_t kMaxRecordingLeadEpochs = 4;

template <typename Item> class FenceQueue
{
  public:
    void RecordCommandList(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList)
    {
        if (!device || !cmdList)
            return;
        std::lock_guard<std::mutex> lock(_fenceMutex);
        EnsureFenceLocked(device);
        _openLists.insert(static_cast<const void*>(cmdList));
        _producerReadyValue = _lastSignaledValue;
    }

    void OnQueueSubmission(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                           uint64_t submitEpoch = 0)
    {
        if (!queue || count == 0 || !lists)
            return;
        std::lock_guard<std::mutex> lock(_fenceMutex);
        bool matched = false;
        for (UINT i = 0; i < count; ++i)
            matched |= (_openLists.erase(static_cast<const void*>(lists[i])) > 0);
        if (matched)
        {
            _lastSubmittedQueue = queue;
            if (submitEpoch > _lastSubmitEpoch)
                _lastSubmitEpoch = submitEpoch;
        }
        if (_fence != nullptr && (matched || _pendingSignal))
        {
            SignalQueueLocked(queue);
            if (matched)
                _composedDoneValue = _lastSignaledValue;
        }
    }

    void SignalEpoch(ID3D12Device* device, ID3D12CommandQueue* queue, uint64_t epoch)
    {
        if (!device || !queue || epoch == _lastSignaledEpoch)
            return;
        std::lock_guard<std::mutex> lock(_fenceMutex);
        _lastSignaledEpoch = epoch;
        _lastSubmittedQueue = queue;
        if (epoch > _lastSubmitEpoch)
            _lastSubmitEpoch = epoch;
        EnsureFenceLocked(device);
        if (_fence != nullptr)
        {
            SignalQueueLocked(queue);
            _composedDoneValue = _lastSignaledValue;
        }
    }

    // Swapchain resize wait: waits ONLY for NR's own submitted work (ResizeWait::For), never blocking on un-reset game
    // producer command lists in _openLists (which only touch NR-owned scratch surfaces).
    bool WaitForResize(uint32_t timeoutMs = 5000)
    {
        ID3D12Fence* fence = nullptr;
        uint64_t ready = 0;
        uint64_t done = 0;
        {
            std::lock_guard<std::mutex> lock(_fenceMutex);
            _openLists.clear(); // un-reset producer lists do not touch swapchain backbuffers
            fence = _fence;
            if (fence == nullptr)
                return true;
            ready = _producerReadyValue;
            done = _composedDoneValue;
            const auto action = DlssNr::ResizeWait::For(ready, done, fence->GetCompletedValue());
            if (action == DlssNr::ResizeWait::Action::None)
                return true;
            if (action == DlssNr::ResizeWait::Action::DeviceRemoved)
                return false;
            fence->AddRef();
        }

        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        bool ok = false;
        if (event != nullptr)
        {
            const HRESULT hr = fence->SetEventOnCompletion(done, event);
            const bool signalled = SUCCEEDED(hr) && WaitForSingleObject(event, timeoutMs) == WAIT_OBJECT_0;
            CloseHandle(event);
            ok = signalled &&
                 DlssNr::ResizeWait::For(ready, done, fence->GetCompletedValue()) == DlssNr::ResizeWait::Action::None;
        }
        fence->Release();
        return ok;
    }

    uint64_t LastSubmitEpoch() const
    {
        std::lock_guard<std::mutex> lock(_fenceMutex);
        return _lastSubmitEpoch;
    }

    bool OrderedOnQueue(const ID3D12CommandQueue* queue) const
    {
        std::lock_guard<std::mutex> lock(_fenceMutex);
        return queue != nullptr && queue == _lastSubmittedQueue &&
               (_fence == nullptr || _fence->GetCompletedValue() != UINT64_MAX);
    }

    void Park(const Item& item)
    {
        uint64_t targetFence = 0;
        uint64_t submitBase = 0;
        {
            std::lock_guard<std::mutex> lock(_fenceMutex);
            targetFence = _nextFenceValue + ((!_openLists.empty() || _lastSignaledValue == 0) ? 1ull : 0ull);
            submitBase = _lastSubmitEpoch;
            _pendingSignal = true;
        }
        _parked.push_back({ item, targetFence, submitBase, kFrames });
    }

    template <typename FreeFn> void Tick(uint64_t epoch, bool gpuSafeEnabled, FreeFn&& freeFn)
    {
        if (epoch == _lastTickEpoch)
            return;
        _lastTickEpoch = epoch;
        uint64_t completed = 0;
        uint64_t submitEpoch = 0;
        bool hasFence = false;
        {
            std::lock_guard<std::mutex> lock(_fenceMutex);
            submitEpoch = _lastSubmitEpoch > 0 ? _lastSubmitEpoch : epoch;
            if (_fence != nullptr)
                hasFence = true, completed = _fence->GetCompletedValue();
        }
        const bool deviceRemoved = hasFence && completed == UINT64_MAX;
        for (size_t i = 0; i < _parked.size();)
        {
            auto& entry = _parked[i];
            // Measure retirement age from submit progress so ahead-of-submit recording does not retire prematurely
            if (submitEpoch >= entry.parkedSubmitEpoch)
                --entry.framesLeft;
            const bool gpuDone =
                !gpuSafeEnabled || (!deviceRemoved && hasFence && entry.fenceValue > 0 && completed >= entry.fenceValue);
            if ((entry.framesLeft <= 0 && gpuDone) || entry.framesLeft <= -kStuckFrames)
            {
                freeFn(entry.item, gpuDone);
                _parked.erase(_parked.begin() + i);
                continue;
            }
            ++i;
        }
    }

    template <typename FreeNowFn> void FreeAll(FreeNowFn&& freeNow)
    {
        for (auto& entry : _parked)
            freeNow(entry.item);
        _parked.clear();
        std::lock_guard<std::mutex> lock(_fenceMutex);
        _openLists.clear();
        _pendingSignal = false;
        _lastSubmittedQueue = nullptr;
        if (_fence != nullptr)
            _fence->Release(), _fence = nullptr;
        _device = nullptr;
        _nextFenceValue = _lastSignaledValue = _producerReadyValue = _composedDoneValue = _lastSubmitEpoch = 0;
        _lastSignaledEpoch = _lastTickEpoch = UINT64_MAX;
    }

  private:
    struct ParkedEntry
    {
        Item item;
        uint64_t fenceValue = 0;
        uint64_t parkedSubmitEpoch = 0;
        int framesLeft = kFrames;
    };

    void SignalQueueLocked(ID3D12CommandQueue* queue)
    {
        const uint64_t nextVal = ++_nextFenceValue;
        if (SUCCEEDED(queue->Signal(_fence, nextVal)))
        {
            _lastSignaledValue = nextVal;
            if (_openLists.empty())
                _pendingSignal = false;
        }
    }

    void EnsureFenceLocked(ID3D12Device* device)
    {
        if (_device == device && _fence != nullptr)
            return;
        if (_fence != nullptr)
            _fence->Release(), _fence = nullptr;
        _device = device;
        _nextFenceValue = _lastSignaledValue = _producerReadyValue = _composedDoneValue = 0;
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_fence))))
            _fence = nullptr;
    }

    mutable std::mutex _fenceMutex;
    ID3D12Device* _device = nullptr;
    ID3D12Fence* _fence = nullptr;
    const ID3D12CommandQueue* _lastSubmittedQueue = nullptr;
    uint64_t _nextFenceValue = 0, _lastSignaledValue = 0, _producerReadyValue = 0, _composedDoneValue = 0;
    uint64_t _lastSubmitEpoch = 0, _lastSignaledEpoch = UINT64_MAX, _lastTickEpoch = UINT64_MAX;
    bool _pendingSignal = false;
    std::unordered_set<const void*> _openLists;
    std::vector<ParkedEntry> _parked;
};

class CreationGuard
{
  public:
    void RecordCreation(ID3D12GraphicsCommandList* cmdList, uint64_t epoch)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _cmdList = cmdList;
        _epoch = epoch;
        _submitEpoch = 0;
        _submitted = false;
        _ready = false;
        _active = (cmdList != nullptr);
    }

    void NotifySubmission(UINT count, ID3D12CommandList* const* lists, uint64_t submitEpoch = 0)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _submissionsSeen = true;
        if (_active && !_submitted && _cmdList != nullptr && lists != nullptr)
        {
            for (UINT i = 0; i < count; ++i)
            {
                if (lists[i] == static_cast<ID3D12CommandList*>(_cmdList))
                {
                    _submitted = true;
                    _submitEpoch = submitEpoch != 0 ? submitEpoch : _epoch;
                    break;
                }
            }
        }
    }

    bool IsSubmitted() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _submitted;
    }

    uint64_t SubmitEpoch() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _submitEpoch;
    }

    bool IsReady(uint64_t epoch)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_active)
            return false;
        if (_ready)
            return true;
        if (_submitted || (!_submissionsSeen && epoch != _epoch))
        {
            _ready = true;
            _discards = 0;
            return true;
        }
        return false;
    }

    // Engines frequently record 1-3 frames ahead of ExecuteCommandLists: age counts from submit, so a recording on a
    // different command list within kMaxRecordingLeadEpochs is in flight, NOT discarded. Re-using the exact same
    // command list before submission or exceeding the lead window without submitting is a genuine discard.
    bool IsDiscarded(uint64_t epoch, ID3D12GraphicsCommandList* currentList) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_active || _ready || !_submissionsSeen || _submitted)
            return false;
        if (currentList != nullptr && currentList == _cmdList)
            return true;
        return epoch > _epoch && (epoch - _epoch) > kMaxRecordingLeadEpochs;
    }

    uint32_t RecordDiscard()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _active = false;
        _cmdList = nullptr;
        ++_totalDiscards;
        return ++_discards;
    }

    void ResetCounter()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _discards = 0;
        _totalDiscards = 0;
    }

    void Clear()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _active = false;
        _cmdList = nullptr;
        _submitEpoch = 0;
        _submitted = false;
        _ready = false;
    }

    uint32_t TotalDiscards() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _totalDiscards;
    }

    const ID3D12GraphicsCommandList* CmdList() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _cmdList;
    }

  private:
    mutable std::mutex _mutex;
    ID3D12GraphicsCommandList* _cmdList = nullptr;
    uint64_t _epoch = 0, _submitEpoch = 0;
    uint32_t _discards = 0, _totalDiscards = 0;
    bool _active = false, _submitted = false, _ready = false, _submissionsSeen = false;
};
} // namespace DlssNr::Retire
