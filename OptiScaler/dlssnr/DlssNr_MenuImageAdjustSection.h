#pragma once

#include <Config.h>
#include <imgui/imgui.h>
#include <algorithm>

namespace DlssNr::MenuImageAdjust
{
inline void RenderSection(Config* config)
{
    if (!config)
        return;

    if (!ImGui::CollapsingHeader("Ajustes de Imagen en Vivo (SDR)"))
        return;

    ImGui::Indent();

    float exposure = config->DlssNrImageExposure.value_or_default();
    if (ImGui::SliderFloat("Exposición (EV)##nr_exp", &exposure, -2.0f, 2.0f, "%+.2f"))
        config->DlssNrImageExposure = std::clamp(exposure, -2.0f, 2.0f);
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##nr_exp_rst"))
        config->DlssNrImageExposure = 0.0f;

    float brightness = config->DlssNrImageBrightness.value_or_default();
    if (ImGui::SliderFloat("Brillo##nr_bri", &brightness, -0.50f, 0.50f, "%+.2f"))
        config->DlssNrImageBrightness = std::clamp(brightness, -0.50f, 0.50f);
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##nr_bri_rst"))
        config->DlssNrImageBrightness = 0.0f;

    float contrast = config->DlssNrImageContrast.value_or_default();
    if (ImGui::SliderFloat("Contraste##nr_con", &contrast, 0.50f, 1.50f, "%.2f"))
        config->DlssNrImageContrast = std::clamp(contrast, 0.50f, 1.50f);
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##nr_con_rst"))
        config->DlssNrImageContrast = 1.0f;

    float gamma = config->DlssNrImageGamma.value_or_default();
    if (ImGui::SliderFloat("Gamma##nr_gam", &gamma, 0.50f, 2.00f, "%.2f"))
        config->DlssNrImageGamma = std::clamp(gamma, 0.50f, 2.00f);
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##nr_gam_rst"))
        config->DlssNrImageGamma = 1.0f;

    float saturation = config->DlssNrImageSaturation.value_or_default();
    if (ImGui::SliderFloat("Saturación##nr_sat", &saturation, 0.00f, 2.00f, "%.2f"))
        config->DlssNrImageSaturation = std::clamp(saturation, 0.00f, 2.00f);
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##nr_sat_rst"))
        config->DlssNrImageSaturation = 1.0f;

    if (ImGui::Button("Restablecer todos los ajustes de imagen##nr_img_all_rst"))
    {
        config->DlssNrImageExposure = 0.0f;
        config->DlssNrImageBrightness = 0.0f;
        config->DlssNrImageContrast = 1.0f;
        config->DlssNrImageGamma = 1.0f;
        config->DlssNrImageSaturation = 1.0f;
    }

    ImGui::Unindent();
}
} // namespace DlssNr::MenuImageAdjust
