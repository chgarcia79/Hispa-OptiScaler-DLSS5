#pragma once

// Live UltraWide Anamorphic X/Y scaling, In-Place UAV Resolve, and Depth-Aware Bilateral Silhouette OSD section.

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
inline void RenderAnamorphicResolveSection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    if (auto ch = ScopedCollapsingHeader("Escalado Anamorfico X/Y UltraWide & In-Place Resolve"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::PushID("DlssNrAnamorphicResolve");
        ImGui::Spacing();

        bool anamorphic = config->DlssNrAnamorphicEnabled.value_or_default();
        if (ImGui::Checkbox("Activar Escalado Anamorfico X/Y Independiente", &anamorphic))
            config->DlssNrAnamorphicEnabled = anamorphic;
        helpMarker("Permite desacoplar la resolucion horizontal (X) y vertical (Y) del tensor neuronal\n"
                   "para maximizar FPS en monitores UltraWide 21:9 y Super-UltraWide 32:9 sin perder nitidez vertical.");

        ImGui::SameLine(0.0f, 14.0f);
        bool lockRatio = config->DlssNrLockAspectRatio.value_or_default();
        ImGui::BeginDisabled(!anamorphic);
        if (ImGui::Checkbox("Bloquear Proporcion X/Y", &lockRatio))
            config->DlssNrLockAspectRatio = lockRatio;
        ImGui::EndDisabled();
        helpMarker("Mantiene constante la relacion actual entre Escala X y Escala Y al arrastrar cualquiera de los dos.");

        auto applyPreset = [&](bool enableAna, float sx, float sy, bool unlockRatio)
        {
            config->DlssNrAnamorphicEnabled = enableAna;
            config->DlssNrScaleX = sx;
            config->DlssNrScaleY = sy;
            if (unlockRatio)
                config->DlssNrLockAspectRatio = false;
            anamorphic = enableAna;
        };

        ImGui::TextDisabled("Presets Rapidos:");
        ImGui::SameLine();
        if (ImGui::SmallButton("21:9 (0.70x/0.85x)"))
            applyPreset(true, 0.70f, 0.85f, false);
        ImGui::SameLine();
        if (ImGui::SmallButton("32:9 (0.60x/0.85x)"))
            applyPreset(true, 0.60f, 0.85f, false);
        ImGui::SameLine();
        if (ImGui::SmallButton("SuperSample (1.25x)"))
            applyPreset(true, 1.25f, 1.25f, false);
        ImGui::SameLine();
        if (ImGui::SmallButton("1:1 Nativo"))
            applyPreset(false, 1.00f, 1.00f, true);

        const float prevX = std::clamp(config->DlssNrScaleX.value_or_default(), 0.34f, 2.00f);
        const float prevY = std::clamp(config->DlssNrScaleY.value_or_default(), 0.34f, 2.00f);
        float scaleX = prevX;
        float scaleY = prevY;

        ImGui::BeginDisabled(!anamorphic);
        bool editedX = ImGui::SliderFloat("Escala Horizontal X", &scaleX, 0.34f, 2.00f, "%.2fx");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##ana_sx"))
        {
            scaleX = 1.00f;
            editedX = true;
        }
        if (editedX)
        {
            scaleX = std::clamp(scaleX, 0.34f, 2.00f);
            config->DlssNrScaleX = scaleX;
            if (lockRatio && prevX > 0.001f)
            {
                scaleY = std::clamp(scaleX * (prevY / prevX), 0.34f, 2.00f);
                config->DlssNrScaleY = scaleY;
            }
        }

        bool editedY = ImGui::SliderFloat("Escala Vertical Y", &scaleY, 0.34f, 2.00f, "%.2fx");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##ana_sy"))
        {
            scaleY = 1.00f;
            editedY = true;
        }
        if (editedY)
        {
            scaleY = std::clamp(scaleY, 0.34f, 2.00f);
            config->DlssNrScaleY = scaleY;
            if (lockRatio && prevY > 0.001f)
                config->DlssNrScaleX = std::clamp(scaleY * (prevX / prevY), 0.34f, 2.00f);
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        bool inPlace = config->DlssNrInPlaceResolveEnabled.value_or_default();
        if (ImGui::Checkbox("In-Place Resolve UAV (-66 a -132 MB VRAM)", &inPlace))
            config->DlssNrInPlaceResolveEnabled = inPlace;
        helpMarker("Resuelve la composicion neuronal directamente sobre el buffer UAV de salida cuando el formato lo permite,\n"
                   "evitando texturas intermedias full-res y ahorrando entre 66 y 132 MB de VRAM en 4K/UltraWide.");

        bool depthSil = config->DlssNrDepthSilhouetteEnabled.value_or_default();
        if (ImGui::Checkbox("Siluetas Bilaterales por Profundidad", &depthSil))
            config->DlssNrDepthSilhouetteEnabled = depthSil;
        helpMarker("Guia el filtrado de reconstruccion anamorfica con discontinuidades del Depth Buffer\n"
                   "para impedir halos o sangrado entre bordes de personajes y fondo lejano.");

        ImGui::BeginDisabled(!depthSil);
        float silStr = std::clamp(config->DlssNrDepthSilhouetteStrength.value_or_default(), 0.0f, 1.0f);
        bool edStr = ImGui::SliderFloat("Fuerza Silueta Bilateral", &silStr, 0.0f, 1.0f, "%.2f");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##sil_str"))
        {
            silStr = 0.65f;
            edStr = true;
        }
        if (edStr)
            config->DlssNrDepthSilhouetteStrength = std::clamp(silStr, 0.0f, 1.0f);

        float edgeThr = std::clamp(config->DlssNrDepthEdgeThreshold.value_or_default(), 0.001f, 0.050f);
        bool edThr = ImGui::SliderFloat("Umbral Borde Profundidad", &edgeThr, 0.001f, 0.050f, "%.3f");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##sil_thr"))
        {
            edgeThr = 0.008f;
            edThr = true;
        }
        if (edThr)
            config->DlssNrDepthEdgeThreshold = std::clamp(edgeThr, 0.001f, 0.050f);
        ImGui::EndDisabled();

        const auto& st = State::Instance();
        const float effX = (std::max)(0.0f, st.dlssNrEffectiveScaleX.load(std::memory_order_relaxed));
        const float effY = (std::max)(0.0f, st.dlssNrEffectiveScaleY.load(std::memory_order_relaxed));
        const float savedMb = (std::max)(0.0f, st.dlssNrInPlaceSavedVramMb.load(std::memory_order_relaxed));
        const bool inPlaceActive = st.dlssNrInPlaceActive.load(std::memory_order_relaxed);
        const float density = effX * effY;

        char liveBar[112];
        std::snprintf(liveBar, sizeof(liveBar), "Densidad Neural: %.1f%% (%.2fx * %.2fx) | VRAM: -%.1f MB%s",
                      density * 100.0f, effX, effY, savedMb, inPlaceActive ? " [UAV Activo]" : "");
        ImGui::ProgressBar(std::clamp(density, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f), liveBar);

        ImGui::PopID();
    }
}

} // namespace DlssNr
