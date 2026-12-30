#pragma once

// OSD section for DLSS 5 Native Low-Latency Mode (-56 ms, native FG + Reflex passthrough).

#include "DlssNr_LowLatencyPreset.h"
#include <imgui/imgui.h>

#include <cstdio>

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace DlssNr
{

template <class ConfigLike, typename HelpFn>
inline void RenderLowLatencySection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    ImGui::Spacing();
    if (ImGui::TreeNode("Modo Baja Latencia Nativa DLSS 5 (-56 ms: FG + Reflex del Juego)"))
    {
        ImGui::PushID("DlssNrLowLatencySection");

        static int s_lastSaveState = 0; // 0 = none, 1 = saved ok, -1 = save error
        const auto health = LowLatencyPreset::InspectHealth(config);

        char barText[128] {};
        if (health.IsOptimal())
        {
            std::snprintf(barText, sizeof(barText),
                          "Salud de Latencia: OPTIMA (5/5) — Passthrough Nativo Activo (-56 ms)");
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.22f, 0.78f, 0.38f, 0.90f));
        }
        else
        {
            std::snprintf(barText, sizeof(barText),
                          "Salud de Latencia: %d/5 — Penalizacion estimada: ~+%d ms (%d avisos)",
                          5 - health.IssueCount(), health.EstimatedPenaltyMs(), health.IssueCount());
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.92f, 0.62f, 0.12f, 0.90f));
        }
        ImGui::ProgressBar(health.HealthFraction(), ImVec2(-1.0f, 0.0f), barText);
        ImGui::PopStyleColor();

        if (!health.IsOptimal())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.18f, 1.0f));
            ImGui::TextWrapped(
                "Aviso: Se detecto interceptacion innecesaria (%s%s%s%s%s). "
                "En GPUs RTX con DLSS 5 conviene dejar FG y Reflex nativos del juego sin hooks intermedios.",
                health.fgInputIntercepted ? "FGInput!=nofg " : "",
                health.fgOutputIntercepted ? "FGOutput!=nofg " : "",
                health.nativePassthroughOff ? "NativePassthrough=false " : "",
                health.streamlineSpoofingActive ? "StreamlineSpoofing=true " : "",
                health.reflexInterceptedOrForced ? "Reflex/LowLatency interceptado" : "");
            ImGui::PopStyleColor();
        }
        else
        {
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.48f, 1.0f),
                               "FGInput=nofg | FGOutput=nofg | NativePassthrough=true | LowLatencyInput=game | StreamlineSpoofing=false");
        }

        bool passthroughFlag = config->DlssNrNativeFgReflexPassthrough.value_or_default();
        if (ImGui::Checkbox("Activar Passthrough Nativo FG + Reflex ([DlssNr] NativeFgReflexPassthrough)", &passthroughFlag))
        {
            config->DlssNrNativeFgReflexPassthrough = passthroughFlag;
            if (passthroughFlag)
                config->FGNativePassthrough = true;
        }
        helpMarker("Evita que OptiScaler intercepte sl.dlss_g o suplante caps de Streamline cuando solo usas DLSS 5 NR.");

        if (ImGui::Button("Aplicar Baja Latencia Nativa (FG + Reflex del Juego)"))
        {
            const bool saved = LowLatencyPreset::ApplyNativeLowLatency(config, true);
            s_lastSaveState = saved ? 1 : -1;
        }
        helpMarker("Aplica en caliente y guarda en OptiScaler.ini:\n"
                   "FGInput = nofg, FGOutput = nofg, NativePassthrough = true,\n"
                   "LowLatencyInput = game, ForceReflex = InGame, StreamlineSpoofing = false.");

        if (s_lastSaveState == 1)
        {
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.48f, 1.0f),
                               "Guardado en OptiScaler.ini. Reinicia el juego si Streamline ya se engancho al arrancar.");
        }
        else if (s_lastSaveState == -1)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.35f, 1.0f),
                               "Aplicado en memoria, pero fallo al escribir OptiScaler.ini.");
        }

        ImGui::PopID();
        ImGui::TreePop();
    }
}

} // namespace DlssNr
