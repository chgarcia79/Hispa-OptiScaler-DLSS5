#pragma once

#include <cstdint>
#include <string>

namespace reflex2
{

inline constexpr uint32_t kVersionMajor = 0u;
inline constexpr uint32_t kVersionMinor = 7u;
inline constexpr uint32_t kVersionPatch = 3u;
inline constexpr const char* kVersionString = "0.7.3";

enum class LogLevel : uint8_t
{
    Info = 0,
    Warn = 1,
    Error = 2,
};

using LogCallback = void (*)(void* userContext, LogLevel level, const char* message);

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// Row-major 4x4 matrix following row-vector convention:
//   clip = worldPos * WorldToView * ViewToClip
struct Mat4
{
    float m[16] = {
        1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f,
    };
};

// Matches the Streamline sl::Constants camera subset used by Reflex 2 Frame Warp.
struct CameraConstants
{
    Mat4 viewToClip;
    Mat4 clipToView;
    Mat4 worldToView;

    Vec3 pos {};
    Vec3 up { 0.0f, 1.0f, 0.0f };
    Vec3 right { 1.0f, 0.0f, 0.0f };
    Vec3 fwd { 0.0f, 0.0f, 1.0f };

    float nearPlane = 0.1f;
    float farPlane = 10000.0f;
    float fovYRad = 1.04719755f; // ~60 degrees
    float aspectRatio = 16.0f / 9.0f;
    bool depthInverted = true;

    uint32_t frameId = 0;
    uint64_t timestampUs = 0;
    bool valid = false;
};

enum class DepthInversionOverride : uint8_t
{
    Auto = 0,
    ForceNormal = 1,
    ForceInverted = 2,
};

enum class FgTimingMode : uint8_t
{
    Auto = 0,
    Original = 1,
    Spaced = 2,
};

enum class CameraSourceMode : uint8_t
{
    Auto = 0,
    Streamline = 1,
    Universal = 2,
};

enum class InputAnchorPhase : uint8_t
{
    SimStart = 0,
    SimEnd = 1,
    PrevSimStart = 2,
    PrevMidSimStart = 3, // ~1.5-frame lag: midpoint between SimStart(fid-2) and SimStart(fid-1)
    Prev2SimStart = 4,   // 2-frame lag: SimStart(fid-2)
};

inline const char* inputAnchorPhaseName(InputAnchorPhase p)
{
    switch (p)
    {
    case InputAnchorPhase::SimStart:
        return "simStart";
    case InputAnchorPhase::SimEnd:
        return "simEnd";
    case InputAnchorPhase::PrevSimStart:
        return "prevSimStart";
    case InputAnchorPhase::PrevMidSimStart:
        return "prevMidSimStart";
    case InputAnchorPhase::Prev2SimStart:
        return "prev2SimStart";
    }
    return "simStart";
}

struct WarpConfig
{
    bool enabled = true;
    float latencyReduction = 1.0f;             // [0..1] scale applied to pending mouse rotation
    float inputDelayMs = 0.0f;                 // [0..30] ms artificial delay to reduce edge smearing
    float maxAngleDeg = 20.0f;                 // Clamp per-frame correction angle
    float maxMouseWindowMs = 25.0f;            // Cap mouse integration lookback window
    bool autoSensitivity = true;               // Estimate deg/count from game camera turns
    float sensitivityYawDegPerCount = 0.06f;   // Fallback horizontal sensitivity
    float sensitivityPitchDegPerCount = 0.06f; // Fallback vertical sensitivity
    bool invertY = false;
    bool useHudless = true;              // Use Streamline HUD-less + diff alpha mask when available
    bool autoStaticHud = true;           // Temporally lock static HUD in 1x when HUD-less is unavailable
    bool thirdPersonCharMask = false;    // Protect foreground 3rd-person character via depth + MV NoWarpMask
    float thirdPersonPivotMeters = 0.0f; // 0 = auto-estimate orbit pivot distance from camera translation
    float hudDiffThreshold =
        0.03f; // [0.003..0.30] HUD diff sensitivity threshold (0.03 default; higher suppresses noise)
    float gunMaskDistanceMeters = 0.75f; // Exclude first-person weapon/hands nearer than this (0 disables)
    bool edgeBlur = false;               // Narrow-strip post-warp edge reflection (excludes HUD & masks)
    float edgeBlurStrength = 0.5f;       // [0.1..1.5] inward reflection reach scale
    uint32_t mirrorEdgePadPx = 0;        // [0..128] mirrored border padding (0 = off, multiples of 8)
    float overscanZoomIn = 0.0f;         // [0..0.25] narrow aimed FOV to pull real rendered margin pixels
    float debugZoomOut = 0.0f;           // [0..2.0] widen aimed FOV to inspect warp edges (non-persistent)
    float drawAhead = 0.0f;              // [0..1.5] lead game camera via Raw Input (0 = off; offline SP only)
    bool drawAheadVertical = false;      // Opt-in vertical Draw Ahead lead
    bool fovScaledMaxAngle = true;       // Scale max warp angle by horizontal FOV relative to 90 deg
    FgTimingMode fgTimingMode = FgTimingMode::Auto;
    CameraSourceMode cameraSource = CameraSourceMode::Auto;
    float manualFovDeg = 0.0f;       // 0 = auto from Streamline/FSR/XeSS (60 deg fallback)
    bool skipWhenCameraStill = true; // Pause in menus/dialogue when mouse moves but camera doesn't
    DepthInversionOverride depthInvertedOverride = DepthInversionOverride::Auto;
};

enum class WarpPauseReason : uint8_t
{
    None = 0,
    Disabled,
    NgxUnavailable,
    NoPresentMarkers,
    NoCameraConstants,
    NoDepthBuffer,
    CalibratingSensitivity,
    NoLiveMouse,
    CameraStillDuringMouse,
    InvalidMatrix,
};

enum class WarpSkipBucket : uint8_t
{
    Disabled = 0,
    NoMarker,
    NoDepth,
    Calibrating,
    NoLiveMouse,
    Still,
    Overflow,
    Camera,
    Fence,
    Other,
};

struct WarpStatus
{
    bool ngxReady = false;
    bool featureCreated = false;
    bool warpedThisFrame = false;
    WarpPauseReason pausedReason = WarpPauseReason::Disabled;
    uint32_t lastNgxResult = 0;

    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    uint32_t detectedFgMultiplier = 1;
    float fgEffectiveMultiplier = 1.0f;
    float fgWarpScale = 1.0f;
    float fgBaseMs = 0.0f;
    float fgSpanMs = 0.0f;
    float lastEarlierMs = 0.0f;
    float lastAnchorAgeMs = 0.0f;
    bool hasCamera = false;
    bool hasDepth = false;
    bool hasPresentMarkers = false;
    bool hudlessActive = false;
    bool temporalHudActive = false;
    bool gunMaskActive = false;
    bool charMaskActive = false;
    bool edgeBlurActive = false;
    bool mirrorEdgePadActive = false;
    bool usingDepthSnapshot = false;
    bool yawTrusted = false;
    bool pitchTrusted = false;
    bool liveMouseActive = false;
    bool usingUniversalCamera = false;
    bool hasMotionVectors = false;
    bool drawAheadActive = false;

    InputAnchorPhase inputAnchorPhase = InputAnchorPhase::SimStart;
    bool inputAnchorPhaseLocked = false;
    float inputPhaseCorrStart = 0.0f;
    float inputPhaseCorrEnd = 0.0f;
    float inputPhaseCorrPrevStart = 0.0f;

    float turnLatencyMs = 0.0f;
    float nativeTurnLatencyMs = 0.0f;
    float measuredYawDegPerCount = 0.0f;
    float measuredPitchDegPerCount = 0.0f;
    float lastYawDeltaDeg = 0.0f;
    float lastPitchDeltaDeg = 0.0f;
    float detectedPivotMeters = 0.0f;
    int32_t drawAheadLeadX = 0;
    int32_t drawAheadLeadY = 0;

    uint64_t warpedFrames = 0;
    uint64_t skippedFrames = 0;
    uint64_t disabledSkips = 0;
    uint64_t noMarkerSkips = 0;
    uint64_t noDepthSkips = 0;
    uint64_t calibratingSkips = 0;
    uint64_t noLiveMouseSkips = 0;
    uint64_t stillSkips = 0;
    uint64_t overflowSkips = 0;
    uint64_t cameraSkips = 0;
    uint64_t fenceSkips = 0;
    uint64_t otherSkips = 0;
    std::string statusText = "not initialised";
};

inline constexpr uint64_t kStreamlineFreshWindowUs = 500000ull;

inline void recordWarpSkip(WarpStatus& status, WarpPauseReason reason, WarpSkipBucket bucket)
{
    status.pausedReason = reason;
    ++status.skippedFrames;
    switch (bucket)
    {
    case WarpSkipBucket::Disabled:
        ++status.disabledSkips;
        break;
    case WarpSkipBucket::NoMarker:
        ++status.noMarkerSkips;
        break;
    case WarpSkipBucket::NoDepth:
        ++status.noDepthSkips;
        break;
    case WarpSkipBucket::Calibrating:
        ++status.calibratingSkips;
        break;
    case WarpSkipBucket::NoLiveMouse:
        ++status.noLiveMouseSkips;
        break;
    case WarpSkipBucket::Still:
        ++status.stillSkips;
        break;
    case WarpSkipBucket::Overflow:
        ++status.overflowSkips;
        break;
    case WarpSkipBucket::Camera:
        ++status.cameraSkips;
        break;
    case WarpSkipBucket::Fence:
        ++status.fenceSkips;
        break;
    case WarpSkipBucket::Other:
        ++status.otherSkips;
        break;
    }
}

inline uint64_t totalBucketedSkips(const WarpStatus& s)
{
    return s.disabledSkips + s.noMarkerSkips + s.noDepthSkips + s.calibratingSkips + s.noLiveMouseSkips + s.stillSkips +
           s.overflowSkips + s.cameraSkips + s.fenceSkips + s.otherSkips;
}

inline const char* warpPauseReasonName(WarpPauseReason r)
{
    switch (r)
    {
    case WarpPauseReason::None:
        return "None";
    case WarpPauseReason::Disabled:
        return "Disabled";
    case WarpPauseReason::NgxUnavailable:
        return "NgxUnavailable";
    case WarpPauseReason::NoPresentMarkers:
        return "NoPresentMarkers";
    case WarpPauseReason::NoCameraConstants:
        return "NoCameraConstants";
    case WarpPauseReason::NoDepthBuffer:
        return "NoDepthBuffer";
    case WarpPauseReason::CalibratingSensitivity:
        return "CalibratingSensitivity";
    case WarpPauseReason::NoLiveMouse:
        return "NoLiveMouse";
    case WarpPauseReason::CameraStillDuringMouse:
        return "CameraStillDuringMouse";
    case WarpPauseReason::InvalidMatrix:
        return "InvalidMatrix";
    }
    return "Unknown";
}

inline bool isTimestampFreshUs(bool hasSeen, uint64_t lastUs, uint64_t nowUs,
                               uint64_t maxAgeUs = kStreamlineFreshWindowUs)
{
    return hasSeen && lastUs > 0ull && nowUs >= lastUs && (nowUs - lastUs) <= maxAgeUs;
}

inline WarpPauseReason evaluateFgWarpGate(bool fgActive, bool autoSensitivity, bool yawTrusted, bool pitchTrusted,
                                          bool liveMouse)
{
    if (!fgActive)
        return WarpPauseReason::None;
    if (!liveMouse)
        return WarpPauseReason::NoLiveMouse;
    if (autoSensitivity && (!yawTrusted || !pitchTrusted))
        return WarpPauseReason::CalibratingSensitivity;
    return WarpPauseReason::None;
}

inline bool shouldPreferStreamlineAuto(bool streamlineCamFresh, bool streamlineMarkersFresh, bool streamlineDepthFresh,
                                       bool hasUniversalCam)
{
    if (!hasUniversalCam)
        return true;
    return streamlineCamFresh && streamlineMarkersFresh && streamlineDepthFresh;
}

struct MouseSample
{
    int32_t dx = 0;
    int32_t dy = 0;
    uint64_t timestampUs = 0;
    int64_t totalX = 0;
    int64_t totalY = 0;
    uint64_t travelX = 0;
    uint64_t travelY = 0;
};

struct UpscalerFrameInputs
{
    void* depth = nullptr;
    uint32_t depthW = 0;
    uint32_t depthH = 0;
    uint32_t depthState = 0;

    void* mv = nullptr;
    uint32_t mvW = 0;
    uint32_t mvH = 0;
    uint32_t mvState = 0;
    float mvScaleX = 1.0f;
    float mvScaleY = 1.0f;

    uint32_t renderW = 0;
    uint32_t renderH = 0;
    uint32_t outputW = 0;
    uint32_t outputH = 0;

    float fovYRad = 0.0f;
    float nearPlane = 0.1f;
    float farPlane = 10000.0f;
    bool depthInverted = true;
    uint32_t frameId = 0;
};

} // namespace reflex2
