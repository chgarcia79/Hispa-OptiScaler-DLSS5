#pragma once

// Live Direct DLSS SR Enlargement and R2 Sub-Pixel Micro-Jitter OSD section for DLSS 5 NR.

#include <State.h>
#include <menu/menu_common.h>
#include <imgui/imgui.h>

#include <algorithm>

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace DlssNr
{

template <class ConfigLike, typename HelpFn>
inline void RenderDirectSrSection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    if (auto ch = ScopedCollapsingHeader("Ampliacion Direct DLSS SR & Micro-Jitter R2"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::PushID("DlssNrDirectSr");
        ImGui::Spacing();

        static const char* kSuperiorModes[] = {
            "Direct DLSS SR (Temporal DX12)",
            "Bicubic / Bilateral",
            "Desactivado"
        };
        int mode = std::clamp(config->DlssNrSuperiorMode.value_or_default(), 0, 2);
        if (ImGui::Combo("Modo de Ampliacion Superior", &mode, kSuperiorModes, IM_ARRAYSIZE(kSuperiorModes)))
            config->DlssNrSuperiorMode = std::clamp(mode, 0, 2);
        helpMarker("Reconstruye la salida neuronal sub-nativa usando una instancia dedicada de DLSS Super Resolution\n"
                   "temporal (DX12) o un filtro espacial Bicubic/Bilateral de baja latencia.");

        ImGui::BeginDisabled(mode == 2);

        bool jitter = config->DlssNrSuperiorJitter.value_or_default();
        if (ImGui::Checkbox("Micro-Jitter Sub-Pixel R2", &jitter))
            config->DlssNrSuperiorJitter = jitter;
        helpMarker("Inyecta desplazamiento cuasi-aleatorio R2 sub-pixel entre fotogramas para alimentar\n"
                   "la acumulacion temporal de Direct DLSS SR y recuperar micro-detalle de alta frecuencia.");

        static const char* kPerfPresets[] = { "DLAA", "Quality", "Balanced", "Performance" };
        int perf = std::clamp(config->DlssNrSuperiorDirectSrPerf.value_or_default(), 0, 3);
        ImGui::BeginDisabled(mode != 0);
        if (ImGui::Combo("Perfil Calidad Direct DLSS SR", &perf, kPerfPresets, IM_ARRAYSIZE(kPerfPresets)))
            config->DlssNrSuperiorDirectSrPerf = std::clamp(perf, 0, 3);
        ImGui::EndDisabled();
        helpMarker("Perfil interno NGX utilizado al inicializar el contexto privado de Direct DLSS SR.");

        float sharp = std::clamp(config->DlssNrSuperiorDirectSrSharpness.value_or_default(), 0.0f, 1.0f);
        bool edSharp = ImGui::SliderFloat("Nitidez Direct SR (Sharpness)", &sharp, 0.0f, 1.0f, "%.2f");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##dsr_sharp"))
        {
            sharp = 0.65f;
            edSharp = true;
        }
        if (edSharp)
            config->DlssNrSuperiorDirectSrSharpness = std::clamp(sharp, 0.0f, 1.0f);
        helpMarker("Realce de nitidez aplicado tras la ampliacion superior (defecto 0.65).");

        float nativeDet = std::clamp(config->DlssNrSuperiorNativeDetail.value_or_default(), 0.0f, 1.0f);
        bool edNative = ImGui::SliderFloat("Retencion Detalle Nativo", &nativeDet, 0.0f, 1.0f, "%.2f");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##dsr_native"))
        {
            nativeDet = 0.25f;
            edNative = true;
        }
        if (edNative)
            config->DlssNrSuperiorNativeDetail = std::clamp(nativeDet, 0.0f, 1.0f);
        helpMarker("Reinyecta micro-textura de alta frecuencia del fotograma nativo original sobre la salida ampliada.");

        ImGui::EndDisabled();
        ImGui::PopID();
    }
}

} // namespace DlssNr
