#pragma once

#include <algorithm>
#include <cstdint>

#include <Config.h>
#include <OptiTypes.h>
#include <menu/ScopedCollapsingHeader.h>
#include <imgui/imgui.h>

namespace MenuNeuralSharpen
{
// Neural (BaBa) performance & anti-halo constants (janblade release/0.1.43):
// - Groupshared 8x8 luma tile preload + flat-patch piecewise subtraction
// - Neighbor highlight cap (4x pixel luma) preventing bright-speck haloing
// - Unclamped output by default (false) avoiding extra saturate work and preserving pre-tonemap/HDR headroom
inline constexpr float kBabaNeighborHighlightRatioCap = 4.0f;
inline constexpr uint32_t kBabaTileGroupSize = 8u;
inline constexpr bool kNeuralClampDefault = false;

constexpr bool ShouldUseFastLinearPath(int configuredLinearMode, bool inputIsFloat, bool isHdr)
{
    return configuredLinearMode == 1 || (configuredLinearMode == 0 && (inputIsFloat || isHdr));
}

inline void HelpTip(const char* desc)
{
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::TextUnformatted(desc);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

inline void RenderRadioOptions(int32_t& sharpnessShader, ::Config* config)
{
    if (!config)
        return;

    if (ImGui::RadioButton("Neural (BaBa)", &sharpnessShader, (int32_t) SharpenShader::BabaNeural))
        config->SharpnessShader = SharpenShader::BabaNeural;
    HelpTip("Red neuronal rapida BaBa con precarga luma en tile 8x8 y limite 4x anti-fireflies.\n"
            "Solo nitidez en luminancia (respeta color, SDR lineal y HDR). 0.50 = fuerza original 1.0.");

    ImGui::SameLine(0.0f, 6.0f);

    if (ImGui::RadioButton("OptiSharpen", &sharpnessShader, (int32_t) SharpenShader::OptiSharpen))
        config->SharpnessShader = SharpenShader::OptiSharpen;
    HelpTip("Red neuronal entrenada para OptiScaler (SDR y HDR, 6 modelos).\n"
            "0.50 de Sharpness equivale a la fuerza entrenada por defecto.");
}

inline void RenderParameters(::Config* config, bool isHdr)
{
    if (!config)
        return;

    const auto shader = config->SharpnessShader.value_or_default();
    if (shader != SharpenShader::BabaNeural && shader != SharpenShader::OptiSharpen)
        return;

    if (bool msDebug = config->MotionSharpnessDebug.value_or_default(); ImGui::Checkbox("MAS Debug", &msDebug))
        config->MotionSharpnessDebug = msDebug;
    HelpTip("Rojo: mas nitidez aplicada; Verde: nitidez reducida por movimiento.");

    const int activeDebugView = shader == SharpenShader::BabaNeural
                                    ? config->BabaNeuralDebugView.value_or_default()
                                    : config->OptiSharpenDebugView.value_or_default();
    if (activeDebugView != 0)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           shader == SharpenShader::BabaNeural ? "Vista Debug activa en Neural (BaBa)"
                                                               : "Vista Debug activa en OptiSharpen");
    }

    const char* headerLabel =
        shader == SharpenShader::OptiSharpen ? "Parametros OptiSharpen" : "Parametros Neural (BaBa)";
    if (auto ch = ScopedCollapsingHeader(headerLabel); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        if (shader == SharpenShader::BabaNeural)
        {
            const char* models[] = { "Model A (Standard)", "Model B (Edge-enhanced)" };
            int model = std::clamp(config->BabaNeuralModel.value_or_default(), 0, 1);
            if (ImGui::Combo("Modelo BaBa", &model, models, IM_ARRAYSIZE(models)))
                config->BabaNeuralModel = model;
            HelpTip("Model A: nitidez equilibrada estandar.\nModel B: realce adicional de contornos.");

            float edgeResp = std::clamp(config->BabaNeuralEdgeResponse.value_or_default(), -1.0f, 1.0f);
            if (ImGui::SliderFloat("Respuesta de Bordes", &edgeResp, -1.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
                config->BabaNeuralEdgeResponse = edgeResp;
            HelpTip("Bajo 0 suaviza bordes dentados; sobre 0 realza bordes; 0 aplica respuesta uniforme.");

            const char* linearModes[] = { "AutoFast (Float+HDR)", "Forzar Lineal (Fast)", "Forzar Perceptual" };
            int linearMode = std::clamp(config->BabaNeuralLinearMode.value_or_default(), 0, 2);
            if (ImGui::Combo("Espacio Lineal / HDR", &linearMode, linearModes, IM_ARRAYSIZE(linearModes)))
                config->BabaNeuralLinearMode = linearMode;
            HelpTip("AutoFast omite conversiones gamma redundantes en texturas FLOAT/HDR10 y limita brillos vecinos a 4x.");

            const char* views[] = { "Normal", "Sharpening map", "Network map" };
            int view = std::clamp(config->BabaNeuralDebugView.value_or_default(), 0, 2);
            if (ImGui::Combo("Vista Debug", &view, views, IM_ARRAYSIZE(views)))
                config->BabaNeuralDebugView = view;
            HelpTip("Normal: imagen final; Sharpening map: delta aplicado (gris = 0); Network map: respuesta de la red.");
        }
        else
        {
            const char* presets[] = { "Natural (Fiel)", "Crisp (Nitidez extra)" };
            int preset = std::clamp(config->OptiSharpenPreset.value_or_default(), 0, 1);
            if (ImGui::Combo("Perfil OptiSharpen v2", &preset, presets, IM_ARRAYSIZE(presets)))
                config->OptiSharpenPreset = preset;
            HelpTip("Usa pipelines precompiladas especializadas Natural o Crisp (OptiSharpen v2).");

            const char* models[] = { "Clean", "TAA", "TAA Wide", "TAA Wide 12", "Punch 10", "Punch 15" };
            int model = std::clamp(config->OptiSharpenModel.value_or_default(), 0, 5);
            if (ImGui::Combo("Modelo OptiSharpen", &model, models, IM_ARRAYSIZE(models)))
                config->OptiSharpenModel = model;

            float hdrLimiter = std::clamp(config->OptiSharpenHdrLimiter.value_or_default(), 0.0f, 2.0f);
            if (ImGui::SliderFloat("Limitador Anti-Halos HDR (hm16)", &hdrLimiter, 0.0f, 2.0f, "%.2f",
                                   ImGuiSliderFlags_AlwaysClamp))
                config->OptiSharpenHdrLimiter = hdrLimiter;
            HelpTip("Controla la respuesta sobre luces brillantes HDR para evitar halos/contornos oscuros.");

            const char* views[] = { "Normal", "Sharpening map", "Change magnitude" };
            int view = std::clamp(config->OptiSharpenDebugView.value_or_default(), 0, 2);
            if (ImGui::Combo("Vista Debug", &view, views, IM_ARRAYSIZE(views)))
                config->OptiSharpenDebugView = view;
        }

        (void) isHdr;
        if (bool clampOut = config->DAClampOutput.value_or(kNeuralClampDefault);
            ImGui::Checkbox("Clamp Output [0..1]", &clampOut))
        {
            if (clampOut == kNeuralClampDefault)
                config->DAClampOutput.reset();
            else
                config->DAClampOutput = clampOut;
        }
        HelpTip("Off por defecto: preserva valores > 1.0 en HDR y buffers SDR lineales pre-tonemap sin coste extra.");

        if (ImGui::Button("Resetear valores Neural"))
        {
            config->DAClampOutput.reset();
            if (shader == SharpenShader::BabaNeural)
            {
                config->BabaNeuralModel.reset();
                config->BabaNeuralEdgeResponse.reset();
                config->BabaNeuralDebugView.reset();
                config->BabaNeuralLinearMode.reset();
            }
            else
            {
                config->OptiSharpenPreset.reset();
                config->OptiSharpenModel.reset();
                config->OptiSharpenHdrLimiter.reset();
                config->OptiSharpenDebugView.reset();
            }
        }
    }
}
} // namespace MenuNeuralSharpen
