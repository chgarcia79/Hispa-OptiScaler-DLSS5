#pragma once

// ExposureScan DX12 Anti-Hang guard controls and live telemetry (v1.0.4-dev20).

#include <Config.h>
#include <dlssnr/DlssNr_ExposureScan.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <cstdio>

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace DlssNr
{

inline const char* ExposureVerdictLabel(ExposureScan::Verdict v) noexcept
{
    switch (v)
    {
    case ExposureScan::Verdict::Off:      return "Off";
    case ExposureScan::Verdict::Waiting:  return "Waiting";
    case ExposureScan::Verdict::Watching: return "Watching";
    case ExposureScan::Verdict::Found:    return "Found";
    case ExposureScan::Verdict::Barren:   return "Barren";
    case ExposureScan::Verdict::Churned:  return "Churned";
    default:                              return "Unknown";
    }
}

template <class ConfigLike, typename HelpFn>
inline void RenderExposureGuardSection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    ImGui::Spacing();
    if (ImGui::TreeNode("Proteccion ExposureScan DX12 (Anti-Hang UE5)"))
    {
        ImGui::PushID("DlssNrExposureGuard");

        bool autoExp = config->DlssNrAutoExposureSearch.value_or_default();
        if (ImGui::Checkbox("Auto-Exposure D3D12 Buffer Search", &autoExp))
            config->DlssNrAutoExposureSearch = autoExp;
        helpMarker("Escanea buffers/texturas 1x1 D3D12 de Eye Adaptation. Desactivado por defecto en UE5 para evitar hangs.");

        bool committedOnly = config->DlssNrExposureCommittedOnly.value_or_default();
        if (ImGui::Checkbox("Committed Resources Only", &committedOnly))
            config->DlssNrExposureCommittedOnly = committedOnly;
        helpMarker("Ignora Placed Resources efimeros de RDG/UE5 y evalua solo ID3D12Resource committed.");

        bool churnGuard = config->DlssNrExposureChurnGuard.value_or_default();
        if (ImGui::Checkbox("Churn Guard Anti-Hang", &churnGuard))
            config->DlssNrExposureChurnGuard = churnGuard;
        helpMarker("Aborta automaticamente el escaneo si se detecta destruccion masiva de recursos transitorios.");

        int churnLimit = std::clamp(config->DlssNrExposureChurnLimit.value_or_default(), 32, 512);
        bool edLimit = ImGui::SliderInt("Churn Limit (32..512)", &churnLimit, 32, 512);
        ImGui::SameLine();
        if (ImGui::SmallButton("R##exp_churn_limit"))
        {
            churnLimit = 128;
            edLimit = true;
        }
        if (edLimit)
            config->DlssNrExposureChurnLimit = std::clamp(churnLimit, 32, 512);
        helpMarker("Umbral de liberaciones recientes antes de disparar el modo Churned (defecto: 128).");

        if (ImGui::SmallButton("Re-arm Churn Guard"))
            ExposureScan::ResetChurnAbort();

        const uint32_t recentFreed = ExposureScan::RecentFreedCount();
        const uint32_t skippedPlaced = ExposureScan::SkippedPlacedCount();
        const unsigned int examined = ExposureScan::Examined();
        const ExposureScan::Verdict verdict = ExposureScan::Where();
        const bool churnAborted = ExposureScan::IsChurnAborted() || verdict == ExposureScan::Verdict::Churned;

        const float pressure = std::clamp(static_cast<float>(recentFreed) / static_cast<float>(std::max(1, churnLimit)),
                                          0.0f, 1.0f);
        char barOverlay[96] {};
        std::snprintf(barOverlay, sizeof(barOverlay), "Churn Pressure: %u / %d", recentFreed, churnLimit);
        ImGui::ProgressBar(pressure, ImVec2(-1.0f, 0.0f), barOverlay);

        const ImVec4 statusCol = churnAborted
            ? ImVec4(1.0f, 0.50f, 0.25f, 1.0f)
            : (verdict == ExposureScan::Verdict::Found ? ImVec4(0.45f, 0.90f, 0.55f, 1.0f)
                                                       : ImVec4(0.75f, 0.80f, 0.85f, 1.0f));
        ImGui::TextColored(statusCol, "Examined: %u | Skipped Placed: %u | Verdict: %s",
                           examined, skippedPlaced, ExposureVerdictLabel(verdict));

        ImGui::PopID();
        ImGui::TreePop();
    }
}

} // namespace DlssNr
