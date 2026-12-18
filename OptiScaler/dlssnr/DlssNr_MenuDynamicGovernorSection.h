#pragma once

// Live Dynamic FPS Scale Governor OSD section with hysteresis hold telemetry for DLSS 5 NR.

#include <State.h>
#include <menu/menu_common.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <cmath>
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
inline void RenderDynamicGovernorSection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    if (auto ch = ScopedCollapsingHeader("Gobernador Dinamico de Escala NR por FPS (Target FPS)"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::PushID("DlssNrDynamicGovernor");
        ImGui::Spacing();

        bool govEnabled = config->DlssNrGovernorEnabled.value_or_default();
        if (ImGui::Checkbox("Activar Gobernador Dinamico de Escala NR", &govEnabled))
            config->DlssNrGovernorEnabled = govEnabled;
        helpMarker("Ajusta automaticamente la escala neuronal dentro de [Min..Max] con histeresis temporal\n"
                   "para sostener el objetivo de FPS sin oscilaciones ni parpadeos de nitidez.");

        ImGui::SameLine(0.0f, 14.0f);
        bool fgAware = config->DlssNrGovernorFgAware.value_or_default();
        ImGui::BeginDisabled(!govEnabled);
        if (ImGui::Checkbox("Consciente de Multiplicador FG 2x-6x", &fgAware))
            config->DlssNrGovernorFgAware = fgAware;
        ImGui::EndDisabled();
        helpMarker("Compara contra la cadencia final presentada (incluyendo Multi-Frame Generation 2x-6x) o base segun pipeline.");

        auto govSlider = [&](const char* label, const char* resetId, auto& field, float lo, float hi, float defVal,
                             const char* fmt, const char* tip)
        {
            float val = std::clamp(field.value_or_default(), lo, hi);
            bool edited = ImGui::SliderFloat(label, &val, lo, hi, fmt);
            ImGui::SameLine();
            if (ImGui::SmallButton(resetId))
            {
                val = defVal;
                edited = true;
            }
            if (edited)
                field = std::clamp(val, lo, hi);
            helpMarker(tip);
            return edited;
        };

        ImGui::BeginDisabled(!govEnabled);
        govSlider("FPS Objetivo (Target FPS)", "R##gov_fps", config->DlssNrGovernorTargetFps, 30.0f, 240.0f, 95.0f,
                  "%.0f FPS", "Meta de fotogramas por segundo que el gobernador mantiene modulando la carga de DLSS 5 NR.");

        if (govSlider("Escala Minima (Suelo)", "R##gov_min", config->DlssNrGovernorMinScale, 0.34f, 1.00f, 0.55f,
                      "%.2fx", "Limite inferior de resolucion neuronal permitido durante escenas de maxima carga GPU."))
        {
            const float curMin = config->DlssNrGovernorMinScale.value_or_default();
            if (config->DlssNrGovernorMaxScale.value_or_default() < curMin)
                config->DlssNrGovernorMaxScale = (std::max)(0.50f, curMin);
        }

        if (govSlider("Escala Maxima (Techo)", "R##gov_max", config->DlssNrGovernorMaxScale, 0.50f, 2.00f, 1.00f,
                      "%.2fx", "Techo de resolucion neuronal (1.00x nativo o >1.00x supersampling) cuando sobra margen de FPS."))
        {
            const float curMax = config->DlssNrGovernorMaxScale.value_or_default();
            if (config->DlssNrGovernorMinScale.value_or_default() > curMax)
                config->DlssNrGovernorMinScale = (std::min)(1.00f, curMax);
        }

        govSlider("Paso de Ajuste (Step)", "R##gov_step", config->DlssNrGovernorStep, 0.01f, 0.15f, 0.05f, "%.2f",
                  "Incremento o decremento de escala aplicado tras cumplirse el tiempo de retencion (histeresis).");
        govSlider("Retencion Bajada (Drop Hold)", "R##gov_drop", config->DlssNrGovernorDropHoldSec, 0.2f, 5.0f, 1.0f,
                  "%.1fs", "Segundos continuos por debajo de Target FPS antes de reducir un escalon la resolucion NR.");
        govSlider("Retencion Subida (Climb Hold)", "R##gov_climb", config->DlssNrGovernorClimbHoldSec, 0.5f, 10.0f,
                  3.0f, "%.1fs", "Segundos continuos con margen de FPS estable antes de recuperar un escalon de escala.");
        ImGui::EndDisabled();

        const auto& st = State::Instance();
        const float minScale = std::clamp(config->DlssNrGovernorMinScale.value_or_default(), 0.34f, 1.00f);
        const float maxScale = (std::max)(minScale, std::clamp(config->DlssNrGovernorMaxScale.value_or_default(), 0.50f, 2.00f));
        const float targetFps = std::clamp(config->DlssNrGovernorTargetFps.value_or_default(), 30.0f, 240.0f);
        const float curScale = st.dlssNrGovernorCurrentScale.load(std::memory_order_relaxed);
        const float measFps = st.dlssNrGovernorMeasuredFps.load(std::memory_order_relaxed);
        const float holdProg = std::clamp(st.dlssNrGovernorHoldProgress.load(std::memory_order_relaxed), 0.0f, 1.0f);
        const int stateIdx = std::clamp(st.dlssNrGovernorState.load(std::memory_order_relaxed), 0, 3);

        const float span = (std::max)(0.001f, maxScale - minScale);
        const float normScale = std::clamp((curScale - minScale) / span, 0.0f, 1.0f);

        char scaleOverlay[96];
        std::snprintf(scaleOverlay, sizeof(scaleOverlay), "Escala actual: %.0f%% (%.1f / %.0f FPS)",
                      curScale * 100.0f, measFps, targetFps);
        ImGui::ProgressBar(normScale, ImVec2(-1.0f, 0.0f), scaleOverlay);

        static const char* kStateLabels[] = { "Off", "Estable", "Bajando Escala", "Subiendo Escala" };
        char holdOverlay[96];
        std::snprintf(holdOverlay, sizeof(holdOverlay), "Histeresis [%s]: %.0f%%",
                      kStateLabels[stateIdx], holdProg * 100.0f);
        ImGui::ProgressBar(holdProg, ImVec2(-1.0f, 0.0f), holdOverlay);

        ImGui::PopID();
    }
}

} // namespace DlssNr
