#include "pch.h"
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "reflex2/math.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace reflex2::math
{

float vec3Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 vec3Cross(const Vec3& a, const Vec3& b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

Vec3 vec3Add(const Vec3& a, const Vec3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }

Vec3 vec3Sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }

Vec3 vec3Scale(const Vec3& v, float s) { return { v.x * s, v.y * s, v.z * s }; }

float vec3Length(const Vec3& v) { return std::sqrt(vec3Dot(v, v)); }

Vec3 vec3Normalize(const Vec3& v)
{
    const float len = vec3Length(v);
    if (len <= 1e-8f)
        return { 0.0f, 0.0f, 0.0f };
    const float inv = 1.0f / len;
    return { v.x * inv, v.y * inv, v.z * inv };
}

Mat4 mat4Identity() { return Mat4 {}; }

Mat4 mat4Mul(const Mat4& a, const Mat4& b)
{
    Mat4 r {};
    for (int row = 0; row < 4; ++row)
    {
        for (int col = 0; col < 4; ++col)
        {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
                sum += a.m[row * 4 + k] * b.m[k * 4 + col];
            r.m[row * 4 + col] = sum;
        }
    }
    return r;
}

Mat4 mat4Transpose(const Mat4& m)
{
    Mat4 r {};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            r.m[row * 4 + col] = m.m[col * 4 + row];
    return r;
}

bool mat4Inverse(const Mat4& m, Mat4& out)
{
    double aug[4][8] {};
    for (int r = 0; r < 4; ++r)
    {
        for (int c = 0; c < 4; ++c)
        {
            const double val = static_cast<double>(m.m[r * 4 + c]);
            if (!std::isfinite(val))
                return false;
            aug[r][c] = val;
            aug[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }

    for (int col = 0; col < 4; ++col)
    {
        int pivotRow = col;
        double maxAbs = std::fabs(aug[col][col]);
        for (int r = col + 1; r < 4; ++r)
        {
            const double candidate = std::fabs(aug[r][col]);
            if (candidate > maxAbs)
            {
                maxAbs = candidate;
                pivotRow = r;
            }
        }
        if (maxAbs < 1e-12)
            return false;

        if (pivotRow != col)
        {
            for (int c = 0; c < 8; ++c)
                std::swap(aug[col][c], aug[pivotRow][c]);
        }

        const double invPivot = 1.0 / aug[col][col];
        for (int c = 0; c < 8; ++c)
            aug[col][c] *= invPivot;

        for (int r = 0; r < 4; ++r)
        {
            if (r == col)
                continue;
            const double factor = aug[r][col];
            if (factor == 0.0)
                continue;
            for (int c = 0; c < 8; ++c)
                aug[r][c] -= factor * aug[col][c];
        }
    }

    for (int r = 0; r < 4; ++r)
    {
        for (int c = 0; c < 4; ++c)
        {
            const double v = aug[r][c + 4];
            if (!std::isfinite(v))
                return false;
            out.m[r * 4 + c] = static_cast<float>(v);
        }
    }
    return true;
}

void mat4TransformRowVec4(const float v[4], const Mat4& m, float out[4])
{
    float tmp[4] {};
    for (int col = 0; col < 4; ++col)
    {
        tmp[col] =
            v[0] * m.m[0 * 4 + col] + v[1] * m.m[1 * 4 + col] + v[2] * m.m[2 * 4 + col] + v[3] * m.m[3 * 4 + col];
    }
    std::memcpy(out, tmp, sizeof(tmp));
}

bool isRightHandedViewToClip(const Mat4& viewToClip)
{
    return std::isfinite(viewToClip.m[11]) && viewToClip.m[11] < -0.5f;
}

Mat4 buildWorldToView(const Vec3& pos, const Vec3& right, const Vec3& up, const Vec3& fwd, bool rightHandedView)
{
    const float zSign = rightHandedView ? -1.0f : 1.0f;
    Mat4 r {};
    r.m[0] = right.x;
    r.m[1] = up.x;
    r.m[2] = fwd.x * zSign;
    r.m[3] = 0.0f;

    r.m[4] = right.y;
    r.m[5] = up.y;
    r.m[6] = fwd.y * zSign;
    r.m[7] = 0.0f;

    r.m[8] = right.z;
    r.m[9] = up.z;
    r.m[10] = fwd.z * zSign;
    r.m[11] = 0.0f;

    r.m[12] = -vec3Dot(pos, right);
    r.m[13] = -vec3Dot(pos, up);
    r.m[14] = -vec3Dot(pos, fwd) * zSign;
    r.m[15] = 1.0f;
    return r;
}

Vec3 computeOrbitEyeOffset(const Vec3& sourceFwd, const Vec3& targetFwd, float orbitMeters, const Vec3& sourceRight,
                           const Vec3& targetRight, float lateralMeters)
{
    Vec3 offset { 0.0f, 0.0f, 0.0f };
    if (std::isfinite(orbitMeters) && orbitMeters > 0.0f)
        offset = vec3Scale(vec3Sub(vec3Normalize(sourceFwd), vec3Normalize(targetFwd)), orbitMeters);
    if (std::isfinite(lateralMeters) && std::fabs(lateralMeters) > 1e-6f)
    {
        const Vec3 sr = vec3Normalize(sourceRight);
        const Vec3 tr = vec3Normalize(targetRight);
        if (vec3Length(sr) > 0.5f && vec3Length(tr) > 0.5f)
            offset = vec3Add(offset, vec3Scale(vec3Sub(sr, tr), lateralMeters));
    }
    return offset;
}

float edgeBudgetAngleDeg(float halfFovTangent, float edgeFraction)
{
    if (!std::isfinite(halfFovTangent) || !std::isfinite(edgeFraction) || halfFovTangent <= 1e-4f ||
        edgeFraction <= 0.0f)
        return 0.0f;

    const float angleRad = edgeFraction * 2.0f * halfFovTangent / (1.0f + halfFovTangent * halfFovTangent);
    return radToDeg(angleRad);
}

namespace
{

Vec3 rotateAroundUnitAxis(const Vec3& v, const Vec3& axis, float cosA, float sinA)
{
    const Vec3 crossAv = vec3Cross(axis, v);
    const float dotAv = vec3Dot(axis, v);
    return vec3Add(vec3Add(vec3Scale(v, cosA), vec3Scale(crossAv, sinA)), vec3Scale(axis, dotAv * (1.0f - cosA)));
}

Vec3 horizontalForward(const Vec3& fwd, const Vec3& up, const Vec3& worldUp)
{
    const Vec3 hCand = vec3Sub(fwd, vec3Scale(worldUp, vec3Dot(fwd, worldUp)));
    if (vec3Length(hCand) > 1e-3f)
        return vec3Normalize(hCand);

    const float poleSign = (vec3Dot(fwd, worldUp) >= 0.0f) ? 1.0f : -1.0f;
    return vec3Normalize(vec3Scale(vec3Sub(up, vec3Scale(worldUp, vec3Dot(up, worldUp))), -poleSign));
}

} // namespace

MirrorPadLayout computeMirrorPadLayout(uint32_t width, uint32_t height, uint32_t padPx, uint32_t depthSubW,
                                       uint32_t depthSubH)
{
    MirrorPadLayout layout {};
    if (width == 0u || height == 0u || padPx == 0u || depthSubW == 0u || depthSubH == 0u)
        return layout;

    layout.paddedW = width + 2u * padPx;
    layout.paddedH = height + 2u * padPx;
    const uint32_t rawDepthPadX = (padPx * depthSubW + width / 2u) / width;
    const uint32_t rawDepthPadY = (padPx * depthSubH + height / 2u) / height;
    const uint32_t depthPadX = (std::max) (1u, rawDepthPadX);
    const uint32_t depthPadY = (std::max) (1u, rawDepthPadY);
    layout.paddedDepthW = depthSubW + 2u * depthPadX;
    layout.paddedDepthH = depthSubH + 2u * depthPadY;
    layout.scaleX = static_cast<float>(layout.paddedW) / static_cast<float>(width);
    layout.scaleY = static_cast<float>(layout.paddedH) / static_cast<float>(height);
    layout.invScaleX = static_cast<float>(width) / static_cast<float>(layout.paddedW);
    layout.invScaleY = static_cast<float>(height) / static_cast<float>(layout.paddedH);
    return layout;
}

bool inferWorldUp(const Vec3& right, const Vec3& up, Vec3& outWorldUp, const Vec3* worldUpHint)
{
    const Vec3 r0 = vec3Normalize(right);
    const Vec3 u0 = vec3Normalize(up);

    if (worldUpHint)
    {
        const Vec3 h = vec3Normalize(*worldUpHint);
        if (vec3Length(h) > 0.5f && vec3Dot(u0, h) > 0.02f && std::fabs(vec3Dot(r0, h)) < 0.15f)
        {
            outWorldUp = h;
            return true;
        }
    }

    const bool zCand = (u0.z > 0.02f && std::fabs(r0.z) < 0.15f);
    const bool yCand = (u0.y > 0.02f && std::fabs(r0.y) < 0.15f);
    if (zCand && !yCand)
    {
        outWorldUp = { 0.0f, 0.0f, 1.0f }; // Z-up (e.g. Cyberpunk 2077)
        return true;
    }
    if (yCand && !zCand)
    {
        outWorldUp = { 0.0f, 1.0f, 0.0f }; // Y-up
        return true;
    }
    if (zCand && yCand)
    {
        // A single steep-pitched frame cannot distinguish Y-up from Z-up (e.g. Y-up pitched -60 deg
        // facing +Z vs Z-up pitched +30 deg facing -Y). Keep local-frame fallback until a hint is confirmed.
        if (std::min(u0.y, u0.z) > 0.25f)
        {
            outWorldUp = u0;
            return false;
        }
        outWorldUp = (u0.z > u0.y) ? Vec3 { 0.0f, 0.0f, 1.0f } : Vec3 { 0.0f, 1.0f, 0.0f };
        return true;
    }

    outWorldUp = u0;
    return false;
}

void rotateCameraBasis(const Vec3& right, const Vec3& up, const Vec3& fwd, float yawRad, float pitchRad, Vec3& outRight,
                       Vec3& outUp, Vec3& outFwd, const Vec3* worldUpHint)
{
    const Vec3 r0 = vec3Normalize(right);
    const Vec3 u0 = vec3Normalize(up);
    const Vec3 f0 = vec3Normalize(fwd);

    // 1. Infer world-up axis so yawing a pitched camera does not introduce roll.
    Vec3 worldUp {};
    const bool hasWorldUp = inferWorldUp(r0, u0, worldUp, worldUpHint);

    // Choose yaw axis sign so positive yawRad always tilts forward toward right
    // regardless of coordinate-system handedness or steep pitch near the poles.
    const Vec3 yawRef = hasWorldUp ? horizontalForward(f0, u0, worldUp) : f0;
    const Vec3 yawAxis = (vec3Dot(vec3Cross(worldUp, yawRef), r0) >= 0.0f) ? worldUp : vec3Scale(worldUp, -1.0f);
    const float cy = std::cos(yawRad);
    const float sy = std::sin(yawRad);
    const Vec3 f1 = rotateAroundUnitAxis(f0, yawAxis, cy, sy);
    const Vec3 r1 = rotateAroundUnitAxis(r0, yawAxis, cy, sy);
    const Vec3 u1 = rotateAroundUnitAxis(u0, yawAxis, cy, sy);

    // 2. Pitch around yawed right axis (positive pitch tilts forward toward up),
    //    clamping both delta pitch and total elevation so warps never flip over the pole.
    float clampedPitch = std::clamp(pitchRad, -1.48f, 1.48f);
    if (hasWorldUp)
    {
        constexpr float kMaxElevRad = 1.5358897f; // ~88 deg
        const float curElev = std::asin(std::clamp(vec3Dot(f1, worldUp), -1.0f, 1.0f));
        const float maxElev = (std::max) (kMaxElevRad, std::fabs(curElev));
        const float targetElev = std::clamp(curElev + clampedPitch, -maxElev, maxElev);
        clampedPitch = targetElev - curElev;
    }
    const float cp = std::cos(clampedPitch);
    const float sp = std::sin(clampedPitch);
    Vec3 f2 = vec3Add(vec3Scale(f1, cp), vec3Scale(u1, sp));
    Vec3 u2 = vec3Sub(vec3Scale(u1, cp), vec3Scale(f1, sp));
    Vec3 r2 = r1;

    // Re-orthonormalize via Gram-Schmidt without altering original basis handedness.
    f2 = vec3Normalize(f2);
    r2 = vec3Normalize(vec3Sub(r2, vec3Scale(f2, vec3Dot(r2, f2))));
    u2 = vec3Normalize(vec3Sub(vec3Sub(u2, vec3Scale(f2, vec3Dot(u2, f2))), vec3Scale(r2, vec3Dot(u2, r2))));

    outRight = r2;
    outUp = u2;
    outFwd = f2;
}

void extractCameraDeltaAngles(const Vec3& prevRight, const Vec3& prevUp, const Vec3& prevFwd, const Vec3& curRight,
                              const Vec3& curUp, const Vec3& curFwd, float& outYawRad, float& outPitchRad,
                              const Vec3* worldUpHint)
{
    const Vec3 pr = vec3Normalize(prevRight);
    const Vec3 pu = vec3Normalize(prevUp);
    const Vec3 pf = vec3Normalize(prevFwd);
    const Vec3 cr = vec3Normalize(curRight);
    const Vec3 cu = vec3Normalize(curUp);
    const Vec3 cf = vec3Normalize(curFwd);

    Vec3 worldUp {};
    const bool hasWorldUp = inferWorldUp(pr, pu, worldUp, worldUpHint);
    if (hasWorldUp && vec3Dot(cu, worldUp) > 0.02f && std::fabs(vec3Dot(cr, worldUp)) < 0.15f)
    {
        const Vec3 prH = vec3Normalize(vec3Sub(pr, vec3Scale(worldUp, vec3Dot(pr, worldUp))));
        const Vec3 crH = vec3Normalize(vec3Sub(cr, vec3Scale(worldUp, vec3Dot(cr, worldUp))));
        Vec3 prevH = horizontalForward(pf, pu, worldUp);
        prevH = vec3Normalize(vec3Sub(prevH, vec3Scale(prH, vec3Dot(prevH, prH))));
        if (vec3Length(prH) > 0.5f && vec3Length(crH) > 0.5f && vec3Length(prevH) > 0.5f)
        {
            outYawRad = std::atan2(-vec3Dot(crH, prevH), vec3Dot(crH, prH));
            outPitchRad = std::asin(std::clamp(vec3Dot(cf, worldUp), -1.0f, 1.0f)) -
                          std::asin(std::clamp(vec3Dot(pf, worldUp), -1.0f, 1.0f));
            return;
        }
    }

    const float fwdProj = (std::max) (0.01f, vec3Dot(cf, pf));
    outYawRad = std::atan2(vec3Dot(cf, pr), fwdProj);
    outPitchRad = std::atan2(vec3Dot(cf, pu), fwdProj);
}

Mat4 applyProjectionZoom(const Mat4& proj, float overscanZoomIn, float debugZoomOut)
{
    const float zoomIn = std::clamp(overscanZoomIn, 0.0f, 0.25f);
    const float zoomOut = std::clamp(debugZoomOut, 0.0f, 2.0f);
    const float scale = (1.0f + zoomIn) / (1.0f + zoomOut);
    if (std::fabs(scale - 1.0f) < 1e-6f)
        return proj;

    Mat4 out = proj;
    out.m[0] *= scale;
    out.m[5] *= scale;
    out.m[8] *= scale;
    out.m[9] *= scale;
    return out;
}

Mat4 applyZoomOutToProjection(const Mat4& proj, float zoomOut) { return applyProjectionZoom(proj, 0.0f, zoomOut); }

Mat4 buildPerspectiveProjection(float fovYRad, float aspect, float nearPlane, float farPlane, bool depthInverted)
{
    const float clampedFov = std::clamp(fovYRad, 0.25f, 2.6f);
    const float safeAspect = (std::isfinite(aspect) && aspect > 0.1f && aspect < 10.0f) ? aspect : (16.0f / 9.0f);
    const float safeNear = (std::isfinite(nearPlane) && nearPlane > 1e-4f && nearPlane < 100.0f) ? nearPlane : 0.1f;
    const float f = 1.0f / std::tan(clampedFov * 0.5f);

    Mat4 p {};
    std::memset(p.m, 0, sizeof(p.m));
    p.m[0] = f / safeAspect;
    p.m[5] = f;
    p.m[11] = 1.0f;

    if (depthInverted)
    {
        if (std::isfinite(farPlane) && farPlane > safeNear + 1e-3f && farPlane < 1e6f)
        {
            p.m[10] = -safeNear / (farPlane - safeNear);
            p.m[14] = (farPlane * safeNear) / (farPlane - safeNear);
        }
        else
        {
            // Infinite reversed-Z far plane.
            p.m[10] = 0.0f;
            p.m[14] = safeNear;
        }
    }
    else
    {
        const float safeFar =
            (std::isfinite(farPlane) && farPlane > safeNear + 1.0f) ? std::min(farPlane, 1e6f) : (safeNear + 10000.0f);
        p.m[10] = safeFar / (safeFar - safeNear);
        p.m[14] = -(safeFar * safeNear) / (safeFar - safeNear);
    }
    return p;
}

CameraConstants buildViewSpaceCamera(uint32_t frameId, float fovYRad, float aspect, float nearPlane, float farPlane,
                                     bool depthInverted, uint64_t timestampUs)
{
    CameraConstants cam {};
    cam.right = { 1.0f, 0.0f, 0.0f };
    cam.up = { 0.0f, 1.0f, 0.0f };
    cam.fwd = { 0.0f, 0.0f, 1.0f };
    cam.pos = { 0.0f, 0.0f, 0.0f };
    cam.worldToView = mat4Identity();
    cam.fovYRad = std::clamp(fovYRad, 0.25f, 2.6f);
    cam.aspectRatio = (std::isfinite(aspect) && aspect > 0.1f && aspect < 10.0f) ? aspect : (16.0f / 9.0f);
    cam.nearPlane = (std::isfinite(nearPlane) && nearPlane > 1e-4f && nearPlane < 100.0f) ? nearPlane : 0.1f;
    cam.farPlane = (std::isfinite(farPlane) && farPlane > cam.nearPlane + 1e-3f) ? farPlane : 10000.0f;
    cam.depthInverted = depthInverted;
    cam.viewToClip =
        buildPerspectiveProjection(cam.fovYRad, cam.aspectRatio, cam.nearPlane, cam.farPlane, depthInverted);
    mat4Inverse(cam.viewToClip, cam.clipToView);
    cam.frameId = frameId;
    cam.timestampUs = timestampUs;
    cam.valid = true;
    return cam;
}

bool buildLatewarpMatrixBuffer(float out32[32], const Mat4& targetWorldToView, const Mat4& targetViewToClip,
                               const Mat4& renderedWorldToView, const Mat4& renderedViewToClip)
{
    if (!out32)
        return false;

    const Mat4 vpTarget = mat4Mul(targetWorldToView, targetViewToClip);
    const Mat4 vpRendered = mat4Mul(renderedWorldToView, renderedViewToClip);

    Mat4 invVpTarget {};
    if (!mat4Inverse(vpTarget, invVpTarget))
        return false;

    const Mat4 m = mat4Mul(invVpTarget, vpRendered);
    Mat4 invM {};
    if (!mat4Inverse(m, invM))
        return false;

    std::memcpy(out32, m.m, sizeof(float) * 16);
    std::memcpy(out32 + 16, invM.m, sizeof(float) * 16);
    return true;
}

} // namespace reflex2::math
