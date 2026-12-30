#pragma once

#include "reflex2/camera_tracker.h"
#include "reflex2/draw_ahead.h"
#include "reflex2/engine_policy.h"
#include "reflex2/fg_cadence.h"
#include "reflex2/latewarp_ngx.h"
#include "reflex2/mv_camera.h"
#include "reflex2/raw_input.h"
#include "reflex2/temporal_hud.h"
#include "reflex2/types.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <d3d12.h>
#else
struct ID3D12CommandAllocator;
struct ID3D12CommandQueue;
struct ID3D12DescriptorHeap;
struct ID3D12Fence;
struct ID3D12GraphicsCommandList;
struct ID3D12PipelineState;
struct ID3D12QueryHeap;
struct ID3D12RootSignature;
#endif

namespace reflex2
{

// High-level D3D12 in-place Frame Warp orchestrator for OptiScaler.
// Hooks feed Streamline constants, markers, and resource tags; onBeforePresent executes
// NVIDIA Reflex 2 Frame Warp cleanly on the game's present queue before Present().
class FrameWarpEngine
{
  public:
    static constexpr uint32_t kSnapshotSlots = 4;
    static constexpr uint32_t kPresentSlots = 4;
    static constexpr uint64_t kRetireAfterPresents = 60;

    FrameWarpEngine() = default;
    ~FrameWarpEngine();

    FrameWarpEngine(const FrameWarpEngine&) = delete;
    FrameWarpEngine& operator=(const FrameWarpEngine&) = delete;

    bool initialize(ID3D12Device* device, const NgxD3D12Callbacks& ngx, const std::wstring& latewarpDir,
                    const std::wstring& logDir = L"", bool startOwnRawInput = true);
    void shutdown();
    bool isInitialized() const;

    void onRawMouseDelta(int32_t dx, int32_t dy);
    uint64_t onRawMouseArrived(int32_t dx, int32_t dy);
    void onRawMouseConsumed(uint64_t seq, int64_t leadTotalX = 0, int64_t leadTotalY = 0);
    uint64_t currentRawMouseSeq() const;

    // Draw Ahead lead prediction (safe to call from the Raw Input thread without waiting on GPU).
    void computeDrawAheadPacketDelta(int32_t rawDx, int32_t rawDy, int32_t& outAddDx, int32_t& outAddDy,
                                     int64_t& outLeadTotalX, int64_t& outLeadTotalY);
    bool pollDrawAheadSettle(int32_t& outSettleDx, int32_t& outSettleDy, int64_t& outLeadTotalX,
                             int64_t& outLeadTotalY);
    void resetDrawAheadLead();
    // Pauses Draw Ahead lead injection without changing warp pause status, skip counters, or tracked lead totals.
    void pauseDrawAhead();

    void setConfig(const WarpConfig& cfg);
    WarpConfig config() const;
    WarpStatus status() const;
    void setHostFrameGenActive(bool active);
    void setLogCallback(LogCallback callback, void* userContext = nullptr);

    // Called from Streamline slSetConstants hook.
    void onStreamlineConstants(const CameraConstants& cam);

    // Called from Streamline slReflexSetMarker / slPCLSetMarker hooks.
    void onSimulationStart(uint32_t frameId);
    void onSimulationEnd(uint32_t frameId);
    void onPresentStart(uint32_t frameId);

    // Called when a non-WM_INPUT API (e.g. DirectInput8 GetDeviceState/GetDeviceData)
    // reads mouse input for the upcoming frame, establishing the simulation-start anchor
    // for Universal (MV) mode when Streamline/Reflex markers are unavailable.
    void onGameMouseRead();

    // Called from Streamline slSetTag / slSetTagForFrame hook.
    void onStreamlineResources(ID3D12Resource* depth, uint32_t depthW, uint32_t depthH, ID3D12Resource* hudless,
                               uint32_t hudlessW, uint32_t hudlessH, uint32_t depthState = 0, uint32_t hudlessState = 0,
                               uint32_t frameId = 0, ID3D12GraphicsCommandList* cmdList = nullptr,
                               uint32_t depthLifecycle = 0, uint32_t hudlessLifecycle = 0);

    // Called from Streamline slEvaluateFeature hook (DLSS / DLSS-RR) to snapshot tagged resources
    // if they were not already copied during slSetTagForFrame.
    void onStreamlineEvaluate(uint32_t frameId, ID3D12GraphicsCommandList* cmdList);

    // Called from OptiScaler's unified DX12 upscaler path (DLSS / DLSS-RR / FSR / XeSS)
    // for non-Streamline games. Only performs barrier + CopyTextureRegion on cmdList.
    void onUpscalerInputs(const UpscalerFrameInputs& in, ID3D12GraphicsCommandList* cmdList);

    // Called right before SwapChain::Present() with backbuffer in PRESENT state.
    // Leaves backbuffer in PRESENT state on return.
    bool onBeforePresent(ID3D12CommandQueue* queue, ID3D12Resource* backbuffer, uint32_t frameId);

    CameraTracker& cameraTracker() { return cameraTracker_; }
    RawMouseInput& rawInput() { return rawInput_; }

  private:
    struct FrameSlot
    {
        ID3D12CommandAllocator* alloc = nullptr;
        ID3D12Resource* matrixBuf = nullptr;
        uint8_t* matrixMap = nullptr;
        ID3D12Resource* temporalMatrixBuf = nullptr;
        uint8_t* temporalMatrixMap = nullptr;
        ID3D12Resource* charMaskCbBuf = nullptr;
        uint8_t* charMaskCbMap = nullptr;
        ID3D12Resource* mvProbeReadback = nullptr;
        uint8_t* mvProbeMap = nullptr;
        uint64_t mvProbeFenceValue = 0;
        uint32_t mvProbeW = 0;
        uint32_t mvProbeH = 0;
        float mvProbeFovYRad = 0.0f;
        float mvProbeAspect = 16.0f / 9.0f;
        bool mvProbeDepthInverted = true;
        bool mvProbeHasDepth = false;
        int32_t mvProbeDeltaConsumedX = 0;
        int32_t mvProbeDeltaConsumedY = 0;
        int32_t mvProbeDeltaArrivedX = 0;
        int32_t mvProbeDeltaArrivedY = 0;
        uint64_t mvProbeDtUs = 0;
        bool mvProbePending = false;
        uint32_t timestampBaseIndex = 0;
        uint64_t timestampFreqHz = 0;
        bool timestampPending = false;
        uint64_t fenceValue = 0;
    };

    struct DepthSnapshot
    {
        ID3D12Resource* tex = nullptr;
        ID3D12Resource* rawTex = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 0;
        uint32_t rawFormat = 0;
        uint32_t rawSrvFormat = 0;
        uint32_t frameId = 0;
        uint32_t depthW = 0;
        uint32_t depthH = 0;
        uint64_t timestampUs = 0;
        uint64_t inFlightFenceValue = 0;
        bool needsExtract = false;
        bool extracted = false;
        bool valid = false;
    };

    struct HudlessSnapshot
    {
        ID3D12Resource* tex = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 0;
        uint32_t frameId = 0;
        uint64_t timestampUs = 0;
        uint64_t inFlightFenceValue = 0;
        bool valid = false;
    };

    struct MvSnapshot
    {
        ID3D12Resource* tex = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 0;
        uint32_t frameId = 0;
        uint32_t mvW = 0;
        uint32_t mvH = 0;
        float mvScaleX = 1.0f;
        float mvScaleY = 1.0f;
        float fovYRad = 1.04719755f;
        float aspect = 16.0f / 9.0f;
        bool depthInverted = true;
        int32_t deltaConsumedX = 0;
        int32_t deltaConsumedY = 0;
        int32_t deltaArrivedX = 0;
        int32_t deltaArrivedY = 0;
        uint64_t dtUs = 0;
        uint64_t timestampUs = 0;
        uint64_t inFlightFenceValue = 0;
        bool valid = false;
        bool probed = false;
    };

    struct RetiredResource
    {
        ID3D12Resource* res = nullptr;
        uint64_t retireAtPresent = 0;
        uint64_t retireFenceValue = 0;
    };

    bool ensureCommandObjects();
    bool ensureTextures(uint32_t width, uint32_t height, uint32_t dxgiFormat);
    bool ensureUiColorAlphaTexture(uint32_t width, uint32_t height);
    bool ensureGunMaskTexture(uint32_t width, uint32_t height);
    bool ensureCharacterMaskTexture(uint32_t width, uint32_t height);
    void retireCharacterMaskTexture();
    bool ensureTemporalHudTextures(uint32_t width, uint32_t height, uint32_t dxgiFormat);
    bool ensureEdgeBlurTexture(uint32_t width, uint32_t height, uint32_t dxgiFormat);
    bool ensureMirrorPadTextures(uint32_t width, uint32_t height, uint32_t padPx, uint32_t dxgiFormat,
                                 uint32_t depthSubW, uint32_t depthSubH, bool needHudPair, bool needMask);
    void retireMirrorPadTextures();
    bool ensureDepthSnapshot(uint32_t slot, uint32_t width, uint32_t height, uint32_t readableFormat, uint32_t flags,
                             bool needsExtract = false, uint32_t rawFormat = 0, uint32_t rawSrvFormat = 0,
                             bool isUpscaler = false);
    DepthSnapshot& depthSnapshotAt(int slot, bool fromUpscaler)
    {
        return fromUpscaler ? upscalerDepthRing_[slot] : depthRing_[slot];
    }
    const DepthSnapshot& depthSnapshotAt(int slot, bool fromUpscaler) const
    {
        return fromUpscaler ? upscalerDepthRing_[slot] : depthRing_[slot];
    }
    bool ensureHudlessSnapshot(uint32_t slot, uint32_t width, uint32_t height, uint32_t rawFormat);
    bool ensureMvSnapshot(uint32_t slot, uint32_t width, uint32_t height, uint32_t readableFormat);
    bool ensureMvProbeTexture();
    bool snapshotDepthOnCmdList(ID3D12GraphicsCommandList* cmdList, uint32_t frameId, ID3D12Resource* src,
                                uint32_t srcW, uint32_t srcH, uint32_t srcState, bool isUpscaler = false);
    void snapshotHudlessOnCmdList(ID3D12GraphicsCommandList* cmdList, uint32_t frameId, ID3D12Resource* src,
                                  uint32_t srcState);
    void snapshotMvOnCmdList(ID3D12GraphicsCommandList* cmdList, const UpscalerFrameInputs& in, uint32_t slot,
                             int32_t dConsumedX, int32_t dConsumedY, int32_t dArrivedX, int32_t dArrivedY,
                             uint64_t dtUs);
    bool waitForGpuFence(uint64_t targetFence, uint32_t timeoutMs);
    bool isSnapshotSlotInFlight(uint64_t slotFenceValue) const;
    void markDeviceLost(const char* message);
    void completePendingLatencySample(bool waitedOnPreviousFence);
    void logFgWarpScaleIfChanged(uint64_t nowUs, float warpScale, float trustScale, float capScale, float ageScale,
                                 float effMult);
    bool dispatchDepthExtractPass(uint32_t presentSlotIdx, int depthSlot, bool depthFromUpscaler);
    bool dispatchHudCoverPass(uint32_t presentSlotIdx, uint32_t width, uint32_t height, uint32_t bbComparableFmt,
                              uint32_t targetFrameId, uint32_t snapSlot, bool hostFgActive,
                              const FgPresentPhase& fgPhase, ID3D12Resource*& outColourForWarp,
                              bool& inOutUiMaskInSrvState, int& outUsedHudlessSlot);
    void dispatchNoWarpMaskPass(uint32_t presentSlotIdx, uint32_t width, uint32_t height, uint32_t bbFormat,
                                uint32_t bbComparableFmt, uint32_t targetFrameId, int depthSlot, bool depthFromUpscaler,
                                uint32_t depthW, uint32_t depthH, bool depthInverted, bool streamlineDepthFresh,
                                bool useUniversalPath, bool hostFgActive, bool useHudPairThisFrame,
                                const FgPresentPhase& fgPhase, const CameraConstants& sourceCam,
                                ID3D12Resource*& outMask, uint32_t& outMaskW, uint32_t& outMaskH,
                                bool& outUpdatePrevBackbuffer, uint32_t& outNextTemporalPing);
    void dispatchCharacterMaskPass(uint32_t presentSlotIdx, uint32_t targetFrameId, int depthSlot,
                                   bool depthFromUpscaler, int mvSlot, ID3D12Resource* depthTex, uint32_t depthW,
                                   uint32_t depthH, bool hostFgActive, const FgPresentPhase& fgPhase,
                                   const CameraConstants& sourceCam, ID3D12Resource*& inOutMask, uint32_t& inOutMaskW,
                                   uint32_t& inOutMaskH, int& outUsedMvSlot);
    bool dispatchMvProbePass(uint32_t presentSlotIdx, int depthSlot, bool depthFromUpscaler, int mvSlot,
                             bool useUniversalPath);
    void submitMvProbeOnly(ID3D12CommandQueue* queue, int depthSlot, bool depthFromUpscaler, int mvSlot);
    void dispatchMirrorPadPasses(uint32_t presentSlotIdx, uint32_t width, uint32_t height, uint32_t bbComparableFmt,
                                 float scaleX, float scaleY, ID3D12Resource* colourForWarp, bool useHudPairThisFrame,
                                 int depthSlot, bool depthFromUpscaler, ID3D12Resource* depthTex, uint32_t depthSubW,
                                 uint32_t depthSubH, ID3D12Resource* noWarpMaskForEval, uint32_t maskW, uint32_t maskH);
    bool dispatchEdgeBlurPass(uint32_t presentSlotIdx, ID3D12Resource* backbuffer, uint32_t width, uint32_t height,
                              uint32_t bbFormat, uint32_t bbComparableFmt, bool depthInverted, bool useHudPairThisFrame,
                              bool& inOutUiMaskInSrvState, ID3D12Resource* noWarpMaskForEval, uint32_t maskW,
                              uint32_t maskH);
    void processCompletedMvProbes();
    bool ensureAuxPipelines();
    void setTaggedResource(ID3D12Resource*& slot, ID3D12Resource* incoming);
    void retireResource(ID3D12Resource* res, uint64_t delayPresents = kRetireAfterPresents);
    void flushRetiredResources(bool forceAll);
    void releaseD3D12Resources();
    void logMessage(LogLevel level, const char* message) const;

    CameraTracker cameraTracker_;
    TemporalHudTracker temporalHud_;
    FgCadenceTracker fgCadence_;
    FgWarpGateSmoother fgWarpGate_;
    RawMouseInput rawInput_;
    LatewarpSession latewarp_;

    mutable std::mutex stateMutex_;
    WarpConfig config_ {};
    WarpStatus status_ {};

    struct DrawAheadRuntimeState
    {
        float share = 0.0f;
        bool vertical = false;
        bool liveMouse = false;
        bool paused = true;
        bool yawTrusted = false;
        bool pitchTrusted = false;
        float signedYawDegPerCount = 0.0f;
        float signedPitchDegPerCount = 0.0f;
        float maxAngleDeg = 20.0f;
        float reachSec = 0.0f;
        float inputDelaySec = 0.0f;
        uint64_t lastWarpedUs = 0;
    };
    mutable std::mutex drawAheadMutex_;
    DrawAheadRuntimeState drawAheadState_ {};
    DrawAheadHand drawAheadHand_ {};
    int64_t drawAheadLeadX_ = 0;
    int64_t drawAheadLeadY_ = 0;
    float drawAheadReachEmaSec_ = 0.0f;

    struct SimLeadEntry
    {
        uint32_t frameId = 0;
        int64_t leadX = 0;
        int64_t leadY = 0;
        bool valid = false;
    };
    mutable std::mutex simLeadMutex_;
    SimLeadEntry simLeadRing_[CameraTracker::kSimStartRingSize] {};
    SimLeadEntry simEndLeadRing_[CameraTracker::kSimStartRingSize] {};

    bool loggedInputPhaseLock_ = false;
    InputAnchorPhase lastLoggedInputPhase_ = InputAnchorPhase::SimStart;
    uint32_t lastPhaseObservedFrameId_ = 0;
    bool hasLastPhaseObservedFrameId_ = false;

    CameraConstants prevCalibCam_ {};
    bool hasPrevCalibCam_ = false;
    uint64_t prevCalibTimestampUs_ = 0;
    bool hasSeenStreamlineCam_ = false;
    uint64_t lastStreamlineCamUs_ = 0;
    bool hasSeenStreamlineDepth_ = false;
    uint64_t lastStreamlineDepthUs_ = 0;
    uint64_t lastUpscalerDepthUs_ = 0;

    UpscalerFrameState upscalerFrameRing_[kSnapshotSlots] {};
    int lastUpscalerFrameSlot_ = -1;
    struct ExternalMouseAnchor
    {
        bool valid = false;
        uint64_t timestampUs = 0;
        int64_t totalX = 0;
        int64_t totalY = 0;
        uint64_t seq = 0;
        uint64_t travelX = 0;
        uint64_t travelY = 0;
        int64_t leadX = 0;
        int64_t leadY = 0;
        int64_t arrivedX = 0;
        int64_t arrivedY = 0;
    };
    mutable std::mutex externalMouseMutex_;
    ExternalMouseAnchor externalMouse_ {};
    uint64_t lastConsumedExternalMouseUs_ = 0;
    int64_t prevUpscalerConsumedX_ = 0;
    int64_t prevUpscalerConsumedY_ = 0;
    int64_t prevUpscalerArrivedX_ = 0;
    int64_t prevUpscalerArrivedY_ = 0;
    uint64_t prevUpscalerTsUs_ = 0;
    int32_t lastUpscalerDeltaConsumedX_ = 0;
    int32_t lastUpscalerDeltaConsumedY_ = 0;
    bool hasPrevUpscalerMouse_ = false;
    bool prevUpscalerUsedExternalAnchor_ = false;

    uint32_t presentingFrameId_ = 0;
    bool hasPresentingFrameId_ = false;
    uint64_t lastPresentStartUs_ = 0;
    uint64_t presentCount_ = 0;

    ID3D12Resource* taggedDepth_ = nullptr;
    uint32_t taggedDepthW_ = 0;
    uint32_t taggedDepthH_ = 0;
    uint32_t taggedDepthState_ = 0;
    uint32_t taggedDepthLifecycle_ = 0;
    uint32_t taggedDepthFrameId_ = 0;
    uint64_t taggedDepthUs_ = 0;
    bool hasTaggedDepthFrameId_ = false;
    bool taggedDepthPending_ = false;
    bool taggedDepthPersistent_ = false;
    bool taggedDepthLiveUsable_ = false;
    ID3D12Resource* taggedHudless_ = nullptr;
    uint32_t taggedHudlessW_ = 0;
    uint32_t taggedHudlessH_ = 0;
    uint32_t taggedHudlessState_ = 0;
    uint32_t taggedHudlessLifecycle_ = 0;
    uint32_t taggedHudlessFrameId_ = 0;
    bool hasTaggedHudlessFrameId_ = false;
    bool taggedHudlessPending_ = false;
    bool taggedHudlessPersistent_ = false;

    DepthSnapshot depthRing_[kSnapshotSlots] {};
    // Lazily allocated only when onUpscalerInputs() captures depth (zero extra VRAM for pure Streamline games).
    DepthSnapshot upscalerDepthRing_[kSnapshotSlots] {};
    HudlessSnapshot hudlessRing_[kSnapshotSlots] {};
    MvSnapshot mvRing_[kSnapshotSlots] {};
    int lastDepthSlot_ = -1;
    int lastHudlessSlot_ = -1;
    int lastUpscalerDepthSlot_ = -1;
    int lastUpscalerMvSlot_ = -1;
    std::vector<RetiredResource> retiredResources_;

    ID3D12Device* device_ = nullptr;
    FrameSlot slots_[kPresentSlots] {};
    ID3D12GraphicsCommandList* cmdList_ = nullptr;
    ID3D12Fence* fence_ = nullptr;
    void* fenceEvent_ = nullptr;
    uint64_t fenceValue_ = 0;
    ID3D12QueryHeap* timestampQueryHeap_ = nullptr;
    ID3D12Resource* timestampReadback_ = nullptr;
    uint64_t* timestampMap_ = nullptr;

    ID3D12Resource* colourCopy_ = nullptr;
    ID3D12Resource* uiColorAlphaTex_ = nullptr;
    ID3D12Resource* noWarpMaskTex_ = nullptr;
    ID3D12Resource* characterMaskTex_ = nullptr;
    ID3D12Resource* prevBackbuffer_ = nullptr;
    ID3D12Resource* temporalHudConf_[2] {};
    ID3D12Resource* mvProbeTex_ = nullptr;
    ID3D12Resource* edgeBlurTex_ = nullptr;
    ID3D12Resource* paddedColourTex_ = nullptr;
    ID3D12Resource* paddedBackbufferTex_ = nullptr;
    ID3D12Resource* paddedUiTex_ = nullptr;
    ID3D12Resource* paddedDepthTex_ = nullptr;
    ID3D12Resource* paddedNoWarpMaskTex_ = nullptr;
    ID3D12Resource* paddedOutputTex_ = nullptr;
    ID3D12Resource* outputTex_ = nullptr;

    ID3D12RootSignature* hudCoverRootSig_ = nullptr;
    ID3D12PipelineState* hudCoverPso_ = nullptr;
    ID3D12RootSignature* gunMaskRootSig_ = nullptr;
    ID3D12PipelineState* gunMaskPso_ = nullptr;
    ID3D12RootSignature* edgeBlurRootSig_ = nullptr;
    ID3D12PipelineState* edgeBlurPso_ = nullptr;
    ID3D12RootSignature* temporalHudUpdateRootSig_ = nullptr;
    ID3D12PipelineState* temporalHudUpdatePso_ = nullptr;
    ID3D12RootSignature* temporalHudMaskRootSig_ = nullptr;
    ID3D12PipelineState* temporalHudMaskPso_ = nullptr;
    ID3D12RootSignature* mvProbeRootSig_ = nullptr;
    ID3D12PipelineState* mvProbePso_ = nullptr;
    ID3D12RootSignature* depthExtractRootSig_ = nullptr;
    ID3D12PipelineState* depthExtractPso_ = nullptr;
    ID3D12RootSignature* mirrorPadRgbaRootSig_ = nullptr;
    ID3D12PipelineState* mirrorPadRgbaPso_ = nullptr;
    ID3D12RootSignature* mirrorPadRRootSig_ = nullptr;
    ID3D12PipelineState* mirrorPadRPso_ = nullptr;
    ID3D12RootSignature* charMaskRootSig_ = nullptr;
    ID3D12PipelineState* charMaskPso_ = nullptr;
    ID3D12DescriptorHeap* auxHeap_ = nullptr;

    bool uiMaskInSrvState_ = false;

    uint32_t texWidth_ = 0;
    uint32_t texHeight_ = 0;
    uint32_t texFormat_ = 0;
    uint32_t uiTexWidth_ = 0;
    uint32_t uiTexHeight_ = 0;
    uint32_t edgeBlurW_ = 0;
    uint32_t edgeBlurH_ = 0;
    uint32_t edgeBlurFormat_ = 0;
    uint32_t paddedW_ = 0;
    uint32_t paddedH_ = 0;
    uint32_t paddedPad_ = 0;
    uint32_t paddedFormat_ = 0;
    uint32_t paddedDepthW_ = 0;
    uint32_t paddedDepthH_ = 0;
    uint32_t paddedMaskW_ = 0;
    uint32_t paddedMaskH_ = 0;
    uint32_t maskTexWidth_ = 0;
    uint32_t maskTexHeight_ = 0;
    uint32_t charMaskW_ = 0;
    uint32_t charMaskH_ = 0;
    uint32_t temporalHudW_ = 0;
    uint32_t temporalHudH_ = 0;
    uint32_t temporalHudFormat_ = 0;
    uint32_t temporalHudPing_ = 0;
    uint32_t prevBackbufferFrameId_ = 0;
    bool hasPrevBackbufferFrameId_ = false;
    bool prevTemporalUniversal_ = false;
    float turnLatencyEmaMs_ = 0.0f;
    float nativeLatencyEmaMs_ = 0.0f;
    struct PendingLatencySample
    {
        uint64_t fenceValue = 0;
        uint64_t submitUs = 0;
        uint64_t anchorMouseUs = 0;
        uint64_t effectiveUsedUs = 0;
        uint32_t timestampSlot = 0;
        uint64_t timestampFreqHz = 0;
        bool hasTimestamps = false;
        bool hasMotion = false;
        bool valid = false;
    };
    PendingLatencySample pendingLatSample_ {};
    float gpuQueueEmaMs_ = 0.0f;
    std::atomic<bool> hostFgActive_ { false };
    std::atomic<bool> liveMouseActive_ { false };
    LogCallback logCallback_ = nullptr;
    void* logUserContext_ = nullptr;
    bool loggedAuxPipelineFail_ = false;
    bool loggedMsaaDepth_ = false;
    bool loggedMsaaHudless_ = false;
    bool loggedMsaaMv_ = false;
    bool loggedInFlightDepthSkip_ = false;
    bool loggedInFlightHudlessSkip_ = false;
    bool loggedInFlightMvSkip_ = false;
    float lastLoggedFgWarpScale_ = -1.0f;
    uint64_t lastFgGateLogUs_ = 0;
    OrbitPivotParams smoothedOrbitPivot_ {};
    float reversalScaleEma_ = 1.0f;
    bool deviceLost_ = false;
    std::atomic<bool> initialized_ { false };
};

} // namespace reflex2
