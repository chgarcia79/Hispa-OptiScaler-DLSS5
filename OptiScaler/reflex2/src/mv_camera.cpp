#include "pch.h"
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "reflex2/mv_camera.h"

#include "reflex2/math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace reflex2
{

namespace
{

constexpr size_t kGridDim = 8u;
constexpr size_t kGridCount = kGridDim * kGridDim;
constexpr size_t kMinSamples = 12u;
constexpr float kFarPlaneEps = 1e-6f;
constexpr float kSkyboxZeroMvPx = 0.01f;
constexpr double kMinTranslationCheckRotDeg = 0.15;
constexpr double kMinTranslationRmsDeg = 0.010;
constexpr double kTranslationWinsRmsRatio = 0.65;
constexpr double kMinStratumInvZRatio = 1.35;

struct Vec3d
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct Mat3d
{
    double m[3][3] {};
};

struct RaySample
{
    Vec3d cur {};
    Vec3d prev {};
    double curX = 0.0;
    double curY = 0.0;
    double prevX = 0.0;
    double prevY = 0.0;
    double invZ = 0.0;
};

Vec3d vec3dCross(const Vec3d& a, const Vec3d& b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

double vec3dDot(const Vec3d& a, const Vec3d& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

double vec3dLength(const Vec3d& v) { return std::sqrt(vec3dDot(v, v)); }

Vec3d vec3dNormalize(const Vec3d& v)
{
    const double len = vec3dLength(v);
    if (len <= 1e-12)
        return {};
    const double inv = 1.0 / len;
    return { v.x * inv, v.y * inv, v.z * inv };
}

Vec3d mat3dMulVec(const Mat3d& r, const Vec3d& v)
{
    return { r.m[0][0] * v.x + r.m[0][1] * v.y + r.m[0][2] * v.z, r.m[1][0] * v.x + r.m[1][1] * v.y + r.m[1][2] * v.z,
             r.m[2][0] * v.x + r.m[2][1] * v.y + r.m[2][2] * v.z };
}

Mat3d mat3dMul(const Mat3d& a, const Mat3d& b)
{
    Mat3d out {};
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
            out.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    }
    return out;
}

Mat3d so3Exp(const Vec3d& omega)
{
    const double angle = vec3dLength(omega);
    if (angle < 1e-12)
    {
        Mat3d id {};
        id.m[0][0] = 1.0;
        id.m[1][1] = 1.0;
        id.m[2][2] = 1.0;
        return id;
    }

    const Vec3d k = { omega.x / angle, omega.y / angle, omega.z / angle };
    const double s = std::sin(angle);
    const double c = std::cos(angle);
    const double oneMinusC = 1.0 - c;

    const double kk[3][3] = {
        { -k.z * k.z - k.y * k.y, k.x * k.y, k.x * k.z },
        { k.y * k.x, -k.z * k.z - k.x * k.x, k.y * k.z },
        { k.z * k.x, k.z * k.y, -k.y * k.y - k.x * k.x },
    };
    const double sk[3][3] = {
        { 0.0, -k.z, k.y },
        { k.z, 0.0, -k.x },
        { -k.y, k.x, 0.0 },
    };

    Mat3d r {};
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = ((i == j) ? 1.0 : 0.0) + s * sk[i][j] + oneMinusC * kk[i][j];
    }
    return r;
}

Mat3d orthonormalizeRows(const Mat3d& r)
{
    Vec3d row0 = vec3dNormalize({ r.m[0][0], r.m[0][1], r.m[0][2] });
    Vec3d row1 = { r.m[1][0], r.m[1][1], r.m[1][2] };
    const double d01 = vec3dDot(row0, row1);
    row1 = vec3dNormalize({ row1.x - d01 * row0.x, row1.y - d01 * row0.y, row1.z - d01 * row0.z });
    const Vec3d row2 = vec3dCross(row0, row1);

    Mat3d out {};
    out.m[0][0] = row0.x;
    out.m[0][1] = row0.y;
    out.m[0][2] = row0.z;
    out.m[1][0] = row1.x;
    out.m[1][1] = row1.y;
    out.m[1][2] = row1.z;
    out.m[2][0] = row2.x;
    out.m[2][1] = row2.y;
    out.m[2][2] = row2.z;
    return out;
}

bool solve3x3(const double a[3][3], const double b[3], double x[3])
{
    double aug[3][4] {};
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
            aug[i][j] = a[i][j];
        aug[i][3] = b[i];
    }

    for (int col = 0; col < 3; ++col)
    {
        int pivot = col;
        double maxAbs = std::fabs(aug[col][col]);
        for (int row = col + 1; row < 3; ++row)
        {
            const double cand = std::fabs(aug[row][col]);
            if (cand > maxAbs)
            {
                maxAbs = cand;
                pivot = row;
            }
        }
        if (maxAbs < 1e-12)
            return false;

        if (pivot != col)
        {
            for (int j = col; j < 4; ++j)
                std::swap(aug[col][j], aug[pivot][j]);
        }

        const double invPivot = 1.0 / aug[col][col];
        for (int j = col; j < 4; ++j)
            aug[col][j] *= invPivot;

        for (int row = 0; row < 3; ++row)
        {
            if (row == col)
                continue;
            const double factor = aug[row][col];
            for (int j = col; j < 4; ++j)
                aug[row][j] -= factor * aug[col][j];
        }
    }

    x[0] = aug[0][3];
    x[1] = aug[1][3];
    x[2] = aug[2][3];
    return std::isfinite(x[0]) && std::isfinite(x[1]) && std::isfinite(x[2]);
}

double rayAngularErrorRad(const Vec3d& a, const Vec3d& b)
{
    return std::atan2(vec3dLength(vec3dCross(a, b)), vec3dDot(a, b));
}

double rotationAngleDeg(const Mat3d& r)
{
    const Vec3d skew = { r.m[2][1] - r.m[1][2], r.m[0][2] - r.m[2][0], r.m[1][0] - r.m[0][1] };
    const double trace = r.m[0][0] + r.m[1][1] + r.m[2][2];
    const double angleRad = std::atan2(vec3dLength(skew), trace - 1.0);
    return math::radToDeg(static_cast<float>(angleRad));
}

void refineSo3Step(const RaySample* rays, size_t rayCount, Mat3d& rot, double cauchySigmaRad, double maxAcceptRad)
{
    double h[3][3] {};
    double g[3] {};
    const double invSigma2 = (cauchySigmaRad > 0.0) ? (1.0 / (cauchySigmaRad * cauchySigmaRad)) : 0.0;

    for (size_t i = 0; i < rayCount; ++i)
    {
        const Vec3d pred = mat3dMulVec(rot, rays[i].cur);
        const double errRad = rayAngularErrorRad(pred, rays[i].prev);
        if (maxAcceptRad > 0.0 && errRad > maxAcceptRad)
            continue;

        const double w = (invSigma2 > 0.0) ? (1.0 / (1.0 + errRad * errRad * invSigma2)) : 1.0;

        // Left-multiplicative SO(3) tangent update: pred' = pred + delta x pred.
        // J_i^T J_i = I - pred * pred^T, J_i^T (prev - pred) = pred x prev.
        h[0][0] += w * (1.0 - pred.x * pred.x);
        h[0][1] += w * (-pred.x * pred.y);
        h[0][2] += w * (-pred.x * pred.z);
        h[1][1] += w * (1.0 - pred.y * pred.y);
        h[1][2] += w * (-pred.y * pred.z);
        h[2][2] += w * (1.0 - pred.z * pred.z);

        const Vec3d crossErr = vec3dCross(pred, rays[i].prev);
        g[0] += w * crossErr.x;
        g[1] += w * crossErr.y;
        g[2] += w * crossErr.z;
    }

    h[1][0] = h[0][1];
    h[2][0] = h[0][2];
    h[2][1] = h[1][2];
    h[0][0] += 1e-6;
    h[1][1] += 1e-6;
    h[2][2] += 1e-6;

    double delta[3] {};
    if (!solve3x3(h, g, delta))
        return;

    const double stepNorm = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
    if (stepNorm > 0.5)
    {
        const double clampScale = 0.5 / stepNorm;
        delta[0] *= clampScale;
        delta[1] *= clampScale;
        delta[2] *= clampScale;
    }

    rot = orthonormalizeRows(mat3dMul(so3Exp({ delta[0], delta[1], delta[2] }), rot));
}

float computeMedian(float* values, size_t count)
{
    std::sort(values, values + count);
    if ((count & 1u) != 0u)
        return values[count / 2u];
    return 0.5f * (values[count / 2u - 1u] + values[count / 2u]);
}

double computeMedianDouble(double* values, size_t count)
{
    std::sort(values, values + count);
    if ((count & 1u) != 0u)
        return values[count / 2u];
    return 0.5 * (values[count / 2u - 1u] + values[count / 2u]);
}

struct Candidate
{
    float u = 0.0f;
    float v = 0.0f;
    float mvPxX = 0.0f;
    float mvPxY = 0.0f;
    float depth = 0.0f;
};

bool isFarPlaneDepth(float depth, bool depthInverted)
{
    return depthInverted ? (depth <= kFarPlaneEps) : (depth >= 1.0f - kFarPlaneEps);
}

bool isUnwrittenSkybox(const Candidate& c, bool depthInverted)
{
    return isFarPlaneDepth(c.depth, depthInverted) && std::fabs(c.mvPxX) <= kSkyboxZeroMvPx &&
           std::fabs(c.mvPxY) <= kSkyboxZeroMvPx;
}

double depthToInvZProxy(float depth, bool depthInverted)
{
    const double raw = depthInverted ? static_cast<double>(depth) : (1.0 - static_cast<double>(depth));
    return (raw > 0.0) ? raw : 0.0;
}

bool buildRaySample(const Candidate& c, float fx, float fy, float invW, float invH, bool depthInverted, bool hasDepth,
                    RaySample& outSample, float* outDYaw = nullptr, float* outDPitch = nullptr)
{
    const float ndcX = c.u * 2.0f - 1.0f;
    const float ndcY = 1.0f - c.v * 2.0f;
    const float prevNdcX = ndcX + c.mvPxX * invW;
    const float prevNdcY = ndcY - c.mvPxY * invH;

    if (std::fabs(prevNdcX) > 2.5f || std::fabs(prevNdcY) > 2.5f)
        return false;

    const double curX = static_cast<double>(ndcX) / static_cast<double>(fx);
    const double curY = static_cast<double>(ndcY) / static_cast<double>(fy);
    const double prevX = static_cast<double>(prevNdcX) / static_cast<double>(fx);
    const double prevY = static_cast<double>(prevNdcY) / static_cast<double>(fy);

    const float dYaw = math::radToDeg(static_cast<float>(std::atan2(prevX, 1.0) - std::atan2(curX, 1.0)));
    const float dPitch = math::radToDeg(static_cast<float>(std::atan2(prevY, 1.0) - std::atan2(curY, 1.0)));
    if (!std::isfinite(dYaw) || !std::isfinite(dPitch))
        return false;

    outSample.cur = vec3dNormalize({ curX, curY, 1.0 });
    outSample.prev = vec3dNormalize({ prevX, prevY, 1.0 });
    outSample.curX = curX;
    outSample.curY = curY;
    outSample.prevX = prevX;
    outSample.prevY = prevY;
    outSample.invZ = hasDepth ? depthToInvZProxy(c.depth, depthInverted) : 1.0;
    if (outDYaw)
        *outDYaw = dYaw;
    if (outDPitch)
        *outDPitch = dPitch;
    return true;
}

struct TranslationFit
{
    double t[3] {};
    double rmsErrRad = 0.0;
    bool valid = false;
};

TranslationFit fitPureTranslation(const RaySample* samples, const double* scales, size_t count)
{
    TranslationFit fit {};
    if (count < 3u)
        return fit;

    double h[3][3] {};
    double g[3] {};
    for (size_t i = 0; i < count; ++i)
    {
        const RaySample& s = samples[i];
        const double sc = scales ? scales[i] : 1.0;
        const double w = 1.0 / (1.0 + s.curX * s.curX + s.curY * s.curY);

        // Linearized projection constraints for prev_dir = (curX - sc*tx, curY - sc*ty, 1 - sc*tz):
        //   sc * tx - sc * prevX * tz = curX - prevX
        //   sc * ty - sc * prevY * tz = curY - prevY
        const double r1[3] = { sc, 0.0, -sc * s.prevX };
        const double b1 = s.curX - s.prevX;
        const double r2[3] = { 0.0, sc, -sc * s.prevY };
        const double b2 = s.curY - s.prevY;

        for (int r = 0; r < 3; ++r)
        {
            g[r] += w * (r1[r] * b1 + r2[r] * b2);
            for (int c = r; c < 3; ++c)
                h[r][c] += w * (r1[r] * r1[c] + r2[r] * r2[c]);
        }
    }

    h[1][0] = h[0][1];
    h[2][0] = h[0][2];
    h[2][1] = h[1][2];
    h[0][0] += 1e-9;
    h[1][1] += 1e-9;
    h[2][2] += 1e-9;

    if (!solve3x3(h, g, fit.t))
        return fit;

    double sumSq = 0.0;
    for (size_t i = 0; i < count; ++i)
    {
        const RaySample& s = samples[i];
        const double sc = scales ? scales[i] : 1.0;
        const double dz = 1.0 - sc * fit.t[2];
        if (!std::isfinite(dz) || dz <= 0.1)
            return fit;
        const Vec3d pred = vec3dNormalize({ s.curX - sc * fit.t[0], s.curY - sc * fit.t[1], dz });
        const double err = rayAngularErrorRad(pred, s.prev);
        if (!std::isfinite(err))
            return fit;
        sumSq += err * err;
    }

    fit.rmsErrRad = std::sqrt(sumSq / static_cast<double>(count));
    fit.valid = std::isfinite(fit.rmsErrRad);
    return fit;
}

} // namespace

MvRotationEstimate estimateRotationFromMvGrid(const MvProbeSample samples[64], uint32_t mvWidth, uint32_t mvHeight,
                                              float fovYRad, float aspect, bool depthInverted, bool hasDepth)
{
    MvRotationEstimate result {};
    if (!samples || mvWidth == 0u || mvHeight == 0u)
        return result;

    if (!std::isfinite(fovYRad) || fovYRad < 0.15f || fovYRad > 2.8f)
        return result;

    const float safeAspect = (std::isfinite(aspect) && aspect > 0.1f && aspect < 10.0f) ? aspect : (16.0f / 9.0f);
    const float maxMvX = static_cast<float>(mvWidth) * 0.45f;
    const float maxMvY = static_cast<float>(mvHeight) * 0.45f;

    std::array<Candidate, kGridCount> candidates {};
    size_t count = 0;

    for (size_t idx = 0; idx < kGridCount; ++idx)
    {
        const MvProbeSample& s = samples[idx];
        if (s.valid <= 0.5f || !std::isfinite(s.mvPxX) || !std::isfinite(s.mvPxY) || !std::isfinite(s.depth))
            continue;
        if (std::fabs(s.mvPxX) > maxMvX || std::fabs(s.mvPxY) > maxMvY)
            continue;

        const size_t col = idx % kGridDim;
        const size_t row = idx / kGridDim;
        Candidate c {};
        c.u = 0.20f + (static_cast<float>(col) + 0.5f) * (0.60f / static_cast<float>(kGridDim));
        c.v = 0.20f + (static_cast<float>(row) + 0.5f) * (0.60f / static_cast<float>(kGridDim));
        c.mvPxX = s.mvPxX;
        c.mvPxY = s.mvPxY;
        c.depth = s.depth;
        candidates[count++] = c;
    }

    if (count < kMinSamples)
        return result;

    size_t keepCount = count;
    if (hasDepth)
    {
        // Exclude unwritten far-plane skybox pixels whose MVs were cleared to (0, 0).
        // Skyboxes that write real rotation MVs are retained (highest parallax immunity).
        size_t filteredCount = 0;
        for (size_t i = 0; i < count; ++i)
        {
            if (!isUnwrittenSkybox(candidates[i], depthInverted))
                candidates[filteredCount++] = candidates[i];
        }
        count = filteredCount;
        if (count < kMinSamples)
            return result;

        std::sort(candidates.begin(), candidates.begin() + static_cast<ptrdiff_t>(count),
                  [depthInverted](const Candidate& a, const Candidate& b)
                  { return depthInverted ? (a.depth < b.depth) : (a.depth > b.depth); });
        keepCount = std::max(kMinSamples, count / 2u);
        keepCount = std::min(keepCount, count);
    }

    const float fy = 1.0f / std::tan(fovYRad * 0.5f);
    const float fx = fy / safeAspect;
    const float invW = 2.0f / static_cast<float>(mvWidth);
    const float invH = 2.0f / static_cast<float>(mvHeight);

    std::array<RaySample, kGridCount> rays {};
    std::array<float, kGridCount> yawSamples {};
    std::array<float, kGridCount> pitchSamples {};
    size_t rayCount = 0;

    for (size_t i = 0; i < keepCount; ++i)
    {
        RaySample rs {};
        float dYaw = 0.0f;
        float dPitch = 0.0f;
        if (!buildRaySample(candidates[i], fx, fy, invW, invH, depthInverted, hasDepth, rs, &dYaw, &dPitch))
            continue;

        rays[rayCount] = rs;
        yawSamples[rayCount] = dYaw;
        pitchSamples[rayCount] = dPitch;
        ++rayCount;
    }

    if (rayCount < kMinSamples)
        return result;

    // Seed SO(3) rotation from componentwise median 1D angles, then refine jointly in 3D via IRLS Gauss-Newton.
    const float medYaw = computeMedian(yawSamples.data(), rayCount);
    const float medPitch = computeMedian(pitchSamples.data(), rayCount);

    Vec3 initR {}, initU {}, initF {};
    math::rotateCameraBasis({ 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, math::degToRad(-medYaw),
                            math::degToRad(-medPitch), initR, initU, initF);
    Mat3d rot {};
    rot.m[0][0] = initR.x;
    rot.m[0][1] = initR.y;
    rot.m[0][2] = initR.z;
    rot.m[1][0] = initU.x;
    rot.m[1][1] = initU.y;
    rot.m[1][2] = initU.z;
    rot.m[2][0] = initF.x;
    rot.m[2][1] = initF.y;
    rot.m[2][2] = initF.z;

    refineSo3Step(rays.data(), rayCount, rot, math::degToRad(1.2f), 0.0);
    refineSo3Step(rays.data(), rayCount, rot, math::degToRad(0.35f), 0.0);
    refineSo3Step(rays.data(), rayCount, rot, math::degToRad(0.20f), 0.0);

    // Score 3D angular reprojection residuals with a tight tolerance so translational parallax is rejected.
    const double rotDeg = rotationAngleDeg(rot);
    const double tolRad = math::degToRad(std::max(0.15f, 0.05f * static_cast<float>(rotDeg)));
    size_t inliers = 0;
    for (size_t i = 0; i < rayCount; ++i)
    {
        const Vec3d pred = mat3dMulVec(rot, rays[i].cur);
        if (rayAngularErrorRad(pred, rays[i].prev) <= tolRad)
            ++inliers;
    }

    if (inliers * 100u < rayCount * 55u)
        return result;

    // One unweighted polish pass strictly over inliers to eliminate residual outlier bias.
    if (inliers >= 3u)
        refineSo3Step(rays.data(), rayCount, rot, 0.0, tolRad);

    const double finalRotDeg = rotationAngleDeg(rot);
    const double finalTolRad = math::degToRad(std::max(0.15f, 0.05f * static_cast<float>(finalRotDeg)));
    size_t finalInliers = 0;
    for (size_t i = 0; i < rayCount; ++i)
    {
        const Vec3d pred = mat3dMulVec(rot, rays[i].cur);
        if (rayAngularErrorRad(pred, rays[i].prev) <= finalTolRad)
            ++finalInliers;
    }

    if (finalInliers * 100u < rayCount * 55u)
        return result;

    // Reject pure camera translation (e.g. indoor close-wall lateral strafing) when a 3-DOF
    // translation model explains the rotation inliers significantly better than SO(3) rotation,
    // or when nearer background depth strata scale linearly with 1/depth (parallax).
    if (finalRotDeg > kMinTranslationCheckRotDeg)
    {
        std::array<RaySample, kGridCount> inlierSamples {};
        std::array<double, kGridCount> inlierInvZ {};
        size_t inlierCount = 0;
        double sumSqRot = 0.0;

        for (size_t i = 0; i < rayCount; ++i)
        {
            const Vec3d pred = mat3dMulVec(rot, rays[i].cur);
            const double err = rayAngularErrorRad(pred, rays[i].prev);
            if (err <= finalTolRad)
            {
                inlierSamples[inlierCount] = rays[i];
                inlierInvZ[inlierCount] = rays[i].invZ;
                sumSqRot += err * err;
                ++inlierCount;
            }
        }

        if (inlierCount >= 3u)
        {
            const double rmsRotRad = std::sqrt(sumSqRot / static_cast<double>(inlierCount));
            const TranslationFit transConst = fitPureTranslation(inlierSamples.data(), nullptr, inlierCount);

            TranslationFit transDepth {};
            double medInvZFar = 0.0;
            if (hasDepth)
            {
                medInvZFar = computeMedianDouble(inlierInvZ.data(), inlierCount);
                if (medInvZFar > 1e-6)
                {
                    std::array<double, kGridCount> invZScales {};
                    for (size_t i = 0; i < inlierCount; ++i)
                        invZScales[i] = inlierSamples[i].invZ / medInvZFar;
                    transDepth = fitPureTranslation(inlierSamples.data(), invZScales.data(), inlierCount);
                }
            }

            double bestTransRmsRad = 1e9;
            if (transConst.valid)
                bestTransRmsRad = std::min(bestTransRmsRad, transConst.rmsErrRad);
            if (transDepth.valid)
                bestTransRmsRad = std::min(bestTransRmsRad, transDepth.rmsErrRad);

            const double minRmsRad = math::degToRad(static_cast<float>(kMinTranslationRmsDeg));
            if (rmsRotRad > minRmsRad && bestTransRmsRad < kTranslationWinsRmsRatio * rmsRotRad)
                return result;

            // Cross-stratum depth-parallax check over the next nearer depth band [50%..75%]
            // (skipping the nearest 25% where held weapons or 3P characters sit).
            if (hasDepth && transDepth.valid && medInvZFar > 1e-6 && count > keepCount)
            {
                const size_t midEnd = std::min(count, keepCount + std::max<size_t>(6u, keepCount / 2u));
                std::array<RaySample, kGridCount> midSamples {};
                std::array<double, kGridCount> midInvZ {};
                size_t midCount = 0;

                for (size_t i = keepCount; i < midEnd; ++i)
                {
                    RaySample rs {};
                    if (buildRaySample(candidates[i], fx, fy, invW, invH, depthInverted, hasDepth, rs))
                    {
                        midSamples[midCount] = rs;
                        midInvZ[midCount] = rs.invZ;
                        ++midCount;
                    }
                }

                if (midCount >= 6u)
                {
                    const double medInvZMid = computeMedianDouble(midInvZ.data(), midCount);
                    if (medInvZMid >= kMinStratumInvZRatio * medInvZFar)
                    {
                        std::array<double, kGridCount> midErrR {};
                        std::array<double, kGridCount> midErrT {};
                        size_t midValidT = 0;
                        size_t midInliersR = 0;
                        size_t midInliersT = 0;

                        for (size_t i = 0; i < midCount; ++i)
                        {
                            const double eR =
                                rayAngularErrorRad(mat3dMulVec(rot, midSamples[i].cur), midSamples[i].prev);
                            midErrR[i] = eR;
                            if (eR <= finalTolRad)
                                ++midInliersR;

                            const double sc = midSamples[i].invZ / medInvZFar;
                            const double dz = 1.0 - sc * transDepth.t[2];
                            if (dz > 0.1)
                            {
                                const Vec3d predT = vec3dNormalize({ midSamples[i].curX - sc * transDepth.t[0],
                                                                     midSamples[i].curY - sc * transDepth.t[1], dz });
                                const double eT = rayAngularErrorRad(predT, midSamples[i].prev);
                                if (std::isfinite(eT))
                                {
                                    midErrT[midValidT++] = eT;
                                    if (eT <= finalTolRad)
                                        ++midInliersT;
                                }
                            }
                        }

                        if (midValidT * 100u >= midCount * 55u && midInliersT * 100u >= midCount * 55u &&
                            midInliersT > midInliersR)
                        {
                            const double medErrR = computeMedianDouble(midErrR.data(), midCount);
                            const double medErrT = computeMedianDouble(midErrT.data(), midValidT);
                            if (medErrR > finalTolRad && medErrT < 0.5 * medErrR)
                                return result;
                        }
                    }
                }
            }
        }
    }

    const Vec3 prevR { static_cast<float>(rot.m[0][0]), static_cast<float>(rot.m[0][1]),
                       static_cast<float>(rot.m[0][2]) };
    const Vec3 prevU { static_cast<float>(rot.m[1][0]), static_cast<float>(rot.m[1][1]),
                       static_cast<float>(rot.m[1][2]) };
    const Vec3 prevF { static_cast<float>(rot.m[2][0]), static_cast<float>(rot.m[2][1]),
                       static_cast<float>(rot.m[2][2]) };
    const Vec3 worldUp { 0.0f, 1.0f, 0.0f };
    float yawRad = 0.0f;
    float pitchRad = 0.0f;
    math::extractCameraDeltaAngles(prevR, prevU, prevF, { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },
                                   { 0.0f, 0.0f, 1.0f }, yawRad, pitchRad, &worldUp);

    const float yawDeg = math::radToDeg(yawRad);
    const float pitchDeg = math::radToDeg(pitchRad);
    if (!std::isfinite(yawDeg) || !std::isfinite(pitchDeg))
        return result;

    result.yawDeg = yawDeg;
    result.pitchDeg = pitchDeg;
    result.usedSamples = static_cast<uint32_t>(finalInliers);
    result.valid = true;
    return result;
}

} // namespace reflex2
