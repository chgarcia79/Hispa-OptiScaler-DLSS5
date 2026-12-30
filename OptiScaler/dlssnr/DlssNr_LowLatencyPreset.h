#pragma once

// Native Low-Latency Passthrough preset (-56 ms) for DLSS 5 Neural Rendering (HispaOptiScaler v1.0.4-dev21-dlss5).

#include <Config.h>
#include <State.h>

#include <algorithm>

namespace DlssNr::LowLatencyPreset
{

struct LatencyHealthReport
{
    bool fgInputIntercepted = false;
    bool fgOutputIntercepted = false;
    bool nativePassthroughOff = false;
    bool streamlineSpoofingActive = false;
    bool reflexInterceptedOrForced = false;
    bool presetFlagEnabled = false;

    constexpr int IssueCount() const noexcept
    {
        return (fgInputIntercepted ? 1 : 0) + (fgOutputIntercepted ? 1 : 0) + (nativePassthroughOff ? 1 : 0) +
               (streamlineSpoofingActive ? 1 : 0) + (reflexInterceptedOrForced ? 1 : 0);
    }

    constexpr bool IsOptimal() const noexcept { return IssueCount() == 0; }

    constexpr float HealthFraction() const noexcept
    {
        const int okCount = 5 - IssueCount();
        return static_cast<float>(okCount) / 5.0f;
    }

    constexpr int EstimatedPenaltyMs() const noexcept
    {
        int ms = 0;
        if (fgInputIntercepted || fgOutputIntercepted)
            ms += 28;
        if (nativePassthroughOff)
            ms += 12;
        if (streamlineSpoofingActive)
            ms += 10;
        if (reflexInterceptedOrForced)
            ms += 6;
        return ms; // Up to +56 ms when full FG + SL spoofing + Reflex interception stack is active
    }
};

template <class ConfigLike>
inline LatencyHealthReport InspectHealth(const ConfigLike* cfg) noexcept
{
    LatencyHealthReport r {};
    if (!cfg)
        return r;

    r.fgInputIntercepted = cfg->FGInput.value_or_default() != FGInput::NoFG;
    r.fgOutputIntercepted = cfg->FGOutput.value_or_default() != FGOutput::NoFG;
    r.nativePassthroughOff = !cfg->FGNativePassthrough.value_or_default();
    r.streamlineSpoofingActive = cfg->StreamlineSpoofing.value_or_default();

    const bool forceReflexActive = cfg->FN_ForceReflex.value_or_default() != ForceReflex::InGame;
    const bool xellOrLfxForced = cfg->ForceXeLL.value_or_default() || cfg->FN_ForceLatencyFlex.value_or_default();
    const auto llIn = cfg->LowLatencyInput.value_or_default();
    const bool llNonGame = cfg->LowLatencyInput.has_value() && llIn != LowLatencyInput::None &&
                           llIn != LowLatencyInput::Reflex;

    r.reflexInterceptedOrForced = forceReflexActive || xellOrLfxForced || llNonGame;
    r.presetFlagEnabled = cfg->DlssNrNativeFgReflexPassthrough.value_or_default();
    return r;
}

template <class ConfigLike>
inline bool ApplyNativeLowLatency(ConfigLike* cfg, bool saveToIni = true) noexcept
{
    if (!cfg)
        return false;

    cfg->DlssNrNativeFgReflexPassthrough = true;
    cfg->FGEnabled = false;
    cfg->FGInput = FGInput::NoFG;
    cfg->FGOutput = FGOutput::NoFG;
    cfg->FGNativePassthrough = true;
    cfg->LowLatencyInput = LowLatencyInput::None; // Persisted as LowLatencyInput=game in OptiScaler.ini
    cfg->LowLatencyOutput = LowLatencyMode::None;
    cfg->FN_ForceReflex = ForceReflex::InGame;
    cfg->ForceXeLL = false;
    cfg->FN_ForceLatencyFlex = false;
    cfg->StreamlineSpoofing = false;

    if (saveToIni)
        return cfg->SaveIni();
    return true;
}

} // namespace DlssNr::LowLatencyPreset
