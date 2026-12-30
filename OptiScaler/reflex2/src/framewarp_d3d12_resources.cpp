#include "pch.h"
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "reflex2/framewarp_engine.h"

#ifdef _WIN32

#include "d3d12_helpers.h"
#include "reflex2/character_mask_cs_bytecode.h"
#include "reflex2/depth_extract_cs_bytecode.h"
#include "reflex2/edge_blur_cs_bytecode.h"
#include "reflex2/gun_mask_cs_bytecode.h"
#include "reflex2/hud_diff_cs_bytecode.h"
#include "reflex2/math.h"
#include "reflex2/mirror_pad_r_cs_bytecode.h"
#include "reflex2/mirror_pad_rgba_cs_bytecode.h"
#include "reflex2/mv_camera_probe_cs_bytecode.h"
#include "reflex2/temporal_hud_mask_cs_bytecode.h"
#include "reflex2/temporal_hud_update_cs_bytecode.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace reflex2
{

namespace d3d12
{

bool createComputePass(ID3D12Device* device, PfnSerializeRootSig serializeRootSig, UINT numSrvs, const void* bytecode,
                       size_t bytecodeSize, ID3D12RootSignature*& outRootSig, ID3D12PipelineState*& outPso,
                       UINT numConstants)
{
    D3D12_DESCRIPTOR_RANGE ranges[2] {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = numSrvs;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].RegisterSpace = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;

    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].RegisterSpace = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = numSrvs;

    D3D12_ROOT_PARAMETER params[2] {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = numConstants;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 2;
    params[1].DescriptorTable.pDescriptorRanges = ranges;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc {};
    rsDesc.NumParameters = 2;
    rsDesc.pParameters = params;
    rsDesc.NumStaticSamplers = 0;
    rsDesc.pStaticSamplers = nullptr;
    rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ID3DBlob* sigBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    if (FAILED(serializeRootSig(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob)))
    {
        safeRelease(sigBlob);
        safeRelease(errBlob);
        return false;
    }
    safeRelease(errBlob);

    const HRESULT rsHr = device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                                     IID_PPV_ARGS(&outRootSig));
    safeRelease(sigBlob);
    if (FAILED(rsHr))
        return false;

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc {};
    psoDesc.pRootSignature = outRootSig;
    psoDesc.CS.pShaderBytecode = bytecode;
    psoDesc.CS.BytecodeLength = bytecodeSize;
    if (FAILED(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&outPso))))
    {
        safeRelease(outRootSig);
        return false;
    }
    return true;
}

bool createCbvComputePass(ID3D12Device* device, PfnSerializeRootSig serializeRootSig, UINT numSrvs, UINT numConstants,
                          const void* bytecode, size_t bytecodeSize, ID3D12RootSignature*& outRootSig,
                          ID3D12PipelineState*& outPso, bool addLinearClampSampler)
{
    D3D12_DESCRIPTOR_RANGE ranges[2] {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = numSrvs;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].RegisterSpace = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;

    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].RegisterSpace = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = numSrvs;

    D3D12_ROOT_PARAMETER params[3] {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].Descriptor.RegisterSpace = 0;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants.ShaderRegister = 1;
    params[1].Constants.RegisterSpace = 0;
    params[1].Constants.Num32BitValues = numConstants;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 2;
    params[2].DescriptorTable.pDescriptorRanges = ranges;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC linearClamp {};
    linearClamp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    linearClamp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linearClamp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linearClamp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linearClamp.MipLODBias = 0.0f;
    linearClamp.MaxAnisotropy = 1;
    linearClamp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    linearClamp.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    linearClamp.MinLOD = 0.0f;
    linearClamp.MaxLOD = D3D12_FLOAT32_MAX;
    linearClamp.ShaderRegister = 0;
    linearClamp.RegisterSpace = 0;
    linearClamp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc {};
    rsDesc.NumParameters = 3;
    rsDesc.pParameters = params;
    rsDesc.NumStaticSamplers = addLinearClampSampler ? 1u : 0u;
    rsDesc.pStaticSamplers = addLinearClampSampler ? &linearClamp : nullptr;
    rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ID3DBlob* sigBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    if (FAILED(serializeRootSig(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob)))
    {
        safeRelease(sigBlob);
        safeRelease(errBlob);
        return false;
    }
    safeRelease(errBlob);

    const HRESULT rsHr = device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                                     IID_PPV_ARGS(&outRootSig));
    safeRelease(sigBlob);
    if (FAILED(rsHr))
        return false;

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc {};
    psoDesc.pRootSignature = outRootSig;
    psoDesc.CS.pShaderBytecode = bytecode;
    psoDesc.CS.BytecodeLength = bytecodeSize;
    if (FAILED(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&outPso))))
    {
        safeRelease(outRootSig);
        return false;
    }
    return true;
}

bool createEdgeBlurPass(ID3D12Device* device, PfnSerializeRootSig serializeRootSig, const void* bytecode,
                        size_t bytecodeSize, ID3D12RootSignature*& outRootSig, ID3D12PipelineState*& outPso)
{
    return createCbvComputePass(device, serializeRootSig, 3u, 8u, bytecode, bytecodeSize, outRootSig, outPso, true);
}

} // namespace d3d12

void FrameWarpEngine::setTaggedResource(ID3D12Resource*& slot, ID3D12Resource* incoming)
{
    if (slot == incoming)
        return;
    if (slot)
        retireResource(slot, 4u);
    slot = incoming;
    if (slot)
        slot->AddRef();
}

void FrameWarpEngine::retireResource(ID3D12Resource* res, uint64_t delayPresents)
{
    if (!res)
        return;
    retiredResources_.push_back(RetiredResource { res, presentCount_ + delayPresents, fenceValue_ });
}

void FrameWarpEngine::flushRetiredResources(bool forceAll)
{
    const uint64_t completedFence = fence_ ? fence_->GetCompletedValue() : fenceValue_;
    if (d3d12::isDeviceRemovedFence(completedFence))
    {
        markDeviceLost("D3D12 device removed (fence sentinel)");
        if (!forceAll)
            return;
    }
    size_t write = 0;
    for (size_t i = 0; i < retiredResources_.size(); ++i)
    {
        if (forceAll || (presentCount_ >= retiredResources_[i].retireAtPresent &&
                         completedFence >= retiredResources_[i].retireFenceValue))
        {
            if (retiredResources_[i].res)
                retiredResources_[i].res->Release();
        }
        else
        {
            retiredResources_[write++] = retiredResources_[i];
        }
    }
    retiredResources_.resize(write);
}

void FrameWarpEngine::markDeviceLost(const char* message)
{
    if (!deviceLost_)
        logMessage(LogLevel::Error, message ? message : "D3D12 device lost");
    deviceLost_ = true;
    status_.ngxReady = false;
    status_.pausedReason = WarpPauseReason::NgxUnavailable;
    status_.statusText = message ? message : "D3D12 device lost";
    pendingLatSample_.valid = false;
    for (uint32_t i = 0; i < kPresentSlots; ++i)
    {
        slots_[i].mvProbePending = false;
        slots_[i].timestampPending = false;
    }
}

bool FrameWarpEngine::waitForGpuFence(uint64_t targetFence, uint32_t timeoutMs)
{
    if (!fence_ || !fenceEvent_ || targetFence == 0ull)
        return true;
    const UINT64 completed = fence_->GetCompletedValue();
    if (d3d12::isDeviceRemovedFence(completed))
    {
        markDeviceLost("D3D12 device removed (fence sentinel)");
        return false;
    }
    if (completed >= targetFence)
        return true;
    ResetEvent(static_cast<HANDLE>(fenceEvent_));
    if (FAILED(fence_->SetEventOnCompletion(targetFence, static_cast<HANDLE>(fenceEvent_))))
        return false;
    return WaitForSingleObject(static_cast<HANDLE>(fenceEvent_), timeoutMs) == WAIT_OBJECT_0;
}

bool FrameWarpEngine::isSnapshotSlotInFlight(uint64_t slotFenceValue) const
{
    if (slotFenceValue == 0ull || !fence_)
        return false;
    const UINT64 completed = fence_->GetCompletedValue();
    return reflex2::isSnapshotSlotInFlight(slotFenceValue, completed, d3d12::isDeviceRemovedFence(completed));
}

bool FrameWarpEngine::ensureCommandObjects()
{
    const D3D12_HEAP_PROPERTIES uploadHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RESOURCE_DESC bufDesc {};
    bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufDesc.Width = 256;
    bufDesc.Height = 1;
    bufDesc.DepthOrArraySize = 1;
    bufDesc.MipLevels = 1;
    bufDesc.Format = DXGI_FORMAT_UNKNOWN;
    bufDesc.SampleDesc.Count = 1;
    bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_RANGE readRange { 0, 0 };

    for (uint32_t i = 0; i < kPresentSlots; ++i)
    {
        slots_[i].timestampBaseIndex = i * 2u;
        if (!slots_[i].alloc)
        {
            if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slots_[i].alloc))))
                return false;
        }
        if (!slots_[i].matrixBuf)
        {
            if (FAILED(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&slots_[i].matrixBuf))))
            {
                return false;
            }
            if (FAILED(slots_[i].matrixBuf->Map(0, &readRange, reinterpret_cast<void**>(&slots_[i].matrixMap))))
            {
                d3d12::safeRelease(slots_[i].matrixBuf);
                slots_[i].matrixMap = nullptr;
                return false;
            }
        }
        if (!slots_[i].temporalMatrixBuf)
        {
            if (FAILED(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&slots_[i].temporalMatrixBuf))))
            {
                return false;
            }
            if (FAILED(slots_[i].temporalMatrixBuf->Map(0, &readRange,
                                                        reinterpret_cast<void**>(&slots_[i].temporalMatrixMap))))
            {
                d3d12::safeRelease(slots_[i].temporalMatrixBuf);
                slots_[i].temporalMatrixMap = nullptr;
                return false;
            }
        }
        if (!slots_[i].charMaskCbBuf)
        {
            if (FAILED(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&slots_[i].charMaskCbBuf))))
            {
                return false;
            }
            if (FAILED(slots_[i].charMaskCbBuf->Map(0, &readRange, reinterpret_cast<void**>(&slots_[i].charMaskCbMap))))
            {
                d3d12::safeRelease(slots_[i].charMaskCbBuf);
                slots_[i].charMaskCbMap = nullptr;
                return false;
            }
        }
        if (!slots_[i].mvProbeReadback)
        {
            const D3D12_HEAP_PROPERTIES readbackHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_READBACK);
            D3D12_RESOURCE_DESC rbDesc = bufDesc;
            rbDesc.Width = d3d12::kMvProbeBufferBytes;
            D3D12_RANGE rbRange { 0, d3d12::kMvProbeBufferBytes };
            if (FAILED(device_->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                        IID_PPV_ARGS(&slots_[i].mvProbeReadback))))
            {
                return false;
            }
            if (FAILED(slots_[i].mvProbeReadback->Map(0, &rbRange, reinterpret_cast<void**>(&slots_[i].mvProbeMap))))
            {
                d3d12::safeRelease(slots_[i].mvProbeReadback);
                slots_[i].mvProbeMap = nullptr;
                return false;
            }
        }
    }

    if (!cmdList_)
    {
        if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slots_[0].alloc, nullptr,
                                              IID_PPV_ARGS(&cmdList_))))
        {
            return false;
        }
        cmdList_->Close();
    }

    if (!fence_)
    {
        if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))))
            return false;
    }
    if (!fenceEvent_)
    {
        fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEvent_)
            return false;
    }

    // Optional GPU timestamp queries for exact pass duration telemetry; fall back cleanly on failure.
    if (!timestampQueryHeap_ && !timestampReadback_)
    {
        constexpr uint32_t kTimestampCount = kPresentSlots * 2u;
        constexpr UINT64 kTimestampBytes = static_cast<UINT64>(kTimestampCount) * sizeof(uint64_t);
        D3D12_QUERY_HEAP_DESC qhDesc {};
        qhDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qhDesc.Count = kTimestampCount;
        qhDesc.NodeMask = 0u;
        if (SUCCEEDED(device_->CreateQueryHeap(&qhDesc, IID_PPV_ARGS(&timestampQueryHeap_))))
        {
            const D3D12_HEAP_PROPERTIES readbackHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_READBACK);
            D3D12_RESOURCE_DESC tsDesc = bufDesc;
            tsDesc.Width = kTimestampBytes;
            D3D12_RANGE tsRange { 0, static_cast<SIZE_T>(kTimestampBytes) };
            if (SUCCEEDED(device_->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &tsDesc,
                                                           D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                           IID_PPV_ARGS(&timestampReadback_))) &&
                SUCCEEDED(timestampReadback_->Map(0, &tsRange, reinterpret_cast<void**>(&timestampMap_))))
            {
                // Populated by ResolveQueryData before fence completion; avoid writing to readback memory.
            }
            else
            {
                d3d12::safeRelease(timestampReadback_);
                d3d12::safeRelease(timestampQueryHeap_);
                timestampMap_ = nullptr;
            }
        }
    }
    return true;
}

bool FrameWarpEngine::ensureAuxPipelines()
{
    if (auxHeap_ && hudCoverPso_ && gunMaskPso_ && edgeBlurPso_ && temporalHudUpdatePso_ && temporalHudMaskPso_ &&
        mvProbePso_ && depthExtractPso_ && mirrorPadRgbaPso_ && mirrorPadRPso_ && charMaskPso_)
        return true;

    HMODULE d3d12Mod = GetModuleHandleW(L"d3d12.dll");
    auto serializeRootSig = d3d12Mod ? reinterpret_cast<d3d12::PfnSerializeRootSig>(reinterpret_cast<void*>(
                                           GetProcAddress(d3d12Mod, "D3D12SerializeRootSignature")))
                                     : nullptr;
    if (!serializeRootSig)
    {
        if (!loggedAuxPipelineFail_)
        {
            loggedAuxPipelineFail_ = true;
            logMessage(LogLevel::Warn, "D3D12SerializeRootSignature unavailable; aux compute passes disabled");
        }
        return false;
    }

    if (!hudCoverPso_)
    {
        d3d12::createComputePass(device_, serializeRootSig, 2u, kHudDiffCsBytecode, sizeof(kHudDiffCsBytecode),
                                 hudCoverRootSig_, hudCoverPso_);
    }
    if (!gunMaskPso_)
    {
        d3d12::createComputePass(device_, serializeRootSig, 1u, kGunMaskCsBytecode, sizeof(kGunMaskCsBytecode),
                                 gunMaskRootSig_, gunMaskPso_);
    }
    if (!edgeBlurPso_)
    {
        d3d12::createEdgeBlurPass(device_, serializeRootSig, kEdgeBlurCsBytecode, sizeof(kEdgeBlurCsBytecode),
                                  edgeBlurRootSig_, edgeBlurPso_);
    }
    if (!temporalHudUpdatePso_)
    {
        d3d12::createCbvComputePass(device_, serializeRootSig, 3u, 8u, kTemporalHudUpdateCsBytecode,
                                    sizeof(kTemporalHudUpdateCsBytecode), temporalHudUpdateRootSig_,
                                    temporalHudUpdatePso_, true);
    }
    if (!temporalHudMaskPso_)
    {
        d3d12::createComputePass(device_, serializeRootSig, 2u, kTemporalHudMaskCsBytecode,
                                 sizeof(kTemporalHudMaskCsBytecode), temporalHudMaskRootSig_, temporalHudMaskPso_, 8u);
    }
    if (!mvProbePso_)
    {
        d3d12::createComputePass(device_, serializeRootSig, 2u, kMvCameraProbeCsBytecode,
                                 sizeof(kMvCameraProbeCsBytecode), mvProbeRootSig_, mvProbePso_, 8u);
    }
    if (!depthExtractPso_)
    {
        d3d12::createComputePass(device_, serializeRootSig, 1u, kDepthExtractCsBytecode,
                                 sizeof(kDepthExtractCsBytecode), depthExtractRootSig_, depthExtractPso_, 4u);
    }
    if (!mirrorPadRgbaPso_)
    {
        d3d12::createComputePass(device_, serializeRootSig, 1u, kMirrorPadRgbaCsBytecode,
                                 sizeof(kMirrorPadRgbaCsBytecode), mirrorPadRgbaRootSig_, mirrorPadRgbaPso_, 8u);
    }
    if (!mirrorPadRPso_)
    {
        d3d12::createComputePass(device_, serializeRootSig, 1u, kMirrorPadRCsBytecode, sizeof(kMirrorPadRCsBytecode),
                                 mirrorPadRRootSig_, mirrorPadRPso_, 8u);
    }
    if (!charMaskPso_)
    {
        d3d12::createCbvComputePass(device_, serializeRootSig, 3u, 16u, kCharacterMaskCsBytecode,
                                    sizeof(kCharacterMaskCsBytecode), charMaskRootSig_, charMaskPso_);
    }

    if (!auxHeap_)
    {
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc {};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.NumDescriptors = d3d12::kAuxHeapDescriptors;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device_->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&auxHeap_))))
        {
            if (!loggedAuxPipelineFail_)
            {
                loggedAuxPipelineFail_ = true;
                logMessage(LogLevel::Warn, "failed to create aux descriptor heap; aux compute passes disabled");
            }
            return false;
        }
    }
    return true;
}

bool FrameWarpEngine::ensureTextures(uint32_t width, uint32_t height, uint32_t dxgiFormat)
{
    if (colourCopy_ && outputTex_ && texWidth_ == width && texHeight_ == height && texFormat_ == dxgiFormat)
        return true;

    retireResource(colourCopy_);
    retireResource(uiColorAlphaTex_);
    retireResource(prevBackbuffer_);
    retireResource(temporalHudConf_[0]);
    retireResource(temporalHudConf_[1]);
    retireResource(edgeBlurTex_);
    retireMirrorPadTextures();
    retireResource(outputTex_);
    colourCopy_ = nullptr;
    uiColorAlphaTex_ = nullptr;
    prevBackbuffer_ = nullptr;
    temporalHudConf_[0] = nullptr;
    temporalHudConf_[1] = nullptr;
    edgeBlurTex_ = nullptr;
    outputTex_ = nullptr;
    texWidth_ = 0;
    texHeight_ = 0;
    texFormat_ = 0;
    uiTexWidth_ = 0;
    uiTexHeight_ = 0;
    temporalHudW_ = 0;
    temporalHudH_ = 0;
    temporalHudFormat_ = 0;
    temporalHudPing_ = 0;
    prevBackbufferFrameId_ = 0;
    hasPrevBackbufferFrameId_ = false;
    temporalHud_.reset();
    edgeBlurW_ = 0;
    edgeBlurH_ = 0;
    edgeBlurFormat_ = 0;
    uiMaskInSrvState_ = false;

    const DXGI_FORMAT texFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(dxgiFormat));
    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);

    const D3D12_RESOURCE_DESC copyDesc = d3d12::makeTex2DDesc(width, height, texFmt, D3D12_RESOURCE_FLAG_NONE);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &copyDesc,
                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&colourCopy_))))
    {
        logMessage(LogLevel::Error, "failed to allocate colourCopy_ texture");
        return false;
    }

    const D3D12_RESOURCE_DESC outDesc =
        d3d12::makeTex2DDesc(width, height, texFmt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &outDesc,
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                IID_PPV_ARGS(&outputTex_))))
    {
        d3d12::safeRelease(colourCopy_);
        logMessage(LogLevel::Error, "failed to allocate outputTex_ texture");
        return false;
    }

    texWidth_ = width;
    texHeight_ = height;
    texFormat_ = dxgiFormat;
    return true;
}

bool FrameWarpEngine::ensureUiColorAlphaTexture(uint32_t width, uint32_t height)
{
    if (uiColorAlphaTex_ && uiTexWidth_ == width && uiTexHeight_ == height)
        return true;

    retireResource(uiColorAlphaTex_);
    uiColorAlphaTex_ = nullptr;
    uiTexWidth_ = 0;
    uiTexHeight_ = 0;
    uiMaskInSrvState_ = false;

    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC uiDesc =
        d3d12::makeTex2DDesc(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &uiDesc,
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                IID_PPV_ARGS(&uiColorAlphaTex_))))
    {
        logMessage(LogLevel::Error, "failed to allocate uiColorAlphaTex_ texture");
        return false;
    }

    uiTexWidth_ = width;
    uiTexHeight_ = height;
    return true;
}

bool FrameWarpEngine::ensureGunMaskTexture(uint32_t width, uint32_t height)
{
    if (noWarpMaskTex_ && maskTexWidth_ == width && maskTexHeight_ == height)
        return true;

    retireResource(noWarpMaskTex_);
    noWarpMaskTex_ = nullptr;
    maskTexWidth_ = 0;
    maskTexHeight_ = 0;
    charMaskW_ = 0;
    charMaskH_ = 0;

    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc =
        d3d12::makeTex2DDesc(width, height, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                IID_PPV_ARGS(&noWarpMaskTex_))))
    {
        return false;
    }

    maskTexWidth_ = width;
    maskTexHeight_ = height;
    return true;
}

bool FrameWarpEngine::ensureTemporalHudTextures(uint32_t width, uint32_t height, uint32_t dxgiFormat)
{
    if (prevBackbuffer_ && temporalHudConf_[0] && temporalHudConf_[1] && temporalHudW_ == width &&
        temporalHudH_ == height && temporalHudFormat_ == dxgiFormat)
    {
        return true;
    }

    retireResource(prevBackbuffer_);
    retireResource(temporalHudConf_[0]);
    retireResource(temporalHudConf_[1]);
    prevBackbuffer_ = nullptr;
    temporalHudConf_[0] = nullptr;
    temporalHudConf_[1] = nullptr;
    temporalHudW_ = 0;
    temporalHudH_ = 0;
    temporalHudFormat_ = 0;
    temporalHudPing_ = 0;
    prevBackbufferFrameId_ = 0;
    hasPrevBackbufferFrameId_ = false;
    temporalHud_.reset();

    const DXGI_FORMAT texFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(dxgiFormat));
    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);

    const D3D12_RESOURCE_DESC prevDesc = d3d12::makeTex2DDesc(width, height, texFmt, D3D12_RESOURCE_FLAG_NONE);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &prevDesc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                IID_PPV_ARGS(&prevBackbuffer_))))
    {
        return false;
    }

    const D3D12_RESOURCE_DESC confDesc =
        d3d12::makeTex2DDesc(width, height, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    for (uint32_t i = 0; i < 2u; ++i)
    {
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &confDesc,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&temporalHudConf_[i]))))
        {
            d3d12::safeRelease(temporalHudConf_[0]);
            d3d12::safeRelease(temporalHudConf_[1]);
            d3d12::safeRelease(prevBackbuffer_);
            return false;
        }
    }

    temporalHudW_ = width;
    temporalHudH_ = height;
    temporalHudFormat_ = dxgiFormat;
    return true;
}

bool FrameWarpEngine::ensureEdgeBlurTexture(uint32_t width, uint32_t height, uint32_t dxgiFormat)
{
    if (edgeBlurTex_ && edgeBlurW_ == width && edgeBlurH_ == height && edgeBlurFormat_ == dxgiFormat)
        return true;

    retireResource(edgeBlurTex_);
    edgeBlurTex_ = nullptr;
    edgeBlurW_ = 0;
    edgeBlurH_ = 0;
    edgeBlurFormat_ = 0;

    const DXGI_FORMAT texFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(dxgiFormat));
    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc =
        d3d12::makeTex2DDesc(width, height, texFmt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr,
                                                IID_PPV_ARGS(&edgeBlurTex_))))
    {
        return false;
    }

    edgeBlurW_ = width;
    edgeBlurH_ = height;
    edgeBlurFormat_ = dxgiFormat;
    return true;
}

void FrameWarpEngine::retireCharacterMaskTexture()
{
    if (!characterMaskTex_)
        return;
    retireResource(characterMaskTex_);
    characterMaskTex_ = nullptr;
    charMaskW_ = 0u;
    charMaskH_ = 0u;
}

bool FrameWarpEngine::ensureCharacterMaskTexture(uint32_t width, uint32_t height)
{
    if (width == 0u || height == 0u)
        return false;
    if (characterMaskTex_ && charMaskW_ == width && charMaskH_ == height)
        return true;

    retireCharacterMaskTexture();
    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc =
        d3d12::makeTex2DDesc(width, height, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                IID_PPV_ARGS(&characterMaskTex_))))
    {
        return false;
    }
    charMaskW_ = width;
    charMaskH_ = height;
    return true;
}

void FrameWarpEngine::retireMirrorPadTextures()
{
    if (!paddedColourTex_ && !paddedBackbufferTex_ && !paddedUiTex_ && !paddedDepthTex_ && !paddedNoWarpMaskTex_ &&
        !paddedOutputTex_)
    {
        return;
    }
    retireResource(paddedColourTex_);
    retireResource(paddedBackbufferTex_);
    retireResource(paddedUiTex_);
    retireResource(paddedDepthTex_);
    retireResource(paddedNoWarpMaskTex_);
    retireResource(paddedOutputTex_);
    paddedColourTex_ = nullptr;
    paddedBackbufferTex_ = nullptr;
    paddedUiTex_ = nullptr;
    paddedDepthTex_ = nullptr;
    paddedNoWarpMaskTex_ = nullptr;
    paddedOutputTex_ = nullptr;
    paddedW_ = 0u;
    paddedH_ = 0u;
    paddedPad_ = 0u;
    paddedFormat_ = 0u;
    paddedDepthW_ = 0u;
    paddedDepthH_ = 0u;
    paddedMaskW_ = 0u;
    paddedMaskH_ = 0u;
}

bool FrameWarpEngine::ensureMirrorPadTextures(uint32_t width, uint32_t height, uint32_t padPx, uint32_t dxgiFormat,
                                              uint32_t depthSubW, uint32_t depthSubH, bool needHudPair, bool needMask)
{
    if (width == 0u || height == 0u || padPx == 0u || depthSubW == 0u || depthSubH == 0u)
        return false;

    const math::MirrorPadLayout padLayout = math::computeMirrorPadLayout(width, height, padPx, depthSubW, depthSubH);
    if (padLayout.paddedW == 0u)
        return false;

    const uint32_t padW = padLayout.paddedW;
    const uint32_t padH = padLayout.paddedH;
    const uint32_t depthPadW = padLayout.paddedDepthW;
    const uint32_t depthPadH = padLayout.paddedDepthH;

    if (paddedW_ != padW || paddedH_ != padH || paddedPad_ != padPx || paddedFormat_ != dxgiFormat ||
        paddedDepthW_ != depthPadW || paddedDepthH_ != depthPadH)
    {
        retireMirrorPadTextures();
    }

    const DXGI_FORMAT texFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(dxgiFormat));
    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);

    if (!paddedColourTex_)
    {
        const D3D12_RESOURCE_DESC desc =
            d3d12::makeTex2DDesc(padW, padH, texFmt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&paddedColourTex_))))
        {
            retireMirrorPadTextures();
            return false;
        }
    }

    if (!paddedOutputTex_)
    {
        const D3D12_RESOURCE_DESC desc =
            d3d12::makeTex2DDesc(padW, padH, texFmt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                    IID_PPV_ARGS(&paddedOutputTex_))))
        {
            retireMirrorPadTextures();
            return false;
        }
    }

    if (!paddedDepthTex_)
    {
        const D3D12_RESOURCE_DESC desc = d3d12::makeTex2DDesc(depthPadW, depthPadH, DXGI_FORMAT_R32_FLOAT,
                                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&paddedDepthTex_))))
        {
            retireMirrorPadTextures();
            return false;
        }
    }

    if (needHudPair)
    {
        if (!paddedBackbufferTex_)
        {
            const D3D12_RESOURCE_DESC desc =
                d3d12::makeTex2DDesc(padW, padH, texFmt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                        IID_PPV_ARGS(&paddedBackbufferTex_))))
            {
                retireMirrorPadTextures();
                return false;
            }
        }
        if (!paddedUiTex_)
        {
            const D3D12_RESOURCE_DESC desc = d3d12::makeTex2DDesc(padW, padH, DXGI_FORMAT_R8G8B8A8_UNORM,
                                                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                        IID_PPV_ARGS(&paddedUiTex_))))
            {
                retireMirrorPadTextures();
                return false;
            }
        }
    }

    if (needMask && !paddedNoWarpMaskTex_)
    {
        const D3D12_RESOURCE_DESC desc =
            d3d12::makeTex2DDesc(padW, padH, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&paddedNoWarpMaskTex_))))
        {
            retireMirrorPadTextures();
            return false;
        }
    }

    paddedW_ = padW;
    paddedH_ = padH;
    paddedPad_ = padPx;
    paddedFormat_ = dxgiFormat;
    paddedDepthW_ = depthPadW;
    paddedDepthH_ = depthPadH;
    paddedMaskW_ = needMask ? padW : 0u;
    paddedMaskH_ = needMask ? padH : 0u;
    return true;
}

bool FrameWarpEngine::ensureDepthSnapshot(uint32_t slot, uint32_t width, uint32_t height, uint32_t readableFormat,
                                          uint32_t flags, bool needsExtract, uint32_t rawFormat, uint32_t rawSrvFormat,
                                          bool isUpscaler)
{
    if (slot >= kSnapshotSlots || width == 0 || height == 0)
        return false;

    DepthSnapshot& entry = depthSnapshotAt(static_cast<int>(slot), isUpscaler);
    if (entry.tex && entry.width == width && entry.height == height && entry.format == readableFormat &&
        entry.needsExtract == needsExtract && (!needsExtract || (entry.rawTex && entry.rawFormat == rawFormat)))
        return true;

    retireResource(entry.tex);
    retireResource(entry.rawTex);
    entry = DepthSnapshot {};

    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    if (needsExtract)
    {
        const D3D12_RESOURCE_DESC rawDesc = d3d12::makeTex2DDesc(width, height, static_cast<DXGI_FORMAT>(rawFormat),
                                                                 D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &rawDesc,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&entry.rawTex))))
        {
            return false;
        }

        const D3D12_RESOURCE_DESC texDesc =
            d3d12::makeTex2DDesc(width, height, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&entry.tex))))
        {
            d3d12::safeRelease(entry.rawTex);
            return false;
        }
    }
    else
    {
        const D3D12_RESOURCE_DESC desc = d3d12::makeTex2DDesc(width, height, static_cast<DXGI_FORMAT>(readableFormat),
                                                              static_cast<D3D12_RESOURCE_FLAGS>(flags));
        if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&entry.tex))))
        {
            return false;
        }
    }

    entry.width = width;
    entry.height = height;
    entry.format = readableFormat;
    entry.rawFormat = needsExtract ? rawFormat : 0u;
    entry.rawSrvFormat = needsExtract ? rawSrvFormat : 0u;
    entry.needsExtract = needsExtract;
    return true;
}

bool FrameWarpEngine::ensureMvSnapshot(uint32_t slot, uint32_t width, uint32_t height, uint32_t readableFormat)
{
    if (slot >= kSnapshotSlots || width == 0u || height == 0u)
        return false;

    MvSnapshot& entry = mvRing_[slot];
    if (entry.tex && entry.width == width && entry.height == height && entry.format == readableFormat)
        return true;

    retireResource(entry.tex);
    entry = MvSnapshot {};

    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc =
        d3d12::makeTex2DDesc(width, height, static_cast<DXGI_FORMAT>(readableFormat), D3D12_RESOURCE_FLAG_NONE);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                IID_PPV_ARGS(&entry.tex))))
    {
        return false;
    }

    entry.width = width;
    entry.height = height;
    entry.format = readableFormat;
    return true;
}

bool FrameWarpEngine::ensureMvProbeTexture()
{
    if (mvProbeTex_)
        return true;

    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc =
        d3d12::makeTex2DDesc(8u, 8u, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                IID_PPV_ARGS(&mvProbeTex_))))
    {
        return false;
    }
    return true;
}

bool FrameWarpEngine::ensureHudlessSnapshot(uint32_t slot, uint32_t width, uint32_t height, uint32_t rawFormat)
{
    if (slot >= kSnapshotSlots || width == 0 || height == 0)
        return false;

    HudlessSnapshot& entry = hudlessRing_[slot];
    if (entry.tex && entry.width == width && entry.height == height && entry.format == rawFormat)
        return true;

    retireResource(entry.tex);
    entry = HudlessSnapshot {};

    const DXGI_FORMAT fmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(rawFormat));
    const D3D12_HEAP_PROPERTIES defaultHeap = d3d12::makeHeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc = d3d12::makeTex2DDesc(width, height, fmt, D3D12_RESOURCE_FLAG_NONE);
    if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                IID_PPV_ARGS(&entry.tex))))
    {
        return false;
    }

    entry.width = width;
    entry.height = height;
    entry.format = rawFormat;
    return true;
}

void FrameWarpEngine::snapshotMvOnCmdList(ID3D12GraphicsCommandList* cmdList, const UpscalerFrameInputs& in,
                                          uint32_t slot, int32_t dConsumedX, int32_t dConsumedY, int32_t dArrivedX,
                                          int32_t dArrivedY, uint64_t dtUs)
{
    ID3D12Resource* src = static_cast<ID3D12Resource*>(in.mv);
    if (!initialized_.load(std::memory_order_acquire) || !device_ || !cmdList || !src || slot >= kSnapshotSlots)
        return;

    // Only snapshot on DIRECT command lists: async COMPUTE/COPY lists lack a cross-queue fence
    // before Present and cannot transition graphics-only states.
    if (!d3d12::isDirectCommandList(cmdList))
    {
        static std::atomic<bool> loggedNonDirectMv { false };
        if (!loggedNonDirectMv.exchange(true, std::memory_order_relaxed))
            logMessage(LogLevel::Warn, "skipping motion-vector snapshot on non-DIRECT command list");
        return;
    }

    if (!d3d12::isKnownResourceState(in.mvState))
    {
        static std::atomic<bool> loggedUnknownMvState { false };
        if (!loggedUnknownMvState.exchange(true, std::memory_order_relaxed))
            logMessage(LogLevel::Warn, "skipping motion-vector snapshot with unknown D3D12 resource state");
        return;
    }

    const D3D12_RESOURCE_DESC desc = src->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
    {
        if (desc.SampleDesc.Count != 1 && !loggedMsaaMv_)
        {
            loggedMsaaMv_ = true;
            logMessage(LogLevel::Warn, "skipping MSAA motion-vector snapshot");
        }
        return;
    }

    const DXGI_FORMAT readableFmt = d3d12::makeReadableColorFormat(desc.Format);
    const uint32_t width = static_cast<uint32_t>(desc.Width);
    const uint32_t height = desc.Height;
    if (isSnapshotSlotInFlight(mvRing_[slot].inFlightFenceValue))
    {
        if (!loggedInFlightMvSkip_)
        {
            loggedInFlightMvSkip_ = true;
            logMessage(LogLevel::Warn, "skipping motion-vector snapshot while previous occupant is in flight on GPU");
        }
        return;
    }
    if (!ensureMvSnapshot(slot, width, height, static_cast<uint32_t>(readableFmt)))
        return;

    MvSnapshot& entry = mvRing_[slot];
    const bool transitionSrc = d3d12::shouldTransitionToCopySource(in.mvState);
    const D3D12_RESOURCE_STATES origState = static_cast<D3D12_RESOURCE_STATES>(in.mvState);

    d3d12::pushTransition(cmdList, entry.tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_COPY_DEST);
    if (transitionSrc)
        d3d12::pushTransitionSubresource(cmdList, src, 0u, origState, D3D12_RESOURCE_STATE_COPY_SOURCE);

    D3D12_TEXTURE_COPY_LOCATION dstLoc {};
    dstLoc.pResource = entry.tex;
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION srcLoc {};
    srcLoc.pResource = src;
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;

    cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    if (transitionSrc)
        d3d12::pushTransitionSubresource(cmdList, src, 0u, D3D12_RESOURCE_STATE_COPY_SOURCE, origState);
    d3d12::pushTransition(cmdList, entry.tex, D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    const uint32_t outW = (in.outputW != 0u) ? in.outputW : ((in.renderW != 0u) ? in.renderW : width);
    const uint32_t outH = (in.outputH != 0u) ? in.outputH : ((in.renderH != 0u) ? in.renderH : height);
    const float autoFovRad =
        (std::isfinite(in.fovYRad) && in.fovYRad > 0.15f && in.fovYRad < 2.8f) ? in.fovYRad : math::degToRad(60.0f);
    entry.frameId = in.frameId;
    entry.mvW = (in.mvW != 0u && in.mvW <= width) ? in.mvW : width;
    entry.mvH = (in.mvH != 0u && in.mvH <= height) ? in.mvH : height;
    entry.mvScaleX = (std::isfinite(in.mvScaleX) && std::fabs(in.mvScaleX) > 1e-6f) ? in.mvScaleX : 1.0f;
    entry.mvScaleY = (std::isfinite(in.mvScaleY) && std::fabs(in.mvScaleY) > 1e-6f) ? in.mvScaleY : 1.0f;
    entry.fovYRad = (config_.manualFovDeg >= 20.0f && config_.manualFovDeg <= 140.0f)
                        ? math::degToRad(config_.manualFovDeg)
                        : autoFovRad;
    entry.aspect = (outH > 0u) ? (static_cast<float>(outW) / static_cast<float>(outH)) : (16.0f / 9.0f);
    entry.depthInverted = d3d12::resolveDepthInverted(in.depthInverted, config_.depthInvertedOverride);
    entry.deltaConsumedX = dConsumedX;
    entry.deltaConsumedY = dConsumedY;
    entry.deltaArrivedX = dArrivedX;
    entry.deltaArrivedY = dArrivedY;
    entry.dtUs = dtUs;
    entry.timestampUs = RawMouseInput::nowUs();
    entry.valid = true;
    entry.probed = false;
}

bool FrameWarpEngine::snapshotDepthOnCmdList(ID3D12GraphicsCommandList* cmdList, uint32_t frameId, ID3D12Resource* src,
                                             uint32_t srcW, uint32_t srcH, uint32_t srcState, bool isUpscaler)
{
    if (!initialized_.load(std::memory_order_acquire) || !device_ || !cmdList || !src)
        return false;

    if (!d3d12::isDirectCommandList(cmdList))
    {
        static std::atomic<bool> loggedNonDirectDepth { false };
        if (!loggedNonDirectDepth.exchange(true, std::memory_order_relaxed))
            logMessage(LogLevel::Warn, "skipping depth snapshot on non-DIRECT command list");
        return false;
    }

    if (!d3d12::isKnownResourceState(srcState))
    {
        static std::atomic<bool> loggedUnknownDepthState { false };
        if (!loggedUnknownDepthState.exchange(true, std::memory_order_relaxed))
            logMessage(LogLevel::Warn, "skipping depth snapshot with unknown D3D12 resource state");
        return false;
    }

    const D3D12_RESOURCE_DESC desc = src->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
    {
        if (desc.SampleDesc.Count != 1 && !loggedMsaaDepth_)
        {
            loggedMsaaDepth_ = true;
            logMessage(LogLevel::Warn, "skipping MSAA depth snapshot");
        }
        return false;
    }

    DXGI_FORMAT rawFmt = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT rawSrvFmt = DXGI_FORMAT_UNKNOWN;
    const bool isPacked = d3d12::classifyPackedDepthStencil(desc.Format, rawFmt, rawSrvFmt);
    if (isPacked && (!depthExtractPso_ || !depthExtractRootSig_ || !auxHeap_))
        return false;
    D3D12_RESOURCE_FLAGS snapFlags = D3D12_RESOURCE_FLAG_NONE;
    const DXGI_FORMAT readableFmt =
        isPacked ? DXGI_FORMAT_R32_FLOAT : d3d12::toReadableDepthFormat(desc.Format, desc.Flags, snapFlags);
    const uint32_t width = static_cast<uint32_t>(desc.Width);
    const uint32_t height = desc.Height;
    const uint32_t slot = frameId % kSnapshotSlots;

    if (isSnapshotSlotInFlight(depthSnapshotAt(static_cast<int>(slot), isUpscaler).inFlightFenceValue))
    {
        if (!loggedInFlightDepthSkip_)
        {
            loggedInFlightDepthSkip_ = true;
            logMessage(LogLevel::Warn, "skipping depth snapshot while previous occupant is in flight on GPU");
        }
        return false;
    }

    if (!ensureDepthSnapshot(slot, width, height, static_cast<uint32_t>(readableFmt), static_cast<uint32_t>(snapFlags),
                             isPacked, static_cast<uint32_t>(rawFmt), static_cast<uint32_t>(rawSrvFmt), isUpscaler))
    {
        return false;
    }

    DepthSnapshot& entry = depthSnapshotAt(static_cast<int>(slot), isUpscaler);
    const bool transitionSrc = d3d12::shouldTransitionToCopySource(srcState);
    const D3D12_RESOURCE_STATES origState = static_cast<D3D12_RESOURCE_STATES>(srcState);

    if (isPacked)
    {
        d3d12::pushTransitionSubresource(cmdList, entry.rawTex, 0u, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                         D3D12_RESOURCE_STATE_COPY_DEST);
        if (transitionSrc)
            d3d12::pushTransitionSubresource(cmdList, src, 0u, origState, D3D12_RESOURCE_STATE_COPY_SOURCE);

        D3D12_TEXTURE_COPY_LOCATION dstLoc {};
        dstLoc.pResource = entry.rawTex;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc {};
        srcLoc.pResource = src;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;

        cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        if (transitionSrc)
            d3d12::pushTransitionSubresource(cmdList, src, 0u, D3D12_RESOURCE_STATE_COPY_SOURCE, origState);
        d3d12::pushTransitionSubresource(cmdList, entry.rawTex, 0u, D3D12_RESOURCE_STATE_COPY_DEST,
                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    else
    {
        d3d12::pushTransition(cmdList, entry.tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                              D3D12_RESOURCE_STATE_COPY_DEST);
        if (transitionSrc)
            d3d12::pushTransitionSubresource(cmdList, src, 0u, origState, D3D12_RESOURCE_STATE_COPY_SOURCE);

        D3D12_TEXTURE_COPY_LOCATION dstLoc {};
        dstLoc.pResource = entry.tex;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc {};
        srcLoc.pResource = src;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;

        cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        if (transitionSrc)
            d3d12::pushTransitionSubresource(cmdList, src, 0u, D3D12_RESOURCE_STATE_COPY_SOURCE, origState);
        d3d12::pushTransition(cmdList, entry.tex, D3D12_RESOURCE_STATE_COPY_DEST,
                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    entry.frameId = frameId;
    entry.depthW = (srcW != 0u && srcW <= width) ? srcW : width;
    entry.depthH = (srcH != 0u && srcH <= height) ? srcH : height;
    entry.timestampUs = RawMouseInput::nowUs();
    entry.extracted = !isPacked;
    entry.valid = true;
    if (!isUpscaler)
        lastDepthSlot_ = static_cast<int>(slot);
    return true;
}

void FrameWarpEngine::snapshotHudlessOnCmdList(ID3D12GraphicsCommandList* cmdList, uint32_t frameId,
                                               ID3D12Resource* src, uint32_t srcState)
{
    if (!initialized_.load(std::memory_order_acquire) || !device_ || !cmdList || !src)
        return;

    if (!d3d12::isDirectCommandList(cmdList))
    {
        static std::atomic<bool> loggedNonDirectHudless { false };
        if (!loggedNonDirectHudless.exchange(true, std::memory_order_relaxed))
            logMessage(LogLevel::Warn, "skipping HUD-less snapshot on non-DIRECT command list");
        return;
    }

    if (!d3d12::isKnownResourceState(srcState))
    {
        static std::atomic<bool> loggedUnknownHudlessState { false };
        if (!loggedUnknownHudlessState.exchange(true, std::memory_order_relaxed))
            logMessage(LogLevel::Warn, "skipping HUD-less snapshot with unknown D3D12 resource state");
        return;
    }

    const D3D12_RESOURCE_DESC desc = src->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
    {
        if (desc.SampleDesc.Count != 1 && !loggedMsaaHudless_)
        {
            loggedMsaaHudless_ = true;
            logMessage(LogLevel::Warn, "skipping MSAA HUD-less snapshot");
        }
        return;
    }

    const uint32_t width = static_cast<uint32_t>(desc.Width);
    const uint32_t height = desc.Height;
    const uint32_t slot = frameId % kSnapshotSlots;

    if (isSnapshotSlotInFlight(hudlessRing_[slot].inFlightFenceValue))
    {
        if (!loggedInFlightHudlessSkip_)
        {
            loggedInFlightHudlessSkip_ = true;
            logMessage(LogLevel::Warn, "skipping HUD-less snapshot while previous occupant is in flight on GPU");
        }
        return;
    }

    if (!ensureHudlessSnapshot(slot, width, height, static_cast<uint32_t>(desc.Format)))
        return;

    HudlessSnapshot& entry = hudlessRing_[slot];
    const bool transitionSrc = d3d12::shouldTransitionToCopySource(srcState);
    const D3D12_RESOURCE_STATES origState = static_cast<D3D12_RESOURCE_STATES>(srcState);

    d3d12::pushTransition(cmdList, entry.tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_COPY_DEST);
    if (transitionSrc)
        d3d12::pushTransitionSubresource(cmdList, src, 0u, origState, D3D12_RESOURCE_STATE_COPY_SOURCE);

    D3D12_TEXTURE_COPY_LOCATION dstLoc {};
    dstLoc.pResource = entry.tex;
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION srcLoc {};
    srcLoc.pResource = src;
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;

    cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    if (transitionSrc)
        d3d12::pushTransitionSubresource(cmdList, src, 0u, D3D12_RESOURCE_STATE_COPY_SOURCE, origState);
    d3d12::pushTransition(cmdList, entry.tex, D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    entry.frameId = frameId;
    entry.timestampUs = RawMouseInput::nowUs();
    entry.valid = true;
    lastHudlessSlot_ = static_cast<int>(slot);
}

void FrameWarpEngine::releaseD3D12Resources()
{
    setTaggedResource(taggedDepth_, nullptr);
    setTaggedResource(taggedHudless_, nullptr);
    flushRetiredResources(true);
    for (uint32_t i = 0; i < kSnapshotSlots; ++i)
    {
        d3d12::safeRelease(depthRing_[i].tex);
        d3d12::safeRelease(depthRing_[i].rawTex);
        depthRing_[i] = DepthSnapshot {};
        d3d12::safeRelease(upscalerDepthRing_[i].tex);
        d3d12::safeRelease(upscalerDepthRing_[i].rawTex);
        upscalerDepthRing_[i] = DepthSnapshot {};
        d3d12::safeRelease(hudlessRing_[i].tex);
        hudlessRing_[i] = HudlessSnapshot {};
        d3d12::safeRelease(mvRing_[i].tex);
        mvRing_[i] = MvSnapshot {};
    }
    for (uint32_t i = 0; i < kPresentSlots; ++i)
    {
        if (slots_[i].matrixBuf && slots_[i].matrixMap)
        {
            slots_[i].matrixBuf->Unmap(0, nullptr);
            slots_[i].matrixMap = nullptr;
        }
        d3d12::safeRelease(slots_[i].matrixBuf);
        if (slots_[i].temporalMatrixBuf && slots_[i].temporalMatrixMap)
        {
            slots_[i].temporalMatrixBuf->Unmap(0, nullptr);
            slots_[i].temporalMatrixMap = nullptr;
        }
        d3d12::safeRelease(slots_[i].temporalMatrixBuf);
        if (slots_[i].charMaskCbBuf && slots_[i].charMaskCbMap)
        {
            slots_[i].charMaskCbBuf->Unmap(0, nullptr);
            slots_[i].charMaskCbMap = nullptr;
        }
        d3d12::safeRelease(slots_[i].charMaskCbBuf);
        if (slots_[i].mvProbeReadback && slots_[i].mvProbeMap)
        {
            D3D12_RANGE emptyRange { 0, 0 };
            slots_[i].mvProbeReadback->Unmap(0, &emptyRange);
            slots_[i].mvProbeMap = nullptr;
        }
        d3d12::safeRelease(slots_[i].mvProbeReadback);
        slots_[i].mvProbePending = false;
        slots_[i].mvProbeFenceValue = 0;
        slots_[i].timestampBaseIndex = 0;
        slots_[i].timestampFreqHz = 0;
        slots_[i].timestampPending = false;
        d3d12::safeRelease(slots_[i].alloc);
        slots_[i].fenceValue = 0;
    }
    if (timestampReadback_ && timestampMap_)
    {
        D3D12_RANGE emptyRange { 0, 0 };
        timestampReadback_->Unmap(0, &emptyRange);
        timestampMap_ = nullptr;
    }
    d3d12::safeRelease(timestampReadback_);
    d3d12::safeRelease(timestampQueryHeap_);
    d3d12::safeRelease(colourCopy_);
    d3d12::safeRelease(uiColorAlphaTex_);
    d3d12::safeRelease(noWarpMaskTex_);
    d3d12::safeRelease(characterMaskTex_);
    d3d12::safeRelease(prevBackbuffer_);
    d3d12::safeRelease(temporalHudConf_[0]);
    d3d12::safeRelease(temporalHudConf_[1]);
    d3d12::safeRelease(mvProbeTex_);
    d3d12::safeRelease(edgeBlurTex_);
    d3d12::safeRelease(paddedColourTex_);
    d3d12::safeRelease(paddedBackbufferTex_);
    d3d12::safeRelease(paddedUiTex_);
    d3d12::safeRelease(paddedDepthTex_);
    d3d12::safeRelease(paddedNoWarpMaskTex_);
    d3d12::safeRelease(paddedOutputTex_);
    d3d12::safeRelease(outputTex_);
    d3d12::safeRelease(auxHeap_);
    d3d12::safeRelease(hudCoverPso_);
    d3d12::safeRelease(hudCoverRootSig_);
    d3d12::safeRelease(gunMaskPso_);
    d3d12::safeRelease(gunMaskRootSig_);
    d3d12::safeRelease(edgeBlurPso_);
    d3d12::safeRelease(edgeBlurRootSig_);
    d3d12::safeRelease(temporalHudUpdatePso_);
    d3d12::safeRelease(temporalHudUpdateRootSig_);
    d3d12::safeRelease(temporalHudMaskPso_);
    d3d12::safeRelease(temporalHudMaskRootSig_);
    d3d12::safeRelease(mvProbePso_);
    d3d12::safeRelease(mvProbeRootSig_);
    d3d12::safeRelease(depthExtractPso_);
    d3d12::safeRelease(depthExtractRootSig_);
    d3d12::safeRelease(mirrorPadRgbaPso_);
    d3d12::safeRelease(mirrorPadRgbaRootSig_);
    d3d12::safeRelease(mirrorPadRPso_);
    d3d12::safeRelease(mirrorPadRRootSig_);
    d3d12::safeRelease(charMaskPso_);
    d3d12::safeRelease(charMaskRootSig_);
    d3d12::safeRelease(cmdList_);
    d3d12::safeRelease(fence_);
    if (fenceEvent_)
    {
        CloseHandle(static_cast<HANDLE>(fenceEvent_));
        fenceEvent_ = nullptr;
    }
    fenceValue_ = 0;
    texWidth_ = 0;
    texHeight_ = 0;
    texFormat_ = 0;
    uiTexWidth_ = 0;
    uiTexHeight_ = 0;
    edgeBlurW_ = 0;
    edgeBlurH_ = 0;
    edgeBlurFormat_ = 0;
    paddedW_ = 0;
    paddedH_ = 0;
    paddedPad_ = 0;
    paddedFormat_ = 0;
    paddedDepthW_ = 0;
    paddedDepthH_ = 0;
    paddedMaskW_ = 0;
    paddedMaskH_ = 0;
    maskTexWidth_ = 0;
    maskTexHeight_ = 0;
    charMaskW_ = 0;
    charMaskH_ = 0;
    temporalHudW_ = 0;
    temporalHudH_ = 0;
    temporalHudFormat_ = 0;
    temporalHudPing_ = 0;
    prevBackbufferFrameId_ = 0;
    hasPrevBackbufferFrameId_ = false;
    prevTemporalUniversal_ = false;
    lastDepthSlot_ = -1;
    lastHudlessSlot_ = -1;
    lastUpscalerDepthSlot_ = -1;
    lastUpscalerMvSlot_ = -1;
    uiMaskInSrvState_ = false;
}

} // namespace reflex2

#endif // _WIN32
