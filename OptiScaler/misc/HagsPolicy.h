#pragma once

// Pure policy for Windows Hardware-Accelerated GPU Scheduling (HAGS) state and DLSS-G / MFG warning banner.
// Kept free of Windows headers so it stays self-contained and unit-testable.

namespace HagsPolicy
{
enum class HagsState
{
    Unknown = 0,
    Enabled = 1,
    Disabled = 2,
    Unsupported = 3
};

constexpr HagsState FromCaps(bool queried, bool supported, bool enabled)
{
    if (!queried)
        return HagsState::Unknown;
    if (!supported)
        return HagsState::Unsupported;
    return enabled ? HagsState::Enabled : HagsState::Disabled;
}

constexpr HagsState FromRegistryValue(bool exists, unsigned long hwSchMode)
{
    if (!exists)
        return HagsState::Unknown;
    if (hwSchMode == 2)
        return HagsState::Enabled;
    if (hwSchMode == 1)
        return HagsState::Disabled;
    return HagsState::Unknown;
}

constexpr bool ShouldWarn(bool isRunningOnLinux, HagsState state)
{
    return !isRunningOnLinux && state == HagsState::Disabled;
}

constexpr const char* StateName(HagsState state)
{
    switch (state)
    {
    case HagsState::Enabled:
        return "enabled";
    case HagsState::Disabled:
        return "disabled";
    case HagsState::Unsupported:
        return "unsupported";
    default:
        return "unknown";
    }
}

inline constexpr const char* DisabledWarningMessage =
    "AVISO: Hardware-Accelerated GPU Scheduling (HAGS) está DESACTIVADO en Windows.\n"
    "DLSS Frame Generation / MFG requiere HAGS activado para funcionar correctamente.\n"
    "Actívalo en Configuración de Windows > Sistema > Pantalla > Gráficos > Configuración predeterminada.";
} // namespace HagsPolicy
