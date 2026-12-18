#pragma once

// ImGui OSD section and background draw-list guide overlay for 3-Zone Dual Foveation (DLSS 5 NR).

#include "../shaders/dlssnr/DlssNr_Foveation3Zone.h"
#include <State.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace DlssNr
{

inline void DrawZoneGuideBoxesOverlay(const Foveation3Zone::Evaluation& eval, int showZones, bool menuIsOpen)
{
    if (!(showZones == 2 || (showZones == 1 && menuIsOpen)))
        return;
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    if (disp.x < 32.0f || disp.y < 32.0f)
        return;

    static int s_lastFrame = -1;
    const int curFrame = ImGui::GetFrameCount();
    if (s_lastFrame == curFrame)
        return;
    s_lastFrame = curFrame;

    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    if (!draw)
        return;

    const auto toScreen = [&](float u, float v) { return ImVec2(u * disp.x, v * disp.y); };
    const auto drawText = [&](ImVec2 pos, ImU32 col, const char* txt) {
        draw->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), IM_COL32(0, 0, 0, 210), txt);
        draw->AddText(pos, col, txt);
    };

    const ImVec2 p0(0.0f, 0.0f), p1(disp.x, disp.y);
    const ImVec2 m0 = toScreen(eval.activeOuterRect.left, eval.activeOuterRect.top);
    const ImVec2 m1 = toScreen(eval.activeOuterRect.right, eval.activeOuterRect.bottom);
    const ImVec2 c0 = toScreen(eval.centerRect.left, eval.centerRect.top);
    const ImVec2 c1 = toScreen(eval.centerRect.right, eval.centerRect.bottom);

    const ImU32 colEdge = IM_COL32(165, 172, 182, 230);
    const ImU32 colContour = IM_COL32(245, 170, 35, 255);
    const ImU32 colCenter = IM_COL32(64, 218, 112, 255);
    const ImU32 colDim = IM_COL32(0, 0, 0, 90);

    const bool hasEdge = eval.activeOuterRect.left > 0.001f || eval.activeOuterRect.right < 0.999f ||
                         eval.activeOuterRect.top > 0.001f || eval.activeOuterRect.bottom < 0.999f;
    if (hasEdge)
    {
        draw->AddRectFilled(p0, ImVec2(p1.x, m0.y), colDim);
        draw->AddRectFilled(ImVec2(p0.x, m1.y), p1, colDim);
        draw->AddRectFilled(ImVec2(p0.x, m0.y), ImVec2(m0.x, m1.y), colDim);
        draw->AddRectFilled(ImVec2(m1.x, m0.y), ImVec2(p1.x, m1.y), colDim);
    }

    draw->AddRect(ImVec2(1.0f, 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f), colEdge, 0.0f, 0, 2.0f);
    draw->AddRect(m0, m1, colContour, 0.0f, 0, 2.0f);
    draw->AddRect(c0, c1, colCenter, 0.0f, 0, 2.0f);

    const float pad = 6.0f;
    if (hasEdge)
        drawText(ImVec2(p0.x + pad, p0.y + pad), colEdge, "EDGE OFF (0% NR - Native)");

    char contourTag[64];
    std::snprintf(contourTag, sizeof(contourTag), "CONTOUR (%.0f%% Scale)", eval.effective.contourScale);
    drawText((c0.y - m0.y > 20.0f) ? ImVec2(m0.x + pad, m0.y + pad) : ImVec2(m0.x + pad, c1.y + pad), colContour,
             contourTag);
    drawText(ImVec2(c0.x + pad, c0.y + pad), colCenter, "CENTER 100%");
}

template <class ConfigLike>
void DrawZoneGuideBoxesOverlay(const ConfigLike* cfg, uint32_t outW, uint32_t outH, bool runBeforeSR, bool menuIsOpen)
{
    if (!cfg)
        return;
    const int showZones = std::clamp(static_cast<int>(cfg->DlssNrFoveationShowZones.value_or_default()), 0, 2);
    if (showZones == 2 || (showZones == 1 && menuIsOpen))
        DrawZoneGuideBoxesOverlay(Foveation3Zone::EvaluateConfig(*cfg, outW, outH, runBeforeSR), showZones, menuIsOpen);
}

template <class ConfigLike, typename HelpFn = void (*)(const char*)>
void RenderFoveation3ZoneSection(ConfigLike* cfg, uint32_t outW, uint32_t outH, bool runBeforeSR, bool menuIsOpen,
                                 HelpFn /*helpMarker*/ = nullptr)
{
    if (!cfg)
        return;

    DrawZoneGuideBoxesOverlay(cfg, outW, outH, runBeforeSR, menuIsOpen);
    if (!ImGui::TreeNodeEx("3-Zone Dual Foveation (UltraWide 21:9 / 32:9)", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    ImGui::PushID("DlssNrFov3Zone");
    bool enabled = cfg->DlssNrFoveation3Zone.value_or_default();
    if (ImGui::Checkbox("Enable 3-Zone Dual Foveation", &enabled))
        cfg->DlssNrFoveation3Zone = enabled;

    ImGui::SameLine();
    bool autoAspect = cfg->DlssNrFoveationAutoAspect.value_or_default();
    if (ImGui::Checkbox("Auto-Adapt Aspect (21:9 / 32:9)", &autoAspect))
    {
        cfg->DlssNrFoveationAutoAspect = autoAspect;
        const int curPreset = std::clamp(static_cast<int>(cfg->DlssNrFoveationPreset.value_or_default()), 0, 3);
        if (curPreset != 0)
            Foveation3Zone::ApplyPresetToConfig(*cfg, static_cast<Foveation3Zone::Preset>(curPreset), outW, outH);
    }

    bool hwSubrect = cfg->DlssNrHardwareSubrectRoiEnabled.value_or_default();
    if (ImGui::Checkbox("Hardware NGX Subrect ROI Crop", &hwSubrect))
        cfg->DlssNrHardwareSubrectRoiEnabled = hwSubrect;

    static const char* kPlacements[] = { "Auto (Pre-SR & Post-SR)", "Post-SR Only", "Pre-SR Only" };
    int placement = std::clamp(static_cast<int>(cfg->DlssNrFoveationPlacement.value_or_default()), 0, 2);
    if (ImGui::Combo("Placement", &placement, kPlacements, IM_ARRAYSIZE(kPlacements)))
        cfg->DlssNrFoveationPlacement = placement;

    static const char* kPresets[] = { "Custom", "Balanced", "Racing (Sky Crop)", "Aggressive" };
    int preset = std::clamp(static_cast<int>(cfg->DlssNrFoveationPreset.value_or_default()), 0, 3);
    if (ImGui::Combo("Preset", &preset, kPresets, IM_ARRAYSIZE(kPresets)))
    {
        if (preset == 0) cfg->DlssNrFoveationPreset = 0;
        else Foveation3Zone::ApplyPresetToConfig(*cfg, static_cast<Foveation3Zone::Preset>(preset), outW, outH);
    }

    static const char* kGuideModes[] = { "Off", "While OSD Open", "Always" };
    int showZones = std::clamp(static_cast<int>(cfg->DlssNrFoveationShowZones.value_or_default()), 0, 2);
    if (ImGui::Combo("Show Zone Guide Boxes", &showZones, kGuideModes, IM_ARRAYSIZE(kGuideModes)))
        cfg->DlssNrFoveationShowZones = showZones;

    Foveation3Zone::Settings cur = Foveation3Zone::EvaluateConfig(*cfg, outW, outH, runBeforeSR).effective;
    auto coupledSlider = [&](const char* label, const char* resetId, float& val, float lo, float hi, float defVal,
                             auto& targetField, auto onChanged)
    {
        const float safeHi = (std::max)(lo, hi);
        val = std::clamp(val, lo, safeHi);
        bool edited = ImGui::SliderFloat(label, &val, lo, safeHi, "%.1f%%");
        ImGui::SameLine();
        if (ImGui::SmallButton(resetId)) { val = std::clamp(defVal, lo, safeHi); edited = true; }
        if (edited) { targetField = val; cfg->DlssNrFoveationPreset = 0; onChanged(val); }
    };

    auto clampAxis = [](float c, float& contour, auto& contourOpt, float& off, auto& offOpt) {
        if (contour > 100.0f - c) { contour = 100.0f - c; contourOpt = contour; }
        const float m = Foveation3Zone::MaxOffsetPercent(c);
        if (std::abs(off) > m) { off = std::clamp(off, -m, m); offOpt = off; }
    };
    ImGui::BeginDisabled(!enabled);
    coupledSlider("Center X (%)", "Reset##fov_cx", cur.centerX, 10.0f, 100.0f, 50.0f, cfg->DlssNrFoveationCenterX,
                  [&](float c) { clampAxis(c, cur.contourX, cfg->DlssNrFoveationContourX, cur.offsetX, cfg->DlssNrFoveationOffsetX); });
    coupledSlider("Center Y (%)", "Reset##fov_cy", cur.centerY, 10.0f, 100.0f, 50.0f, cfg->DlssNrFoveationCenterY,
                  [&](float c) { clampAxis(c, cur.contourY, cfg->DlssNrFoveationContourY, cur.offsetY, cfg->DlssNrFoveationOffsetY); });
    coupledSlider("Contour X (%)", "Reset##fov_kx", cur.contourX, 0.0f, 100.0f - cur.centerX, 25.0f, cfg->DlssNrFoveationContourX, [](float) {});
    coupledSlider("Contour Y (%)", "Reset##fov_ky", cur.contourY, 0.0f, 100.0f - cur.centerY, 25.0f, cfg->DlssNrFoveationContourY, [](float) {});
    coupledSlider("Contour Scale (%)", "Reset##fov_cs", cur.contourScale, 25.0f, 100.0f, 50.0f, cfg->DlssNrFoveationContourScale, [](float) {});
    coupledSlider("Edge Fade (%)", "Reset##fov_ef", cur.edgeFade, 0.0f, 50.0f, 10.0f, cfg->DlssNrFoveationEdgeFade, [](float) {});
    const float maxOffX = Foveation3Zone::MaxOffsetPercent(cur.centerX);
    const float maxOffY = Foveation3Zone::MaxOffsetPercent(cur.centerY);
    coupledSlider("Offset X (%)", "Reset##fov_ox", cur.offsetX, -maxOffX, maxOffX, 0.0f, cfg->DlssNrFoveationOffsetX, [](float) {});
    coupledSlider("Offset Y (%)", "Reset##fov_oy", cur.offsetY, -maxOffY, maxOffY, 0.0f, cfg->DlssNrFoveationOffsetY, [](float) {});
    ImGui::EndDisabled();

    const Foveation3Zone::Evaluation eval = Foveation3Zone::EvaluateConfig(*cfg, outW, outH, runBeforeSR);
    char overlayText[96];
    std::snprintf(overlayText, sizeof(overlayText), "NR Pixel Load: %.1f%% | Saving: %.1f%% (%.1fx)",
                  eval.activePixelRatio * 100.0f, eval.savedPercent, eval.speedupFactor);
    ImGui::ProgressBar(eval.activePixelRatio, ImVec2(-1.0f, 0.0f), overlayText);

    const auto& st = State::Instance();
    const float subSaved = std::clamp(st.dlssNrSubrectSavedPct.load(std::memory_order_relaxed), 0.0f, 100.0f);
    const uint32_t subW = st.dlssNrSubrectRoiWidth.load(std::memory_order_relaxed);
    const uint32_t subH = st.dlssNrSubrectRoiHeight.load(std::memory_order_relaxed);
    char subOverlay[96];
    std::snprintf(subOverlay, sizeof(subOverlay), "NGX Subrect Tensor Crop: -%.1f%% (%ux%u)", subSaved, subW, subH);
    ImGui::ProgressBar(subSaved * 0.01f, ImVec2(-1.0f, 0.0f), subOverlay);

    ImGui::TextDisabled("Aspect %.2f:1 | Edge OFF: %.0f%% W / %.0f%% H%s", eval.aspect, eval.edgeOffX, eval.edgeOffY,
                        eval.shouldBypass ? " | Status: Bypassed" : " | Status: Active");

    ImGui::PopID();
    ImGui::TreePop();
}

} // namespace DlssNr
