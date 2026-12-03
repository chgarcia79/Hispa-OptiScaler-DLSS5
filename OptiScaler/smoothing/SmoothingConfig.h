#pragma once

#include <algorithm>
#include <cstddef>

namespace OptiSmoothing
{
struct Config
{
    bool deJitterEnabled = false;
    size_t deJitterWindow = 9;
};

inline Config Clamp(bool enabled, int window)
{
    Config c;
    c.deJitterEnabled = enabled;
    c.deJitterWindow = static_cast<size_t>(std::clamp(window, 5, 15));
    return c;
}
} // namespace OptiSmoothing
