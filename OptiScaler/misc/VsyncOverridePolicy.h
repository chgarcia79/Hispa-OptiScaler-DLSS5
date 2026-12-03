#pragma once

// Pure decisions behind OptiScaler's V-Sync override ([V-Sync] ForceVsync / SyncInterval).

namespace VsyncOverridePolicy
{
// External FG mode: the game's frame generation controls presentation and sync interval.
constexpr bool AppliesInMode(bool externalFrameGeneration) { return !externalFrameGeneration; }

inline constexpr const char* ExternalModeMessage =
    "El override de V-Sync de OptiScaler no se aplica en modo FG externo:\n"
    "la generación de fotogramas del juego controla la presentación.\n"
    "Usa el V-Sync del juego o del Panel de Control de NVIDIA.";
} // namespace VsyncOverridePolicy
