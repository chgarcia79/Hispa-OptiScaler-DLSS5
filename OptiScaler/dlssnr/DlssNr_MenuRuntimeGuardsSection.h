#pragma once

// Runtime guards OSD section for RTX 50 OTA override, UltraWide DLSS recovery, and Vulkan 617-621+ (v1.0.4-dev20).

#include <Config.h>
#include <State.h>
#include <imgui/imgui.h>

#include <algorithm>
#include <atomic>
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
inline void RenderRuntimeGuardsSection(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    ImGui::Spacing();
    if (ImGui::TreeNode("Guardas Runtime RTX 50 / UltraWide / Vulkan (dev20)"))
    {
        ImGui::PushID("DlssNrRuntimeGuards");

        bool ignoreOta = config->DlssGIgnoreDriverOtaOverride.value_or_default();
        if (ImGui::Checkbox("Ignore NVIDIA App OTA Override (SL_DLSS_OVERRIDE)", &ignoreOta))
            config->DlssGIgnoreDriverOtaOverride = ignoreOta;
        helpMarker("Bloquea overrides OTA del driver NVIDIA App (SL_DLSS_OVERRIDE) para preservar los presets locales.");

        bool autoSizeRec = config->DlssAutoSizeRecovery.value_or_default();
        if (ImGui::Checkbox("DLSS Auto-Size Recovery (UltraWide Cutscene -> Gameplay)", &autoSizeRec))
            config->DlssAutoSizeRecovery = autoSizeRec;
        helpMarker("Recupera automaticamente la resolucion 21:9/32:9 cuando DLSS queda atascado tras cinematicas 16:9.");

        bool vkDualLayer = config->VulkanDualLayerPresentHook.value_or_default();
        if (ImGui::Checkbox("Vulkan Dual-Layer Hook (617-621+)", &vkDualLayer))
            config->VulkanDualLayerPresentHook = vkDualLayer;
        helpMarker("Instala doble hook de Present Vulkan compatible con drivers NVIDIA 617-621+ y overlays externos.");

        bool passClicks = config->MenuPassClicksToGameWindow.value_or_default();
        if (ImGui::Checkbox("Pass Menu Clicks to Game Window", &passClicks))
            config->MenuPassClicksToGameWindow = passClicks;
        helpMarker("Reenvia los clics realizados fuera de ventanas ImGui a la ventana principal del juego.");

        int watchdogMs = std::clamp(config->VulkanMenuDrawWatchdogMs.value_or_default(), 200, 2000);
        bool edWatchdog = ImGui::SliderInt("Vulkan Menu Watchdog (200..2000 ms)", &watchdogMs, 200, 2000);
        ImGui::SameLine();
        if (ImGui::SmallButton("R##vk_watchdog_ms"))
        {
            watchdogMs = 500;
            edWatchdog = true;
        }
        if (edWatchdog)
            config->VulkanMenuDrawWatchdogMs = std::clamp(watchdogMs, 200, 2000);
        helpMarker("Auto-cierra el overlay Vulkan si ImGui deja de recibir draws durante este intervalo (defecto: 500 ms).");

        const auto& st = State::Instance();
        const uint32_t otaBlocked = st.dlssOtaOverrideBlockedCount.load(std::memory_order_relaxed);
        const uint32_t sizeRec = st.dlssSizeRecoveryCount.load(std::memory_order_relaxed);
        const bool vkDualActive = st.vulkanDualLayerHookActive.load(std::memory_order_relaxed);
        const uint32_t vkTrips = st.vulkanMenuWatchdogTrips.load(std::memory_order_relaxed);
        const bool xellSleep = st.xellNrFgPreInputSleepActive.load(std::memory_order_relaxed);
        const int xeMfgFrames = std::clamp(st.xeMfgOfferedMaxFrames.load(std::memory_order_relaxed), 1, 5);

        const int enabledGuards = (ignoreOta ? 1 : 0) + (autoSizeRec ? 1 : 0) + (vkDualLayer ? 1 : 0);
        const float healthFrac = static_cast<float>(enabledGuards) / 3.0f;
        char barOverlay[112] {};
        std::snprintf(barOverlay, sizeof(barOverlay), "Guardas activos: %d/3 | XeMFG Max: %dX | Watchdog: %ums",
                      enabledGuards, xeMfgFrames + 1, static_cast<unsigned>(watchdogMs));
        ImGui::ProgressBar(healthFrac, ImVec2(-1.0f, 0.0f), barOverlay);

        ImGui::TextWrapped(
            "OTA Blocked: %u | Size Recoveries: %u | Vulkan Dual-Layer: %s | Watchdog Trips: %u | XeLL Pre-Input Sleep: %s",
            otaBlocked, sizeRec, vkDualActive ? "ON" : "OFF", vkTrips, xellSleep ? "ON" : "OFF");

        ImGui::PopID();
        ImGui::TreePop();
    }
}

} // namespace DlssNr
