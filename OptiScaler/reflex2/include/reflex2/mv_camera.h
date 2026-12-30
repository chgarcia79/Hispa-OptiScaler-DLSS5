#pragma once

#include <cstdint>

namespace reflex2
{

struct MvProbeSample
{
    float mvPxX = 0.0f;
    float mvPxY = 0.0f;
    float depth = 0.0f;
    float valid = 0.0f;
};

struct MvRotationEstimate
{
    float yawDeg = 0.0f;
    float pitchDeg = 0.0f;
    uint32_t usedSamples = 0;
    bool valid = false;
};

// Estimates frame-to-frame camera rotation (positive yaw = turned right, positive pitch = pitched up)
// from an 8x8 motion-vector grid sampled over the central 60% of the screen.
// Uses NGX/FSR convention: prevUv = curUv + mvPx / renderSize.
MvRotationEstimate estimateRotationFromMvGrid(const MvProbeSample samples[64], uint32_t mvWidth, uint32_t mvHeight,
                                              float fovYRad, float aspect, bool depthInverted, bool hasDepth);

} // namespace reflex2
