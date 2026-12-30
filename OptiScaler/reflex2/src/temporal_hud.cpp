#include "pch.h"
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "reflex2/temporal_hud.h"

#include "reflex2/math.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace reflex2
{

namespace
{

void writeIdentityPair(float out32[32])
{
    if (!out32)
        return;
    const Mat4 id = math::mat4Identity();
    std::memcpy(out32, id.m, sizeof(float) * 16);
    std::memcpy(out32 + 16, id.m, sizeof(float) * 16);
}

} // namespace

void TemporalHudTracker::reset()
{
    prevCam_ = CameraConstants {};
    prevFrameId_ = 0;
    hasPrev_ = false;
}

TemporalHudStep TemporalHudTracker::prepareFrame(uint32_t frameId, const CameraConstants& curCam, float outMatrix32[32])
{
    TemporalHudStep step {};
    writeIdentityPair(outMatrix32);

    if (!curCam.valid)
    {
        reset();
        step.reset = true;
        return step;
    }

    if (!hasPrev_ || frameId < prevFrameId_ || (frameId - prevFrameId_) > kMaxFrameGap)
    {
        prevCam_ = curCam;
        prevFrameId_ = frameId;
        hasPrev_ = true;
        step.reset = true;
        return step;
    }

    if (frameId == prevFrameId_)
    {
        // Duplicate present of the same rendered frame: hold confidence steady.
        step.reset = false;
        step.hasTurn = false;
        step.turnDeg = 0.0f;
        return step;
    }

    const Vec3 prevFwd = math::vec3Normalize(prevCam_.fwd);
    const Vec3 curFwd = math::vec3Normalize(curCam.fwd);
    const float fwdDot = std::clamp(math::vec3Dot(prevFwd, curFwd), -1.0f, 1.0f);
    const float turnDeg = math::radToDeg(std::acos(fwdDot));

    const Vec3 prevRight = math::vec3Normalize(prevCam_.right);
    const Vec3 curRight = math::vec3Normalize(curCam.right);
    const float rightDot = std::clamp(math::vec3Dot(prevRight, curRight), -1.0f, 1.0f);
    const float rollTurnDeg = math::radToDeg(std::acos(rightDot));
    const float effectiveTurnDeg = std::max(turnDeg, rollTurnDeg);

    if (fwdDot < kMinFwdDot || turnDeg > kMaxTurnDeg || rightDot < kMinFwdDot)
    {
        prevCam_ = curCam;
        prevFrameId_ = frameId;
        hasPrev_ = true;
        step.reset = true;
        step.turnDeg = effectiveTurnDeg;
        return step;
    }

    const Vec3 zeroPos { 0.0f, 0.0f, 0.0f };
    const Mat4 centeredCurW2V = math::buildWorldToView(zeroPos, curCam.right, curCam.up, curCam.fwd,
                                                       math::isRightHandedViewToClip(curCam.viewToClip));
    const Mat4 centeredPrevW2V = math::buildWorldToView(zeroPos, prevCam_.right, prevCam_.up, prevCam_.fwd,
                                                        math::isRightHandedViewToClip(prevCam_.viewToClip));

    if (!outMatrix32 || !math::buildLatewarpMatrixBuffer(outMatrix32, centeredCurW2V, curCam.viewToClip,
                                                         centeredPrevW2V, prevCam_.viewToClip))
    {
        writeIdentityPair(outMatrix32);
        prevCam_ = curCam;
        prevFrameId_ = frameId;
        hasPrev_ = true;
        step.reset = true;
        return step;
    }

    prevCam_ = curCam;
    prevFrameId_ = frameId;
    hasPrev_ = true;
    step.reset = false;
    step.hasTurn = (effectiveTurnDeg >= kMinTurnDeg);
    step.turnDeg = effectiveTurnDeg;
    return step;
}

TemporalHudStep TemporalHudTracker::prepareFrameFromAngles(uint32_t frameId, const CameraConstants& curCam,
                                                           float deltaYawDeg, float deltaPitchDeg,
                                                           float outMatrix32[32])
{
    TemporalHudStep step {};
    writeIdentityPair(outMatrix32);

    if (!curCam.valid || !std::isfinite(deltaYawDeg) || !std::isfinite(deltaPitchDeg))
    {
        reset();
        step.reset = true;
        return step;
    }

    if (!hasPrev_ || frameId < prevFrameId_ || (frameId - prevFrameId_) > kMaxFrameGap)
    {
        prevCam_ = curCam;
        prevFrameId_ = frameId;
        hasPrev_ = true;
        step.reset = true;
        return step;
    }

    if (frameId == prevFrameId_)
    {
        step.reset = false;
        step.hasTurn = false;
        step.turnDeg = 0.0f;
        return step;
    }

    const float effectiveTurnDeg = std::sqrt(deltaYawDeg * deltaYawDeg + deltaPitchDeg * deltaPitchDeg);
    if (effectiveTurnDeg > kMaxTurnDeg)
    {
        prevCam_ = curCam;
        prevFrameId_ = frameId;
        hasPrev_ = true;
        step.reset = true;
        step.turnDeg = effectiveTurnDeg;
        return step;
    }

    Vec3 prevRight {}, prevUp {}, prevFwd {};
    math::rotateCameraBasis(curCam.right, curCam.up, curCam.fwd, math::degToRad(-deltaYawDeg),
                            math::degToRad(-deltaPitchDeg), prevRight, prevUp, prevFwd);
    const Vec3 zeroPos { 0.0f, 0.0f, 0.0f };
    const bool rhView = math::isRightHandedViewToClip(curCam.viewToClip);
    const Mat4 centeredCurW2V = math::buildWorldToView(zeroPos, curCam.right, curCam.up, curCam.fwd, rhView);
    const Mat4 centeredPrevW2V = math::buildWorldToView(zeroPos, prevRight, prevUp, prevFwd, rhView);

    if (!outMatrix32 || !math::buildLatewarpMatrixBuffer(outMatrix32, centeredCurW2V, curCam.viewToClip,
                                                         centeredPrevW2V, curCam.viewToClip))
    {
        writeIdentityPair(outMatrix32);
        prevCam_ = curCam;
        prevFrameId_ = frameId;
        hasPrev_ = true;
        step.reset = true;
        return step;
    }

    prevCam_ = curCam;
    prevFrameId_ = frameId;
    hasPrev_ = true;
    step.reset = false;
    step.hasTurn = (effectiveTurnDeg >= kMinTurnDeg);
    step.turnDeg = effectiveTurnDeg;
    return step;
}

} // namespace reflex2
