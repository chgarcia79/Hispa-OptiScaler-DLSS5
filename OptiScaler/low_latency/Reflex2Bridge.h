#pragma once

#include <reflex2/types.h>

#include <cstdint>

struct ID3D12CommandQueue;
struct ID3D12GraphicsCommandList;
struct IDXGISwapChain;

namespace sl
{
struct Constants;
struct ResourceTag;
} // namespace sl

namespace Reflex2Bridge
{

bool IsRuntimeAvailable() noexcept;
void RefreshRuntimeAvailability() noexcept;
bool IsEnabledAndAvailable() noexcept;
bool IsD3D12Ready() noexcept;
bool IsWaitingForNgx() noexcept;
const char* GetStatusBanner() noexcept;

void SetStreamlineContext(bool slV2D3D12Seen, bool hooksAttached) noexcept;
void SetEnabledHint(bool enabled) noexcept;
void SetHostFrameGenActive(bool active) noexcept;

void OnStreamlineConstants(const sl::Constants& values, uint32_t frameId) noexcept;
void OnStreamlineTags(const sl::ResourceTag* tags, uint32_t numTags, uint32_t frameId = 0,
                      ID3D12GraphicsCommandList* cmdList = nullptr) noexcept;
void OnStreamlineEvaluate(uint32_t featureId, uint32_t frameId, ID3D12GraphicsCommandList* cmdList) noexcept;
void OnStreamlineMarker(uint32_t marker, uint32_t frameId) noexcept;
void OnUpscalerInputs(const reflex2::UpscalerFrameInputs& inputs, ID3D12GraphicsCommandList* cmdList) noexcept;
void OnBeforePresent(IDXGISwapChain* pSwapChain, ID3D12CommandQueue* cq, uint32_t frameId) noexcept;

reflex2::WarpStatus GetStatus() noexcept;
void RetryInit() noexcept;
void BeginNgxShutdown() noexcept;
void EndNgxShutdown() noexcept;
void Shutdown() noexcept;

struct ScopedNgxShutdown
{
    ScopedNgxShutdown() noexcept { BeginNgxShutdown(); }
    ~ScopedNgxShutdown() noexcept { EndNgxShutdown(); }
    ScopedNgxShutdown(const ScopedNgxShutdown&) = delete;
    ScopedNgxShutdown& operator=(const ScopedNgxShutdown&) = delete;
};

} // namespace Reflex2Bridge
