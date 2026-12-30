#pragma once

#include <Config.h>
#include <Util.h>
#include <dlssnr/DlssNr_Weights.h>
#include <dlssnr/DlssNr_WeightsRules.h>
#include <dlssnr/NrNvfp4.h>
#include <imgui/imgui.h>
#include <filesystem>
#include <string>
#include <vector>

namespace DlssNr::Nvfp4ModelBHelper
{
inline std::filesystem::path AssetsRoot()
{
    return Util::DllPath().parent_path() / L"OptiScaler" / L"nvfp4";
}

inline std::string SyncConfigPresetBWeights(::Config* config)
{
    if (!config)
        return {};
    const std::string normB = WeightsRules::NormalizePresetBSelection(
        config->DlssNrPresetBWeightsSet.value_or(config->DlssNrWeightsSetB.value_or_default()));
    if (Nvfp4::PresetBWeightsSet() != normB)
        Nvfp4::SetPresetBWeightsSet(normB);
    return normB;
}

inline bool AnyActivePassUsesEnginePresetB(::Config* config, unsigned& outPreset)
{
    outPreset = 0;
    if (!config)
        return false;
    const uint32_t p0 = config->DlssNrPreset.value_or_default();
    if (Nvfp4::IsPresetB(p0))
    {
        outPreset = p0;
        return true;
    }
    const uint32_t passes = config->DlssNrPasses.value_or_default();
    for (uint32_t i = 0; i + 1 < passes && i < std::size(config->DlssNrPassOverrides); ++i)
    {
        if (config->DlssNrPassOverrides[i].preset.has_value() &&
            Nvfp4::IsPresetB(config->DlssNrPassOverrides[i].preset.value()))
        {
            outPreset = config->DlssNrPassOverrides[i].preset.value();
            return true;
        }
    }
    return false;
}

template <typename HelpFn>
inline void RenderEnginePresetBWeightsRow(::Config* config, unsigned activePresetB, HelpFn helpMarker)
{
    const std::string normB = SyncConfigPresetBWeights(config);
    const bool isNvfp4 = Nvfp4::IsNvfp4PresetB(activePresetB);
    const bool isInt8 = Nvfp4::IsInt8PresetB(activePresetB);

    static std::vector<WeightsRules::PresetBOptionState> catalog = Weights::InspectPresetBCatalog();
    if (ImGui::SmallButton("Refrescar sets Preset B##nvfp4"))
        catalog = Weights::InspectPresetBCatalog();
    ImGui::SameLine();

    std::string preview = "Pack Model B (Defecto)";
    if (!normB.empty())
    {
        const auto scanned = Weights::ScanSet(normB);
        preview = normB + WeightsRules::EnginePresetBSuffix(scanned, isNvfp4, isInt8);
    }

    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::BeginCombo("Pesos Preset B (NVFP4/INT8)", preview.c_str()))
    {
        for (const auto& item : catalog)
        {
            const auto models = item.id.empty() ? WeightsRules::Models {} : Weights::ScanSet(item.id);
            const std::string label =
                item.id.empty() ? std::string("Pack Model B (Defecto)")
                                : (item.label + WeightsRules::EnginePresetBSuffix(models, isNvfp4, isInt8));
            const bool selected = (item.id == normB);
            if (ImGui::Selectable(label.c_str(), selected))
            {
                if (item.id.empty())
                {
                    config->DlssNrPresetBWeightsSet = std::string("auto");
                    config->DlssNrWeightsSetB.reset();
                    Nvfp4::SetPresetBWeightsSet({});
                }
                else
                {
                    config->DlssNrPresetBWeightsSet = item.id;
                    config->DlssNrWeightsSetB = item.id;
                    Nvfp4::SetPresetBWeightsSet(item.id);
                }
            }
        }
        ImGui::EndCombo();
    }
    helpMarker("Selecciona el set de pesos de Preset B (Model B) sobre kernels NVFP4 (RTX 50 sm_120) o INT8.\n"
               "Requiere archivo WEIGHTS_CC_SMALL_NVFP4 / WEIGHTS_CC_SMALL_INT8 desempaquetado o carpeta Model B.");

    const std::string engineStatus = Nvfp4::PresetBWeightsStatus(activePresetB, AssetsRoot());
    if (!engineStatus.empty())
    {
        const bool warn = engineStatus.rfind("Not used", 0) == 0 || engineStatus.find("missing") != std::string::npos ||
                          engineStatus.find("requires") != std::string::npos;
        ImGui::TextColored(warn ? ImVec4(1.0f, 0.75f, 0.30f, 1.0f) : ImVec4(0.55f, 0.88f, 0.95f, 1.0f),
                           "  Pesos Model B: %s", engineStatus.c_str());
    }
}
} // namespace DlssNr::Nvfp4ModelBHelper
