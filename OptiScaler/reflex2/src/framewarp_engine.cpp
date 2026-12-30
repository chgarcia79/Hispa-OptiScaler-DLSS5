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
#include <cstdio>
#include <cstring>

namespace reflex2
{

FrameWarpEngine::~FrameWarpEngine() { shutdown(); }

bool FrameWarpEngine::isInitialized() const { return initialized_.load(std::memory_order_acquire); }

bool FrameWarpEngine::initialize(ID3D12Device* device, const NgxD3D12Callbacks& ngx, const std::wstring& latewarpDir,
                                 const std::wstring& logDir, bool startOwnRawInput)
{
    std::scoped_lock lock(stateMutex_);
    if (initialized_.load(std::memory_order_relaxed))
        return status_.ngxReady;

    device_ = device;
    if (!device_)
    {
        status_.pausedReason = WarpPauseReason::NgxUnavailable;
        status_.statusText = "missing D3D12 device";
        logMessage(LogLevel::Error, "FrameWarpEngine::initialize: missing D3D12 device");
        return false;
    }

    const bool ngxOk = latewarp_.init(device_, ngx, latewarpDir, logDir);
    status_.ngxReady = ngxOk;
    status_.lastNgxResult = latewarp_.lastResult();
    status_.statusText = latewarp_.status();
    if (!ngxOk)
    {
        status_.pausedReason = WarpPauseReason::NgxUnavailable;
        logMessage(LogLevel::Error, status_.statusText.c_str());
        return false;
    }

    if (!ensureCommandObjects())
    {
        releaseD3D12Resources();
        latewarp_.shutdown();
        status_.ngxReady = false;
        status_.pausedReason = WarpPauseReason::NgxUnavailable;
        status_.statusText = "failed to allocate D3D12 Frame Warp resources";
        logMessage(LogLevel::Error, status_.statusText.c_str());
        return false;
    }

    ensureAuxPipelines(); // Optional HUD separation and gun mask passes.

    if (startOwnRawInput)
        rawInput_.start();
    deviceLost_ = false;
    initialized_.store(true, std::memory_order_release);
    status_.pausedReason = WarpPauseReason::None;
    return true;
}

void FrameWarpEngine::shutdown()
{
    std::scoped_lock lock(stateMutex_);
    initialized_.store(false, std::memory_order_release);
    rawInput_.stop();

    // Mark snapshot and universal rings invalid before draining and releasing GPU resources.
    for (uint32_t i = 0; i < kSnapshotSlots; ++i)
    {
        depthRing_[i].valid = false;
        upscalerDepthRing_[i].valid = false;
        hudlessRing_[i].valid = false;
        mvRing_[i].valid = false;
        upscalerFrameRing_[i] = UpscalerFrameState {};
    }
    {
        std::scoped_lock simLock(simLeadMutex_);
        for (size_t i = 0; i < CameraTracker::kSimStartRingSize; ++i)
        {
            simLeadRing_[i] = SimLeadEntry {};
            simEndLeadRing_[i] = SimLeadEntry {};
        }
    }
    loggedInputPhaseLock_ = false;
    lastLoggedInputPhase_ = InputAnchorPhase::SimStart;
    lastPhaseObservedFrameId_ = 0;
    hasLastPhaseObservedFrameId_ = false;
    lastDepthSlot_ = -1;
    lastHudlessSlot_ = -1;
    lastUpscalerDepthSlot_ = -1;
    lastUpscalerMvSlot_ = -1;
    lastUpscalerFrameSlot_ = -1;

    waitForGpuFence(fenceValue_, 2000u);

    latewarp_.shutdown();
    releaseD3D12Resources();
    cameraTracker_.reset();
    temporalHud_.reset();
    fgCadence_.reset();
    fgWarpGate_.reset();

    hasPrevCalibCam_ = false;
    prevCalibTimestampUs_ = 0;
    hasSeenStreamlineCam_ = false;
    lastStreamlineCamUs_ = 0;
    hasSeenStreamlineDepth_ = false;
    lastStreamlineDepthUs_ = 0;
    lastUpscalerDepthUs_ = 0;
    {
        std::scoped_lock extLock(externalMouseMutex_);
        externalMouse_ = ExternalMouseAnchor {};
    }
    lastConsumedExternalMouseUs_ = 0;
    {
        std::scoped_lock daLock(drawAheadMutex_);
        drawAheadState_ = DrawAheadRuntimeState {};
        drawAheadHand_ = DrawAheadHand {};
        drawAheadLeadX_ = 0;
        drawAheadLeadY_ = 0;
    }
    drawAheadReachEmaSec_ = 0.0f;
    prevUpscalerConsumedX_ = 0;
    prevUpscalerConsumedY_ = 0;
    prevUpscalerArrivedX_ = 0;
    prevUpscalerArrivedY_ = 0;
    prevUpscalerTsUs_ = 0;
    lastUpscalerDeltaConsumedX_ = 0;
    lastUpscalerDeltaConsumedY_ = 0;
    hasPrevUpscalerMouse_ = false;
    prevUpscalerUsedExternalAnchor_ = false;
    presentingFrameId_ = 0;
    hasPresentingFrameId_ = false;
    lastPresentStartUs_ = 0;
    presentCount_ = 0;

    taggedDepth_ = nullptr;
    taggedDepthW_ = 0;
    taggedDepthH_ = 0;
    taggedDepthState_ = 0;
    taggedDepthLifecycle_ = 0;
    taggedDepthFrameId_ = 0;
    taggedDepthUs_ = 0;
    hasTaggedDepthFrameId_ = false;
    taggedDepthPending_ = false;
    taggedDepthPersistent_ = false;
    taggedDepthLiveUsable_ = false;
    taggedHudless_ = nullptr;
    taggedHudlessW_ = 0;
    taggedHudlessH_ = 0;
    taggedHudlessState_ = 0;
    taggedHudlessLifecycle_ = 0;
    taggedHudlessFrameId_ = 0;
    hasTaggedHudlessFrameId_ = false;
    taggedHudlessPending_ = false;
    taggedHudlessPersistent_ = false;
    uiMaskInSrvState_ = false;
    loggedAuxPipelineFail_ = false;
    loggedMsaaDepth_ = false;
    loggedMsaaHudless_ = false;
    loggedMsaaMv_ = false;
    loggedInFlightDepthSkip_ = false;
    loggedInFlightHudlessSkip_ = false;
    loggedInFlightMvSkip_ = false;
    lastLoggedFgWarpScale_ = -1.0f;
    lastFgGateLogUs_ = 0;
    smoothedOrbitPivot_ = OrbitPivotParams {};
    reversalScaleEma_ = 1.0f;
    deviceLost_ = false;
    prevBackbufferFrameId_ = 0;
    hasPrevBackbufferFrameId_ = false;
    prevTemporalUniversal_ = false;
    liveMouseActive_.store(false, std::memory_order_release);
    hostFgActive_.store(false, std::memory_order_release);
    turnLatencyEmaMs_ = 0.0f;
    nativeLatencyEmaMs_ = 0.0f;
    pendingLatSample_ = PendingLatencySample {};
    gpuQueueEmaMs_ = 0.0f;
    device_ = nullptr;
    status_ = WarpStatus {};
}

void FrameWarpEngine::setHostFrameGenActive(bool active) { hostFgActive_.store(active, std::memory_order_release); }

void FrameWarpEngine::setLogCallback(LogCallback callback, void* userContext)
{
    std::scoped_lock lock(stateMutex_);
    logCallback_ = callback;
    logUserContext_ = userContext;
}

void FrameWarpEngine::logMessage(LogLevel level, const char* message) const
{
    if (logCallback_ && message)
        logCallback_(logUserContext_, level, message);
}

void FrameWarpEngine::logFgWarpScaleIfChanged(uint64_t nowUs, float warpScale, float trustScale, float capScale,
                                              float ageScale, float effMult)
{
    const bool boundaryTransition =
        (lastLoggedFgWarpScale_ < 0.0f && warpScale < 0.99f) ||
        (lastLoggedFgWarpScale_ >= 0.0f && lastLoggedFgWarpScale_ > 0.01f && warpScale <= 0.01f) ||
        (lastLoggedFgWarpScale_ >= 0.0f && lastLoggedFgWarpScale_ <= 0.01f && warpScale > 0.01f) ||
        (lastLoggedFgWarpScale_ >= 0.0f && lastLoggedFgWarpScale_ < 0.99f && warpScale >= 0.99f);
    const bool cooldownElapsed = nowUs >= lastFgGateLogUs_ && (nowUs - lastFgGateLogUs_) >= 500000ull;
    const bool significantDelta =
        cooldownElapsed && lastLoggedFgWarpScale_ >= 0.0f && std::fabs(warpScale - lastLoggedFgWarpScale_) >= 0.25f;
    const bool periodicWhileFaded =
        warpScale < 0.99f && nowUs >= lastFgGateLogUs_ && (nowUs - lastFgGateLogUs_) >= 2000000ull;
    if (!boundaryTransition && !significantDelta && !periodicWhileFaded)
        return;

    char buf[160] {};
    std::snprintf(buf, sizeof(buf), "FG warp gate scale=%.2f (trust=%.2f cap=%.2f age=%.2f mult=%.2fx)", warpScale,
                  trustScale, capScale, ageScale, effMult);
    logMessage(LogLevel::Info, buf);
    lastLoggedFgWarpScale_ = warpScale;
    lastFgGateLogUs_ = nowUs;
}

void FrameWarpEngine::setConfig(const WarpConfig& cfg)
{
    std::scoped_lock lock(stateMutex_);
    config_ = cfg;
}

WarpConfig FrameWarpEngine::config() const
{
    std::scoped_lock lock(stateMutex_);
    return config_;
}

WarpStatus FrameWarpEngine::status() const
{
    std::scoped_lock lock(stateMutex_);
    WarpStatus out = status_;
    out.measuredYawDegPerCount = cameraTracker_.measuredYawDegPerCount();
    out.measuredPitchDegPerCount = cameraTracker_.measuredPitchDegPerCount();
    out.yawTrusted = cameraTracker_.isYawTrusted();
    out.pitchTrusted = cameraTracker_.isPitchTrusted();
    out.liveMouseActive = liveMouseActive_.load(std::memory_order_acquire);
    out.inputAnchorPhase = cameraTracker_.detectedInputAnchorPhase();
    out.inputAnchorPhaseLocked = cameraTracker_.isInputAnchorPhaseLocked();
    cameraTracker_.inputPhaseCorrelations(out.inputPhaseCorrStart, out.inputPhaseCorrEnd, out.inputPhaseCorrPrevStart);
    out.featureCreated = latewarp_.hasFeature();
    out.outputWidth = latewarp_.outputWidth();
    out.outputHeight = latewarp_.outputHeight();
    return out;
}

void FrameWarpEngine::onRawMouseDelta(int32_t dx, int32_t dy)
{
    if (dx == 0 && dy == 0)
        return;
    const uint64_t seq = rawInput_.ring().push(dx, dy, RawMouseInput::nowUs());
    rawInput_.ring().markConsumed(seq);
}

uint64_t FrameWarpEngine::onRawMouseArrived(int32_t dx, int32_t dy)
{
    liveMouseActive_.store(true, std::memory_order_release);
    if (dx == 0 && dy == 0)
        return rawInput_.ring().currentSeq();
    return rawInput_.ring().push(dx, dy, RawMouseInput::nowUs());
}

void FrameWarpEngine::onRawMouseConsumed(uint64_t seq, int64_t leadTotalX, int64_t leadTotalY)
{
    rawInput_.ring().markConsumed(seq, leadTotalX, leadTotalY);
}

void FrameWarpEngine::computeDrawAheadPacketDelta(int32_t rawDx, int32_t rawDy, int32_t& outAddDx, int32_t& outAddDy,
                                                  int64_t& outLeadTotalX, int64_t& outLeadTotalY)
{
    (void) rawDx;
    (void) rawDy;
    outAddDx = 0;
    outAddDy = 0;

    std::scoped_lock lock(drawAheadMutex_);
    const DrawAheadRuntimeState& st = drawAheadState_;
    const uint64_t nowUs = RawMouseInput::nowUs();
    const bool active = st.share > 0.0f && st.liveMouse && !st.paused && st.reachSec >= 0.001f &&
                        st.reachSec <= 0.200f && st.lastWarpedUs > 0u && nowUs >= st.lastWarpedUs &&
                        (nowUs - st.lastWarpedUs) <= 250000ull && (st.yawTrusted || (st.vertical && st.pitchTrusted));
    const double horizonSec =
        active ? (std::max) (0.0, static_cast<double>(st.reachSec * st.share) - static_cast<double>(st.inputDelaySec))
               : 0.0;

    if (!active || horizonSec <= 0.0)
    {
        outAddDx = static_cast<int32_t>(-drawAheadLeadX_);
        outAddDy = static_cast<int32_t>(-drawAheadLeadY_);
        drawAheadLeadX_ = 0;
        drawAheadLeadY_ = 0;
        outLeadTotalX = 0;
        outLeadTotalY = 0;
        return;
    }

    MouseSample samples[64] {};
    const size_t n = rawInput_.ring().latestSamples(samples, 64u);
    if (n == 0u)
    {
        outLeadTotalX = drawAheadLeadX_;
        outLeadTotalY = drawAheadLeadY_;
        return;
    }

    observeDrawAhead(drawAheadHand_, samples, n);
    const double sinceSec =
        (nowUs > drawAheadHand_.latestUs) ? (static_cast<double>(nowUs - drawAheadHand_.latestUs) * 1e-6) : 0.0;
    if (drawAheadRests(drawAheadHand_, sinceSec))
    {
        outAddDx = static_cast<int32_t>(-drawAheadLeadX_);
        outAddDy = static_cast<int32_t>(-drawAheadLeadY_);
        drawAheadLeadX_ = 0;
        drawAheadLeadY_ = 0;
        outLeadTotalX = 0;
        outLeadTotalY = 0;
        return;
    }

    const auto computeAxisTarget = [&](const DrawAheadAxis& axis, float signedDegPerCount) -> int64_t
    {
        const double absDeg = std::fabs(static_cast<double>(signedDegPerCount));
        if (!std::isfinite(absDeg) || absDeg < 1e-4)
            return 0;
        const double undoCounts = static_cast<double>(st.maxAngleDeg) / absDeg;
        const double maxDeg = (std::min) (20.0, static_cast<double>(st.maxAngleDeg) * 1.5);
        const double maxLeadCounts = maxDeg / absDeg;
        return std::llround(predictDrawAheadAxis(axis, sinceSec, horizonSec, undoCounts, maxLeadCounts));
    };

    const int64_t targetX = st.yawTrusted ? computeAxisTarget(drawAheadHand_.x, st.signedYawDegPerCount) : 0;
    const int64_t targetY =
        (st.vertical && st.pitchTrusted) ? computeAxisTarget(drawAheadHand_.y, st.signedPitchDegPerCount) : 0;

    outAddDx = static_cast<int32_t>(targetX - drawAheadLeadX_);
    outAddDy = static_cast<int32_t>(targetY - drawAheadLeadY_);
    drawAheadLeadX_ = targetX;
    drawAheadLeadY_ = targetY;
    outLeadTotalX = drawAheadLeadX_;
    outLeadTotalY = drawAheadLeadY_;
}

bool FrameWarpEngine::pollDrawAheadSettle(int32_t& outSettleDx, int32_t& outSettleDy, int64_t& outLeadTotalX,
                                          int64_t& outLeadTotalY)
{
    outSettleDx = 0;
    outSettleDy = 0;
    outLeadTotalX = 0;
    outLeadTotalY = 0;

    std::scoped_lock lock(drawAheadMutex_);
    if (drawAheadLeadX_ == 0 && drawAheadLeadY_ == 0)
        return false;

    const DrawAheadRuntimeState& st = drawAheadState_;
    const uint64_t nowUs = RawMouseInput::nowUs();
    const bool active = st.share > 0.0f && st.liveMouse && !st.paused && st.reachSec >= 0.001f &&
                        st.reachSec <= 0.200f && st.lastWarpedUs > 0u && nowUs >= st.lastWarpedUs &&
                        (nowUs - st.lastWarpedUs) <= 250000ull;
    const double sinceSec =
        (nowUs > drawAheadHand_.latestUs) ? (static_cast<double>(nowUs - drawAheadHand_.latestUs) * 1e-6) : 0.0;
    if (!active || drawAheadRests(drawAheadHand_, sinceSec))
    {
        outSettleDx = static_cast<int32_t>(-drawAheadLeadX_);
        outSettleDy = static_cast<int32_t>(-drawAheadLeadY_);
        drawAheadLeadX_ = 0;
        drawAheadLeadY_ = 0;
        outLeadTotalX = 0;
        outLeadTotalY = 0;
        return true;
    }

    outLeadTotalX = drawAheadLeadX_;
    outLeadTotalY = drawAheadLeadY_;
    return false;
}

void FrameWarpEngine::resetDrawAheadLead()
{
    std::scoped_lock lock(drawAheadMutex_);
    drawAheadLeadX_ = 0;
    drawAheadLeadY_ = 0;
    drawAheadHand_ = DrawAheadHand {};
}

void FrameWarpEngine::pauseDrawAhead()
{
    std::scoped_lock lock(drawAheadMutex_);
    drawAheadState_.paused = true;
    drawAheadState_.share = 0.0f;
}

uint64_t FrameWarpEngine::currentRawMouseSeq() const { return rawInput_.ring().currentSeq(); }

void FrameWarpEngine::onStreamlineConstants(const CameraConstants& cam)
{
    if (!cam.valid)
        return;

    CameraConstants stamped = cam;
    if (stamped.timestampUs == 0)
        stamped.timestampUs = RawMouseInput::nowUs();

    cameraTracker_.recordCamera(stamped);

    std::scoped_lock lock(stateMutex_);
    hasSeenStreamlineCam_ = true;
    lastStreamlineCamUs_ = stamped.timestampUs;
    if (stamped.frameId != 0u)
    {
        if (taggedDepth_ && taggedDepthPending_)
        {
            taggedDepthFrameId_ = stamped.frameId;
            hasTaggedDepthFrameId_ = true;
            taggedDepthPending_ = false;
        }
        if (taggedHudless_ && taggedHudlessPending_)
        {
            taggedHudlessFrameId_ = stamped.frameId;
            hasTaggedHudlessFrameId_ = true;
            taggedHudlessPending_ = false;
        }
    }
    if (hasPrevCalibCam_ && stamped.frameId == prevCalibCam_.frameId + 1u)
    {
        int32_t arrivedDx = 0;
        int32_t arrivedDy = 0;
        if (stamped.timestampUs > prevCalibTimestampUs_)
            rawInput_.ring().sumRange(prevCalibTimestampUs_, stamped.timestampUs, arrivedDx, arrivedDy);

        const auto lookupPairDeltas = [&](uint32_t prevId, uint32_t curId, int32_t& outDStartX, int32_t& outDStartY,
                                          bool& outHasStart, int32_t& outDEndX, int32_t& outDEndY, bool& outHasEnd,
                                          int32_t& outDPrevStartX, int32_t& outDPrevStartY, bool& outHasPrevStart,
                                          int32_t& outDPrev2StartX, int32_t& outDPrev2StartY, bool& outHasPrev2Start)
        {
            outDStartX = 0;
            outDStartY = 0;
            outHasStart = false;
            outDEndX = 0;
            outDEndY = 0;
            outHasEnd = false;
            outDPrevStartX = 0;
            outDPrevStartY = 0;
            outHasPrevStart = false;
            outDPrev2StartX = 0;
            outDPrev2StartY = 0;
            outHasPrev2Start = false;

            uint64_t prevStartTs = 0;
            int64_t prevStartMx = 0;
            int64_t prevStartMy = 0;
            bool prevStartHasM = false;
            const bool foundPrevStart =
                cameraTracker_.findSimulationStart(prevId, prevStartTs, &prevStartMx, &prevStartMy, &prevStartHasM) &&
                prevStartHasM;

            uint64_t curStartTs = 0;
            int64_t curStartMx = 0;
            int64_t curStartMy = 0;
            bool curStartHasM = false;
            const bool foundCurStart =
                cameraTracker_.findSimulationStart(curId, curStartTs, &curStartMx, &curStartMy, &curStartHasM) &&
                curStartHasM;

            if (foundPrevStart && foundCurStart)
            {
                outDStartX = static_cast<int32_t>(curStartMx - prevStartMx);
                outDStartY = static_cast<int32_t>(curStartMy - prevStartMy);
                outHasStart = true;
            }

            uint64_t prevEndTs = 0;
            int64_t prevEndMx = 0;
            int64_t prevEndMy = 0;
            bool prevEndHasM = false;
            uint64_t curEndTs = 0;
            int64_t curEndMx = 0;
            int64_t curEndMy = 0;
            bool curEndHasM = false;
            if (cameraTracker_.findSimulationEnd(prevId, prevEndTs, &prevEndMx, &prevEndMy, &prevEndHasM) &&
                prevEndHasM && cameraTracker_.findSimulationEnd(curId, curEndTs, &curEndMx, &curEndMy, &curEndHasM) &&
                curEndHasM)
            {
                outDEndX = static_cast<int32_t>(curEndMx - prevEndMx);
                outDEndY = static_cast<int32_t>(curEndMy - prevEndMy);
                outHasEnd = true;
            }

            if (foundPrevStart && prevId > 0u)
            {
                uint64_t prevPrevStartTs = 0;
                int64_t prevPrevStartMx = 0;
                int64_t prevPrevStartMy = 0;
                bool prevPrevStartHasM = false;
                if (cameraTracker_.findSimulationStart(prevId - 1u, prevPrevStartTs, &prevPrevStartMx, &prevPrevStartMy,
                                                       &prevPrevStartHasM) &&
                    prevPrevStartHasM)
                {
                    outDPrevStartX = static_cast<int32_t>(prevStartMx - prevPrevStartMx);
                    outDPrevStartY = static_cast<int32_t>(prevStartMy - prevPrevStartMy);
                    outHasPrevStart = true;

                    if (prevId >= 2u)
                    {
                        uint64_t prev3StartTs = 0;
                        int64_t prev3StartMx = 0;
                        int64_t prev3StartMy = 0;
                        bool prev3StartHasM = false;
                        if (cameraTracker_.findSimulationStart(prevId - 2u, prev3StartTs, &prev3StartMx, &prev3StartMy,
                                                               &prev3StartHasM) &&
                            prev3StartHasM)
                        {
                            outDPrev2StartX = static_cast<int32_t>(prevPrevStartMx - prev3StartMx);
                            outDPrev2StartY = static_cast<int32_t>(prevPrevStartMy - prev3StartMy);
                            outHasPrev2Start = true;
                        }
                    }
                }
            }
        };

        int32_t dStartX = 0;
        int32_t dStartY = 0;
        bool hasStart = false;
        int32_t dEndX = 0;
        int32_t dEndY = 0;
        bool hasEnd = false;
        int32_t dPrevStartX = 0;
        int32_t dPrevStartY = 0;
        bool hasPrevStart = false;
        int32_t dPrev2StartX = 0;
        int32_t dPrev2StartY = 0;
        bool hasPrev2Start = false;
        lookupPairDeltas(prevCalibCam_.frameId, stamped.frameId, dStartX, dStartY, hasStart, dEndX, dEndY, hasEnd,
                         dPrevStartX, dPrevStartY, hasPrevStart, dPrev2StartX, dPrev2StartY, hasPrev2Start);

        if (hasStart && hasEnd && (!hasLastPhaseObservedFrameId_ || lastPhaseObservedFrameId_ != stamped.frameId))
        {
            float yawDeg = 0.0f;
            float pitchDeg = 0.0f;
            if (cameraTracker_.extractCameraDeltaDeg(prevCalibCam_, stamped, yawDeg, pitchDeg))
            {
                cameraTracker_.observeInputPhaseSample(yawDeg, pitchDeg, dStartX, dStartY, hasStart, dEndX, dEndY,
                                                       hasEnd, dPrevStartX, dPrevStartY, hasPrevStart, dPrev2StartX,
                                                       dPrev2StartY, hasPrev2Start);
                lastPhaseObservedFrameId_ = stamped.frameId;
                hasLastPhaseObservedFrameId_ = true;
            }
        }
        else if (!hasEnd && prevCalibCam_.frameId > 0u &&
                 (!hasLastPhaseObservedFrameId_ || lastPhaseObservedFrameId_ != prevCalibCam_.frameId))
        {
            // Support single-threaded games that call slSetConstants(N) before eSimulationEnd(N)
            // by observing the just-completed pair (N-2, N-1) once eSimulationEnd(N-1) is available.
            CameraConstants prevPrevCam {};
            CameraConstants prevCamPair {};
            if (cameraTracker_.findCameraPair(prevCalibCam_.frameId, prevPrevCam, prevCamPair))
            {
                int32_t pStartX = 0;
                int32_t pStartY = 0;
                bool pHasStart = false;
                int32_t pEndX = 0;
                int32_t pEndY = 0;
                bool pHasEnd = false;
                int32_t pPrevX = 0;
                int32_t pPrevY = 0;
                bool pHasPrev = false;
                int32_t pPrev2X = 0;
                int32_t pPrev2Y = 0;
                bool pHasPrev2 = false;
                lookupPairDeltas(prevPrevCam.frameId, prevCamPair.frameId, pStartX, pStartY, pHasStart, pEndX, pEndY,
                                 pHasEnd, pPrevX, pPrevY, pHasPrev, pPrev2X, pPrev2Y, pHasPrev2);
                if (pHasStart && pHasEnd)
                {
                    float yawDeg = 0.0f;
                    float pitchDeg = 0.0f;
                    if (cameraTracker_.extractCameraDeltaDeg(prevPrevCam, prevCamPair, yawDeg, pitchDeg))
                    {
                        cameraTracker_.observeInputPhaseSample(yawDeg, pitchDeg, pStartX, pStartY, pHasStart, pEndX,
                                                               pEndY, pHasEnd, pPrevX, pPrevY, pHasPrev, pPrev2X,
                                                               pPrev2Y, pHasPrev2);
                        lastPhaseObservedFrameId_ = prevCamPair.frameId;
                        hasLastPhaseObservedFrameId_ = true;
                    }
                }
            }
        }

        const bool phaseLocked = cameraTracker_.isInputAnchorPhaseLocked();
        const InputAnchorPhase phase = cameraTracker_.detectedInputAnchorPhase();
        if (phaseLocked && (!loggedInputPhaseLock_ || phase != lastLoggedInputPhase_))
        {
            float cStart = 0.0f;
            float cEnd = 0.0f;
            float cPrev = 0.0f;
            float cPrevMid = 0.0f;
            float cPrev2 = 0.0f;
            cameraTracker_.inputPhaseCorrelations(cStart, cEnd, cPrev, cPrevMid, cPrev2);
            char buf[200] {};
            std::snprintf(buf, sizeof(buf),
                          "Input anchor phase %s: %s (corr start=%.2f end=%.2f prev=%.2f mid=%.2f prev2=%.2f)",
                          loggedInputPhaseLock_ ? "switched" : "locked", inputAnchorPhaseName(phase), cStart, cEnd,
                          cPrev, cPrevMid, cPrev2);
            logMessage(LogLevel::Info, buf);
            loggedInputPhaseLock_ = true;
            lastLoggedInputPhase_ = phase;
        }

        const CalibrationCountPair calibCounts = selectPhaseCalibrationCounts(
            phase, dStartX, dStartY, hasStart, dEndX, dEndY, hasEnd, dPrevStartX, dPrevStartY, hasPrevStart,
            dPrev2StartX, dPrev2StartY, hasPrev2Start, arrivedDx, arrivedDy);
        cameraTracker_.updateCalibration(prevCalibCam_, stamped, calibCounts.dx, calibCounts.dy, arrivedDx, arrivedDy);
    }
    prevCalibCam_ = stamped;
    prevCalibTimestampUs_ = stamped.timestampUs;
    hasPrevCalibCam_ = true;
}

void FrameWarpEngine::onSimulationStart(uint32_t frameId)
{
    int64_t mx = 0;
    int64_t my = 0;
    uint64_t seq = 0;
    uint64_t tx = 0;
    uint64_t ty = 0;
    int64_t leadX = 0;
    int64_t leadY = 0;
    if (liveMouseActive_.load(std::memory_order_acquire))
    {
        rawInput_.ring().consumedTravelAndLeadSnapshot(seq, mx, my, tx, ty, leadX, leadY);
    }
    else
    {
        rawInput_.ring().currentTotalsAndTravel(mx, my, tx, ty);
        seq = rawInput_.ring().currentSeq();
    }
    {
        std::scoped_lock simLock(simLeadMutex_);
        const size_t slot = frameId % CameraTracker::kSimStartRingSize;
        if (!(simLeadRing_[slot].valid && simLeadRing_[slot].frameId == frameId))
            simLeadRing_[slot] = SimLeadEntry { frameId, leadX, leadY, true };
    }
    // Include injected Draw Ahead lead in the frame's baseline so calibration and warp match the drawn view.
    cameraTracker_.recordSimulationStart(frameId, RawMouseInput::nowUs(), mx + leadX, my + leadY, true, seq, tx, ty);
}

void FrameWarpEngine::onSimulationEnd(uint32_t frameId)
{
    int64_t mx = 0;
    int64_t my = 0;
    uint64_t seq = 0;
    uint64_t tx = 0;
    uint64_t ty = 0;
    int64_t leadX = 0;
    int64_t leadY = 0;
    if (liveMouseActive_.load(std::memory_order_acquire))
    {
        rawInput_.ring().consumedTravelAndLeadSnapshot(seq, mx, my, tx, ty, leadX, leadY);
    }
    else
    {
        rawInput_.ring().currentTotalsAndTravel(mx, my, tx, ty);
        seq = rawInput_.ring().currentSeq();
    }
    {
        std::scoped_lock simLock(simLeadMutex_);
        const size_t slot = frameId % CameraTracker::kSimStartRingSize;
        if (!(simEndLeadRing_[slot].valid && simEndLeadRing_[slot].frameId == frameId))
            simEndLeadRing_[slot] = SimLeadEntry { frameId, leadX, leadY, true };
    }
    // Include injected Draw Ahead lead in the frame's baseline so calibration and warp match the drawn view.
    cameraTracker_.recordSimulationEnd(frameId, RawMouseInput::nowUs(), mx + leadX, my + leadY, true, seq, tx, ty);
}

void FrameWarpEngine::onPresentStart(uint32_t frameId)
{
    std::scoped_lock lock(stateMutex_);
    lastPresentStartUs_ = RawMouseInput::nowUs();
    if (hasPresentingFrameId_ && presentingFrameId_ == frameId)
        return;
    presentingFrameId_ = frameId;
    hasPresentingFrameId_ = true;
}

void FrameWarpEngine::onGameMouseRead()
{
    int64_t mx = 0;
    int64_t my = 0;
    uint64_t seq = 0;
    uint64_t tx = 0;
    uint64_t ty = 0;
    int64_t leadX = 0;
    int64_t leadY = 0;
    if (liveMouseActive_.load(std::memory_order_acquire))
    {
        rawInput_.ring().consumedTravelAndLeadSnapshot(seq, mx, my, tx, ty, leadX, leadY);
    }
    else
    {
        rawInput_.ring().currentTotalsAndTravel(mx, my, tx, ty);
        seq = rawInput_.ring().currentSeq();
    }

    int64_t arrivedX = 0;
    int64_t arrivedY = 0;
    rawInput_.ring().currentTotals(arrivedX, arrivedY);

    const uint64_t nowUs = RawMouseInput::nowUs();
    std::scoped_lock lock(externalMouseMutex_);
    externalMouse_.valid = true;
    externalMouse_.timestampUs = nowUs;
    externalMouse_.totalX = mx + leadX;
    externalMouse_.totalY = my + leadY;
    externalMouse_.seq = seq;
    externalMouse_.travelX = tx;
    externalMouse_.travelY = ty;
    externalMouse_.leadX = leadX;
    externalMouse_.leadY = leadY;
    externalMouse_.arrivedX = arrivedX;
    externalMouse_.arrivedY = arrivedY;
}

void FrameWarpEngine::onUpscalerInputs(const UpscalerFrameInputs& in, ID3D12GraphicsCommandList* cmdList)
{
    std::scoped_lock lock(stateMutex_);
    if (!initialized_.load(std::memory_order_relaxed) || !config_.enabled || deviceLost_ || !cmdList)
        return;

    const uint64_t nowUs = RawMouseInput::nowUs();
    const bool streamlineCamFresh = isTimestampFreshUs(hasSeenStreamlineCam_, lastStreamlineCamUs_, nowUs);
    const bool streamlineMarkersFresh = isTimestampFreshUs(hasPresentingFrameId_, lastPresentStartUs_, nowUs);
    const bool streamlineDepthFresh = isTimestampFreshUs(hasSeenStreamlineDepth_, lastStreamlineDepthUs_, nowUs);
    const bool needCameraAndMv =
        (config_.cameraSource == CameraSourceMode::Universal) ||
        (config_.cameraSource == CameraSourceMode::Auto && !(streamlineCamFresh && streamlineMarkersFresh));
    const bool needDepth = (config_.cameraSource == CameraSourceMode::Universal) || !streamlineDepthFresh;
    const bool needMvOnly = !needCameraAndMv && config_.thirdPersonCharMask;
    if (!needCameraAndMv && !needDepth && !needMvOnly)
        return;

    const uint32_t slot = in.frameId % kSnapshotSlots;
    if (needDepth && in.depth)
    {
        if (snapshotDepthOnCmdList(cmdList, in.frameId, static_cast<ID3D12Resource*>(in.depth), in.depthW, in.depthH,
                                   in.depthState, /*isUpscaler=*/true) &&
            upscalerDepthRing_[slot].valid && upscalerDepthRing_[slot].frameId == in.frameId &&
            upscalerDepthRing_[slot].tex)
        {
            lastUpscalerDepthSlot_ = static_cast<int>(slot);
            lastUpscalerDepthUs_ = nowUs;
        }
    }

    if (!needCameraAndMv)
    {
        if (needMvOnly && in.mv)
        {
            snapshotMvOnCmdList(cmdList, in, slot, 0, 0, 0, 0, 0);
            if (mvRing_[slot].valid && mvRing_[slot].frameId == in.frameId && mvRing_[slot].tex)
                lastUpscalerMvSlot_ = static_cast<int>(slot);
        }
        else if (!config_.thirdPersonCharMask)
        {
            lastUpscalerMvSlot_ = -1;
        }
        return;
    }

    const uint32_t w = (in.outputW != 0u) ? in.outputW : ((in.renderW != 0u) ? in.renderW : 1920u);
    const uint32_t h = (in.outputH != 0u) ? in.outputH : ((in.renderH != 0u) ? in.renderH : 1080u);
    const float aspect = (h > 0u) ? (static_cast<float>(w) / static_cast<float>(h)) : (16.0f / 9.0f);
    const float autoFovRad =
        (std::isfinite(in.fovYRad) && in.fovYRad > 0.15f && in.fovYRad < 2.8f) ? in.fovYRad : math::degToRad(60.0f);
    const float fovRad = (config_.manualFovDeg >= 20.0f && config_.manualFovDeg <= 140.0f)
                             ? math::degToRad(config_.manualFovDeg)
                             : autoFovRad;

    int64_t curConsumedX = 0;
    int64_t curConsumedY = 0;
    uint64_t curConsumedSeq = 0;
    uint64_t curConsumedTravelX = 0;
    uint64_t curConsumedTravelY = 0;
    int64_t curLeadX = 0;
    int64_t curLeadY = 0;
    ExternalMouseAnchor ext {};
    {
        std::scoped_lock extLock(externalMouseMutex_);
        ext = externalMouse_;
    }
    const bool useExternalAnchor = ext.valid && nowUs >= ext.timestampUs && (nowUs - ext.timestampUs) <= 100000ull &&
                                   (ext.timestampUs > lastConsumedExternalMouseUs_ || prevUpscalerUsedExternalAnchor_);
    uint64_t anchorTsUs = nowUs;
    if (useExternalAnchor)
    {
        curConsumedX = ext.totalX;
        curConsumedY = ext.totalY;
        curConsumedSeq = ext.seq;
        curConsumedTravelX = ext.travelX;
        curConsumedTravelY = ext.travelY;
        curLeadX = ext.leadX;
        curLeadY = ext.leadY;
        anchorTsUs = ext.timestampUs;
        if (ext.timestampUs > lastConsumedExternalMouseUs_)
            lastConsumedExternalMouseUs_ = ext.timestampUs;
    }
    else if (liveMouseActive_.load(std::memory_order_acquire))
    {
        rawInput_.ring().consumedTravelAndLeadSnapshot(curConsumedSeq, curConsumedX, curConsumedY, curConsumedTravelX,
                                                       curConsumedTravelY, curLeadX, curLeadY);
        // Include injected Draw Ahead lead in the frame's baseline so calibration and warp match the drawn view.
        curConsumedX += curLeadX;
        curConsumedY += curLeadY;
    }
    else
    {
        rawInput_.ring().currentTotalsAndTravel(curConsumedX, curConsumedY, curConsumedTravelX, curConsumedTravelY);
        curConsumedSeq = rawInput_.ring().currentSeq();
    }

    int64_t curArrivedX = 0;
    int64_t curArrivedY = 0;
    if (useExternalAnchor)
    {
        curArrivedX = ext.arrivedX;
        curArrivedY = ext.arrivedY;
    }
    else
    {
        rawInput_.ring().currentTotals(curArrivedX, curArrivedY);
    }

    int32_t dConsumedX = 0;
    int32_t dConsumedY = 0;
    int32_t dArrivedX = 0;
    int32_t dArrivedY = 0;
    uint64_t dtUs = 0;
    if (hasPrevUpscalerMouse_ && useExternalAnchor == prevUpscalerUsedExternalAnchor_)
    {
        dConsumedX = static_cast<int32_t>(curConsumedX - prevUpscalerConsumedX_);
        dConsumedY = static_cast<int32_t>(curConsumedY - prevUpscalerConsumedY_);
        dArrivedX = static_cast<int32_t>(curArrivedX - prevUpscalerArrivedX_);
        dArrivedY = static_cast<int32_t>(curArrivedY - prevUpscalerArrivedY_);
        dtUs = (anchorTsUs > prevUpscalerTsUs_) ? (anchorTsUs - prevUpscalerTsUs_) : 0ull;
    }
    prevUpscalerConsumedX_ = curConsumedX;
    prevUpscalerConsumedY_ = curConsumedY;
    prevUpscalerArrivedX_ = curArrivedX;
    prevUpscalerArrivedY_ = curArrivedY;
    prevUpscalerTsUs_ = anchorTsUs;
    prevUpscalerUsedExternalAnchor_ = useExternalAnchor;
    lastUpscalerDeltaConsumedX_ = dConsumedX;
    lastUpscalerDeltaConsumedY_ = dConsumedY;
    hasPrevUpscalerMouse_ = true;

    const bool effectiveDepthInverted = d3d12::resolveDepthInverted(in.depthInverted, config_.depthInvertedOverride);
    UpscalerFrameState& fs = upscalerFrameRing_[slot];
    fs.cam = math::buildViewSpaceCamera(in.frameId, fovRad, aspect, in.nearPlane, in.farPlane, effectiveDepthInverted,
                                        nowUs);
    fs.rawDepthInverted = in.depthInverted;
    fs.anchorUs = anchorTsUs;
    fs.anchorMouseX = curConsumedX;
    fs.anchorMouseY = curConsumedY;
    fs.anchorMouseSeq = curConsumedSeq;
    fs.anchorTravelX = curConsumedTravelX;
    fs.anchorTravelY = curConsumedTravelY;
    fs.anchorLeadX = curLeadX;
    fs.anchorLeadY = curLeadY;
    fs.deltaConsumedX = dConsumedX;
    fs.deltaConsumedY = dConsumedY;
    fs.hasAnchor = true;
    fs.presented = false;
    fs.valid = true;
    lastUpscalerFrameSlot_ = static_cast<int>(slot);

    if (in.mv)
    {
        snapshotMvOnCmdList(cmdList, in, slot, dConsumedX, dConsumedY, dArrivedX, dArrivedY, dtUs);
        if (mvRing_[slot].valid && mvRing_[slot].frameId == in.frameId && mvRing_[slot].tex)
            lastUpscalerMvSlot_ = static_cast<int>(slot);
    }
}

void FrameWarpEngine::onStreamlineResources(ID3D12Resource* depth, uint32_t depthW, uint32_t depthH,
                                            ID3D12Resource* hudless, uint32_t hudlessW, uint32_t hudlessH,
                                            uint32_t depthState, uint32_t hudlessState, uint32_t frameId,
                                            ID3D12GraphicsCommandList* cmdList, uint32_t depthLifecycle,
                                            uint32_t hudlessLifecycle)
{
    std::scoped_lock lock(stateMutex_);
    if (!initialized_.load(std::memory_order_relaxed) || !config_.enabled || deviceLost_)
        return;

    CameraConstants latest {};
    const bool hasLatestCam = cameraTracker_.latestCamera(latest);

    if (depth)
    {
        const bool latestDepthSnapshotted = hasLatestCam && latest.frameId != 0u &&
                                            depthRing_[latest.frameId % kSnapshotSlots].valid &&
                                            depthRing_[latest.frameId % kSnapshotSlots].frameId == latest.frameId;
        const LegacyTagResolution depthRes =
            resolveLegacyTagFrame(frameId, depthLifecycle, d3d12::kResourceLifecycleValidUntilPresent, hasLatestCam,
                                  latest.frameId, latestDepthSnapshotted);

        setTaggedResource(taggedDepth_, depth);
        taggedDepthW_ = depthW;
        taggedDepthH_ = depthH;
        taggedDepthState_ = depthState;
        taggedDepthLifecycle_ = depthLifecycle;
        taggedDepthUs_ = RawMouseInput::nowUs();
        taggedDepthPersistent_ = depthRes.markPersistent;
        taggedDepthPending_ = depthRes.markPending;
        taggedDepthFrameId_ = depthRes.stampNow ? depthRes.snapFrameId : 0u;
        hasTaggedDepthFrameId_ = depthRes.stampNow && (depthRes.snapFrameId != 0u);
        taggedDepthLiveUsable_ = (depthLifecycle == d3d12::kResourceLifecycleValidUntilPresent) &&
                                 d3d12::isSafeLiveCopyState(depthState) && d3d12::isUsableLiveDepthResource(depth);

        if (cmdList && depthRes.stampNow && depthRes.snapFrameId != 0u)
        {
            if (snapshotDepthOnCmdList(cmdList, depthRes.snapFrameId, depth, depthW, depthH, depthState,
                                       /*isUpscaler=*/false))
            {
                hasSeenStreamlineDepth_ = true;
                lastStreamlineDepthUs_ = RawMouseInput::nowUs();
            }
        }
    }
    if (hudless)
    {
        const bool latestHudlessSnapshotted = hasLatestCam && latest.frameId != 0u &&
                                              hudlessRing_[latest.frameId % kSnapshotSlots].valid &&
                                              hudlessRing_[latest.frameId % kSnapshotSlots].frameId == latest.frameId;
        const LegacyTagResolution hudlessRes =
            resolveLegacyTagFrame(frameId, hudlessLifecycle, d3d12::kResourceLifecycleValidUntilPresent, hasLatestCam,
                                  latest.frameId, latestHudlessSnapshotted);

        setTaggedResource(taggedHudless_, hudless);
        taggedHudlessW_ = hudlessW;
        taggedHudlessH_ = hudlessH;
        taggedHudlessState_ = hudlessState;
        taggedHudlessLifecycle_ = hudlessLifecycle;
        taggedHudlessPersistent_ = hudlessRes.markPersistent;
        taggedHudlessPending_ = hudlessRes.markPending;
        taggedHudlessFrameId_ = hudlessRes.stampNow ? hudlessRes.snapFrameId : 0u;
        hasTaggedHudlessFrameId_ = hudlessRes.stampNow && (hudlessRes.snapFrameId != 0u);

        // Defer eValidUntilPresent HUD-less buffers to Present-time live copy so early batch tags
        // before post-processing/tonemapping never lock an unrendered or previous-frame HUD-less buffer.
        if (cmdList && hudlessRes.stampNow && hudlessRes.snapFrameId != 0u &&
            shouldSnapshotHudlessEarly(config_.useHudless, hudlessLifecycle,
                                       d3d12::kResourceLifecycleValidUntilPresent))
        {
            snapshotHudlessOnCmdList(cmdList, hudlessRes.snapFrameId, hudless, hudlessState);
        }
    }
}

void FrameWarpEngine::onStreamlineEvaluate(uint32_t frameId, ID3D12GraphicsCommandList* cmdList)
{
    std::scoped_lock lock(stateMutex_);
    if (!initialized_.load(std::memory_order_relaxed) || !config_.enabled || deviceLost_ || !cmdList)
        return;

    const uint32_t slot = frameId % kSnapshotSlots;
    const bool depthTagMatches =
        taggedDepthPersistent_ || taggedDepthPending_ || (hasTaggedDepthFrameId_ && taggedDepthFrameId_ == frameId);
    if (taggedDepth_ && depthTagMatches && !(depthRing_[slot].valid && depthRing_[slot].frameId == frameId))
    {
        if (taggedDepthPending_)
        {
            taggedDepthFrameId_ = frameId;
            hasTaggedDepthFrameId_ = (frameId != 0u);
            taggedDepthPending_ = false;
        }
        if (snapshotDepthOnCmdList(cmdList, frameId, taggedDepth_, taggedDepthW_, taggedDepthH_, taggedDepthState_,
                                   /*isUpscaler=*/false))
        {
            hasSeenStreamlineDepth_ = true;
            lastStreamlineDepthUs_ = RawMouseInput::nowUs();
        }
    }

    const bool hudlessTagMatches =
        taggedHudlessPending_ || (hasTaggedHudlessFrameId_ && taggedHudlessFrameId_ == frameId);
    if (taggedHudless_ && hudlessTagMatches &&
        shouldSnapshotHudlessEarly(config_.useHudless, taggedHudlessLifecycle_,
                                   d3d12::kResourceLifecycleValidUntilPresent) &&
        !(hudlessRing_[slot].valid && hudlessRing_[slot].frameId == frameId))
    {
        if (taggedHudlessPending_)
        {
            taggedHudlessFrameId_ = frameId;
            hasTaggedHudlessFrameId_ = (frameId != 0u);
            taggedHudlessPending_ = false;
        }
        snapshotHudlessOnCmdList(cmdList, frameId, taggedHudless_, taggedHudlessState_);
    }
}

void FrameWarpEngine::completePendingLatencySample(bool waitedOnPreviousFence)
{
    if (!pendingLatSample_.valid || !fence_ || deviceLost_)
        return;

    const UINT64 completed = fence_->GetCompletedValue();
    if (d3d12::isDeviceRemovedFence(completed))
    {
        markDeviceLost("D3D12 device removed (fence sentinel)");
        return;
    }
    if (completed < pendingLatSample_.fenceValue)
        return;

    const uint64_t afterWaitUs = RawMouseInput::nowUs();
    const uint64_t elapsedUs =
        (afterWaitUs > pendingLatSample_.submitUs) ? (afterWaitUs - pendingLatSample_.submitUs) : 0ull;
    uint64_t gpuDoneUs = afterWaitUs;
    double gpuMs = 0.0;
    const bool hasValidGpuTimestamp =
        pendingLatSample_.hasTimestamps && timestampMap_ && pendingLatSample_.timestampSlot < kPresentSlots &&
        d3d12::tryComputeGpuDurationMs(timestampMap_[pendingLatSample_.timestampSlot * 2u],
                                       timestampMap_[pendingLatSample_.timestampSlot * 2u + 1u],
                                       pendingLatSample_.timestampFreqHz, gpuMs);
    if (pendingLatSample_.hasTimestamps && pendingLatSample_.timestampSlot < kPresentSlots)
        slots_[pendingLatSample_.timestampSlot].timestampPending = false;

    if (hasValidGpuTimestamp)
    {
        const float execMs = std::clamp(static_cast<float>(gpuMs), 0.01f, 80.0f);
        gpuQueueEmaMs_ = (gpuQueueEmaMs_ <= 0.0f) ? execMs : (gpuQueueEmaMs_ * 0.85f + execMs * 0.15f);
        const uint64_t gpuExecUs = std::min<uint64_t>(elapsedUs, static_cast<uint64_t>(std::llround(gpuMs * 1000.0)));
        gpuDoneUs = pendingLatSample_.submitUs + gpuExecUs;
    }
    else if (waitedOnPreviousFence && pendingLatSample_.fenceValue == fenceValue_)
    {
        const float execMs = std::clamp(static_cast<float>(elapsedUs) / 1000.0f, 0.2f, 80.0f);
        gpuQueueEmaMs_ = (gpuQueueEmaMs_ <= 0.0f) ? execMs : (gpuQueueEmaMs_ * 0.85f + execMs * 0.15f);
    }
    else
    {
        const uint64_t estExecUs = (gpuQueueEmaMs_ > 0.1f)
                                       ? std::min<uint64_t>(elapsedUs, static_cast<uint64_t>(gpuQueueEmaMs_ * 1000.0f))
                                       : (elapsedUs / 2ull);
        gpuDoneUs = pendingLatSample_.submitUs + estExecUs;
    }

    if (pendingLatSample_.hasMotion)
    {
        const float nativeMs = std::clamp(static_cast<float>(gpuDoneUs > pendingLatSample_.anchorMouseUs
                                                                 ? gpuDoneUs - pendingLatSample_.anchorMouseUs
                                                                 : 0ull) /
                                              1000.0f,
                                          0.0f, 200.0f);
        const float warpMs = std::clamp(static_cast<float>(gpuDoneUs > pendingLatSample_.effectiveUsedUs
                                                               ? gpuDoneUs - pendingLatSample_.effectiveUsedUs
                                                               : 0ull) /
                                            1000.0f,
                                        0.0f, nativeMs);
        nativeLatencyEmaMs_ =
            (nativeLatencyEmaMs_ <= 0.0f) ? nativeMs : (nativeLatencyEmaMs_ * 0.88f + nativeMs * 0.12f);
        turnLatencyEmaMs_ = (turnLatencyEmaMs_ <= 0.0f) ? warpMs : (turnLatencyEmaMs_ * 0.88f + warpMs * 0.12f);
        status_.nativeTurnLatencyMs = nativeLatencyEmaMs_;
        status_.turnLatencyMs = turnLatencyEmaMs_;
    }
    pendingLatSample_.valid = false;
}

void FrameWarpEngine::submitMvProbeOnly(ID3D12CommandQueue* queue, int depthSlot, bool depthFromUpscaler, int mvSlot)
{
    if (!initialized_.load(std::memory_order_relaxed) || deviceLost_ || !queue || !fence_ || mvSlot < 0 ||
        mvRing_[mvSlot].probed || !cmdList_ || !mvProbePso_ || !mvProbeRootSig_ || !auxHeap_)
        return;

    const uint32_t presentSlotIdx = static_cast<uint32_t>(presentCount_ % kPresentSlots);
    FrameSlot& slot = slots_[presentSlotIdx];
    if (!slot.alloc || !slot.mvProbeReadback || !slot.mvProbeMap)
        return;

    bool needWait = false;
    if (fence_ && fenceValue_ > 0ull)
    {
        const UINT64 completed = fence_->GetCompletedValue();
        if (d3d12::isDeviceRemovedFence(completed))
        {
            markDeviceLost("D3D12 device removed (fence sentinel)");
            return;
        }
        needWait = (completed < fenceValue_);
    }
    if (needWait && !waitForGpuFence(fenceValue_, 100u))
        return;

    completePendingLatencySample(needWait);
    processCompletedMvProbes();
    flushRetiredResources(false);
    if (deviceLost_)
        return;

    if (FAILED(slot.alloc->Reset()) || FAILED(cmdList_->Reset(slot.alloc, nullptr)))
        return;

    const bool didDepthExtract = dispatchDepthExtractPass(presentSlotIdx, depthSlot, depthFromUpscaler);
    const bool submitted = dispatchMvProbePass(presentSlotIdx, depthSlot, depthFromUpscaler, mvSlot, true);
    if (FAILED(cmdList_->Close()) || !submitted)
        return;

    ID3D12CommandList* lists[] = { cmdList_ };
    queue->ExecuteCommandLists(1, lists);
    const uint64_t nextFence = fenceValue_ + 1ull;
    const HRESULT sigHr = queue->Signal(fence_, nextFence);
    if (FAILED(sigHr))
    {
        markDeviceLost("D3D12 queue->Signal failed during MV probe");
        return;
    }
    fenceValue_ = nextFence;
    slot.fenceValue = nextFence;
    if (depthSlot >= 0)
    {
        DepthSnapshot& d = depthSnapshotAt(depthSlot, depthFromUpscaler);
        d.inFlightFenceValue = nextFence;
        if (didDepthExtract)
            d.extracted = true;
    }
    slot.mvProbeFenceValue = nextFence;
    slot.mvProbePending = true;
    mvRing_[mvSlot].inFlightFenceValue = nextFence;
    mvRing_[mvSlot].probed = true;
}

bool FrameWarpEngine::onBeforePresent(ID3D12CommandQueue* queue, ID3D12Resource* backbuffer, uint32_t frameId)
{
    std::scoped_lock lock(stateMutex_);
    ++presentCount_;
    flushRetiredResources(false);
    completePendingLatencySample(false);
    processCompletedMvProbes();

    status_.warpedThisFrame = false;
    status_.hudlessActive = false;
    status_.temporalHudActive = false;
    status_.gunMaskActive = false;
    status_.charMaskActive = false;
    status_.edgeBlurActive = false;
    status_.mirrorEdgePadActive = false;
    status_.usingDepthSnapshot = false;
    status_.usingUniversalCamera = false;
    status_.hasMotionVectors = false;
    status_.drawAheadActive = false;
    status_.hasCamera = false;
    status_.hasDepth = false;
    status_.hasPresentMarkers = false;
    status_.detectedPivotMeters = cameraTracker_.estimatedPivotDistance();
    const InputAnchorPhase activeInputPhase = cameraTracker_.detectedInputAnchorPhase();
    status_.inputAnchorPhase = activeInputPhase;
    status_.inputAnchorPhaseLocked = cameraTracker_.isInputAnchorPhaseLocked();
    cameraTracker_.inputPhaseCorrelations(status_.inputPhaseCorrStart, status_.inputPhaseCorrEnd,
                                          status_.inputPhaseCorrPrevStart);

    const auto skipAndPause = [this](WarpPauseReason reason, WarpSkipBucket bucket) -> bool
    {
        pauseDrawAhead();
        reversalScaleEma_ = 1.0f;
        recordWarpSkip(status_, reason, bucket);
        return false;
    };

    const auto bucketForPauseReason = [](WarpPauseReason reason) -> WarpSkipBucket
    {
        switch (reason)
        {
        case WarpPauseReason::CameraStillDuringMouse:
            return WarpSkipBucket::Still;
        case WarpPauseReason::CalibratingSensitivity:
            return WarpSkipBucket::Calibrating;
        case WarpPauseReason::NoLiveMouse:
            return WarpSkipBucket::NoLiveMouse;
        case WarpPauseReason::Disabled:
            return WarpSkipBucket::Disabled;
        case WarpPauseReason::NoCameraConstants:
            return WarpSkipBucket::Camera;
        case WarpPauseReason::NoDepthBuffer:
            return WarpSkipBucket::NoDepth;
        case WarpPauseReason::NoPresentMarkers:
            return WarpSkipBucket::NoMarker;
        default:
            return WarpSkipBucket::Other;
        }
    };

    if (!initialized_.load(std::memory_order_relaxed) || !status_.ngxReady || deviceLost_)
        return skipAndPause(WarpPauseReason::NgxUnavailable, WarpSkipBucket::Other);

    if (!config_.enabled)
    {
        const uint32_t effectiveFrameId = hasPresentingFrameId_ ? presentingFrameId_ : frameId;
        CameraConstants cam {};
        bool exact = false;
        if (cameraTracker_.findCamera(effectiveFrameId, cam, &exact))
        {
            uint64_t simUs = 0;
            uint64_t anchorUs = cam.timestampUs;
            bool foundSimUs = false;
            if (activeInputPhase == InputAnchorPhase::SimEnd)
            {
                foundSimUs = cameraTracker_.findSimulationEnd(cam.frameId, simUs);
            }
            else if (activeInputPhase == InputAnchorPhase::PrevSimStart && cam.frameId > 0u)
            {
                foundSimUs = cameraTracker_.findSimulationStart(cam.frameId - 1u, simUs);
            }
            else if (activeInputPhase == InputAnchorPhase::PrevMidSimStart)
            {
                uint64_t us1 = 0;
                uint64_t us2 = 0;
                if (cam.frameId >= 2u && cameraTracker_.findSimulationStart(cam.frameId - 1u, us1) &&
                    cameraTracker_.findSimulationStart(cam.frameId - 2u, us2) && us1 >= us2)
                {
                    simUs = us2 + (us1 - us2) / 2ull;
                    foundSimUs = true;
                }
                else if (cam.frameId > 0u)
                {
                    foundSimUs = cameraTracker_.findSimulationStart(cam.frameId - 1u, simUs);
                }
            }
            else if (activeInputPhase == InputAnchorPhase::Prev2SimStart)
            {
                foundSimUs = (cam.frameId >= 2u && cameraTracker_.findSimulationStart(cam.frameId - 2u, simUs)) ||
                             (cam.frameId > 0u && cameraTracker_.findSimulationStart(cam.frameId - 1u, simUs));
            }
            if (!foundSimUs)
                foundSimUs = cameraTracker_.findSimulationStart(cam.frameId, simUs);
            if (foundSimUs)
                anchorUs = simUs;
            const uint64_t nowUs = RawMouseInput::nowUs();
            if (nowUs > anchorUs && (nowUs - anchorUs) <= 150000ull)
            {
                const float ageMs = static_cast<float>(nowUs - anchorUs) / 1000.0f;
                status_.lastAnchorAgeMs = ageMs;
                const float sampleMs = std::clamp(ageMs + gpuQueueEmaMs_, 0.0f, 200.0f);
                nativeLatencyEmaMs_ =
                    (nativeLatencyEmaMs_ <= 0.0f) ? sampleMs : (nativeLatencyEmaMs_ * 0.88f + sampleMs * 0.12f);
                status_.nativeTurnLatencyMs = nativeLatencyEmaMs_;
                status_.turnLatencyMs = nativeLatencyEmaMs_;
            }
        }
        temporalHud_.reset();
        fgWarpGate_.reset();
        reversalScaleEma_ = 1.0f;
        drawAheadReachEmaSec_ = 0.0f;
        smoothedOrbitPivot_ = OrbitPivotParams {};
        lastLoggedFgWarpScale_ = -1.0f;
        status_.fgWarpScale = 1.0f;
        status_.fgEffectiveMultiplier = 1.0f;
        setTaggedResource(taggedDepth_, nullptr);
        setTaggedResource(taggedHudless_, nullptr);
        hasTaggedDepthFrameId_ = false;
        taggedDepthPending_ = false;
        taggedDepthPersistent_ = false;
        taggedDepthLiveUsable_ = false;
        taggedDepthUs_ = 0;
        hasTaggedHudlessFrameId_ = false;
        taggedHudlessPending_ = false;
        taggedHudlessPersistent_ = false;
        return skipAndPause(WarpPauseReason::Disabled, WarpSkipBucket::Disabled);
    }

    if (!queue || !backbuffer)
        return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Other);

    const uint64_t presentNowUs = RawMouseInput::nowUs();
    const bool hostFgActive = hostFgActive_.load(std::memory_order_acquire);
    const bool streamlineCamFresh = isTimestampFreshUs(hasSeenStreamlineCam_, lastStreamlineCamUs_, presentNowUs);
    const bool streamlineMarkersFresh = isTimestampFreshUs(hasPresentingFrameId_, lastPresentStartUs_, presentNowUs);
    const bool streamlineDepthFresh = isTimestampFreshUs(hasSeenStreamlineDepth_, lastStreamlineDepthUs_, presentNowUs);
    const bool streamlineLiveDepthReady =
        !hostFgActive && taggedDepth_ != nullptr && taggedDepthLiveUsable_ &&
        (taggedDepthPersistent_ || isTimestampFreshUs(hasTaggedDepthFrameId_, taggedDepthUs_, presentNowUs));
    const bool upscalerDepthFresh = isTimestampFreshUs(lastUpscalerDepthSlot_ >= 0, lastUpscalerDepthUs_, presentNowUs);
    const bool universalCamFresh = hasFreshUpscalerFrame(upscalerFrameRing_, presentNowUs);
    status_.hasPresentMarkers = streamlineMarkersFresh;

    const bool useUniversalPath =
        (config_.cameraSource == CameraSourceMode::Universal) ||
        (config_.cameraSource == CameraSourceMode::Auto &&
         !shouldPreferStreamlineAuto(streamlineCamFresh, streamlineMarkersFresh,
                                     streamlineDepthFresh || streamlineLiveDepthReady || upscalerDepthFresh,
                                     universalCamFresh));
    status_.usingUniversalCamera = useUniversalPath;
    status_.hasCamera = useUniversalPath ? universalCamFresh : streamlineCamFresh;
    status_.hasDepth = useUniversalPath ? upscalerDepthFresh
                                        : (streamlineDepthFresh || streamlineLiveDepthReady || upscalerDepthFresh);

    const uint32_t effectiveFrameId = hasPresentingFrameId_ ? presentingFrameId_ : frameId;

    CameraConstants renderedCam {};
    int upscalerFrameSlot = -1;
    bool upscalerExactMatch = false;
    bool upscalerAlreadyPresented = false;
    if (useUniversalPath)
    {
        upscalerFrameSlot = selectUpscalerFrameSlot(upscalerFrameRing_, lastUpscalerFrameSlot_, frameId, presentNowUs,
                                                    upscalerExactMatch, upscalerAlreadyPresented);
        (void) upscalerExactMatch;
        if (upscalerFrameSlot < 0)
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);

        const UpscalerFrameState& fs = upscalerFrameRing_[upscalerFrameSlot];
        renderedCam = fs.cam;
        const bool effectiveUpscalerDepthInv =
            d3d12::resolveDepthInverted(fs.rawDepthInverted, config_.depthInvertedOverride);
        const float desiredFovRad = (config_.manualFovDeg >= 20.0f && config_.manualFovDeg <= 140.0f)
                                        ? math::degToRad(config_.manualFovDeg)
                                        : renderedCam.fovYRad;
        if (std::fabs(desiredFovRad - renderedCam.fovYRad) > 1e-3f ||
            effectiveUpscalerDepthInv != renderedCam.depthInverted)
        {
            renderedCam = math::buildViewSpaceCamera(renderedCam.frameId, desiredFovRad, renderedCam.aspectRatio,
                                                     renderedCam.nearPlane, renderedCam.farPlane,
                                                     effectiveUpscalerDepthInv, renderedCam.timestampUs);
        }
    }
    else
    {
        if (!streamlineMarkersFresh)
        {
            status_.hasDepth = streamlineDepthFresh || streamlineLiveDepthReady || upscalerDepthFresh;
            return skipAndPause(WarpPauseReason::NoPresentMarkers, WarpSkipBucket::NoMarker);
        }

        bool exactCamMatch = false;
        if (!cameraTracker_.findCamera(presentingFrameId_, renderedCam, &exactCamMatch) || !exactCamMatch)
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);
    }

    const bool liveMouse = liveMouseActive_.load(std::memory_order_acquire);
    status_.liveMouseActive = liveMouse;

    const uint32_t cadenceFrameId = (!useUniversalPath) ? presentingFrameId_ : renderedCam.frameId;
    FgPresentPhase fgPhase =
        fgCadence_.observePresent(cadenceFrameId, presentNowUs, config_.fgTimingMode, hostFgActive);
    status_.detectedFgMultiplier = fgPhase.multiplier;
    status_.fgEffectiveMultiplier = fgCadence_.effectiveMultiplier();
    status_.fgBaseMs = static_cast<float>(fgCadence_.baseFrameIntervalUs()) / 1000.0f;
    status_.fgSpanMs = static_cast<float>(fgCadence_.cycleSpanUs()) / 1000.0f;
    status_.lastEarlierMs = static_cast<float>(fgPhase.targetEarlierUs) / 1000.0f;

    if (fgPhase.overflow)
        return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Overflow);

    if (useUniversalPath)
    {
        if (shouldSkipUniversalFgPresent(hostFgActive, fgPhase.multiplier, fgPhase.isGenerated, fgPhase.isSteady,
                                         fgPhase.overflow, upscalerAlreadyPresented))
        {
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);
        }
        upscalerFrameRing_[upscalerFrameSlot].presented = true;
    }

    // Apply continuous spaced-present marker jitter offset (-1 / 0 / +1) in Streamline mode.
    // Never revert targetFrameId to effectiveFrameId while retaining a non-zero offset phase.
    uint32_t targetFrameId = useUniversalPath ? renderedCam.frameId : effectiveFrameId;
    if (!useUniversalPath && fgPhase.frameOffset != 0)
    {
        const ShiftedTargetResult shifted = resolveShiftedTargetFrameId(effectiveFrameId, fgPhase.frameOffset);
        if (shifted.shouldSkip)
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);

        CameraConstants shiftedCam {};
        bool shiftedExact = false;
        if (!cameraTracker_.findCamera(shifted.targetFrameId, shiftedCam, &shiftedExact) || !shiftedExact)
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);

        renderedCam = shiftedCam;
        targetFrameId = shifted.targetFrameId;
    }

    // Pick a frame-matched depth snapshot. Fallback slots must be within 1 frame and <= 100 ms.
    // Never read live game depth while FG is active.
    ID3D12Resource* depthTex = nullptr;
    int depthSlot = -1;
    bool depthFromUpscaler = false;
    uint32_t depthW = 0;
    uint32_t depthH = 0;
    bool usingLiveDepth = false;

    const auto isDepthSlotUsable = [this](int slotIdx, bool fromUpscaler) -> bool
    {
        if (slotIdx < 0 || slotIdx >= static_cast<int>(kSnapshotSlots))
            return false;
        const DepthSnapshot& d = depthSnapshotAt(slotIdx, fromUpscaler);
        return d.valid && d.tex && (!d.needsExtract || (depthExtractPso_ && depthExtractRootSig_ && auxHeap_));
    };

    const auto selectExactDepth = [&](uint32_t slotIdx, bool fromUpscaler) -> bool
    {
        if (!isDepthSlotUsable(static_cast<int>(slotIdx), fromUpscaler))
            return false;
        const DepthSnapshot& d = depthSnapshotAt(static_cast<int>(slotIdx), fromUpscaler);
        if (!isSnapshotExactFresh(d.valid, d.frameId, targetFrameId, d.timestampUs, presentNowUs))
            return false;
        depthSlot = static_cast<int>(slotIdx);
        depthFromUpscaler = fromUpscaler;
        return true;
    };

    const auto selectFallbackDepth = [&](int slotIdx, bool fromUpscaler) -> bool
    {
        if (!isDepthSlotUsable(slotIdx, fromUpscaler))
            return false;
        const DepthSnapshot& d = depthSnapshotAt(slotIdx, fromUpscaler);
        if (!isSnapshotFallbackFresh(d.valid, d.frameId, targetFrameId, d.timestampUs, presentNowUs))
            return false;
        depthSlot = slotIdx;
        depthFromUpscaler = fromUpscaler;
        return true;
    };

    const uint32_t snapSlot = targetFrameId % kSnapshotSlots;
    if (useUniversalPath)
    {
        if (upscalerDepthFresh)
        {
            if (!selectExactDepth(snapSlot, true))
                selectFallbackDepth(lastUpscalerDepthSlot_, true);
        }
    }
    else
    {
        bool foundDepth = false;
        if (streamlineDepthFresh)
        {
            foundDepth = selectExactDepth(snapSlot, false);
            if (!foundDepth)
                foundDepth = selectFallbackDepth(lastDepthSlot_, false);
        }
        if (!foundDepth && upscalerDepthFresh)
        {
            foundDepth = selectExactDepth(snapSlot, true);
            if (!foundDepth)
                selectFallbackDepth(lastUpscalerDepthSlot_, true);
        }
    }

    int mvSlot = -1;
    if (useUniversalPath)
    {
        if (mvRing_[snapSlot].tex && isSnapshotExactFresh(mvRing_[snapSlot].valid, mvRing_[snapSlot].frameId,
                                                          targetFrameId, mvRing_[snapSlot].timestampUs, presentNowUs))
        {
            mvSlot = static_cast<int>(snapSlot);
        }
        else if (lastUpscalerMvSlot_ >= 0 && lastUpscalerMvSlot_ < static_cast<int>(kSnapshotSlots) &&
                 mvRing_[lastUpscalerMvSlot_].tex &&
                 isSnapshotFallbackFresh(mvRing_[lastUpscalerMvSlot_].valid, mvRing_[lastUpscalerMvSlot_].frameId,
                                         targetFrameId, mvRing_[lastUpscalerMvSlot_].timestampUs, presentNowUs))
        {
            mvSlot = lastUpscalerMvSlot_;
        }
        status_.hasMotionVectors = (mvSlot >= 0);
    }
    else if (!config_.thirdPersonCharMask)
    {
        lastUpscalerMvSlot_ = -1;
    }

    if (depthSlot >= 0)
    {
        const DepthSnapshot& d = depthSnapshotAt(depthSlot, depthFromUpscaler);
        depthTex = d.tex;
        depthW = d.depthW;
        depthH = d.depthH;
        status_.usingDepthSnapshot = true;
    }
    else if (isLiveDepthEligible(useUniversalPath, fgPhase.multiplier, hostFgActive, taggedDepth_ != nullptr,
                                 taggedDepthPersistent_, hasTaggedDepthFrameId_, taggedDepthFrameId_, targetFrameId,
                                 taggedDepthLifecycle_, d3d12::kResourceLifecycleValidUntilPresent,
                                 d3d12::isSafeLiveCopyState(taggedDepthState_),
                                 d3d12::isUsableLiveDepthResource(taggedDepth_)))
    {
        const D3D12_RESOURCE_DESC liveDesc = taggedDepth_->GetDesc();
        const uint32_t liveW = static_cast<uint32_t>(liveDesc.Width);
        const uint32_t liveH = liveDesc.Height;
        depthTex = taggedDepth_;
        depthW = (taggedDepthW_ > 0u && taggedDepthW_ <= liveW) ? taggedDepthW_ : liveW;
        depthH = (taggedDepthH_ > 0u && taggedDepthH_ <= liveH) ? taggedDepthH_ : liveH;
        usingLiveDepth = true;
    }

    status_.hasDepth = (depthTex != nullptr);
    if (!depthTex)
        return skipAndPause(WarpPauseReason::NoDepthBuffer, WarpSkipBucket::NoDepth);

    const bool fgActive = (fgPhase.multiplier > 1u) || hostFgActive;
    if (fgActive && !liveMouse)
    {
        FgWarpGateInput gateIn {};
        gateIn.fgActive = true;
        gateIn.autoSensitivity = config_.autoSensitivity;
        gateIn.liveMouse = false;
        gateIn.fgMultiplier = (fgPhase.multiplier > 1u) ? fgPhase.multiplier : 2u;
        fgWarpGate_.evaluate(gateIn);
        status_.fgWarpScale = 0.0f;
        return skipAndPause(WarpPauseReason::NoLiveMouse, WarpSkipBucket::NoLiveMouse);
    }

    const CameraConstants anchorCam = renderedCam;
    CameraConstants sourceCam = renderedCam;
    if (fgPhase.isGenerated)
    {
        CameraConstants prevCam {};
        CameraConstants curCam {};
        if (!cameraTracker_.findCameraPair(targetFrameId, prevCam, curCam))
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);

        const float fwdDot = math::vec3Dot(math::vec3Normalize(prevCam.fwd), math::vec3Normalize(curCam.fwd));
        if (fwdDot <= 0.8f)
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);

        sourceCam = interpolateCamera(prevCam, curCam, fgPhase.phaseT);
    }

    // Determine anchor mouse totals and floored target mouse totals.
    uint64_t anchorMouseUs = anchorCam.timestampUs;
    int64_t anchorMouseX = 0;
    int64_t anchorMouseY = 0;
    uint64_t anchorMouseSeq = 0;
    uint64_t anchorTravelX = 0;
    uint64_t anchorTravelY = 0;
    int64_t anchorLeadX = 0;
    int64_t anchorLeadY = 0;
    bool haveAnchorMouse = false;
    const auto findStreamlineAnchor = [&](uint32_t fid, uint64_t& outUs, int64_t& outMx, int64_t& outMy, bool& outHasM,
                                          uint64_t& outSeq, uint64_t& outTrvX, uint64_t& outTrvY, int64_t& outLeadX,
                                          int64_t& outLeadY) -> bool
    {
        const auto lookupStartAt = [&](uint32_t lookupFid, uint64_t& us, int64_t& mx, int64_t& my, bool& hasM,
                                       uint64_t& seq, uint64_t& trvX, uint64_t& trvY, int64_t& leadX,
                                       int64_t& leadY) -> bool
        {
            if (!cameraTracker_.findSimulationStart(lookupFid, us, &mx, &my, &hasM, &seq, &trvX, &trvY))
                return false;
            leadX = 0;
            leadY = 0;
            if (hasM)
            {
                std::scoped_lock simLock(simLeadMutex_);
                const SimLeadEntry& le = simLeadRing_[lookupFid % CameraTracker::kSimStartRingSize];
                if (le.valid && le.frameId == lookupFid)
                {
                    leadX = le.leadX;
                    leadY = le.leadY;
                }
            }
            return true;
        };

        const auto lookupStart = [&](uint32_t lookupFid) -> bool
        {
            return lookupStartAt(lookupFid, outUs, outMx, outMy, outHasM, outSeq, outTrvX, outTrvY, outLeadX, outLeadY);
        };

        const auto lookupEnd = [&](uint32_t lookupFid) -> bool
        {
            if (!cameraTracker_.findSimulationEnd(lookupFid, outUs, &outMx, &outMy, &outHasM, &outSeq, &outTrvX,
                                                  &outTrvY))
                return false;
            outLeadX = 0;
            outLeadY = 0;
            if (outHasM)
            {
                std::scoped_lock simLock(simLeadMutex_);
                const SimLeadEntry& le = simEndLeadRing_[lookupFid % CameraTracker::kSimStartRingSize];
                if (le.valid && le.frameId == lookupFid)
                {
                    outLeadX = le.leadX;
                    outLeadY = le.leadY;
                }
            }
            return true;
        };

        if (activeInputPhase == InputAnchorPhase::SimEnd)
            return lookupEnd(fid) || lookupStart(fid);
        if (activeInputPhase == InputAnchorPhase::PrevSimStart)
            return (fid > 0u && lookupStart(fid - 1u)) || lookupStart(fid);
        if (activeInputPhase == InputAnchorPhase::PrevMidSimStart)
        {
            uint64_t us1 = 0;
            uint64_t us2 = 0;
            int64_t mx1 = 0;
            int64_t my1 = 0;
            int64_t mx2 = 0;
            int64_t my2 = 0;
            bool hasM1 = false;
            bool hasM2 = false;
            uint64_t seq1 = 0;
            uint64_t seq2 = 0;
            uint64_t trvX1 = 0;
            uint64_t trvY1 = 0;
            uint64_t trvX2 = 0;
            uint64_t trvY2 = 0;
            int64_t leadX1 = 0;
            int64_t leadY1 = 0;
            int64_t leadX2 = 0;
            int64_t leadY2 = 0;
            if (fid >= 2u && lookupStartAt(fid - 1u, us1, mx1, my1, hasM1, seq1, trvX1, trvY1, leadX1, leadY1) &&
                lookupStartAt(fid - 2u, us2, mx2, my2, hasM2, seq2, trvX2, trvY2, leadX2, leadY2) && hasM1 && hasM2 &&
                us1 >= us2 && seq1 >= seq2)
            {
                outUs = us2 + (us1 - us2) / 2ull;
                int64_t rawMx = 0;
                int64_t rawMy = 0;
                rawInput_.ring().totalsAndTravelAt(outUs, seq2, rawMx, rawMy, outTrvX, outTrvY);
                outLeadX = (leadX1 + leadX2) / 2;
                outLeadY = (leadY1 + leadY2) / 2;
                outMx = rawMx + outLeadX;
                outMy = rawMy + outLeadY;
                outSeq = seq2;
                outHasM = true;
                return true;
            }
            return (fid > 0u && lookupStart(fid - 1u)) || lookupStart(fid);
        }
        if (activeInputPhase == InputAnchorPhase::Prev2SimStart)
            return (fid >= 2u && lookupStart(fid - 2u)) || (fid > 0u && lookupStart(fid - 1u)) || lookupStart(fid);
        return lookupStart(fid);
    };

    if (useUniversalPath)
    {
        const UpscalerFrameState& fs = upscalerFrameRing_[upscalerFrameSlot];
        if (fs.hasAnchor)
        {
            anchorMouseUs = fs.anchorUs;
            anchorMouseX = fs.anchorMouseX;
            anchorMouseY = fs.anchorMouseY;
            anchorMouseSeq = fs.anchorMouseSeq;
            anchorTravelX = fs.anchorTravelX;
            anchorTravelY = fs.anchorTravelY;
            anchorLeadX = fs.anchorLeadX;
            anchorLeadY = fs.anchorLeadY;
            haveAnchorMouse = true;
        }
    }
    else
    {
        uint64_t simUs = 0;
        int64_t simMx = 0;
        int64_t simMy = 0;
        uint64_t simSeq = 0;
        uint64_t simTrvX = 0;
        uint64_t simTrvY = 0;
        int64_t simLeadX = 0;
        int64_t simLeadY = 0;
        bool simHasM = false;
        if (findStreamlineAnchor(anchorCam.frameId, simUs, simMx, simMy, simHasM, simSeq, simTrvX, simTrvY, simLeadX,
                                 simLeadY))
        {
            anchorMouseUs = simUs;
            if (simHasM)
            {
                anchorMouseX = simMx;
                anchorMouseY = simMy;
                anchorMouseSeq = simSeq;
                anchorTravelX = simTrvX;
                anchorTravelY = simTrvY;
                anchorLeadX = simLeadX;
                anchorLeadY = simLeadY;
                haveAnchorMouse = true;
            }
        }
    }

    uint64_t floorSeq = anchorMouseSeq;
    uint64_t floorUs = anchorMouseUs;
    if (haveAnchorMouse)
    {
        if (presentNowUs > anchorMouseUs && (presentNowUs - anchorMouseUs) > 150000ull)
            return skipAndPause(WarpPauseReason::NoCameraConstants, WarpSkipBucket::Camera);

        if (!useUniversalPath && fgPhase.isGenerated && targetFrameId > 0)
        {
            uint64_t prevSimUs = 0;
            int64_t prevMx = 0;
            int64_t prevMy = 0;
            uint64_t prevSeq = 0;
            uint64_t prevTrvX = 0;
            uint64_t prevTrvY = 0;
            int64_t prevLeadX = 0;
            int64_t prevLeadY = 0;
            bool prevHasM = false;
            if (findStreamlineAnchor(targetFrameId - 1u, prevSimUs, prevMx, prevMy, prevHasM, prevSeq, prevTrvX,
                                     prevTrvY, prevLeadX, prevLeadY) &&
                prevHasM && prevSeq <= anchorMouseSeq && prevSimUs <= anchorMouseUs)
            {
                floorSeq = prevSeq;
                floorUs = prevSimUs + ((anchorMouseUs - prevSimUs) * static_cast<uint64_t>(fgPhase.subIndex + 1u)) /
                                          static_cast<uint64_t>(fgPhase.multiplier);
            }
        }
    }

    status_.lastAnchorAgeMs =
        (presentNowUs > anchorMouseUs) ? static_cast<float>(presentNowUs - anchorMouseUs) / 1000.0f : 0.0f;

    const uint64_t inputDelayUs = static_cast<uint64_t>(std::clamp(config_.inputDelayMs, 0.0f, 30.0f) * 1000.0f);
    const auto computeAnchorDelta =
        [&](uint64_t nowUs, int32_t& outDx, int32_t& outDy, uint64_t* outEndUs, float* outReversalScale)
    {
        const uint64_t totalBackUs = fgPhase.targetEarlierUs + inputDelayUs;
        uint64_t endUs = (nowUs > totalBackUs) ? (nowUs - totalBackUs) : nowUs;
        int64_t targetX = 0;
        int64_t targetY = 0;
        float rawRevScale = 1.0f;
        if (haveAnchorMouse)
        {
            if (endUs < floorUs)
                endUs = floorUs;
            uint64_t targetTravelX = 0;
            uint64_t targetTravelY = 0;
            rawInput_.ring().totalsAndTravelAt(endUs, floorSeq, targetX, targetY, targetTravelX, targetTravelY);
            outDx = static_cast<int32_t>(targetX - anchorMouseX);
            outDy = static_cast<int32_t>(targetY - anchorMouseY);
            // Compare physical net displacement against physical travel so Draw Ahead lead never trips reversalScale.
            rawRevScale =
                computePhysicalReversalScale(targetX, targetY, targetTravelX, targetTravelY, anchorMouseX - anchorLeadX,
                                             anchorMouseY - anchorLeadY, anchorTravelX, anchorTravelY);
        }
        else
        {
            const uint64_t startUs =
                CameraTracker::clampMouseWindowStartUs(anchorMouseUs, endUs, config_.maxMouseWindowMs);
            int64_t fallbackAnchorX = 0;
            int64_t fallbackAnchorY = 0;
            rawInput_.ring().totalsAt(startUs, 0, fallbackAnchorX, fallbackAnchorY);
            rawInput_.ring().totalsAt(endUs, 0, targetX, targetY);
            outDx = static_cast<int32_t>(targetX - fallbackAnchorX);
            outDy = static_cast<int32_t>(targetY - fallbackAnchorY);
        }
        const float revScale = smoothReversalScale(reversalScaleEma_, rawRevScale);
        if (outEndUs)
            *outEndUs = endUs;
        if (outReversalScale)
            *outReversalScale = revScale;
    };

    int32_t anchorDx = 0;
    int32_t anchorDy = 0;
    uint64_t finalEndUs = presentNowUs;
    float reversalScale = 1.0f;
    computeAnchorDelta(presentNowUs, anchorDx, anchorDy, &finalEndUs, &reversalScale);

    const auto buildEffectiveConfig = [&](uint32_t padPxForCap, uint32_t widthForCap, bool mirrorPadActive,
                                          float fgScale) -> WarpConfig
    {
        return buildEffectiveWarpConfig(config_, sourceCam, fgActive, fgScale, padPxForCap, widthForCap,
                                        mirrorPadActive);
    };

    // Smooth FG warp gate: fade in/out on trust, cap-pinning, and anchor age without hard snapping.
    // At 1x (!fgActive), fgWarpScale is strictly 1.0 and 1x behaviour is unchanged.
    float fgWarpScale = 1.0f;
    const WarpConfig preFgCapCfg = buildEffectiveConfig(0u, 0u, false, 1.0f);
    if (fgActive)
    {
        WarpConfig probeCfg = config_;
        probeCfg.maxAngleDeg = 45.0f;
        CameraConstants probeTarget {};
        float probeYawDeg = 0.0f;
        float probePitchDeg = 0.0f;
        WarpPauseReason probePause = WarpPauseReason::None;
        const bool probeOk =
            cameraTracker_.computeTargetCameraFromAnchor(sourceCam, anchorCam, anchorDx, anchorDy, probeCfg,
                                                         probeTarget, probeYawDeg, probePitchDeg, probePause, 1.0f);
        if (!probeOk && probePause == WarpPauseReason::CameraStillDuringMouse)
        {
            temporalHud_.reset();
            if (useUniversalPath && mvSlot >= 0)
                submitMvProbeOnly(queue, depthSlot, depthFromUpscaler, mvSlot);
            return skipAndPause(WarpPauseReason::CameraStillDuringMouse, WarpSkipBucket::Still);
        }

        const float requestedAngleDeg = probeOk ? (std::max) (std::fabs(probeYawDeg), std::fabs(probePitchDeg)) : 0.0f;
        const float fgEdgeCapDeg = CameraTracker::effectiveMaxAngleDeg(sourceCam, preFgCapCfg, reversalScale);
        const bool yawTrustedForFov = cameraTracker_.isYawTrustedForFov(sourceCam.fovYRad);
        const bool pitchTrustedForFov = cameraTracker_.isPitchTrustedForFov(sourceCam.fovYRad);
        const bool usableCalib =
            !config_.autoSensitivity || (cameraTracker_.hasUsableYawCalibration(sourceCam.fovYRad) &&
                                         cameraTracker_.hasUsablePitchCalibration(sourceCam.fovYRad));

        FgWarpGateInput gateIn {};
        gateIn.fgActive = true;
        gateIn.autoSensitivity = config_.autoSensitivity;
        gateIn.yawTrusted = yawTrustedForFov && usableCalib;
        gateIn.pitchTrusted = pitchTrustedForFov && usableCalib;
        gateIn.liveMouse = liveMouse;
        gateIn.fgMultiplier = (fgPhase.multiplier > 1u) ? fgPhase.multiplier : 2u;
        gateIn.requestedAngleDeg = requestedAngleDeg;
        gateIn.maxAngleDeg = fgEdgeCapDeg;
        gateIn.anchorAgeMs = status_.lastAnchorAgeMs;

        const FgWarpGateResult gateRes = fgWarpGate_.evaluate(gateIn);
        fgWarpScale = gateRes.warpScale;
        status_.fgWarpScale = fgWarpScale;
        logFgWarpScaleIfChanged(presentNowUs, gateRes.warpScale, gateRes.trustScale, gateRes.capScale, gateRes.ageScale,
                                fgCadence_.effectiveMultiplier());

        if (gateRes.shouldSkip || !usableCalib || !probeOk)
        {
            const WarpPauseReason reason =
                (gateRes.pauseReason != WarpPauseReason::None)
                    ? gateRes.pauseReason
                    : ((!usableCalib || probePause == WarpPauseReason::CalibratingSensitivity)
                           ? WarpPauseReason::CalibratingSensitivity
                           : (probeOk ? WarpPauseReason::None : probePause));
            return skipAndPause(reason, bucketForPauseReason(reason));
        }
    }
    else
    {
        FgWarpGateInput gateIn {};
        gateIn.fgActive = false;
        gateIn.autoSensitivity = config_.autoSensitivity;
        gateIn.yawTrusted = cameraTracker_.isYawTrustedForFov(sourceCam.fovYRad);
        gateIn.pitchTrusted = cameraTracker_.isPitchTrustedForFov(sourceCam.fovYRad);
        gateIn.liveMouse = liveMouse;
        gateIn.fgMultiplier = 1u;
        fgWarpGate_.evaluate(gateIn);
        status_.fgWarpScale = 1.0f;
        lastLoggedFgWarpScale_ = -1.0f;
    }

    const WarpConfig preEffectiveCfg = buildEffectiveConfig(0u, 0u, false, fgWarpScale);

    CameraConstants targetCam {};
    float yawDeltaDeg = 0.0f;
    float pitchDeltaDeg = 0.0f;
    WarpPauseReason pauseReason = WarpPauseReason::None;
    if (!cameraTracker_.computeTargetCameraFromAnchor(sourceCam, anchorCam, anchorDx, anchorDy, preEffectiveCfg,
                                                      targetCam, yawDeltaDeg, pitchDeltaDeg, pauseReason,
                                                      reversalScale))
    {
        if (pauseReason == WarpPauseReason::CameraStillDuringMouse)
        {
            temporalHud_.reset();
            if (useUniversalPath && mvSlot >= 0)
                submitMvProbeOnly(queue, depthSlot, depthFromUpscaler, mvSlot);
        }
        return skipAndPause(pauseReason, bucketForPauseReason(pauseReason));
    }

    // Use camera-centered worldToView (pos = {0, 0, 0}) for both rendered and target
    // to preserve FP32 precision in large worlds (e.g. Night City) and avoid translation erosion.
    const Vec3 zeroPos { 0.0f, 0.0f, 0.0f };
    const bool sourceRhView = math::isRightHandedViewToClip(sourceCam.viewToClip);
    const Mat4 centeredRenderedW2V =
        math::buildWorldToView(zeroPos, sourceCam.right, sourceCam.up, sourceCam.fwd, sourceRhView);
    Mat4 centeredTargetW2V = math::buildWorldToView(zeroPos, targetCam.right, targetCam.up, targetCam.fwd,
                                                    math::isRightHandedViewToClip(targetCam.viewToClip));
    Mat4 targetProj = math::applyProjectionZoom(targetCam.viewToClip, config_.overscanZoomIn, config_.debugZoomOut);

    float matrixPayload[32] {};
    if (!math::buildLatewarpMatrixBuffer(matrixPayload, centeredTargetW2V, targetProj, centeredRenderedW2V,
                                         sourceCam.viewToClip))
    {
        return skipAndPause(WarpPauseReason::InvalidMatrix, WarpSkipBucket::Other);
    }

    const D3D12_RESOURCE_DESC bbDesc = backbuffer->GetDesc();
    const uint32_t width = static_cast<uint32_t>(bbDesc.Width);
    const uint32_t height = static_cast<uint32_t>(bbDesc.Height);
    const DXGI_FORMAT bbComparableFmt = d3d12::makeReadableColorFormat(bbDesc.Format);
    if (width == 0 || height == 0)
        return skipAndPause(WarpPauseReason::None, WarpSkipBucket::Other);

    const uint32_t presentSlotIdx = static_cast<uint32_t>(presentCount_ % kPresentSlots);
    FrameSlot& slot = slots_[presentSlotIdx];
    if (!fence_)
        return skipAndPause(WarpPauseReason::NgxUnavailable, WarpSkipBucket::Other);

    // Serialize access to shared GPU textures, Latewarp's single feature handle (including
    // safe releaseFeature() on resize/mirror-pad changes), and post-wait fresh mouse sampling.
    bool needWait = false;
    if (fenceValue_ > 0ull)
    {
        const UINT64 completed = fence_->GetCompletedValue();
        if (d3d12::isDeviceRemovedFence(completed))
        {
            markDeviceLost("D3D12 device removed (fence sentinel)");
            return skipAndPause(WarpPauseReason::NgxUnavailable, WarpSkipBucket::Other);
        }
        needWait = (completed < fenceValue_);
    }
    if (needWait && !waitForGpuFence(fenceValue_, 100u))
    {
        if (deviceLost_)
            return skipAndPause(WarpPauseReason::NgxUnavailable, WarpSkipBucket::Other);
        logMessage(LogLevel::Warn, "GPU fence wait timed out; skipping frame to avoid overwriting in-flight work");
        return skipAndPause(WarpPauseReason::None, WarpSkipBucket::Fence);
    }
    completePendingLatencySample(needWait);
    processCompletedMvProbes();
    flushRetiredResources(false);
    if (deviceLost_)
        return skipAndPause(WarpPauseReason::NgxUnavailable, WarpSkipBucket::Other);

    if (!ensureTextures(width, height, static_cast<uint32_t>(bbDesc.Format)))
        return skipAndPause(WarpPauseReason::None, WarpSkipBucket::Other);

    if (FAILED(slot.alloc->Reset()) || FAILED(cmdList_->Reset(slot.alloc, nullptr)))
        return skipAndPause(WarpPauseReason::None, WarpSkipBucket::Other);

    UINT64 timestampFreqHz = 0ull;
    const bool canQueryTimestamps = timestampQueryHeap_ && timestampReadback_ && timestampMap_ &&
                                    SUCCEEDED(queue->GetTimestampFrequency(&timestampFreqHz)) &&
                                    timestampFreqHz != 0ull && timestampFreqHz != UINT64_MAX;
    const uint32_t tsBase = slot.timestampBaseIndex;
    if (canQueryTimestamps)
        cmdList_->EndQuery(timestampQueryHeap_, D3D12_QUERY_TYPE_TIMESTAMP, tsBase);

    bool nextUiMaskInSrvState = uiMaskInSrvState_;

    // Copy rendered backbuffer into colourCopy_ for Latewarp SRV input.
    d3d12::pushTransition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmdList_->CopyResource(colourCopy_, backbuffer);
    d3d12::pushTransition(cmdList_, colourCopy_, D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // Extract plane 0 (depth) from packed depth-stencil snapshots into clean R32_FLOAT.
    const bool didDepthExtract = dispatchDepthExtractPass(presentSlotIdx, depthSlot, depthFromUpscaler);

    const bool depthInverted = d3d12::resolveDepthInverted(sourceCam.depthInverted, config_.depthInvertedOverride);

    // HUD separation: strictly steady 1x mode with exact targetFrameId match and no stale fallback.
    ID3D12Resource* colourForWarp = colourCopy_;
    int usedHudlessSlot = -1;
    const bool useHudPairThisFrame =
        dispatchHudCoverPass(presentSlotIdx, width, height, static_cast<uint32_t>(bbComparableFmt), targetFrameId,
                             snapSlot, hostFgActive, fgPhase, colourForWarp, nextUiMaskInSrvState, usedHudlessSlot);

    // NoWarpMask: temporal static-HUD lock (unioned with optional gun mask) or standalone gun mask.
    ID3D12Resource* noWarpMaskForEval = nullptr;
    uint32_t maskW = 0;
    uint32_t maskH = 0;
    bool updatePrevBackbuffer = false;
    uint32_t nextTemporalPing = temporalHudPing_;
    dispatchNoWarpMaskPass(presentSlotIdx, width, height, static_cast<uint32_t>(bbDesc.Format),
                           static_cast<uint32_t>(bbComparableFmt), targetFrameId, depthSlot, depthFromUpscaler, depthW,
                           depthH, depthInverted, streamlineDepthFresh, useUniversalPath, hostFgActive,
                           useHudPairThisFrame, fgPhase, sourceCam, noWarpMaskForEval, maskW, maskH,
                           updatePrevBackbuffer, nextTemporalPing);

    // Third-person character protection mask (depth silhouette + optional MV residual).
    int usedCharMvSlot = -1;
    dispatchCharacterMaskPass(presentSlotIdx, targetFrameId, depthSlot, depthFromUpscaler, mvSlot, depthTex, depthW,
                              depthH, hostFgActive, fgPhase, sourceCam, noWarpMaskForEval, maskW, maskH,
                              usedCharMvSlot);

    // Lightweight 8x8 motion-vector camera probe in Universal mode.
    const bool submitMvProbe =
        dispatchMvProbePass(presentSlotIdx, depthSlot, depthFromUpscaler, mvSlot, useUniversalPath);

    const auto stampInFlightSnapshots = [&](uint64_t signaledFence)
    {
        if (depthSlot >= 0)
            depthSnapshotAt(depthSlot, depthFromUpscaler).inFlightFenceValue = signaledFence;
        if (usedHudlessSlot >= 0 && usedHudlessSlot < static_cast<int>(kSnapshotSlots))
            hudlessRing_[usedHudlessSlot].inFlightFenceValue = signaledFence;
        if (submitMvProbe && mvSlot >= 0 && mvSlot < static_cast<int>(kSnapshotSlots))
            mvRing_[mvSlot].inFlightFenceValue = signaledFence;
        if (usedCharMvSlot >= 0 && usedCharMvSlot < static_cast<int>(kSnapshotSlots))
            mvRing_[usedCharMvSlot].inFlightFenceValue = signaledFence;
    };

    const auto abortOpenCmdListAndSkip = [&](WarpPauseReason reason, WarpSkipBucket bucket) -> bool
    {
        d3d12::BarrierBatch<4> restoreBarriers;
        restoreBarriers.transition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                   D3D12_RESOURCE_STATE_PRESENT);
        restoreBarriers.transition(cmdList_, colourCopy_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                   D3D12_RESOURCE_STATE_COPY_DEST);
        restoreBarriers.flush(cmdList_);
        if (updatePrevBackbuffer || reason == WarpPauseReason::CameraStillDuringMouse)
        {
            temporalHud_.reset();
            hasPrevBackbufferFrameId_ = false;
        }
        if (SUCCEEDED(cmdList_->Close()))
        {
            uiMaskInSrvState_ = nextUiMaskInSrvState;
            ID3D12CommandList* lists[] = { cmdList_ };
            queue->ExecuteCommandLists(1, lists);
            const uint64_t nextFence = fenceValue_ + 1ull;
            const HRESULT sigHr = queue->Signal(fence_, nextFence);
            if (FAILED(sigHr))
            {
                markDeviceLost("D3D12 queue->Signal failed after warp abort");
            }
            else
            {
                fenceValue_ = nextFence;
                slot.fenceValue = nextFence;
                stampInFlightSnapshots(nextFence);
                if (didDepthExtract && depthSlot >= 0)
                    depthSnapshotAt(depthSlot, depthFromUpscaler).extracted = true;
                if (submitMvProbe)
                {
                    slot.mvProbeFenceValue = nextFence;
                    slot.mvProbePending = true;
                    if (mvSlot >= 0)
                        mvRing_[mvSlot].probed = true;
                }
            }
        }
        return skipAndPause(reason, bucket);
    };

    const uint32_t padPx = std::min<uint32_t>((config_.mirrorEdgePadPx + 7u) & ~7u, 128u);
    if (padPx == 0u)
        retireMirrorPadTextures();

    const DepthSnapshot* activeDepthSnap = (depthSlot >= 0) ? &depthSnapshotAt(depthSlot, depthFromUpscaler) : nullptr;
    const bool canMirrorPad = padPx > 0u && mirrorPadRgbaPso_ && mirrorPadRgbaRootSig_ && mirrorPadRPso_ &&
                              mirrorPadRRootSig_ && auxHeap_ && activeDepthSnap != nullptr &&
                              (activeDepthSnap->format == static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT) ||
                               activeDepthSnap->format == static_cast<uint32_t>(DXGI_FORMAT_R16_UNORM));
    const uint32_t depthSubW =
        activeDepthSnap ? ((depthW > 0u && depthW <= activeDepthSnap->width) ? depthW : activeDepthSnap->width) : 0u;
    const uint32_t depthSubH =
        activeDepthSnap ? ((depthH > 0u && depthH <= activeDepthSnap->height) ? depthH : activeDepthSnap->height) : 0u;
    const bool useMirrorPad =
        canMirrorPad && ensureMirrorPadTextures(width, height, padPx, static_cast<uint32_t>(bbDesc.Format), depthSubW,
                                                depthSubH, useHudPairThisFrame, noWarpMaskForEval != nullptr);

    const math::MirrorPadLayout padLayout =
        useMirrorPad ? math::computeMirrorPadLayout(width, height, padPx, depthSubW, depthSubH)
                     : math::MirrorPadLayout {};

    Mat4 renderedProjForWarp = sourceCam.viewToClip;
    Mat4 targetProjForWarp = targetProj;
    const float invPadScaleX = useMirrorPad ? padLayout.invScaleX : 1.0f;
    const float invPadScaleY = useMirrorPad ? padLayout.invScaleY : 1.0f;
    if (useMirrorPad)
    {
        renderedProjForWarp.m[0] *= invPadScaleX;
        renderedProjForWarp.m[5] *= invPadScaleY;
        renderedProjForWarp.m[8] *= invPadScaleX;
        renderedProjForWarp.m[9] *= invPadScaleY;
    }

    // Refresh pending mouse delta right before submitting EvaluateFeature, using the same
    // anchor baseline and floorSeq/floorUs so generated and real frames stay locked together.
    const WarpConfig postEffectiveCfg = buildEffectiveConfig(padPx, width, useMirrorPad, fgWarpScale);
    computeAnchorDelta(RawMouseInput::nowUs(), anchorDx, anchorDy, &finalEndUs, &reversalScale);
    const bool refreshedTarget =
        cameraTracker_.computeTargetCameraFromAnchor(sourceCam, anchorCam, anchorDx, anchorDy, postEffectiveCfg,
                                                     targetCam, yawDeltaDeg, pitchDeltaDeg, pauseReason, reversalScale);
    if (!refreshedTarget)
        return abortOpenCmdListAndSkip(pauseReason, bucketForPauseReason(pauseReason));
    reversalScaleEma_ = reversalScale;

    const OrbitPivotParams rawPivot =
        resolveOrbitPivot(config_, useUniversalPath, cameraTracker_.pivotSampleCount(),
                          cameraTracker_.estimatedPivotDistance(), cameraTracker_.estimatedPivotLateralOffset());
    smoothedOrbitPivot_ = smoothOrbitPivot(smoothedOrbitPivot_, rawPivot, fgActive);
    const OrbitPivotParams pivot = smoothedOrbitPivot_;
    const Vec3 orbitEyeOffset = math::computeOrbitEyeOffset(sourceCam.fwd, targetCam.fwd, pivot.orbitMeters,
                                                            sourceCam.right, targetCam.right, pivot.lateralMeters);
    centeredTargetW2V = math::buildWorldToView(orbitEyeOffset, targetCam.right, targetCam.up, targetCam.fwd,
                                               math::isRightHandedViewToClip(targetCam.viewToClip));
    targetProj = math::applyProjectionZoom(targetCam.viewToClip, config_.overscanZoomIn, config_.debugZoomOut);
    targetProjForWarp = targetProj;
    if (useMirrorPad)
    {
        targetProjForWarp.m[0] *= invPadScaleX;
        targetProjForWarp.m[5] *= invPadScaleY;
        targetProjForWarp.m[8] *= invPadScaleX;
        targetProjForWarp.m[9] *= invPadScaleY;
    }
    if (!math::buildLatewarpMatrixBuffer(matrixPayload, centeredTargetW2V, targetProjForWarp, centeredRenderedW2V,
                                         renderedProjForWarp))
    {
        return abortOpenCmdListAndSkip(WarpPauseReason::InvalidMatrix, WarpSkipBucket::Other);
    }
    std::memcpy(slot.matrixMap, matrixPayload, sizeof(matrixPayload));

    if (useMirrorPad)
    {
        dispatchMirrorPadPasses(presentSlotIdx, width, height, static_cast<uint32_t>(bbComparableFmt), padLayout.scaleX,
                                padLayout.scaleY, colourForWarp, useHudPairThisFrame, depthSlot, depthFromUpscaler,
                                depthTex, depthSubW, depthSubH, noWarpMaskForEval, maskW, maskH);
    }

    const bool transitionDepth = !useMirrorPad && usingLiveDepth && d3d12::isKnownResourceState(taggedDepthState_) &&
                                 taggedDepthState_ != 0u &&
                                 (taggedDepthState_ & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0u;
    const D3D12_RESOURCE_STATES depthOrigState = static_cast<D3D12_RESOURCE_STATES>(taggedDepthState_);
    if (transitionDepth)
        d3d12::pushTransition(cmdList_, depthTex, depthOrigState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    LatewarpInputs inputs {};
    inputs.colour = useMirrorPad ? paddedColourTex_ : colourForWarp;
    inputs.backbuffer = useHudPairThisFrame ? (useMirrorPad ? paddedBackbufferTex_ : colourCopy_) : nullptr;
    inputs.uiColorAlpha = useHudPairThisFrame ? (useMirrorPad ? paddedUiTex_ : uiColorAlphaTex_) : nullptr;
    inputs.depth = useMirrorPad ? paddedDepthTex_ : depthTex;
    inputs.noWarpMask = noWarpMaskForEval ? (useMirrorPad ? paddedNoWarpMaskTex_ : noWarpMaskForEval) : nullptr;
    inputs.maskWidth = noWarpMaskForEval ? (useMirrorPad ? paddedW_ : maskW) : 0u;
    inputs.maskHeight = noWarpMaskForEval ? (useMirrorPad ? paddedH_ : maskH) : 0u;
    inputs.output = useMirrorPad ? paddedOutputTex_ : outputTex_;
    inputs.width = useMirrorPad ? paddedW_ : width;
    inputs.height = useMirrorPad ? paddedH_ : height;
    inputs.dxgiFormat = static_cast<uint32_t>(bbComparableFmt);
    inputs.depthWidth = useMirrorPad ? paddedDepthW_ : (depthW ? depthW : width);
    inputs.depthHeight = useMirrorPad ? paddedDepthH_ : (depthH ? depthH : height);
    inputs.depthInverted = depthInverted;
    inputs.renderedWorldToView = centeredRenderedW2V.m;
    inputs.renderedViewToClip = renderedProjForWarp.m;
    inputs.targetWorldToView = centeredTargetW2V.m;
    inputs.targetViewToClip = targetProjForWarp.m;
    inputs.matrixBuffer = slot.matrixBuf;

    const bool evalOk = latewarp_.evaluate(cmdList_, inputs);
    status_.hudlessActive = useHudPairThisFrame;

    if (transitionDepth)
        d3d12::pushTransition(cmdList_, depthTex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthOrigState);

    status_.lastNgxResult = latewarp_.lastResult();
    status_.ngxReady = latewarp_.isReady();
    status_.statusText = latewarp_.status();

    d3d12::BarrierBatch<8> postCopyBarriers;
    if (evalOk)
    {
        if (useMirrorPad)
        {
            d3d12::BarrierBatch<4> preCopyBarriers;
            preCopyBarriers.transition(cmdList_, paddedOutputTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                       D3D12_RESOURCE_STATE_COPY_SOURCE);
            preCopyBarriers.transition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                       D3D12_RESOURCE_STATE_COPY_DEST);
            preCopyBarriers.flush(cmdList_);

            D3D12_TEXTURE_COPY_LOCATION dstLoc {};
            dstLoc.pResource = backbuffer;
            dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = 0;

            D3D12_TEXTURE_COPY_LOCATION srcLoc {};
            srcLoc.pResource = paddedOutputTex_;
            srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            srcLoc.SubresourceIndex = 0;

            D3D12_BOX cropBox {};
            cropBox.left = paddedPad_;
            cropBox.top = paddedPad_;
            cropBox.front = 0;
            cropBox.right = paddedPad_ + width;
            cropBox.bottom = paddedPad_ + height;
            cropBox.back = 1;

            cmdList_->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &cropBox);
            postCopyBarriers.transition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                        D3D12_RESOURCE_STATE_PRESENT);
            postCopyBarriers.transition(cmdList_, paddedOutputTex_, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            status_.edgeBlurActive = false;
            status_.mirrorEdgePadActive = true;
        }
        else if (dispatchEdgeBlurPass(presentSlotIdx, backbuffer, width, height, static_cast<uint32_t>(bbDesc.Format),
                                      static_cast<uint32_t>(bbComparableFmt), depthInverted, useHudPairThisFrame,
                                      nextUiMaskInSrvState, noWarpMaskForEval, maskW, maskH))
        {
            status_.edgeBlurActive = true;
        }
        else
        {
            d3d12::BarrierBatch<4> preCopyBarriers;
            preCopyBarriers.transition(cmdList_, outputTex_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                       D3D12_RESOURCE_STATE_COPY_SOURCE);
            preCopyBarriers.transition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                       D3D12_RESOURCE_STATE_COPY_DEST);
            preCopyBarriers.flush(cmdList_);
            cmdList_->CopyResource(backbuffer, outputTex_);
            postCopyBarriers.transition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                        D3D12_RESOURCE_STATE_PRESENT);
            postCopyBarriers.transition(cmdList_, outputTex_, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            status_.edgeBlurActive = false;
        }
    }
    else
    {
        postCopyBarriers.transition(cmdList_, backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12_RESOURCE_STATE_PRESENT);
    }

    const bool resolvedTimestamps = canQueryTimestamps && evalOk;
    if (resolvedTimestamps)
    {
        cmdList_->EndQuery(timestampQueryHeap_, D3D12_QUERY_TYPE_TIMESTAMP, tsBase + 1u);
        cmdList_->ResolveQueryData(timestampQueryHeap_, D3D12_QUERY_TYPE_TIMESTAMP, tsBase, 2u, timestampReadback_,
                                   static_cast<UINT64>(tsBase) * sizeof(uint64_t));
    }

    // Prepare colourCopy_ for next frame's COPY_DEST (and save prevBackbuffer_ if temporal HUD lock ran).
    if (updatePrevBackbuffer && prevBackbuffer_)
    {
        postCopyBarriers.transition(cmdList_, colourCopy_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                    D3D12_RESOURCE_STATE_COPY_SOURCE);
        postCopyBarriers.transition(cmdList_, prevBackbuffer_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                    D3D12_RESOURCE_STATE_COPY_DEST);
        postCopyBarriers.flush(cmdList_);
        cmdList_->CopyResource(prevBackbuffer_, colourCopy_);
        postCopyBarriers.transition(cmdList_, prevBackbuffer_, D3D12_RESOURCE_STATE_COPY_DEST,
                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        postCopyBarriers.transition(cmdList_, colourCopy_, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12_RESOURCE_STATE_COPY_DEST);
        postCopyBarriers.flush(cmdList_);
    }
    else
    {
        postCopyBarriers.transition(cmdList_, colourCopy_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                    D3D12_RESOURCE_STATE_COPY_DEST);
        postCopyBarriers.flush(cmdList_);
    }

    if (FAILED(cmdList_->Close()))
    {
        logMessage(LogLevel::Error, "failed to close Frame Warp command list");
        return skipAndPause(WarpPauseReason::None, WarpSkipBucket::Other);
    }

    // Commit tracked GPU resource states only after the command list closes cleanly.
    uiMaskInSrvState_ = nextUiMaskInSrvState;
    if (updatePrevBackbuffer && prevBackbuffer_)
    {
        temporalHudPing_ = nextTemporalPing;
        prevBackbufferFrameId_ = targetFrameId;
        hasPrevBackbufferFrameId_ = true;
    }

    ID3D12CommandList* lists[] = { cmdList_ };
    queue->ExecuteCommandLists(1, lists);
    const uint64_t nextFence = fenceValue_ + 1ull;
    const HRESULT sigHr = queue->Signal(fence_, nextFence);
    if (FAILED(sigHr))
    {
        markDeviceLost("D3D12 queue->Signal failed");
        return skipAndPause(WarpPauseReason::NgxUnavailable, WarpSkipBucket::Other);
    }
    fenceValue_ = nextFence;
    slot.fenceValue = nextFence;
    stampInFlightSnapshots(nextFence);
    if (didDepthExtract && depthSlot >= 0)
        depthSnapshotAt(depthSlot, depthFromUpscaler).extracted = true;
    if (submitMvProbe)
    {
        slot.mvProbeFenceValue = nextFence;
        slot.mvProbePending = true;
        if (mvSlot >= 0)
            mvRing_[mvSlot].probed = true;
    }

    if (!evalOk)
        return skipAndPause(WarpPauseReason::NgxUnavailable, WarpSkipBucket::Other);

    const uint64_t submitDoneUs = RawMouseInput::nowUs();
    const double lr = std::clamp(static_cast<double>(config_.latencyReduction * fgWarpScale), 0.0, 1.0);
    const uint64_t effectiveUsedUs =
        (finalEndUs > anchorMouseUs)
            ? (anchorMouseUs + static_cast<uint64_t>(static_cast<double>(finalEndUs - anchorMouseUs) * lr))
            : anchorMouseUs;
    if (resolvedTimestamps)
    {
        slot.timestampFreqHz = timestampFreqHz;
        slot.timestampPending = true;
    }
    pendingLatSample_.fenceValue = slot.fenceValue;
    pendingLatSample_.submitUs = submitDoneUs;
    pendingLatSample_.anchorMouseUs = anchorMouseUs;
    pendingLatSample_.effectiveUsedUs = effectiveUsedUs;
    pendingLatSample_.timestampSlot = presentSlotIdx;
    pendingLatSample_.timestampFreqHz = resolvedTimestamps ? timestampFreqHz : 0ull;
    pendingLatSample_.hasTimestamps = resolvedTimestamps;
    pendingLatSample_.hasMotion = haveAnchorMouse && (anchorDx != 0 || anchorDy != 0);
    pendingLatSample_.valid = true;

    status_.pausedReason = WarpPauseReason::None;
    status_.warpedThisFrame = true;
    status_.lastYawDeltaDeg = yawDeltaDeg;
    status_.lastPitchDeltaDeg = pitchDeltaDeg;
    ++status_.warpedFrames;

    drawAheadReachEmaSec_ = smoothDrawAheadReachSec(drawAheadReachEmaSec_, status_.lastAnchorAgeMs, fgActive);
    {
        std::scoped_lock daLock(drawAheadMutex_);
        drawAheadState_.share = std::clamp(config_.drawAhead, 0.0f, 1.5f);
        drawAheadState_.vertical = config_.drawAheadVertical;
        drawAheadState_.liveMouse = liveMouse;
        drawAheadState_.paused = false;
        drawAheadState_.yawTrusted = cameraTracker_.isYawTrustedForFov(sourceCam.fovYRad);
        drawAheadState_.pitchTrusted = cameraTracker_.isPitchTrustedForFov(sourceCam.fovYRad);
        drawAheadState_.signedYawDegPerCount = cameraTracker_.signedYawDegPerCountForFov(sourceCam.fovYRad);
        drawAheadState_.signedPitchDegPerCount = cameraTracker_.signedPitchDegPerCountForFov(sourceCam.fovYRad);
        drawAheadState_.maxAngleDeg =
            CameraTracker::effectiveMaxAngleDeg(sourceCam, postEffectiveCfg, 1.0f) * fgWarpScale;
        drawAheadState_.reachSec = drawAheadReachEmaSec_;
        drawAheadState_.inputDelaySec = std::clamp(config_.inputDelayMs, 0.0f, 30.0f) * 0.001f;
        drawAheadState_.lastWarpedUs = submitDoneUs;
        status_.drawAheadLeadX = static_cast<int32_t>(drawAheadLeadX_);
        status_.drawAheadLeadY = static_cast<int32_t>(drawAheadLeadY_);
        status_.drawAheadActive = drawAheadState_.share > 0.0f && (drawAheadLeadX_ != 0 || drawAheadLeadY_ != 0);
    }
    return true;
}

} // namespace reflex2

#endif
