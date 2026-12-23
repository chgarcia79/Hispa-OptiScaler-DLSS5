#pragma once

// Hybrid Stuttometer ETW live diagnostics OSD section (zero-UAC, zero-crash, v1.0.4-dev20).

#include <Config.h>
#include <dlssnr/DlssNr_StuttometerBridge.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace DlssNr
{

template <class ConfigLike, typename HelpFn>
inline void RenderStuttometerSection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    auto& bridge = StuttometerBridge::Instance();
    bridge.MaybeAutoStart(config);

    ImGui::Spacing();
    if (ImGui::TreeNode("Diagnostico de Stuttering (Stuttometer Hibrido)"))
    {
        ImGui::PushID("DlssNrStuttometer");

        const bool exePresent = bridge.IsExecutablePresent();
        if (exePresent && bridge.IsActive())
            bridge.PollLiveReports();

        bool snapActive = false;
        bool snapWarn = false;
        std::string snapStatus;
        std::array<StuttometerHitch, 5> hitches {};
        size_t hitchCount = 0;
        bridge.GetSnapshot(snapActive, snapWarn, snapStatus, hitches, hitchCount);

        if (!exePresent)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f),
                               "Stuttometer no detectado en el sistema (instalalo desde HispaGameControl)");
        }

        ImGui::BeginDisabled(!exePresent);

        bool liveToggle = snapActive;
        if (ImGui::Checkbox("Diagnostico Stuttometer en Vivo (ON/OFF sin UAC)", &liveToggle))
        {
            if (liveToggle)
                bridge.StartAsync(config);
            else
                bridge.StopAsync();
        }
        helpMarker("Lanza la tarea elevada HispaGameControl_Stuttometer_Runner en segundo plano sin ventana UAC.");

        if (!snapStatus.empty())
        {
            const ImVec4 col = snapWarn
                ? ImVec4(1.0f, 0.78f, 0.25f, 1.0f)
                : (snapActive ? ImVec4(0.45f, 0.90f, 0.55f, 1.0f) : ImVec4(0.70f, 0.74f, 0.78f, 1.0f));
            ImGui::TextColored(col, "Estado: %s", snapStatus.c_str());
        }

        bool autoStart = config->StuttometerAutoStart.value_or_default();
        if (ImGui::Checkbox("Auto-arrancar al abrir este juego", &autoStart))
            config->StuttometerAutoStart = autoStart;
        helpMarker("Inicia automaticamente la sesion ETW de Stuttometer al lanzar este juego (desactivado por defecto).");

        static const char* kPresetNames[] = { "Balanced", "Competitive", "Conservative", "Forensic" };
        int preset = std::clamp(config->StuttometerPreset.value_or_default(), 0, 3);
        if (ImGui::Combo("Preset", &preset, kPresetNames, IM_ARRAYSIZE(kPresetNames)))
            config->StuttometerPreset = std::clamp(preset, 0, 3);
        helpMarker("Perfil de sensibilidad y atribucion ETW de Stuttometer.");

        float spikeMult = std::clamp(config->StuttometerSpikeMultiplier.value_or_default(), 1.2f, 6.0f);
        bool edMult = ImGui::SliderFloat("Spike Multiplier (1.2x..6.0x)", &spikeMult, 1.2f, 6.0f, "%.2fx");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##stut_mult"))
        {
            spikeMult = 2.0f;
            edMult = true;
        }
        if (edMult)
            config->StuttometerSpikeMultiplier = std::clamp(spikeMult, 1.2f, 6.0f);
        helpMarker("Multiplicador sobre el frametime medio para considerar un fotograma como tiron (defecto: 2.0x).");

        float minDelta = std::clamp(config->StuttometerMinSpikeDeltaMs.value_or_default(), 1.0f, 30.0f);
        bool edDelta = ImGui::SliderFloat("Min Spike Delta (1..30 ms)", &minDelta, 1.0f, 30.0f, "%.1f ms");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##stut_delta"))
        {
            minDelta = 4.0f;
            edDelta = true;
        }
        if (edDelta)
            config->StuttometerMinSpikeDeltaMs = std::clamp(minDelta, 1.0f, 30.0f);
        helpMarker("Delta minimo en milisegundos para registrar un stutter (defecto: 4.0 ms).");

        bool transSal = config->StuttometerTransitionSalience.value_or_default();
        if (ImGui::Checkbox("Ignorar Pantallas de Carga / Menus (--transition-salience)", &transSal))
            config->StuttometerTransitionSalience = transSal;
        helpMarker("Filtra pausas de menu ESC y pantallas de carga para evitar falsos positivos.");

        bool audioTrg = config->StuttometerAudioTrigger.value_or_default();
        if (ImGui::Checkbox("Detectar Glitches de Audio", &audioTrg))
            config->StuttometerAudioTrigger = audioTrg;
        helpMarker("Correlaciona cortes de audio/DPC junto a los picos de frametime.");

        ImGui::EndDisabled();

        ImGui::Separator();
        if (hitchCount > 0)
        {
            const auto& latest = hitches[0];
            char confOverlay[128] {};
            std::snprintf(confOverlay, sizeof(confOverlay), "Culpable: %s (%s) - %.0f%%",
                          latest.cause, latest.driver, latest.confidence * 100.0f);
            ImGui::ProgressBar(std::clamp(latest.confidence, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f), confOverlay);

            ImGui::TextDisabled("Ultimos %zu tirones capturados:", hitchCount);
            for (size_t i = 0; i < hitchCount; ++i)
            {
                const auto& h = hitches[i];
                ImGui::Text("  #%zu  %.1f ms | %s | %s (%.0f%%)",
                            i + 1, h.stallMs, h.cause, h.driver, h.confidence * 100.0f);
            }
        }
        else
        {
            ImGui::ProgressBar(0.0f, ImVec2(-1.0f, 0.0f), "Confianza culpable: 0% (sin tirones capturados)");
        }

        ImGui::PopID();
        ImGui::TreePop();
    }
}

} // namespace DlssNr
