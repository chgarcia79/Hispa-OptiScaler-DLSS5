#pragma once
// Draw Ahead velocity & braking predictor (adapted from JeanueOW/reflex2warp, MIT).
// Fits a parabola through the newest ~12 ms of raw mouse reports to estimate speed and braking,
// keeping camera lead within the hand's stopping distance + what Latewarp can pull back.
// Header-only with zero Win32 dependencies so unit tests run on both Linux and Windows.

#include "reflex2/types.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace reflex2
{

struct DrawAheadAxis
{
    double speed = 0.0; // counts / sec
    double accel = 0.0; // counts / sec^2
    double brake = 0.0; // hardest confirmed deceleration recently (counts / sec^2)
};

struct DrawAheadHand
{
    DrawAheadAxis x {};
    DrawAheadAxis y {};
    double intervalSec = 0.0;
    uint64_t latestUs = 0;
};

namespace draw_ahead_detail
{
constexpr double kWindowSec = 0.012;
constexpr double kMemorySec = 1.2;
constexpr double kSlowStopSec = 0.050;
constexpr double kReactionSec = 0.005;
constexpr double kMinBrakeDecel = 100.0; // counts / sec^2 floor against FP/quantization noise
} // namespace draw_ahead_detail

// Fits a least-squares parabola to newest-first MouseSample reports.
inline void observeDrawAhead(DrawAheadHand& hand, const MouseSample* newestFirst, size_t count)
{
    if (!newestFirst || count == 0u)
        return;

    const MouseSample& newest = newestFirst[0];
    const double dtFromPrev = (hand.latestUs != 0u && newest.timestampUs > hand.latestUs)
                                  ? (static_cast<double>(newest.timestampUs - hand.latestUs) * 1e-6)
                                  : 0.0;
    const double keep =
        (hand.latestUs != 0u) ? std::exp(-(std::max) (0.0, dtFromPrev) / draw_ahead_detail::kMemorySec) : 0.0;

    double s[5] { 1.0, 0.0, 0.0, 0.0, 0.0 };
    double px[3] {};
    double py[3] {};
    double span = 0.0;
    double dx = 0.0;
    double dy = 0.0;
    int n = 1;

    for (size_t i = 1u; i < count && i < 1024u; ++i)
    {
        const MouseSample& r = newestFirst[i];
        if (r.timestampUs > newest.timestampUs)
            break;
        const double back = static_cast<double>(newest.timestampUs - r.timestampUs) * 1e-6;
        // Skip burst-stamped reports (< 0.3 ms apart) so only the true arrival timestamp is kept.
        if (back >= span && (back - span) < 0.0003)
            continue;
        if (back < span || (back - span) > 0.025 || back > 0.040 || (back > draw_ahead_detail::kWindowSec && n >= 4))
        {
            break;
        }
        span = back;
        dx = static_cast<double>(r.totalX - newest.totalX);
        dy = static_cast<double>(r.totalY - newest.totalY);
        double p = 1.0;
        const double tNorm = -back / draw_ahead_detail::kWindowSec;
        for (int k = 0; k < 5; ++k)
        {
            s[k] += p;
            if (k < 3)
            {
                px[k] += p * dx;
                py[k] += p * dy;
            }
            p *= tNorm;
        }
        ++n;
    }

    const double line = s[0] * s[2] - s[1] * s[1];
    const double cross = s[1] * s[2] - s[0] * s[3];
    const double c0 = s[2] * s[4] - s[3] * s[3];
    const double c1 = s[2] * s[3] - s[1] * s[4];
    const double c2 = s[1] * s[3] - s[2] * s[2];
    const double det = s[0] * c0 + s[1] * c1 + s[2] * c2;
    const bool curve = (n >= 4) && (span >= draw_ahead_detail::kWindowSec * 0.25) && (det > 1e-9);
    // Whole-count quantization variance (1/12) creates spurious curvature on slow steady turns.
    const double noise = curve ? (line / det / 12.0) : 0.0;

    const auto decelOf = [](double speed, double accel)
    {
        if (speed == 0.0)
            return 0.0;
        const double side = (speed < 0.0) ? -1.0 : 1.0;
        const double decel = -side * accel;
        const double floor =
            (std::max) (draw_ahead_detail::kMinBrakeDecel, 0.05 * std::fabs(speed) / draw_ahead_detail::kSlowStopSec);
        return (decel > floor) ? decel : 0.0;
    };

    const auto fit = [&](DrawAheadAxis& a, const double (&p)[3], double moved)
    {
        const double prevDecel = decelOf(a.speed, a.accel);
        a.brake *= keep;
        if (!curve)
        {
            a.speed = -moved / (std::max) (span, draw_ahead_detail::kWindowSec / 3.0);
            a.accel = 0.0;
            return;
        }
        double bend = (c2 * p[0] + cross * p[1] + line * p[2]) / det;
        bend *= (bend * bend) / (bend * bend + noise);
        a.speed = (s[0] * (p[1] - bend * s[3]) - s[1] * (p[0] - bend * s[2])) / (line * draw_ahead_detail::kWindowSec);
        a.accel = 2.0 * bend / (draw_ahead_detail::kWindowSec * draw_ahead_detail::kWindowSec);
        // Require two consecutive decelerating fits above the conservative noise floor to confirm hard braking
        // so fast flick acceleration, steady-cruise FP noise, or a single delayed report cannot poison brake memory.
        const double decel = decelOf(a.speed, a.accel);
        a.brake = (std::max) (a.brake, (std::min) (prevDecel, decel));
    };

    fit(hand.x, px, dx);
    fit(hand.y, py, dy);
    hand.intervalSec = (n > 1) ? (span / static_cast<double>(n - 1)) : 0.0;
    hand.latestUs = newest.timestampUs;
}

inline bool drawAheadRests(const DrawAheadHand& hand, double sinceSec)
{
    return (hand.latestUs == 0u) || (sinceSec > (std::max) (0.005, 2.0 * hand.intervalSec));
}

// Predicts how far one axis will travel over horizonSec (counts), bounded by braking stopping distance + undoCounts.
inline double predictDrawAheadAxis(const DrawAheadAxis& a, double sinceSec, double horizonSec, double undoCounts,
                                   double maxLeadCounts)
{
    const double side = (a.speed < 0.0) ? -1.0 : 1.0;
    const double slowing = (std::max) (0.0, -side * a.accel);
    const double v = std::fabs(a.speed) - slowing * (std::max) (0.0, sinceSec);
    if (!(v > 0.0 && horizonSec > 0.0 && maxLeadCounts > 0.0))
        return 0.0;

    // Never extrapolate a decelerating hand past zero velocity.
    const double t = (slowing * horizonSec > v) ? (v / slowing) : horizonSec;
    const double coast = (v - 0.5 * slowing * t) * t;

    const double brake = (std::max) (a.brake, v / draw_ahead_detail::kSlowStopSec);
    const double reaction = draw_ahead_detail::kReactionSec * (1.0 - (std::min) (1.0, slowing / brake));
    const double stop = v * (0.5 * v / brake + reaction);
    return side * (std::min) ({ coast, stop + (std::max) (0.0, undoCounts), maxLeadCounts });
}

} // namespace reflex2
