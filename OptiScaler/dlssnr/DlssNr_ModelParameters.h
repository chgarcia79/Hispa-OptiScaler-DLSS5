#pragma once

#include "../shaders/dlssnr/DlssNr_Guides.h"
#include <nvsdk_ngx_params.h>

namespace DlssNr
{
struct ModelSettings
{
    unsigned int preset = 0, style = 0;
    float intensity = 1.0f, localStructure = 1.0f, localTone = 0.0f, skinStructure = -1.0f;
    bool autoMask = true;
    // A model of ours the pass asked for (DlssNr::Nvfp4: 4..29), 0 for the runtime's own. `preset` is then 1: our
    // kernels replace the launches of the runtime's Model A (or Model B on INT8 Preset B, #454).
    unsigned int requested = 0;
    // Reads the internal skin mask produced by NVIDIA's Neural Rendering model instead of a colour heuristic (janblade).
    bool readSkinFromModel = false;
    // True when Preset B is routed through the INT8 small-network host (#454).
    bool presetBInt8 = false;
    bool operator==(const ModelSettings&) const = default;
};

constexpr bool SupportsReadSkinFromModel(bool isDx12Api, bool passUsesExternalEngine = false)
{
    return isDx12Api && !passUsesExternalEngine;
}

constexpr void ApplyReadSkinFromModel(ModelSettings& settings, bool enabled, bool isDx12Api = true,
                                      bool passUsesExternalEngine = false)
{
    settings.readSkinFromModel = enabled && SupportsReadSkinFromModel(isDx12Api, passUsesExternalEngine);
}

inline const char* ReadSkinFromModelNotice(bool requested, bool startedWith, bool isDx12Api,
                                           bool passUsesExternalEngine = false)
{
    if (!isDx12Api)
        return "Direct3D 12 only: model skin mask is unavailable on this API.";
    if (passUsesExternalEngine && requested)
        return "Model skin mask unavailable while pass 1 runs on an external NVFP4/INT8/FP8 host (colour test is used).";
    if (requested != startedWith)
        return requested ? "Press Save INI and restart the game to enable reading skin from the model."
                         : "Press Save INI and restart the game to disable reading skin from the model.";
    return "";
}

inline void SetModelTuning(NVSDK_NGX_Parameter* params, const ModelSettings& settings)
{
    params->Set("DLSSNR.Intensity", settings.intensity);
    params->Set("DLSSNR.Style", settings.style);
    params->Set("DLSSNR.LocalStructureStrength", settings.localStructure);
    params->Set("DLSSNR.LocalToneStrength", settings.localTone);
    params->Set("DLSSNR.SkinStructureStrength", settings.skinStructure);
    params->Set("DLSSNR.UseAutoMask", (settings.autoMask || settings.readSkinFromModel) ? 1u : 0u);
    params->Set("DLSSNR.ReadSkinFromModel", settings.readSkinFromModel ? 1u : 0u);
}

inline void SetModelRegions(NVSDK_NGX_Parameter* params, GuideExtent size, const GuideRegions& guides)
{
    params->Set("DLSSNR.ColorSubrectBaseX", 0u);
    params->Set("DLSSNR.ColorSubrectBaseY", 0u);
    params->Set("DLSSNR.ColorSubrectWidth", size.width);
    params->Set("DLSSNR.ColorSubrectHeight", size.height);
    params->Set("DLSSNR.OutputSubrectBaseX", 0u);
    params->Set("DLSSNR.OutputSubrectBaseY", 0u);
    params->Set("DLSSNR.OutputSubrectWidth", size.width);
    params->Set("DLSSNR.OutputSubrectHeight", size.height);
    params->Set("DLSSNR.DepthSubrectBaseX", guides.depth.x);
    params->Set("DLSSNR.DepthSubrectBaseY", guides.depth.y);
    params->Set("DLSSNR.DepthSubrectWidth", guides.depth.width);
    params->Set("DLSSNR.DepthSubrectHeight", guides.depth.height);
    params->Set("DLSSNR.MVecSubrectBaseX", guides.motion.x);
    params->Set("DLSSNR.MVecSubrectBaseY", guides.motion.y);
    params->Set("DLSSNR.MVecSubrectWidth", guides.motion.width);
    params->Set("DLSSNR.MVecSubrectHeight", guides.motion.height);
}
} // namespace DlssNr
