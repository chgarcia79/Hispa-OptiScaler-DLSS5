#pragma once

#include "reflex2/types.h"

#include <cstdint>

namespace reflex2
{

struct TemporalHudStep
{
    bool reset = true;
    bool hasTurn = false;
    float turnDeg = 0.0f;
};

// Tracks previous rendered frame camera state to build ToPrev/FromPrev matrices
// and gate temporal static-HUD confidence updates.
class TemporalHudTracker
{
  public:
    static constexpr uint32_t kMaxFrameGap = 4u;
    static constexpr float kMinTurnDeg = 0.08f;
    static constexpr float kMaxTurnDeg = 25.0f;
    static constexpr float kMinFwdDot = 0.85f;

    void reset();
    TemporalHudStep prepareFrame(uint32_t frameId, const CameraConstants& curCam, float outMatrix32[32]);
    TemporalHudStep prepareFrameFromAngles(uint32_t frameId, const CameraConstants& curCam, float deltaYawDeg,
                                           float deltaPitchDeg, float outMatrix32[32]);

  private:
    CameraConstants prevCam_ {};
    uint32_t prevFrameId_ = 0;
    bool hasPrev_ = false;
};

} // namespace reflex2
