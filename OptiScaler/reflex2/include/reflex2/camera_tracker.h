#pragma once

#include "reflex2/types.h"

#include <array>
#include <cstdint>
#include <mutex>

namespace reflex2
{

class CameraTracker
{
  public:
    static constexpr size_t kRingSize = 32;
    static constexpr size_t kSimStartRingSize = 64;
    static constexpr size_t kCalibWindowSize = 15;
    static constexpr size_t kFovBucketCount = 4;
    static constexpr float kFovBucketTolRad = 0.035f; // ~2.0 deg vFOV match window
    static constexpr size_t kPivotWindowSize = 25;
    static constexpr size_t kInputPhaseWindowSize = 48;
    static constexpr size_t kInputPhaseMinLockSamples = 8;
    static constexpr size_t kInputPhaseMinSwitchSamples = 16;
    static constexpr uint32_t kWorldUpConfirmFrames = 3;
    static constexpr uint32_t kMaxWorldUpVotes = 16;
    static constexpr uint32_t kFovBucketSettleFrames = 2;
    static constexpr int kTrustOn = 3;
    static constexpr int kTrustMax = 12;
    static constexpr int kTrustCut = 3;

    void reset();

    void recordCamera(const CameraConstants& cam);
    void recordSimulationStart(uint32_t frameId, uint64_t timestampUs, int64_t mouseX = 0, int64_t mouseY = 0,
                               bool hasMouse = false, uint64_t mouseSeq = 0, uint64_t travelX = 0,
                               uint64_t travelY = 0);
    bool findSimulationStart(uint32_t frameId, uint64_t& outTimestampUs, int64_t* outMouseX = nullptr,
                             int64_t* outMouseY = nullptr, bool* outHasMouse = nullptr, uint64_t* outMouseSeq = nullptr,
                             uint64_t* outTravelX = nullptr, uint64_t* outTravelY = nullptr) const;
    void recordSimulationEnd(uint32_t frameId, uint64_t timestampUs, int64_t mouseX = 0, int64_t mouseY = 0,
                             bool hasMouse = false, uint64_t mouseSeq = 0, uint64_t travelX = 0, uint64_t travelY = 0);
    bool findSimulationEnd(uint32_t frameId, uint64_t& outTimestampUs, int64_t* outMouseX = nullptr,
                           int64_t* outMouseY = nullptr, bool* outHasMouse = nullptr, uint64_t* outMouseSeq = nullptr,
                           uint64_t* outTravelX = nullptr, uint64_t* outTravelY = nullptr) const;

    // Extracts world-up-aware camera delta angles (degrees) between two valid cameras,
    // rejecting FOV zoom transitions, >100 ms hitches, and extreme camera cuts.
    bool extractCameraDeltaDeg(const CameraConstants& prevCam, const CameraConstants& curCam, float& outYawDeg,
                               float& outPitchDeg) const;

    // Observes a frame's camera delta against SimStart, SimEnd, PrevSimStart, and Prev2SimStart mouse deltas
    // to automatically detect which marker phase corresponds to the game's input consumption.
    void observeInputPhaseSample(float yawDeg, float pitchDeg, int32_t dStartX, int32_t dStartY, bool hasStart,
                                 int32_t dEndX, int32_t dEndY, bool hasEnd, int32_t dPrevStartX, int32_t dPrevStartY,
                                 bool hasPrevStart, int32_t dPrev2StartX = 0, int32_t dPrev2StartY = 0,
                                 bool hasPrev2Start = false);
    InputAnchorPhase detectedInputAnchorPhase() const;
    bool isInputAnchorPhaseLocked() const;
    void inputPhaseCorrelations(float& outStart, float& outEnd, float& outPrevStart) const;
    void inputPhaseCorrelations(float& outStart, float& outEnd, float& outPrevStart, float& outPrevMidStart,
                                float& outPrev2Start) const;

    // Clamps mouse integration lookback start timestamp so queued/stalled frames never overshoot.
    static uint64_t clampMouseWindowStartUs(uint64_t frameTimestampUs, uint64_t targetEndUs, float maxWindowMs);

    // Finds the camera matching frameId if present, otherwise returns the latest valid camera.
    bool findCamera(uint32_t frameId, CameraConstants& outCam, bool* outExactMatch = nullptr) const;
    bool findCameraPair(uint32_t frameId, CameraConstants& outPrev, CameraConstants& outCur) const;
    bool latestCamera(CameraConstants& outCam) const;
    bool latestTwoCameras(CameraConstants& outPrev, CameraConstants& outCur) const;

    // Updates median/trust sensitivity calibration and menu/still-camera pause detection from two
    // consecutive rendered frames and the raw mouse deltas collected between them.
    void updateCalibration(const CameraConstants& prevCam, const CameraConstants& curCam, int32_t mouseDx,
                           int32_t mouseDy, int32_t arrivedDx = 0, int32_t arrivedDy = 0);

    // Updates sensitivity calibration and menu pause detection from directly measured
    // camera rotation angles (e.g. estimated from motion vectors without Streamline constants).
    void updateCalibrationFromAngles(float yawDeg, float pitchDeg, int32_t mouseDx, int32_t mouseDy,
                                     int32_t arrivedDx = 0, int32_t arrivedDy = 0, uint64_t dtUs = 16667ull);

    // Effective maximum warp angle after optional FOV scaling and reversal travel clamping.
    static float effectiveMaxAngleDeg(const CameraConstants& cam, const WarpConfig& cfg, float reversalScale = 1.0f);

    // Monotonic C1 soft-knee saturation: 1:1 linear up to 0.70 * maxAngleDeg, then smoothly
    // approaches maxAngleDeg via tanh without kinks or negative-slope pull-back.
    static float softCapAngleDeg(float angleDeg, float maxAngleDeg);

    // Produces the target camera by rotating rendered camera by pending raw mouse deltas.
    bool computeTargetCamera(const CameraConstants& rendered, int32_t pendingDx, int32_t pendingDy,
                             const WarpConfig& cfg, CameraConstants& outTarget, float& outYawDeg, float& outPitchDeg,
                             WarpPauseReason& outPauseReason, float reversalScale = 1.0f) const;

    // Produces the target camera relative to renderedFrom using an anchor frame's cumulative mouse delta
    // (used for interpolated FG subframes so turns stay spaced cleanly relative to the real frame).
    bool computeTargetCameraFromAnchor(const CameraConstants& renderedFrom, const CameraConstants& anchorCam,
                                       int32_t anchorDx, int32_t anchorDy, const WarpConfig& cfg,
                                       CameraConstants& outTarget, float& outYawDeg, float& outPitchDeg,
                                       WarpPauseReason& outPauseReason, float reversalScale = 1.0f) const;

    bool isPausedDueToStillCamera() const;
    bool isYawTrusted() const;
    bool isPitchTrusted() const;
    bool isYawTrustedForFov(float fovYRad) const;
    bool isPitchTrustedForFov(float fovYRad) const;
    bool hasUsableYawCalibration(float fovYRad = 0.0f) const;
    bool hasUsablePitchCalibration(float fovYRad = 0.0f) const;
    float measuredYawDegPerCount() const;
    float measuredPitchDegPerCount() const;
    float signedYawDegPerCount() const;
    float signedPitchDegPerCount() const;
    float signedYawDegPerCountForFov(float fovYRad) const;
    float signedPitchDegPerCountForFov(float fovYRad) const;
    bool detectedInvertY() const;
    float estimatedPivotDistance() const;
    float estimatedPivotLateralOffset() const;
    uint32_t pivotSampleCount() const;
    size_t cachedFovBucketCount() const;

  private:
    struct AxisCalib
    {
        std::array<float, kCalibWindowSize> window {};
        size_t next = 0;
        size_t count = 0;
        float perCount = 0.0f; // signed degrees per mouse count
        float lastGoodPerCount = 0.0f;
        bool known = false;
        bool hasLastGood = false;
        bool contradicted = false;
        int trust = 0;
        uint32_t gainMismatchStreak = 0;
        float easingResidualDeg = 0.0f;
        int32_t stretchCounts = 0;
        int32_t stretchTravel = 0;
        float stretchAngleDeg = 0.0f;
        uint32_t stretchFrames = 0;
    };

    struct FovBucket
    {
        float fovYRad = 0.0f;
        uint64_t lastUsedTick = 0;
        bool hasFov = false;
        bool used = false;
        AxisCalib yaw {};
        AxisCalib pitch {};
    };

    struct SimStartEntry
    {
        uint32_t frameId = 0;
        uint64_t timestampUs = 0;
        int64_t mouseX = 0;
        int64_t mouseY = 0;
        uint64_t mouseSeq = 0;
        uint64_t travelX = 0;
        uint64_t travelY = 0;
        bool hasMouse = false;
        bool valid = false;
    };

    struct InputPhaseSample
    {
        float yawDeg = 0.0f;
        float pitchDeg = 0.0f;
        int32_t dStartX = 0;
        int32_t dStartY = 0;
        int32_t dEndX = 0;
        int32_t dEndY = 0;
        int32_t dPrevStartX = 0;
        int32_t dPrevStartY = 0;
        int32_t dPrev2StartX = 0;
        int32_t dPrev2StartY = 0;
        bool hasPrevStart = false;
        bool hasPrev2Start = false;
    };

    struct ResolvedFovCalib
    {
        const FovBucket* bucket = nullptr;
        float fovScale = 1.0f;
        bool exactMatch = false;
    };

    static float axisConfidence(const AxisCalib& axis);
    static float axisEffectivePerCount(const AxisCalib& axis);
    static bool axisUsable(const AxisCalib& axis);
    static void updateAxis(AxisCalib& axis, int32_t counts, float angleDeg);
    static bool isValidFovYRad(float fovYRad);
    int findFovBucketLocked(float fovYRad) const;
    ResolvedFovCalib resolveFovCalibLocked(float fovYRad) const;
    size_t selectFovBucketLocked(float fovYRad);
    void updateWorldUpHintLocked(const CameraConstants& cam);
    void resetPivotLocked();
    void updatePivot(const CameraConstants& prevCam, const CameraConstants& curCam);

    mutable std::mutex mutex_;
    std::array<CameraConstants, kRingSize> ring_ {};
    size_t writeIndex_ = 0;
    size_t count_ = 0;

    std::array<SimStartEntry, kSimStartRingSize> simStartRing_ {};
    size_t simStartWriteIndex_ = 0;
    size_t simStartCount_ = 0;

    std::array<SimStartEntry, kSimStartRingSize> simEndRing_ {};
    size_t simEndWriteIndex_ = 0;
    size_t simEndCount_ = 0;
    bool simEndObserved_ = false;

    std::array<InputPhaseSample, kInputPhaseWindowSize> phaseWindow_ {};
    size_t phaseNext_ = 0;
    size_t phaseCount_ = 0;
    InputAnchorPhase inputAnchorPhase_ = InputAnchorPhase::SimStart;
    bool inputPhaseLocked_ = false;
    size_t samplesSincePhaseChange_ = 0;
    float inputPhaseCorrStart_ = 0.0f;
    float inputPhaseCorrEnd_ = 0.0f;
    float inputPhaseCorrPrevStart_ = 0.0f;
    float inputPhaseCorrPrevMid_ = 0.0f;
    float inputPhaseCorrPrev2_ = 0.0f;

    std::array<FovBucket, kFovBucketCount> fovBuckets_ {};
    size_t activeBucket_ = 0;
    uint64_t bucketTick_ = 0;
    float stableFovRefRad_ = 0.0f;
    uint32_t fovStableFrames_ = 0;

    std::array<float, kPivotWindowSize> pivotWindow_ {};
    size_t pivotNext_ = 0;
    size_t pivotCount_ = 0;
    float pivotMeters_ = 0.0f;
    std::array<float, kPivotWindowSize> pivotLateralWindow_ {};
    size_t pivotLateralNext_ = 0;
    size_t pivotLateralCount_ = 0;
    float pivotLateralMeters_ = 0.0f;
    uint32_t pivotStationaryFrames_ = 0;

    Vec3 worldUpHint_ {};
    bool hasWorldUpHint_ = false;
    uint32_t worldUpVotesY_ = 0;
    uint32_t worldUpVotesZ_ = 0;
    uint32_t lastWorldUpFrameId_ = 0;
    bool hasLastWorldUpFrameId_ = false;

    uint32_t stillMouseFrames_ = 0;
    float stillMouseAccum_ = 0.0f;
    float stillExpectedDegAccum_ = 0.0f;
    bool cameraStillDuringMouse_ = false;
};

} // namespace reflex2
