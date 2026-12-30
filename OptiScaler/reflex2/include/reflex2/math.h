#pragma once

#include "reflex2/types.h"

namespace reflex2::math
{

constexpr float kPi = 3.14159265358979323846f;

inline constexpr float degToRad(float deg) { return deg * (kPi / 180.0f); }
inline constexpr float radToDeg(float rad) { return rad * (180.0f / kPi); }

float vec3Dot(const Vec3& a, const Vec3& b);
Vec3 vec3Cross(const Vec3& a, const Vec3& b);
Vec3 vec3Add(const Vec3& a, const Vec3& b);
Vec3 vec3Sub(const Vec3& a, const Vec3& b);
Vec3 vec3Scale(const Vec3& v, float s);
float vec3Length(const Vec3& v);
Vec3 vec3Normalize(const Vec3& v);

Mat4 mat4Identity();
Mat4 mat4Mul(const Mat4& a, const Mat4& b);
Mat4 mat4Transpose(const Mat4& m);
bool mat4Inverse(const Mat4& m, Mat4& out);

// Transforms a 4D row vector (x, y, z, w) by row-major matrix m: out = v * m.
void mat4TransformRowVec4(const float v[4], const Mat4& m, float out[4]);

// Returns true when viewToClip uses right-handed view space (w_clip = -z_view, i.e. m[11] < -0.5).
bool isRightHandedViewToClip(const Mat4& viewToClip);

// Builds row-major row-vector WorldToView from camera position and basis vectors.
// When rightHandedView is true, column 2 uses -fwd so z_view = -dot(p - pos, fwd) for RH projections (m[11] == -1).
Mat4 buildWorldToView(const Vec3& pos, const Vec3& right, const Vec3& up, const Vec3& fwd,
                      bool rightHandedView = false);

// Computes the camera eye offset required to orbit around a pivot located orbitMeters ahead of sourceFwd
// and lateralMeters along sourceRight (positive = pivot to the right of camera center).
Vec3 computeOrbitEyeOffset(const Vec3& sourceFwd, const Vec3& targetFwd, float orbitMeters,
                           const Vec3& sourceRight = {}, const Vec3& targetRight = {}, float lateralMeters = 0.0f);

// Computes the maximum warp angle (degrees) that stays within a fractional edge budget
// for a given half-FOV tangent (tan(fov / 2)). Returns 0 for invalid or non-positive inputs.
float edgeBudgetAngleDeg(float halfFovTangent, float edgeFraction);

struct MirrorPadLayout
{
    uint32_t paddedW = 0;
    uint32_t paddedH = 0;
    uint32_t paddedDepthW = 0;
    uint32_t paddedDepthH = 0;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    float invScaleX = 1.0f;
    float invScaleY = 1.0f;
};

// Computes padded color/depth texture dimensions and shared UV/projection scale factors
// so padded depth covers the exact same normalized frustum as padded color at any upscaling ratio.
MirrorPadLayout computeMirrorPadLayout(uint32_t width, uint32_t height, uint32_t padPx, uint32_t depthSubW,
                                       uint32_t depthSubH);

// Infers a canonical world-up axis ({0, 1, 0} or {0, 0, 1}) for a non-rolled camera basis.
// Returns false when the camera is rolled/inverted (outWorldUp falls back to normalized up).
bool inferWorldUp(const Vec3& right, const Vec3& up, Vec3& outWorldUp, const Vec3* worldUpHint = nullptr);

// Applies yaw (positive turns toward right) and pitch (positive pitches toward up)
// while preserving the input basis handedness and unit orthogonality.
void rotateCameraBasis(const Vec3& right, const Vec3& up, const Vec3& fwd, float yawRad, float pitchRad, Vec3& outRight,
                       Vec3& outUp, Vec3& outFwd, const Vec3* worldUpHint = nullptr);

// Extracts (yawRad, pitchRad) rotating (prevRight, prevUp, prevFwd) to (curRight, curUp, curFwd)
// in rotateCameraBasis's world-up yaw + local pitch convention (falls back to local-frame angles when rolled).
void extractCameraDeltaAngles(const Vec3& prevRight, const Vec3& prevUp, const Vec3& prevFwd, const Vec3& curRight,
                              const Vec3& curUp, const Vec3& curFwd, float& outYawRad, float& outPitchRad,
                              const Vec3* worldUpHint = nullptr);

// Scales X/Y projection focal lengths by (1 + overscanZoomIn) / (1 + debugZoomOut).
// overscanZoomIn in [0, 0.25] narrows aimed FOV so Frame Warp pulls real rendered margin
// pixels instead of inpainting edges; debugZoomOut in [0, 2.0] widens aimed FOV for inspection.
Mat4 applyProjectionZoom(const Mat4& proj, float overscanZoomIn, float debugZoomOut);

// Widens the projection matrix FOV by scaling X/Y focal lengths by 1 / (1 + zoomOut)
// for inspecting warped frame edges. Returns proj unchanged when zoomOut <= 0.
Mat4 applyZoomOutToProjection(const Mat4& proj, float zoomOut);

// Builds a row-major left-handed D3D12 perspective projection matrix (row-vector convention, w_clip = z_view).
Mat4 buildPerspectiveProjection(float fovYRad, float aspect, float nearPlane, float farPlane, bool depthInverted);

// Builds a camera-centered view-space CameraConstants (worldToView = identity) for non-Streamline games.
CameraConstants buildViewSpaceCamera(uint32_t frameId, float fovYRad, float aspect, float nearPlane, float farPlane,
                                     bool depthInverted, uint64_t timestampUs = 0);

// Builds the 32-float Latewarp.MatrixBuffer payload:
//   [0..15]  M = inverse(targetWorldToView * targetViewToClip) * (renderedWorldToView * renderedViewToClip)
//   [16..31] inverse(M)
bool buildLatewarpMatrixBuffer(float out32[32], const Mat4& targetWorldToView, const Mat4& targetViewToClip,
                               const Mat4& renderedWorldToView, const Mat4& renderedViewToClip);

} // namespace reflex2::math
