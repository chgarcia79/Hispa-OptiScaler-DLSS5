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
#include "reflex2/math.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace reflex2
{

void FrameWarpEngine::processCompletedMvProbes()
{
    if (!fence_ || deviceLost_)
        return;

    const uint64_t completed = fence_->GetCompletedValue();
    if (d3d12::isDeviceRemovedFence(completed))
    {
        markDeviceLost("D3D12 device removed (fence sentinel)");
        return;
    }
    for (uint32_t i = 0; i < kPresentSlots; ++i)
    {
        FrameSlot& s = slots_[i];
        if (!s.mvProbePending || !s.mvProbeMap || completed < s.mvProbeFenceValue)
            continue;

        MvProbeSample samples[64] {};
        for (uint32_t row = 0; row < 8u; ++row)
        {
            std::memcpy(samples + row * 8u, s.mvProbeMap + row * d3d12::kMvProbeRowPitch, 8u * sizeof(MvProbeSample));
        }

        const MvRotationEstimate est =
            estimateRotationFromMvGrid(samples, s.mvProbeW, s.mvProbeH, s.mvProbeFovYRad, s.mvProbeAspect,
                                       s.mvProbeDepthInverted, s.mvProbeHasDepth);
        if (est.valid)
        {
            cameraTracker_.updateCalibrationFromAngles(est.yawDeg, est.pitchDeg, s.mvProbeDeltaConsumedX,
                                                       s.mvProbeDeltaConsumedY, s.mvProbeDeltaArrivedX,
                                                       s.mvProbeDeltaArrivedY, s.mvProbeDtUs);
        }
        s.mvProbePending = false;
    }
}

bool FrameWarpEngine::dispatchDepthExtractPass(uint32_t presentSlotIdx, int depthSlot, bool depthFromUpscaler)
{
    if (depthSlot < 0 || !depthExtractPso_ || !depthExtractRootSig_ || !auxHeap_)
        return false;

    const DepthSnapshot& d = depthSnapshotAt(depthSlot, depthFromUpscaler);
    if (!d.needsExtract || d.extracted || !d.rawTex || !d.tex || d.rawSrvFormat == 0u)
        return false;

    D3D12_CPU_DESCRIPTOR_HANDLE cpu {};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu {};
    UINT descInc = 0;
    d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotDepthExtractOff, cpu, gpu, descInc);
    d3d12::writeTex2DSrv(device_, d.rawTex, static_cast<DXGI_FORMAT>(d.rawSrvFormat), cpu, 0u);
    cpu.ptr += descInc;
    d3d12::writeTex2DUav(device_, d.tex, DXGI_FORMAT_R32_FLOAT, cpu);

    d3d12::pushTransition(cmdList_, d.tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
    cmdList_->SetDescriptorHeaps(1, heaps);
    cmdList_->SetComputeRootSignature(depthExtractRootSig_);
    cmdList_->SetPipelineState(depthExtractPso_);
    uint32_t extConsts[4] { d.width, d.height, 0u, 0u };
    cmdList_->SetComputeRoot32BitConstants(0, 4, extConsts, 0);
    cmdList_->SetComputeRootDescriptorTable(1, gpu);
    cmdList_->Dispatch((d.width + 7u) / 8u, (d.height + 7u) / 8u, 1u);
    d3d12::pushTransition(cmdList_, d.tex, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return true;
}

bool FrameWarpEngine::dispatchHudCoverPass(uint32_t presentSlotIdx, uint32_t width, uint32_t height,
                                           uint32_t bbComparableFmt, uint32_t targetFrameId, uint32_t snapSlot,
                                           bool hostFgActive, const FgPresentPhase& fgPhase,
                                           ID3D12Resource*& outColourForWarp, bool& inOutUiMaskInSrvState,
                                           int& outUsedHudlessSlot)
{
    outColourForWarp = colourCopy_;
    outUsedHudlessSlot = -1;
    if (shouldExpireTaggedHudless(taggedHudlessPersistent_, hasTaggedHudlessFrameId_, taggedHudlessFrameId_,
                                  targetFrameId))
    {
        setTaggedResource(taggedHudless_, nullptr);
        hasTaggedHudlessFrameId_ = false;
        taggedHudlessPending_ = false;
    }

    if (!config_.useHudless || hostFgActive || fgPhase.multiplier != 1u || !fgPhase.isSteady || fgPhase.isGenerated ||
        !auxHeap_ || !hudCoverPso_ || !hudCoverRootSig_)
    {
        return false;
    }

    const DXGI_FORMAT bbFmt = static_cast<DXGI_FORMAT>(bbComparableFmt);
    int hudSlot = -1;
    if (hudlessRing_[snapSlot].valid && hudlessRing_[snapSlot].frameId == targetFrameId && hudlessRing_[snapSlot].tex)
        hudSlot = static_cast<int>(snapSlot);

    bool validHudSlot = false;
    if (hudSlot >= 0)
    {
        const HudlessSnapshot& hl = hudlessRing_[hudSlot];
        const DXGI_FORMAT hlComparableFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(hl.format));
        validHudSlot = (hl.width == width && hl.height == height && hlComparableFmt == bbFmt);
    }

    // Fallback for eValidUntilPresent HUD-less tags in 1x mode when no snapshot was taken earlier.
    // Skip Present-time live copies unless the tracked state is guaranteed safe (COMMON / COPY_SOURCE / read-only SRV).
    const bool hudlessTagMatches =
        taggedHudlessPersistent_ || (hasTaggedHudlessFrameId_ && taggedHudlessFrameId_ == targetFrameId);
    if (!validHudSlot && taggedHudless_ && hudlessTagMatches &&
        taggedHudlessLifecycle_ == d3d12::kResourceLifecycleValidUntilPresent &&
        d3d12::isSafeLiveCopyState(taggedHudlessState_))
    {
        const D3D12_RESOURCE_DESC hlDesc = taggedHudless_->GetDesc();
        const DXGI_FORMAT hlComparableFmt = d3d12::makeReadableColorFormat(hlDesc.Format);
        if (hlDesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && hlDesc.SampleDesc.Count == 1 &&
            static_cast<uint32_t>(hlDesc.Width) == width && hlDesc.Height == height && hlComparableFmt == bbFmt)
        {
            snapshotHudlessOnCmdList(cmdList_, targetFrameId, taggedHudless_, taggedHudlessState_);
            hudSlot = static_cast<int>(targetFrameId % kSnapshotSlots);
            validHudSlot = hudlessRing_[hudSlot].valid && hudlessRing_[hudSlot].frameId == targetFrameId &&
                           hudlessRing_[hudSlot].tex != nullptr;
        }
    }

    if (!validHudSlot || hudSlot < 0)
        return false;

    const ID3D12Resource* prevUiTex = uiColorAlphaTex_;
    if (!ensureUiColorAlphaTexture(width, height))
        return false;
    if (uiColorAlphaTex_ != prevUiTex)
        inOutUiMaskInSrvState = false;

    const HudlessSnapshot& hl = hudlessRing_[hudSlot];
    if (inOutUiMaskInSrvState)
    {
        d3d12::pushTransition(cmdList_, uiColorAlphaTex_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        inOutUiMaskInSrvState = false;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu {};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu {};
    UINT descInc = 0;
    d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotCoverOff, cpu, gpu, descInc);
    d3d12::writeTex2DSrv(device_, colourCopy_, d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(texFormat_)),
                         cpu);
    cpu.ptr += descInc;
    d3d12::writeTex2DSrv(device_, hl.tex, d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(hl.format)), cpu);
    cpu.ptr += descInc;
    d3d12::writeTex2DUav(device_, uiColorAlphaTex_, DXGI_FORMAT_R8G8B8A8_UNORM, cpu);

    const float hudColorMode = d3d12::hudColorModeForFormat(bbFmt);
    const float hudDiffThreshold = (std::isfinite(config_.hudDiffThreshold) && config_.hudDiffThreshold > 0.0f)
                                       ? std::clamp(config_.hudDiffThreshold, 0.003f, 0.30f)
                                       : 0.03f;
    uint32_t rootConsts[4] { width, height, 0u, 0u };
    std::memcpy(&rootConsts[2], &hudColorMode, sizeof(float));
    std::memcpy(&rootConsts[3], &hudDiffThreshold, sizeof(float));

    ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
    cmdList_->SetDescriptorHeaps(1, heaps);
    cmdList_->SetComputeRootSignature(hudCoverRootSig_);
    cmdList_->SetPipelineState(hudCoverPso_);
    cmdList_->SetComputeRoot32BitConstants(0, 4, rootConsts, 0);
    cmdList_->SetComputeRootDescriptorTable(1, gpu);
    cmdList_->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);

    d3d12::pushTransition(cmdList_, uiColorAlphaTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    inOutUiMaskInSrvState = true;
    outColourForWarp = hl.tex;
    outUsedHudlessSlot = hudSlot;
    return true;
}

void FrameWarpEngine::dispatchNoWarpMaskPass(uint32_t presentSlotIdx, uint32_t width, uint32_t height,
                                             uint32_t bbFormat, uint32_t bbComparableFmt, uint32_t targetFrameId,
                                             int depthSlot, bool depthFromUpscaler, uint32_t depthW, uint32_t depthH,
                                             bool depthInverted, bool streamlineDepthFresh, bool useUniversalPath,
                                             bool hostFgActive, bool useHudPairThisFrame, const FgPresentPhase& fgPhase,
                                             const CameraConstants& sourceCam, ID3D12Resource*& outMask,
                                             uint32_t& outMaskW, uint32_t& outMaskH, bool& outUpdatePrevBackbuffer,
                                             uint32_t& outNextTemporalPing)
{
    (void) streamlineDepthFresh;
    outMask = nullptr;
    outMaskW = 0u;
    outMaskH = 0u;
    outUpdatePrevBackbuffer = false;
    outNextTemporalPing = temporalHudPing_;

    const bool effectiveDepthInverted = d3d12::resolveDepthInverted(depthInverted, config_.depthInvertedOverride);

    const bool steady1x = !hostFgActive && !fgPhase.isGenerated && fgPhase.multiplier == 1u && fgPhase.isSteady;
    if (!steady1x || !config_.autoStaticHud)
    {
        temporalHud_.reset();
        hasPrevBackbufferFrameId_ = false;
    }

    FrameSlot& slot = slots_[presentSlotIdx];
    const bool canAutoStaticHud = config_.autoStaticHud && !useHudPairThisFrame && steady1x && temporalHudUpdatePso_ &&
                                  temporalHudUpdateRootSig_ && temporalHudMaskPso_ && temporalHudMaskRootSig_ &&
                                  auxHeap_ && slot.temporalMatrixBuf && slot.temporalMatrixMap &&
                                  ensureTemporalHudTextures(width, height, bbFormat) &&
                                  ensureGunMaskTexture(width, height);
    if (canAutoStaticHud)
    {
        // In Universal mode the consumed mouse delta only covers 1 frame, so any frame gap > 1
        // means prevBackbuffer_ is >1 frame old and cannot be reprojected with a 1-frame delta.
        // Also reset when switching between Streamline and Universal frameId namespaces.
        if (useUniversalPath != prevTemporalUniversal_)
        {
            temporalHud_.reset();
            hasPrevBackbufferFrameId_ = false;
            prevTemporalUniversal_ = useUniversalPath;
        }
        const uint32_t maxFrameGap = useUniversalPath ? 1u : TemporalHudTracker::kMaxFrameGap;
        if (!hasPrevBackbufferFrameId_ || targetFrameId < prevBackbufferFrameId_ ||
            (targetFrameId - prevBackbufferFrameId_) > maxFrameGap)
        {
            temporalHud_.reset();
        }
        float temporalMatPayload[32] {};
        TemporalHudStep hudStep {};
        if (useUniversalPath)
        {
            int32_t deltaX = lastUpscalerDeltaConsumedX_;
            int32_t deltaY = lastUpscalerDeltaConsumedY_;
            const uint32_t mvSnapSlot = targetFrameId % kSnapshotSlots;
            if (mvRing_[mvSnapSlot].valid && mvRing_[mvSnapSlot].frameId == targetFrameId)
            {
                deltaX = mvRing_[mvSnapSlot].deltaConsumedX;
                deltaY = mvRing_[mvSnapSlot].deltaConsumedY;
            }
            else if (upscalerFrameRing_[mvSnapSlot].valid &&
                     upscalerFrameRing_[mvSnapSlot].cam.frameId == targetFrameId)
            {
                deltaX = upscalerFrameRing_[mvSnapSlot].deltaConsumedX;
                deltaY = upscalerFrameRing_[mvSnapSlot].deltaConsumedY;
            }

            float predYaw = 0.0f;
            float predPitch = 0.0f;
            if (!config_.autoSensitivity)
            {
                const float yawPerCount = config_.sensitivityYawDegPerCount;
                const float pitchPerCount =
                    config_.invertY ? config_.sensitivityPitchDegPerCount : -config_.sensitivityPitchDegPerCount;
                if (std::isfinite(yawPerCount) && std::isfinite(pitchPerCount))
                {
                    predYaw = static_cast<float>(deltaX) * yawPerCount;
                    predPitch = static_cast<float>(deltaY) * pitchPerCount;
                }
            }
            else if (cameraTracker_.isYawTrustedForFov(sourceCam.fovYRad) &&
                     cameraTracker_.isPitchTrustedForFov(sourceCam.fovYRad))
            {
                predYaw = static_cast<float>(deltaX) * cameraTracker_.signedYawDegPerCountForFov(sourceCam.fovYRad);
                predPitch = static_cast<float>(deltaY) * cameraTracker_.signedPitchDegPerCountForFov(sourceCam.fovYRad);
            }
            hudStep =
                temporalHud_.prepareFrameFromAngles(targetFrameId, sourceCam, predYaw, predPitch, temporalMatPayload);
        }
        else
        {
            hudStep = temporalHud_.prepareFrame(targetFrameId, sourceCam, temporalMatPayload);
        }
        std::memcpy(slot.temporalMatrixMap, temporalMatPayload, sizeof(temporalMatPayload));

        const uint32_t ping = temporalHudPing_ & 1u;
        const uint32_t writeIdx = 1u - ping;

        D3D12_CPU_DESCRIPTOR_HANDLE updCpu {};
        D3D12_GPU_DESCRIPTOR_HANDLE updGpu {};
        UINT descInc = 0;
        d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotTemporalUpdateOff, updCpu, updGpu,
                                    descInc);
        const DXGI_FORMAT colorFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(texFormat_));
        const DXGI_FORMAT prevFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(temporalHudFormat_));
        d3d12::writeTex2DSrv(device_, colourCopy_, colorFmt, updCpu);
        updCpu.ptr += descInc;
        d3d12::writeTex2DSrv(device_, prevBackbuffer_, prevFmt, updCpu);
        updCpu.ptr += descInc;
        d3d12::writeTex2DSrv(device_, temporalHudConf_[ping], DXGI_FORMAT_R8_UNORM, updCpu);
        updCpu.ptr += descInc;
        d3d12::writeTex2DUav(device_, temporalHudConf_[writeIdx], DXGI_FORMAT_R8_UNORM, updCpu);

        ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
        cmdList_->SetDescriptorHeaps(1, heaps);

        // Pass 1: update temporal static-HUD confidence texture.
        d3d12::pushTransition(cmdList_, temporalHudConf_[writeIdx], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList_->SetComputeRootSignature(temporalHudUpdateRootSig_);
        cmdList_->SetPipelineState(temporalHudUpdatePso_);
        cmdList_->SetComputeRootConstantBufferView(0, slot.temporalMatrixBuf->GetGPUVirtualAddress());

        const float farZ = effectiveDepthInverted ? 0.0f : 1.0f;
        const float colorMode = d3d12::hudColorModeForFormat(static_cast<DXGI_FORMAT>(bbComparableFmt));
        const float resetFlag = hudStep.reset ? 1.0f : 0.0f;
        const float hasTurnFlag = hudStep.hasTurn ? 1.0f : 0.0f;
        const float stillTol = 0.020f;
        const float bgMoveMin = 0.055f;
        uint32_t updConsts[8] {};
        updConsts[0] = width;
        updConsts[1] = height;
        std::memcpy(&updConsts[2], &farZ, sizeof(float));
        std::memcpy(&updConsts[3], &colorMode, sizeof(float));
        std::memcpy(&updConsts[4], &resetFlag, sizeof(float));
        std::memcpy(&updConsts[5], &hasTurnFlag, sizeof(float));
        std::memcpy(&updConsts[6], &stillTol, sizeof(float));
        std::memcpy(&updConsts[7], &bgMoveMin, sizeof(float));
        cmdList_->SetComputeRoot32BitConstants(1, 8, updConsts, 0);
        cmdList_->SetComputeRootDescriptorTable(2, updGpu);
        cmdList_->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);

        // Pass 2: 3x3 filter static-HUD confidence and union optional first-person gun depth mask.
        const DepthSnapshot* activeDepth = (depthSlot >= 0) ? &depthSnapshotAt(depthSlot, depthFromUpscaler) : nullptr;
        const bool depthMatchesFrame = activeDepth != nullptr && activeDepth->valid && activeDepth->tex != nullptr &&
                                       activeDepth->frameId == targetFrameId;
        const bool readableDepth =
            depthMatchesFrame && (activeDepth->format == static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT) ||
                                  activeDepth->format == static_cast<uint32_t>(DXGI_FORMAT_R16_UNORM));
        const bool wantGunMask = readableDepth && config_.gunMaskDistanceMeters > 0.01f &&
                                 effectiveDepthInverted == sourceCam.depthInverted &&
                                 std::fabs(sourceCam.viewToClip.m[11] - 1.0f) < 1e-3f &&
                                 std::fabs(sourceCam.viewToClip.m[14]) > 1e-6f;
        const float nearestDepth =
            wantGunMask ? (sourceCam.viewToClip.m[10] + sourceCam.viewToClip.m[14] / config_.gunMaskDistanceMeters)
                        : 0.0f;
        const float invFlag = effectiveDepthInverted ? 1.0f : 0.0f;
        const float useGunFlag = wantGunMask ? 1.0f : 0.0f;
        const float maskThreshold = 0.62f;
        uint32_t depthSubW = 0u;
        uint32_t depthSubH = 0u;
        if (wantGunMask)
        {
            const DepthSnapshot& d = *activeDepth;
            depthSubW = (depthW > 0u && depthW <= d.width) ? depthW : d.width;
            depthSubH = (depthH > 0u && depthH <= d.height) ? depthH : d.height;
        }

        D3D12_CPU_DESCRIPTOR_HANDLE maskCpu {};
        D3D12_GPU_DESCRIPTOR_HANDLE maskGpu {};
        d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotTemporalMaskOff, maskCpu, maskGpu,
                                    descInc);
        d3d12::writeTex2DSrv(device_, temporalHudConf_[writeIdx], DXGI_FORMAT_R8_UNORM, maskCpu);
        maskCpu.ptr += descInc;
        if (wantGunMask)
        {
            d3d12::writeTex2DSrv(device_, activeDepth->tex, static_cast<DXGI_FORMAT>(activeDepth->format), maskCpu);
        }
        else
        {
            d3d12::writeTex2DSrv(device_, temporalHudConf_[writeIdx], DXGI_FORMAT_R8_UNORM, maskCpu);
        }
        maskCpu.ptr += descInc;
        d3d12::writeTex2DUav(device_, noWarpMaskTex_, DXGI_FORMAT_R8_UNORM, maskCpu);

        d3d12::BarrierBatch<4> betweenBarriers;
        betweenBarriers.transition(cmdList_, temporalHudConf_[writeIdx], D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        betweenBarriers.transition(cmdList_, noWarpMaskTex_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        betweenBarriers.flush(cmdList_);
        cmdList_->SetComputeRootSignature(temporalHudMaskRootSig_);
        cmdList_->SetPipelineState(temporalHudMaskPso_);

        uint32_t maskConsts[8] {};
        maskConsts[0] = width;
        maskConsts[1] = height;
        maskConsts[2] = depthSubW;
        maskConsts[3] = depthSubH;
        std::memcpy(&maskConsts[4], &nearestDepth, sizeof(float));
        std::memcpy(&maskConsts[5], &invFlag, sizeof(float));
        std::memcpy(&maskConsts[6], &useGunFlag, sizeof(float));
        std::memcpy(&maskConsts[7], &maskThreshold, sizeof(float));
        cmdList_->SetComputeRoot32BitConstants(0, 8, maskConsts, 0);
        cmdList_->SetComputeRootDescriptorTable(1, maskGpu);
        cmdList_->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        d3d12::pushTransition(cmdList_, noWarpMaskTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        outMask = noWarpMaskTex_;
        outMaskW = width;
        outMaskH = height;
        status_.temporalHudActive = true;
        status_.gunMaskActive = wantGunMask;
        outUpdatePrevBackbuffer = true;
        outNextTemporalPing = writeIdx;
        return;
    }

    const DepthSnapshot* activeDepth = (depthSlot >= 0) ? &depthSnapshotAt(depthSlot, depthFromUpscaler) : nullptr;
    if (config_.gunMaskDistanceMeters > 0.01f && effectiveDepthInverted == sourceCam.depthInverted && !hostFgActive &&
        !fgPhase.isGenerated && fgPhase.multiplier == 1u && activeDepth != nullptr && activeDepth->valid &&
        activeDepth->tex != nullptr && activeDepth->frameId == targetFrameId && gunMaskPso_ && gunMaskRootSig_ &&
        auxHeap_ && std::fabs(sourceCam.viewToClip.m[11] - 1.0f) < 1e-3f &&
        std::fabs(sourceCam.viewToClip.m[14]) > 1e-6f)
    {
        const DepthSnapshot& d = *activeDepth;
        if ((d.format == static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT) ||
             d.format == static_cast<uint32_t>(DXGI_FORMAT_R16_UNORM)) &&
            ensureGunMaskTexture(d.width, d.height))
        {
            const uint32_t dispatchW = (depthW > 0u && depthW <= d.width) ? depthW : d.width;
            const uint32_t dispatchH = (depthH > 0u && depthH <= d.height) ? depthH : d.height;
            D3D12_CPU_DESCRIPTOR_HANDLE maskCpu {};
            D3D12_GPU_DESCRIPTOR_HANDLE maskGpu {};
            UINT descInc = 0;
            d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotTemporalMaskOff, maskCpu,
                                        maskGpu, descInc);
            d3d12::writeTex2DSrv(device_, d.tex, static_cast<DXGI_FORMAT>(d.format), maskCpu);
            maskCpu.ptr += descInc;
            d3d12::writeTex2DUav(device_, noWarpMaskTex_, DXGI_FORMAT_R8_UNORM, maskCpu);

            const float nearestDepth =
                sourceCam.viewToClip.m[10] + sourceCam.viewToClip.m[14] / config_.gunMaskDistanceMeters;
            d3d12::pushTransition(cmdList_, noWarpMaskTex_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
            cmdList_->SetDescriptorHeaps(1, heaps);
            cmdList_->SetComputeRootSignature(gunMaskRootSig_);
            cmdList_->SetPipelineState(gunMaskPso_);

            uint32_t maskConsts[4] {};
            maskConsts[0] = dispatchW;
            maskConsts[1] = dispatchH;
            std::memcpy(&maskConsts[2], &nearestDepth, sizeof(float));
            const float invFlag = effectiveDepthInverted ? 1.0f : 0.0f;
            std::memcpy(&maskConsts[3], &invFlag, sizeof(float));
            cmdList_->SetComputeRoot32BitConstants(0, 4, maskConsts, 0);
            cmdList_->SetComputeRootDescriptorTable(1, maskGpu);
            cmdList_->Dispatch((dispatchW + 7u) / 8u, (dispatchH + 7u) / 8u, 1u);

            d3d12::pushTransition(cmdList_, noWarpMaskTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            outMask = noWarpMaskTex_;
            outMaskW = dispatchW;
            outMaskH = dispatchH;
            status_.gunMaskActive = true;
        }
    }
}

void FrameWarpEngine::dispatchCharacterMaskPass(uint32_t presentSlotIdx, uint32_t targetFrameId, int depthSlot,
                                                bool depthFromUpscaler, int mvSlot, ID3D12Resource* depthTex,
                                                uint32_t depthW, uint32_t depthH, bool hostFgActive,
                                                const FgPresentPhase& fgPhase, const CameraConstants& sourceCam,
                                                ID3D12Resource*& inOutMask, uint32_t& inOutMaskW, uint32_t& inOutMaskH,
                                                int& outUsedMvSlot)
{
    outUsedMvSlot = -1;
    if (!config_.thirdPersonCharMask)
    {
        retireCharacterMaskTexture();
        return;
    }

    FrameSlot& slot = slots_[presentSlotIdx];
    const DepthSnapshot* activeDepth = (depthSlot >= 0) ? &depthSnapshotAt(depthSlot, depthFromUpscaler) : nullptr;
    const bool effectiveDepthInverted =
        d3d12::resolveDepthInverted(sourceCam.depthInverted, config_.depthInvertedOverride);
    if (hostFgActive || fgPhase.isGenerated || fgPhase.multiplier != 1u || activeDepth == nullptr ||
        !activeDepth->valid || !activeDepth->tex || activeDepth->frameId != targetFrameId || !depthTex ||
        effectiveDepthInverted != sourceCam.depthInverted || !charMaskPso_ || !charMaskRootSig_ || !auxHeap_ ||
        !slot.charMaskCbBuf || !slot.charMaskCbMap ||
        (activeDepth->format != static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT) &&
         activeDepth->format != static_cast<uint32_t>(DXGI_FORMAT_R16_UNORM)) ||
        std::fabs(sourceCam.viewToClip.m[11] - 1.0f) >= 1e-3f || std::fabs(sourceCam.viewToClip.m[14]) <= 1e-6f)
    {
        return;
    }

    const float pivotDist =
        (config_.thirdPersonPivotMeters >= 0.4f) ? config_.thirdPersonPivotMeters : status_.detectedPivotMeters;
    const DepthSnapshot& d = *activeDepth;
    const uint32_t dSubW = (depthW > 0u && depthW <= d.width) ? depthW : d.width;
    const uint32_t dSubH = (depthH > 0u && depthH <= d.height) ? depthH : d.height;
    const bool useHalfRes = (!inOutMask && dSubW >= 640u && dSubH >= 360u);
    const uint32_t outMaskW = inOutMask ? inOutMaskW : (useHalfRes ? ((dSubW + 1u) / 2u) : dSubW);
    const uint32_t outMaskH = inOutMask ? inOutMaskH : (useHalfRes ? ((dSubH + 1u) / 2u) : dSubH);
    if (pivotDist < 0.4f || outMaskW == 0u || outMaskH == 0u || !ensureCharacterMaskTexture(outMaskW, outMaskH))
        return;

    const Vec3 zeroPos { 0.0f, 0.0f, 0.0f };
    Mat4 toPrevClip = math::mat4Identity();
    bool hasMvForCharMask = false;
    int charMvSlot = -1;
    if (mvSlot >= 0 && mvSlot < static_cast<int>(kSnapshotSlots) && mvRing_[mvSlot].valid && mvRing_[mvSlot].tex &&
        mvRing_[mvSlot].frameId == targetFrameId)
    {
        charMvSlot = mvSlot;
    }
    else
    {
        const uint32_t mvRingSlot = targetFrameId % kSnapshotSlots;
        if (mvRing_[mvRingSlot].valid && mvRing_[mvRingSlot].tex && mvRing_[mvRingSlot].frameId == targetFrameId)
            charMvSlot = static_cast<int>(mvRingSlot);
        else if (lastUpscalerMvSlot_ >= 0 && lastUpscalerMvSlot_ < static_cast<int>(kSnapshotSlots) &&
                 mvRing_[lastUpscalerMvSlot_].valid && mvRing_[lastUpscalerMvSlot_].tex &&
                 mvRing_[lastUpscalerMvSlot_].frameId == targetFrameId)
            charMvSlot = lastUpscalerMvSlot_;
    }
    CameraConstants prevCam {};
    CameraConstants curCam {};
    if (charMvSlot >= 0 && cameraTracker_.findCameraPair(targetFrameId, prevCam, curCam))
    {
        const Mat4 curW2V = math::buildWorldToView(zeroPos, curCam.right, curCam.up, curCam.fwd,
                                                   math::isRightHandedViewToClip(curCam.viewToClip));
        const Vec3 prevPosRel = math::vec3Sub(prevCam.pos, curCam.pos);
        const Mat4 prevW2V = math::buildWorldToView(prevPosRel, prevCam.right, prevCam.up, prevCam.fwd,
                                                    math::isRightHandedViewToClip(prevCam.viewToClip));
        const Mat4 vpCur = math::mat4Mul(curW2V, curCam.viewToClip);
        const Mat4 vpPrev = math::mat4Mul(prevW2V, prevCam.viewToClip);
        Mat4 invVpCur {};
        if (math::mat4Inverse(vpCur, invVpCur))
        {
            toPrevClip = math::mat4Mul(invVpCur, vpPrev);
            hasMvForCharMask = true;
            outUsedMvSlot = charMvSlot;
        }
    }
    std::memcpy(slot.charMaskCbMap, toPrevClip.m, sizeof(toPrevClip.m));

    D3D12_CPU_DESCRIPTOR_HANDLE cpu {};
    D3D12_GPU_DESCRIPTOR_HANDLE charGpu {};
    UINT descInc = 0;
    d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotCharMaskOff, cpu, charGpu, descInc);

    const DXGI_FORMAT depthFmt = static_cast<DXGI_FORMAT>(d.format);
    d3d12::writeTex2DSrv(device_, depthTex, depthFmt, cpu);

    cpu.ptr += descInc;
    if (hasMvForCharMask)
    {
        d3d12::writeTex2DSrv(device_, mvRing_[charMvSlot].tex,
                             d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(mvRing_[charMvSlot].format)), cpu);
    }
    else
    {
        d3d12::writeTex2DSrv(device_, depthTex, depthFmt, cpu);
    }

    cpu.ptr += descInc;
    const bool hasExisting = (inOutMask != nullptr);
    if (hasExisting)
        d3d12::writeTex2DSrv(device_, inOutMask, DXGI_FORMAT_R8_UNORM, cpu);
    else
        d3d12::writeTex2DSrv(device_, depthTex, depthFmt, cpu);

    cpu.ptr += descInc;
    d3d12::writeTex2DUav(device_, characterMaskTex_, DXGI_FORMAT_R8_UNORM, cpu);

    d3d12::pushTransition(cmdList_, characterMaskTex_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
    cmdList_->SetDescriptorHeaps(1, heaps);
    cmdList_->SetComputeRootSignature(charMaskRootSig_);
    cmdList_->SetPipelineState(charMaskPso_);
    cmdList_->SetComputeRootConstantBufferView(0, slot.charMaskCbBuf->GetGPUVirtualAddress());

    const float projM10 = sourceCam.viewToClip.m[10];
    const float projM14 = sourceCam.viewToClip.m[14];
    const float mvScaleX = hasMvForCharMask ? mvRing_[charMvSlot].mvScaleX : 1.0f;
    const float mvScaleY = hasMvForCharMask ? mvRing_[charMvSlot].mvScaleY : 1.0f;
    const float hasMvFlag = hasMvForCharMask ? 1.0f : 0.0f;
    const float hasExFlag = hasExisting ? 1.0f : 0.0f;
    const float dilation = useHalfRes ? 1.0f : 2.0f;
    uint32_t cmConsts[16] {};
    cmConsts[0] = outMaskW;
    cmConsts[1] = outMaskH;
    cmConsts[2] = dSubW;
    cmConsts[3] = dSubH;
    cmConsts[4] = hasMvForCharMask ? mvRing_[charMvSlot].mvW : 0u;
    cmConsts[5] = hasMvForCharMask ? mvRing_[charMvSlot].mvH : 0u;
    cmConsts[6] = hasExisting ? inOutMaskW : 0u;
    cmConsts[7] = hasExisting ? inOutMaskH : 0u;
    std::memcpy(&cmConsts[8], &projM10, sizeof(float));
    std::memcpy(&cmConsts[9], &projM14, sizeof(float));
    std::memcpy(&cmConsts[10], &pivotDist, sizeof(float));
    std::memcpy(&cmConsts[11], &mvScaleX, sizeof(float));
    std::memcpy(&cmConsts[12], &mvScaleY, sizeof(float));
    std::memcpy(&cmConsts[13], &hasMvFlag, sizeof(float));
    std::memcpy(&cmConsts[14], &hasExFlag, sizeof(float));
    std::memcpy(&cmConsts[15], &dilation, sizeof(float));
    cmdList_->SetComputeRoot32BitConstants(1, 16, cmConsts, 0);
    cmdList_->SetComputeRootDescriptorTable(2, charGpu);
    cmdList_->Dispatch((outMaskW + 15u) / 16u, (outMaskH + 15u) / 16u, 1u);
    d3d12::pushTransition(cmdList_, characterMaskTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    inOutMask = characterMaskTex_;
    inOutMaskW = outMaskW;
    inOutMaskH = outMaskH;
    status_.charMaskActive = true;
}

bool FrameWarpEngine::dispatchMvProbePass(uint32_t presentSlotIdx, int depthSlot, bool depthFromUpscaler, int mvSlot,
                                          bool useUniversalPath)
{
    FrameSlot& slot = slots_[presentSlotIdx];
    if (!useUniversalPath || mvSlot < 0 || mvRing_[mvSlot].probed || !mvProbePso_ || !mvProbeRootSig_ || !auxHeap_ ||
        !slot.mvProbeReadback || !slot.mvProbeMap || !ensureMvProbeTexture())
    {
        return false;
    }

    const MvSnapshot& mvSnap = mvRing_[mvSlot];
    const DepthSnapshot& probeDepth = upscalerDepthRing_[mvSlot];
    const bool probeHasDepth = depthFromUpscaler && (depthSlot == mvSlot) && probeDepth.valid &&
                               probeDepth.tex != nullptr && probeDepth.frameId == mvSnap.frameId &&
                               (probeDepth.format == static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT) ||
                                probeDepth.format == static_cast<uint32_t>(DXGI_FORMAT_R16_UNORM));
    const float hasDepthFlag = probeHasDepth ? 1.0f : 0.0f;

    D3D12_CPU_DESCRIPTOR_HANDLE cpu {};
    D3D12_GPU_DESCRIPTOR_HANDLE probeGpu {};
    UINT descInc = 0;
    d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotMvProbeOff, cpu, probeGpu, descInc);
    const DXGI_FORMAT mvFmt = d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(mvSnap.format));
    d3d12::writeTex2DSrv(device_, mvSnap.tex, mvFmt, cpu);
    cpu.ptr += descInc;
    if (probeHasDepth)
        d3d12::writeTex2DSrv(device_, probeDepth.tex, static_cast<DXGI_FORMAT>(probeDepth.format), cpu);
    else
        d3d12::writeTex2DSrv(device_, mvSnap.tex, mvFmt, cpu);
    cpu.ptr += descInc;
    d3d12::writeTex2DUav(device_, mvProbeTex_, DXGI_FORMAT_R32G32B32A32_FLOAT, cpu);

    d3d12::pushTransition(cmdList_, mvProbeTex_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
    cmdList_->SetDescriptorHeaps(1, heaps);
    cmdList_->SetComputeRootSignature(mvProbeRootSig_);
    cmdList_->SetPipelineState(mvProbePso_);

    uint32_t probeConsts[8] {};
    probeConsts[0] = mvSnap.mvW;
    probeConsts[1] = mvSnap.mvH;
    probeConsts[2] = probeHasDepth ? probeDepth.depthW : 0u;
    probeConsts[3] = probeHasDepth ? probeDepth.depthH : 0u;
    std::memcpy(&probeConsts[4], &mvSnap.mvScaleX, sizeof(float));
    std::memcpy(&probeConsts[5], &mvSnap.mvScaleY, sizeof(float));
    std::memcpy(&probeConsts[6], &hasDepthFlag, sizeof(float));
    cmdList_->SetComputeRoot32BitConstants(0, 8, probeConsts, 0);
    cmdList_->SetComputeRootDescriptorTable(1, probeGpu);
    cmdList_->Dispatch(1u, 1u, 1u);

    d3d12::pushTransition(cmdList_, mvProbeTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION rbDst {};
    rbDst.pResource = slot.mvProbeReadback;
    rbDst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    rbDst.PlacedFootprint.Offset = 0;
    rbDst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    rbDst.PlacedFootprint.Footprint.Width = 8u;
    rbDst.PlacedFootprint.Footprint.Height = 8u;
    rbDst.PlacedFootprint.Footprint.Depth = 1u;
    rbDst.PlacedFootprint.Footprint.RowPitch = d3d12::kMvProbeRowPitch;
    D3D12_TEXTURE_COPY_LOCATION rbSrc {};
    rbSrc.pResource = mvProbeTex_;
    rbSrc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    rbSrc.SubresourceIndex = 0;
    cmdList_->CopyTextureRegion(&rbDst, 0, 0, 0, &rbSrc, nullptr);
    d3d12::pushTransition(cmdList_, mvProbeTex_, D3D12_RESOURCE_STATE_COPY_SOURCE,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    slot.mvProbeW = mvSnap.mvW;
    slot.mvProbeH = mvSnap.mvH;
    slot.mvProbeFovYRad = mvSnap.fovYRad;
    slot.mvProbeAspect = mvSnap.aspect;
    slot.mvProbeDepthInverted = d3d12::resolveDepthInverted(mvSnap.depthInverted, config_.depthInvertedOverride);
    slot.mvProbeHasDepth = probeHasDepth;
    slot.mvProbeDeltaConsumedX = mvSnap.deltaConsumedX;
    slot.mvProbeDeltaConsumedY = mvSnap.deltaConsumedY;
    slot.mvProbeDeltaArrivedX = mvSnap.deltaArrivedX;
    slot.mvProbeDeltaArrivedY = mvSnap.deltaArrivedY;
    slot.mvProbeDtUs = mvSnap.dtUs;
    return true;
}

void FrameWarpEngine::dispatchMirrorPadPasses(uint32_t presentSlotIdx, uint32_t width, uint32_t height,
                                              uint32_t bbComparableFmt, float scaleX, float scaleY,
                                              ID3D12Resource* colourForWarp, bool useHudPairThisFrame, int depthSlot,
                                              bool depthFromUpscaler, ID3D12Resource* depthTex, uint32_t depthSubW,
                                              uint32_t depthSubH, ID3D12Resource* noWarpMaskForEval, uint32_t maskW,
                                              uint32_t maskH)
{
    const DXGI_FORMAT bbFmt = static_cast<DXGI_FORMAT>(bbComparableFmt);
    ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
    cmdList_->SetDescriptorHeaps(1, heaps);

    struct MirrorPadPair
    {
        uint32_t pairIndex;
        bool isRgba;
        ID3D12Resource* srcRes;
        DXGI_FORMAT srcFmt;
        ID3D12Resource* dstRes;
        DXGI_FORMAT dstFmt;
        uint32_t srcW;
        uint32_t srcH;
        uint32_t dstW;
        uint32_t dstH;
        float zeroOutside;
    };

    MirrorPadPair pairs[5] {};
    uint32_t pairCount = 0u;
    pairs[pairCount++] = { 0u,     true,     colourForWarp, bbFmt, paddedColourTex_, bbFmt, width,
                           height, paddedW_, paddedH_,      0.0f };
    if (useHudPairThisFrame)
    {
        pairs[pairCount++] = { 1u,     true,     colourCopy_, bbFmt, paddedBackbufferTex_, bbFmt, width,
                               height, paddedW_, paddedH_,    0.0f };
        pairs[pairCount++] = { 2u,
                               true,
                               uiColorAlphaTex_,
                               DXGI_FORMAT_R8G8B8A8_UNORM,
                               paddedUiTex_,
                               DXGI_FORMAT_R8G8B8A8_UNORM,
                               width,
                               height,
                               paddedW_,
                               paddedH_,
                               1.0f };
    }
    const DepthSnapshot& d = depthSnapshotAt(depthSlot, depthFromUpscaler);
    pairs[pairCount++] = { 3u,
                           false,
                           depthTex,
                           static_cast<DXGI_FORMAT>(d.format),
                           paddedDepthTex_,
                           DXGI_FORMAT_R32_FLOAT,
                           depthSubW,
                           depthSubH,
                           paddedDepthW_,
                           paddedDepthH_,
                           0.0f };
    if (noWarpMaskForEval)
    {
        pairs[pairCount++] = { 4u,
                               false,
                               noWarpMaskForEval,
                               DXGI_FORMAT_R8_UNORM,
                               paddedNoWarpMaskTex_,
                               DXGI_FORMAT_R8_UNORM,
                               maskW,
                               maskH,
                               paddedW_,
                               paddedH_,
                               1.0f };
    }

    // Batch all independent SRV->UAV transitions before dispatching and UAV->SRV after.
    d3d12::BarrierBatch<8> padBarriers;
    for (uint32_t i = 0u; i < pairCount; ++i)
    {
        padBarriers.transition(cmdList_, pairs[i].dstRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    padBarriers.flush(cmdList_);

    for (uint32_t i = 0u; i < pairCount; ++i)
    {
        const MirrorPadPair& p = pairs[i];
        D3D12_CPU_DESCRIPTOR_HANDLE cpu {};
        D3D12_GPU_DESCRIPTOR_HANDLE gpu {};
        UINT descInc = 0;
        d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotMirrorPadOff + p.pairIndex * 2u, cpu,
                                    gpu, descInc);
        d3d12::writeTex2DSrv(device_, p.srcRes, p.srcFmt, cpu);
        cpu.ptr += descInc;
        d3d12::writeTex2DUav(device_, p.dstRes, p.dstFmt, cpu);

        cmdList_->SetComputeRootSignature(p.isRgba ? mirrorPadRgbaRootSig_ : mirrorPadRRootSig_);
        cmdList_->SetPipelineState(p.isRgba ? mirrorPadRgbaPso_ : mirrorPadRPso_);
        uint32_t consts[8] {};
        consts[0] = p.srcW;
        consts[1] = p.srcH;
        consts[2] = p.dstW;
        consts[3] = p.dstH;
        std::memcpy(&consts[4], &scaleX, sizeof(float));
        std::memcpy(&consts[5], &scaleY, sizeof(float));
        std::memcpy(&consts[6], &p.zeroOutside, sizeof(float));
        cmdList_->SetComputeRoot32BitConstants(0, 8, consts, 0);
        cmdList_->SetComputeRootDescriptorTable(1, gpu);
        cmdList_->Dispatch((p.dstW + 7u) / 8u, (p.dstH + 7u) / 8u, 1u);
    }

    for (uint32_t i = 0u; i < pairCount; ++i)
    {
        padBarriers.transition(cmdList_, pairs[i].dstRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    padBarriers.flush(cmdList_);
}

bool FrameWarpEngine::dispatchEdgeBlurPass(uint32_t presentSlotIdx, ID3D12Resource* backbuffer, uint32_t width,
                                           uint32_t height, uint32_t bbFormat, uint32_t bbComparableFmt,
                                           bool depthInverted, bool useHudPairThisFrame, bool& inOutUiMaskInSrvState,
                                           ID3D12Resource* noWarpMaskForEval, uint32_t maskW, uint32_t maskH)
{
    if (!config_.edgeBlur || config_.edgeBlurStrength <= 0.01f || !edgeBlurPso_ || !edgeBlurRootSig_ || !auxHeap_ ||
        !ensureEdgeBlurTexture(width, height, bbFormat))
    {
        return false;
    }

    d3d12::BarrierBatch<4> preDispatchBarriers;
    const bool bindCover = useHudPairThisFrame && uiColorAlphaTex_ != nullptr;
    if (bindCover && !inOutUiMaskInSrvState)
    {
        preDispatchBarriers.transition(cmdList_, uiColorAlphaTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        inOutUiMaskInSrvState = true;
    }
    preDispatchBarriers.transition(cmdList_, outputTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    preDispatchBarriers.transition(cmdList_, edgeBlurTex_, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    preDispatchBarriers.flush(cmdList_);

    FrameSlot& slot = slots_[presentSlotIdx];
    ID3D12DescriptorHeap* heaps[] = { auxHeap_ };
    cmdList_->SetDescriptorHeaps(1, heaps);
    cmdList_->SetComputeRootSignature(edgeBlurRootSig_);
    cmdList_->SetPipelineState(edgeBlurPso_);
    cmdList_->SetComputeRootConstantBufferView(0, slot.matrixBuf->GetGPUVirtualAddress());

    D3D12_CPU_DESCRIPTOR_HANDLE eCpu {};
    D3D12_GPU_DESCRIPTOR_HANDLE blurGpu {};
    UINT descInc = 0;
    d3d12::auxDescriptorHandles(device_, auxHeap_, presentSlotIdx, d3d12::kSlotEdgeBlurOff, eCpu, blurGpu, descInc);

    const DXGI_FORMAT bbFmt = static_cast<DXGI_FORMAT>(bbComparableFmt);
    d3d12::writeTex2DSrv(device_, outputTex_, bbFmt, eCpu);
    eCpu.ptr += descInc;
    if (bindCover)
        d3d12::writeTex2DSrv(device_, uiColorAlphaTex_, DXGI_FORMAT_R8G8B8A8_UNORM, eCpu);
    else
        d3d12::writeTex2DSrv(device_, outputTex_, bbFmt, eCpu);
    eCpu.ptr += descInc;
    if (noWarpMaskForEval)
        d3d12::writeTex2DSrv(device_, noWarpMaskForEval, DXGI_FORMAT_R8_UNORM, eCpu);
    else
        d3d12::writeTex2DSrv(device_, outputTex_, bbFmt, eCpu);
    eCpu.ptr += descInc;
    d3d12::writeTex2DUav(device_, edgeBlurTex_,
                         d3d12::makeReadableColorFormat(static_cast<DXGI_FORMAT>(edgeBlurFormat_)), eCpu);

    const float farZ = depthInverted ? 0.0f : 1.0f;
    const float strength = std::clamp(config_.edgeBlurStrength, 0.1f, 1.5f);
    const float hasCover = useHudPairThisFrame ? 1.0f : 0.0f;
    const float hasMask = noWarpMaskForEval ? 1.0f : 0.0f;
    const float mWf = static_cast<float>(noWarpMaskForEval ? maskW : 0u);
    const float mHf = static_cast<float>(noWarpMaskForEval ? maskH : 0u);
    uint32_t blurConsts[8] {};
    blurConsts[0] = width;
    blurConsts[1] = height;
    std::memcpy(&blurConsts[2], &farZ, sizeof(float));
    std::memcpy(&blurConsts[3], &strength, sizeof(float));
    std::memcpy(&blurConsts[4], &hasCover, sizeof(float));
    std::memcpy(&blurConsts[5], &hasMask, sizeof(float));
    std::memcpy(&blurConsts[6], &mWf, sizeof(float));
    std::memcpy(&blurConsts[7], &mHf, sizeof(float));
    cmdList_->SetComputeRoot32BitConstants(1, 8, blurConsts, 0);
    cmdList_->SetComputeRootDescriptorTable(2, blurGpu);
    cmdList_->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);

    d3d12::BarrierBatch<4> preCopyBarriers;
    preCopyBarriers.transition(cmdList_, edgeBlurTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_COPY_SOURCE);
    preCopyBarriers.transition(cmdList_, outputTex_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    preCopyBarriers.transition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    preCopyBarriers.flush(cmdList_);
    cmdList_->CopyResource(backbuffer, edgeBlurTex_);
    d3d12::pushTransition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    return true;
}

} // namespace reflex2

#endif // _WIN32
