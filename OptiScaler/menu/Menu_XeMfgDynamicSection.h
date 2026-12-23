#pragma once

// ImGui section for XeMFG Dynamic Multi-Frame Generation (auto-multiplier) and Force UI Recomposition.

#include <State.h>
#include <framegen/xefg/XeFG_Dx12.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace MenuXeMfgDynamic
{

inline void ShowTip(const char* text)
{
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 38.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

template <class ConfigLike> void SyncXeMfgDynamicConfig(const ConfigLike* cfg, XeFG_Dx12* xefg)
{
    if (!cfg || !xefg)
        return;

    xefg->SetDynamicMfgConfig(cfg->XeMfgDynamic.value_or_default(),
                              static_cast<int>(cfg->XeMfgDynamicTargetFps.value_or_default()),
                              cfg->XeMfgForceUiRecomposition.value_or_default());
}

template <class ConfigLike> void SyncXeMfgDynamicConfig(const ConfigLike* cfg, IFGFeature_Dx12* fgOutput)
{
    SyncXeMfgDynamicConfig(cfg, dynamic_cast<XeFG_Dx12*>(fgOutput));
}

template <class ConfigLike>
void RenderXeMfgDynamicSection(ConfigLike* cfg, XeFG_Dx12* xefg, float menuScale = 1.0f, bool isDx11Session = false)
{
    if (!cfg)
        return;

    SyncXeMfgDynamicConfig(cfg, xefg);
    const XeFG_Dx12::DynamicMfgStatus st = xefg ? xefg->GetDynamicMfgStatus() : XeFG_Dx12::DynamicMfgStatus {};

    ImGui::PushID("XeMfgDynSection");
    ImGui::Separator();

    bool dynEnabled = cfg->XeMfgDynamic.value_or_default();
    if (ImGui::Checkbox("Dynamic Multi-Frame Generation (DynamicMFG)", &dynEnabled))
    {
        cfg->XeMfgDynamic = dynEnabled;
        SyncXeMfgDynamicConfig(cfg, xefg);
    }
    ShowTip("Automatically steps the XeMFG multiplier up or down by 1 step every >= 1000 ms\n"
            "based on smoothed base frametime to reach Target FPS without exceeding the\n"
            "configured maximum MFG multiplier.");

    ImGui::BeginDisabled(!dynEnabled);
    int targetFps = std::clamp(static_cast<int>(cfg->XeMfgDynamicTargetFps.value_or_default()), 0, 360);
    ImGui::PushItemWidth(175.0f * (std::max)(0.5f, menuScale));
    bool targetEdited = ImGui::SliderInt("Target FPS (0 = Display Hz)", &targetFps, 0, 360,
                                         targetFps <= 0 ? "0 (Display Hz)" : "%d FPS");
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##xemfg_target"))
    {
        targetFps = 0;
        targetEdited = true;
    }
    if (targetEdited)
    {
        cfg->XeMfgDynamicTargetFps = std::clamp(targetFps, 0, 360);
        SyncXeMfgDynamicConfig(cfg, xefg);
    }
    ShowTip("0 uses the active monitor refresh rate (Hz) or active OptiScaler FPS limit.\n"
            "Values 1..360 target an explicit output framerate.");
    ImGui::EndDisabled();

    const int offeredMax = std::clamp(State::Instance().xeMfgOfferedMaxFrames.load(std::memory_order_relaxed), 1, 5);
    ImGui::TextDisabled("Offered to the game: up to %dX", offeredMax + 1);
    int offeredSlider = offeredMax;
    ImGui::PushItemWidth(175.0f * (std::max)(0.5f, menuScale));
    if (ImGui::SliderInt("Max Offered (Game)##xemfg_offer", &offeredSlider, 1, 5, "%d interp"))
    {
        offeredSlider = std::clamp(offeredSlider, 1, 5);
        State::Instance().xeMfgOfferedMaxFrames.store(offeredSlider, std::memory_order_release);
        if (xefg)
            xefg->SetGameOfferedMaxFrames(offeredSlider);
    }
    ImGui::PopItemWidth();
    ShowTip("Caps the maximum XeMFG multiplier offered to the game (1=2X .. 5=6X, default 4X).\n"
            "Lowering live steps down the active multiplier immediately.");

    float scThreshold = std::clamp(cfg->XeFGSceneChangeThreshold.value_or_default(), 0.05f, 1.00f);
    ImGui::PushItemWidth(175.0f * (std::max)(0.5f, menuScale));
    bool scEdited = ImGui::SliderFloat("Scene Change Threshold##xefg_sct", &scThreshold, 0.05f, 1.00f, "%.2f");
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::SmallButton("R##xefg_sct_reset"))
    {
        scThreshold = 0.35f;
        scEdited = true;
    }
    if (scEdited)
        cfg->XeFGSceneChangeThreshold = std::clamp(scThreshold, 0.05f, 1.00f);
    ShowTip("XeFG scene-change sensitivity (0.05..1.00, default 0.35).\n"
            "Higher values disable interpolation more readily on camera cuts.");

    const bool dx11Blocked = isDx11Session || st.forceUiRecompBlockedDx11;
    const bool hudfixBlocked = st.forceUiRecompBlockedHudfixOff;
    bool forceUi = cfg->XeMfgForceUiRecomposition.value_or_default();

    ImGui::BeginDisabled((dx11Blocked || hudfixBlocked) && !forceUi);
    if (ImGui::Checkbox("Force UI Recomposition (HUDFix Hudless)", &forceUi))
    {
        cfg->XeMfgForceUiRecomposition = forceUi;
        SyncXeMfgDynamicConfig(cfg, xefg);
    }
    ImGui::EndDisabled();
    ShowTip("Enables HUDFix Hudless capture and XeFG UI recomposition over generated frames\n"
            "to eliminate HUD/crosshair ghosting (similar to DLSS-G Preset B).\n"
            "Keeps HUDFix Extended strictly OFF for stability and auto-disables on DX11.");

    if (dx11Blocked)
        ImGui::TextColored(ImVec4(1.0f, 0.70f, 0.25f, 1.0f), "UI Recomposition disabled: DirectX 11 session detected.");
    else if (hudfixBlocked)
        ImGui::TextColored(ImVec4(1.0f, 0.70f, 0.25f, 1.0f), "UI Recomposition disabled: HUDFix is disabled in config.");

    const int activeMult = st.active ? (std::max)(1, st.activeMultiplier) : 1;
    const int maxMult = (std::max)(activeMult, (std::max)(2, st.maxMultiplier));
    const float barRatio =
        st.active ? std::clamp(static_cast<float>(activeMult) / static_cast<float>(maxMult), 0.0f, 1.0f) : 0.0f;
    const char* hudlessLabel = st.hudlessCaptured ? "Captured" : "Waiting";

    char barText[112];
    std::snprintf(barText, sizeof(barText), "Active: %dx / Max %dx | Hudless: %s", activeMult, maxMult, hudlessLabel);
    ImGui::ProgressBar(barRatio, ImVec2(-1.0f, 0.0f), barText);

    if (st.active && st.smoothedBaseFrameMs > 0.1f)
    {
        const float baseFps = 1000.0f / st.smoothedBaseFrameMs;
        const char* srcTag = st.targetFromFpsCap ? " (FPS Cap)" : (st.targetFromDisplayHz ? " (Display Hz)" : "");
        ImGui::TextDisabled("Base: %.2f ms (%.0f FPS) -> Est. %.0f / Target %.0f FPS%s", st.smoothedBaseFrameMs,
                            baseFps, st.estimatedOutputFps, st.effectiveTargetFps, srcTag);
    }
    else
    {
        ImGui::TextDisabled("XeMFG telemetry waiting for active DirectX 12 frame generation.");
    }

    ImGui::PopID();
}

template <class ConfigLike>
void RenderXeMfgDynamicSection(ConfigLike* cfg, IFGFeature_Dx12* fgOutput, float menuScale = 1.0f,
                               bool isDx11Session = false)
{
    RenderXeMfgDynamicSection(cfg, dynamic_cast<XeFG_Dx12*>(fgOutput), menuScale, isDx11Session);
}

} // namespace MenuXeMfgDynamic
