#pragma once

#ifdef _WIN32

#include "reflex2/framewarp_engine.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <d3d12.h>

namespace reflex2::d3d12
{

inline constexpr uint32_t kResourceLifecycleValidUntilPresent = 1u;
inline constexpr uint32_t kMvProbeRowPitch = 256u;
inline constexpr uint32_t kMvProbeBufferBytes = kMvProbeRowPitch * 8u;

// Per-present-slot shader-visible descriptor layout inside auxHeap_ (4 x 33 = 132 descriptors).
// Every descriptor is written inside onBeforePresent() after waiting on the GPU fence so
// asynchronous hooks never mutate descriptor tables that may still be in flight on the GPU.
//   [0..1]   (2):  DEPTH_EXTRACT   (rawTex plane0 SRV, tex R32F UAV)
//   [2..4]   (3):  COVER           (colourCopy_ SRV, hudless SRV, uiColorAlpha_ UAV)
//   [5..8]   (4):  TEMPORAL_UPDATE (colourCopy_ SRV, prevBackbuffer_ SRV, conf[ping] SRV, conf[writeIdx] UAV)
//   [9..11]  (3):  TEMPORAL_MASK / GUN_MASK (mutually exclusive)
//   [12..15] (4):  CHAR_MASK       (depth, mv/depth, existing/depth, characterMask_ UAV)
//   [16..18] (3):  MV_PROBE        (mv, depth/mv, mvProbeTex_ UAV)
//   [19..28] (10): MIRROR_PAD      (5 pairs x 2: src SRV, dst UAV)
//   [29..32] (4):  EDGE_BLUR       (outputTex_, uiColorAlpha_/outputTex_, mask/outputTex_, edgeBlurTex_ UAV)
inline constexpr uint32_t kSlotDepthExtractOff = 0u;
inline constexpr uint32_t kSlotCoverOff = 2u;
inline constexpr uint32_t kSlotTemporalUpdateOff = 5u;
inline constexpr uint32_t kSlotTemporalMaskOff = 9u;
inline constexpr uint32_t kSlotCharMaskOff = 12u;
inline constexpr uint32_t kSlotMvProbeOff = 16u;
inline constexpr uint32_t kSlotMirrorPadOff = 19u;
inline constexpr uint32_t kSlotEdgeBlurOff = 29u;
inline constexpr uint32_t kAuxDescsPerPresentSlot = 33u;
inline constexpr uint32_t kAuxHeapDescriptors = FrameWarpEngine::kPresentSlots * kAuxDescsPerPresentSlot;

template <typename T> inline void safeRelease(T*& ptr)
{
    if (ptr)
    {
        ptr->Release();
        ptr = nullptr;
    }
}

inline void pushTransitionSubresource(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res, UINT subresource,
                                      D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    if (!cmdList || !res || before == after)
        return;
    D3D12_RESOURCE_BARRIER b {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = res;
    b.Transition.Subresource = subresource;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    cmdList->ResourceBarrier(1, &b);
}

inline void pushTransition(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                           D3D12_RESOURCE_STATES after)
{
    pushTransitionSubresource(cmdList, res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after);
}

// Lightweight stack-allocated batch for consecutive independent D3D12 barriers.
// Always call flush(cmdList) before any Dispatch, Copy*, or EvaluateFeature that depends on them,
// and never queue two transitions for the same (resource, subresource) in one batch.
template <size_t N = 16> class BarrierBatch
{
  public:
    static_assert(N > 0, "BarrierBatch capacity must be positive");

    void transitionSubresource(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res, UINT subresource,
                               D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        if (!cmdList || !res || before == after)
            return;
        if (count_ == N)
            flush(cmdList);
        D3D12_RESOURCE_BARRIER& b = barriers_[count_++];
        b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        b.Transition.pResource = res;
        b.Transition.Subresource = subresource;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
    }

    void transition(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after)
    {
        transitionSubresource(cmdList, res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after);
    }

    void uav(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res)
    {
        if (!cmdList || !res)
            return;
        if (count_ == N)
            flush(cmdList);
        D3D12_RESOURCE_BARRIER& b = barriers_[count_++];
        b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        b.UAV.pResource = res;
    }

    void flush(ID3D12GraphicsCommandList* cmdList)
    {
        if (count_ == 0 || !cmdList)
        {
            count_ = 0;
            return;
        }
        cmdList->ResourceBarrier(static_cast<UINT>(count_), barriers_);
        count_ = 0;
    }

    size_t pending() const { return count_; }
    bool empty() const { return count_ == 0; }

  private:
    D3D12_RESOURCE_BARRIER barriers_[N] {};
    size_t count_ = 0;
};

inline bool tryComputeGpuDurationMs(uint64_t startTick, uint64_t endTick, uint64_t freqHz, double& outMs)
{
    if (freqHz == 0ull || freqHz == UINT64_MAX || endTick <= startTick)
        return false;
    const double ms = (static_cast<double>(endTick - startTick) * 1000.0) / static_cast<double>(freqHz);
    if (!std::isfinite(ms) || ms < 0.0 || ms > 200.0)
        return false;
    outMs = ms;
    return true;
}

inline D3D12_HEAP_PROPERTIES makeHeapProps(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES hp {};
    hp.Type = type;
    hp.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    hp.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;
    return hp;
}

inline D3D12_RESOURCE_DESC makeTex2DDesc(uint32_t width, uint32_t height, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Alignment = 0;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = fmt;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = flags;
    return desc;
}

// Normalizes _TYPELESS and _SRGB formats to matching readable UNORM/FLOAT formats
// so Cyberpunk's R8G8B8A8_TYPELESS (27) HUD-less buffer matches R8G8B8A8_UNORM (28).
inline DXGI_FORMAT makeReadableColorFormat(DXGI_FORMAT fmt)
{
    switch (fmt)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:
        return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS:
        return DXGI_FORMAT_R32G32_FLOAT;
    default:
        return fmt;
    }
}

inline bool classifyPackedDepthStencil(DXGI_FORMAT fmt, DXGI_FORMAT& outRawFormat, DXGI_FORMAT& outRawSrvFormat)
{
    switch (fmt)
    {
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        outRawFormat = DXGI_FORMAT_R32G8X24_TYPELESS;
        outRawSrvFormat = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        return true;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        outRawFormat = DXGI_FORMAT_R24G8_TYPELESS;
        outRawSrvFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        return true;
    default:
        return false;
    }
}

inline DXGI_FORMAT toReadableDepthFormat(DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS srcFlags, D3D12_RESOURCE_FLAGS& outFlags)
{
    switch (fmt)
    {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        outFlags = D3D12_RESOURCE_FLAG_NONE;
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
        outFlags = D3D12_RESOURCE_FLAG_NONE;
        return DXGI_FORMAT_R16_UNORM;
    default:
        outFlags = srcFlags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        return fmt;
    }
}

inline bool isDeviceRemovedFence(UINT64 value) { return value == UINT64_MAX; }

inline bool isDirectCommandList(ID3D12GraphicsCommandList* cmdList)
{
    return cmdList != nullptr && cmdList->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
}

inline bool isKnownResourceState(uint32_t state) { return state != UINT32_MAX; }

inline bool hasGraphicsOnlyResourceState(uint32_t state)
{
    constexpr uint32_t kGraphicsOnlyStates = D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_DEPTH_READ |
                                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                             D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_STREAM_OUT;
    return state != UINT32_MAX && (state & kGraphicsOnlyStates) != 0u;
}

inline bool resolveDepthInverted(bool rawDepthInverted, DepthInversionOverride overrideMode)
{
    if (overrideMode == DepthInversionOverride::ForceNormal)
        return false;
    if (overrideMode == DepthInversionOverride::ForceInverted)
        return true;
    return rawDepthInverted;
}

inline bool shouldTransitionToCopySource(uint32_t state)
{
    return state != UINT32_MAX && state != 0u && (state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0u;
}

inline bool isSafeLiveCopyState(uint32_t state)
{
    if (state == UINT32_MAX)
        return false;
    if (state == D3D12_RESOURCE_STATE_COMMON || (state & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0u)
        return true;
    constexpr uint32_t kSafeSrvReadMask =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    return (state & kSafeSrvReadMask) != 0u && (state & ~kSafeSrvReadMask) == 0u;
}

inline bool isUsableLiveDepthResource(ID3D12Resource* res)
{
    if (!res)
        return false;
    const D3D12_RESOURCE_DESC desc = res->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
        return false;
    if ((desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0)
        return false;
    DXGI_FORMAT rawFmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT rawSrvFmt = DXGI_FORMAT_UNKNOWN;
    if (classifyPackedDepthStencil(desc.Format, rawFmt, rawSrvFmt))
        return false;
    // Reject typed depth-only formats (D32_FLOAT / D16_UNORM): D3D12 cannot create SRVs on them
    // without a *_TYPELESS resource format; only SRV-compatible formats are safe for live reads.
    return desc.Format == DXGI_FORMAT_R32_FLOAT || desc.Format == DXGI_FORMAT_R32_TYPELESS ||
           desc.Format == DXGI_FORMAT_R16_UNORM || desc.Format == DXGI_FORMAT_R16_TYPELESS;
}

inline float hudColorModeForFormat(DXGI_FORMAT fmt)
{
    if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT)
        return 2.0f;
    if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM)
        return 1.0f;
    return 0.0f;
}

inline void writeTex2DSrv(ID3D12Device* device, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                          UINT planeSlice = 0u)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC srv {};
    srv.Format = fmt;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    srv.Texture2D.PlaneSlice = planeSlice;
    device->CreateShaderResourceView(res, &srv, cpu);
}

inline void writeTex2DUav(ID3D12Device* device, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE cpu)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav {};
    uav.Format = fmt;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(res, nullptr, &uav, cpu);
}

inline void auxDescriptorHandles(ID3D12Device* device, ID3D12DescriptorHeap* heap, uint32_t presentSlotIdx,
                                 uint32_t slotOffset, D3D12_CPU_DESCRIPTOR_HANDLE& outCpu,
                                 D3D12_GPU_DESCRIPTOR_HANDLE& outGpu, UINT& outInc)
{
    outInc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT64 descIdx = static_cast<UINT64>(presentSlotIdx) * kAuxDescsPerPresentSlot + slotOffset;
    outCpu = heap->GetCPUDescriptorHandleForHeapStart();
    outCpu.ptr += static_cast<SIZE_T>(descIdx) * outInc;
    outGpu = heap->GetGPUDescriptorHandleForHeapStart();
    outGpu.ptr += descIdx * outInc;
}

using PfnSerializeRootSig = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**,
                                             ID3DBlob**);

bool createComputePass(ID3D12Device* device, PfnSerializeRootSig serializeRootSig, UINT numSrvs, const void* bytecode,
                       size_t bytecodeSize, ID3D12RootSignature*& outRootSig, ID3D12PipelineState*& outPso,
                       UINT numConstants = 4u);

bool createCbvComputePass(ID3D12Device* device, PfnSerializeRootSig serializeRootSig, UINT numSrvs, UINT numConstants,
                          const void* bytecode, size_t bytecodeSize, ID3D12RootSignature*& outRootSig,
                          ID3D12PipelineState*& outPso, bool addLinearClampSampler = false);

bool createEdgeBlurPass(ID3D12Device* device, PfnSerializeRootSig serializeRootSig, const void* bytecode,
                        size_t bytecodeSize, ID3D12RootSignature*& outRootSig, ID3D12PipelineState*& outPso);

} // namespace reflex2::d3d12

#endif // _WIN32
