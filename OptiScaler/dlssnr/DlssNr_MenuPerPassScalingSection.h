#pragma once

// Live per-pass independent scaling, transfer mode, private upscaler, and spatial foveation OSD section.

#include <State.h>
#include <menu/menu_common.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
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
inline void RenderPerPassScalingSection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    if (auto ch = ScopedCollapsingHeader("Multipass Independiente por Pase (Escala / Upscaler Privado)");
        ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::PushID("DlssNrPerPassScaling");
        ImGui::Spacing();

        const uint32_t totalPasses = std::clamp(config->DlssNrPasses.value_or_default(), 1u, 10u);
        if (totalPasses < 2u)
        {
            if (ImGui::Button("Activar 2 Pases"))
                config->DlssNrPasses = 2u;
            ImGui::SameLine();
            ImGui::TextDisabled("Activa >= 2 pases para personalizar escala, transferencia y upscaler por pase.");
            ImGui::PopID();
            return;
        }

        int passesUi = static_cast<int>(totalPasses);
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::SliderInt("Pases", &passesUi, 1, 10))
            config->DlssNrPasses = static_cast<uint32_t>(std::clamp(passesUi, 1, 10));
        ImGui::SameLine();
        if (ImGui::SmallButton("Volver a 1 Pase"))
            config->DlssNrPasses = 1u;
        ImGui::Spacing();

        static const char* kTransfers[] = {
            "Default (Heredar Pase 1)",
            "Residual (Delta Emparejado)",
            "Direct (Bicubic / Bilateral)",
            "Direct DLSS SR (Temporal)"
        };
        static const char* kPrivateUpscalers[] = {
            "Inherit / None",
            "DLSS",
            "XeSS",
            "FSR"
        };
        static const char* kDownscalers[] = {
            "Heredar Pase 1", "FSR1", "Bicubic", "Catmull-Rom", "Lanczos2", "Lanczos3", "Kaiser2", "Kaiser3", "MAGIC"
        };

        const float baseScale = std::clamp(config->DlssNrWorkingScale.value_or_default(), 0.34f, 1.50f);

        for (uint32_t passNum = 2u; passNum <= totalPasses; ++passNum)
        {
            ImGui::PushID(static_cast<int>(passNum));
            auto& ov = config->DlssNrPassOverrides[passNum - 2u];

            char nodeLabel[64];
            std::snprintf(nodeLabel, sizeof(nodeLabel), "Pase %u (Escala %.2fx)",
                          passNum, std::clamp(ov.workingScale.value_or(baseScale), 0.34f, 1.50f));
            const ImGuiTreeNodeFlags nodeFlags = (passNum == 2u) ? ImGuiTreeNodeFlags_DefaultOpen : 0;
            if (!ImGui::TreeNodeEx(nodeLabel, nodeFlags))
            {
                ImGui::PopID();
                continue;
            }

            bool hasScale = ov.workingScale.has_value();
            if (ImGui::Checkbox("Override Escala de Trabajo", &hasScale))
            {
                if (hasScale)
                    ov.workingScale = baseScale;
                else
                    ov.workingScale.reset();
            }
            helpMarker("Define una resolucion neuronal exclusiva para este pase independiente del Pase 1.");

            float scale = std::clamp(ov.workingScale.value_or(baseScale), 0.34f, 1.50f);
            ImGui::BeginDisabled(!hasScale);
            bool scaleEdited = ImGui::SliderFloat("Working Scale", &scale, 0.34f, 1.50f, "%.2fx");
            ImGui::SameLine();
            if (ImGui::SmallButton("R##ws"))
            {
                scale = 1.00f;
                scaleEdited = true;
            }
            if (scaleEdited && hasScale)
                ov.workingScale = std::clamp(scale, 0.34f, 1.50f);

            if (scale > 1.001f)
            {
                int dsIdx = ov.scalingDownscaler.has_value()
                                ? std::clamp(static_cast<int>(ov.scalingDownscaler.value()) + 1, 1, 8)
                                : 0;
                if (ImGui::Combo("Downscaler Supersampling", &dsIdx, kDownscalers, IM_ARRAYSIZE(kDownscalers)))
                {
                    if (dsIdx == 0)
                        ov.scalingDownscaler.reset();
                    else
                        ov.scalingDownscaler = static_cast<Scaler>(dsIdx - 1);
                }
            }
            ImGui::EndDisabled();

            const float relCost = scale * scale;
            char costOverlay[80];
            std::snprintf(costOverlay, sizeof(costOverlay), "Coste Relativo Pixeles: %.0f%% (%.2fx)",
                          relCost * 100.0f, scale);
            ImGui::ProgressBar(std::clamp(relCost, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f), costOverlay);

            int transfer = std::clamp(static_cast<int>(ov.transfer.value_or(0u)), 0, 3);
            if (ImGui::Combo("Modo Transferencia", &transfer, kTransfers, IM_ARRAYSIZE(kTransfers)))
                ov.transfer = static_cast<uint32_t>(std::clamp(transfer, 0, 3));
            helpMarker("Selecciona como se proyecta la salida reducida de este pase al fotograma completo.");

            int upIdx = std::clamp(ov.privateUpscaler.value_or(-1) + 1, 0, 3);
            if (ImGui::Combo("Upscaler Privado", &upIdx, kPrivateUpscalers, IM_ARRAYSIZE(kPrivateUpscalers)))
                ov.privateUpscaler = std::clamp(upIdx, 0, 3) - 1;
            helpMarker("Backend temporal privado para reconstruir este pase (-1 hereda o desactiva upscaler privado).");

            bool sp = ov.spatialCompression.value_or(false);
            if (ImGui::Checkbox("Compresion Espacial por Pase", &sp))
                ov.spatialCompression = sp;
            ImGui::SameLine();
            if (ImGui::SmallButton("Copiar de Pase 1"))
            {
                ov.spatialCompression = config->DlssNrSpatialCompression.value_or_default();
                ov.spatialCenterX = config->DlssNrSpatialCenterX.value_or_default();
                ov.spatialCenterY = config->DlssNrSpatialCenterY.value_or_default();
                ov.spatialWorkX = config->DlssNrSpatialWorkX.value_or_default();
                ov.spatialWorkY = config->DlssNrSpatialWorkY.value_or_default();
                ov.spatialOffsetX = config->DlssNrSpatialOffsetX.value_or_default();
                ov.spatialOffsetY = config->DlssNrSpatialOffsetY.value_or_default();
                ov.spatialShiftX = config->DlssNrSpatialShiftX.value_or_default();
                ov.spatialShiftY = config->DlssNrSpatialShiftY.value_or_default();
                sp = ov.spatialCompression.value_or(false);
            }

            auto spatialSlider = [&](const char* lbl, const char* rId, auto& opt, float fallback, float resetDef)
            {
                float v = std::clamp(opt.value_or(fallback), 10.0f, 100.0f);
                bool ed = ImGui::SliderFloat(lbl, &v, 10.0f, 100.0f, "%.1f%%");
                ImGui::SameLine();
                if (ImGui::SmallButton(rId)) { v = resetDef; ed = true; }
                if (ed) opt = std::clamp(v, 10.0f, 100.0f);
            };

            ImGui::BeginDisabled(!sp);
            spatialSlider("Centro X (%)", "R##sp_cx", ov.spatialCenterX, config->DlssNrSpatialCenterX.value_or_default(), 80.0f);
            spatialSlider("Centro Y (%)", "R##sp_cy", ov.spatialCenterY, config->DlssNrSpatialCenterY.value_or_default(), 80.0f);
            spatialSlider("Zona Trabajo X (%)", "R##sp_wx", ov.spatialWorkX, config->DlssNrSpatialWorkX.value_or_default(), 90.0f);
            spatialSlider("Zona Trabajo Y (%)", "R##sp_wy", ov.spatialWorkY, config->DlssNrSpatialWorkY.value_or_default(), 90.0f);
            ImGui::EndDisabled();

            ImGui::TreePop();
            ImGui::PopID();
        }

        ImGui::PopID();
    }
}

} // namespace DlssNr
