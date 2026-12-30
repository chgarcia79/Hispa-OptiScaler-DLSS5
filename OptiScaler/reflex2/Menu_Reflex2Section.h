#pragma once

// NVIDIA Reflex 2 Frame Warp v0.7.3 live OSD section (Carril A3 - HispaOptiScaler v1.0.4-dev21-dlss5).

#include <Config.h>
#include <low_latency/Reflex2Bridge.h>
#include <reflex2/types.h>
#include <imgui/imgui.h>

#include <algorithm>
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
inline void RenderReflex2Section(ConfigLike* config, HelpFn helpMarker)
{
    if (!config)
        return;

    ImGui::Spacing();
    if (ImGui::TreeNode("NVIDIA Reflex 2 Frame Warp (v0.7.3 - D3D12)"))
    {
        ImGui::PushID("Reflex2FrameWarpSection");

        const bool dllAvailable = Reflex2Bridge::IsRuntimeAvailable();
        bool enabled = config->Reflex2Enabled.value_or_default();
        if (!dllAvailable && enabled)
        {
            enabled = false;
            config->Reflex2Enabled = false;
            Reflex2Bridge::SetEnabledHint(false);
        }

        const auto st = Reflex2Bridge::GetStatus();

        if (!dllAvailable)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.18f, 1.0f));
            ImGui::TextWrapped("Estado: %s — Coloca nvngx_latewarp.dll junto al EXE del juego u OptiScaler.dll.",
                               Reflex2Bridge::GetStatusBanner());
            ImGui::PopStyleColor();
            if (ImGui::SmallButton("Reescanear nvngx_latewarp.dll"))
                Reflex2Bridge::RefreshRuntimeAvailability();
        }
        else if (!enabled)
        {
            ImGui::TextDisabled("Estado: Desactivado (0 coste CPU/GPU/VRAM, 0 hilos Raw Input).");
        }
        else if (Reflex2Bridge::IsWaitingForNgx() || !st.ngxReady)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.18f, 1.0f));
            ImGui::TextWrapped("Estado: %s",
                               st.statusText.empty() ? Reflex2Bridge::GetStatusBanner() : st.statusText.c_str());
            ImGui::PopStyleColor();
            if (!Reflex2Bridge::IsWaitingForNgx() && ImGui::SmallButton("Reintentar NGX"))
                Reflex2Bridge::RetryInit();
        }
        else
        {
            const char* camModeStr = st.usingUniversalCamera ? "Universal MV" : "Streamline";
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.48f, 1.0f),
                               "Estado: Activo (%ux%u, %s, FG %ux) | Warped: %llu | Omitidos: %llu",
                               st.outputWidth, st.outputHeight, camModeStr, st.detectedFgMultiplier,
                               static_cast<unsigned long long>(st.warpedFrames),
                               static_cast<unsigned long long>(st.skippedFrames));

            const float nativeMs = std::max(st.nativeTurnLatencyMs, 0.1f);
            const float turnMs = std::clamp(st.turnLatencyMs, 0.0f, nativeMs);
            const float savedFrac = (st.nativeTurnLatencyMs > 0.1f)
                                        ? std::clamp(1.0f - (turnMs / nativeMs), 0.0f, 1.0f)
                                        : 0.0f;
            char latOverlay[128] {};
            std::snprintf(latOverlay, sizeof(latOverlay),
                          "Turn-to-GPU: %.1f ms (Nativo: %.1f ms | Ahorro: -%.1f ms)",
                          st.turnLatencyMs, st.nativeTurnLatencyMs,
                          std::max(0.0f, st.nativeTurnLatencyMs - st.turnLatencyMs));
            ImGui::ProgressBar(savedFrac, ImVec2(-1.0f, 0.0f), latOverlay);
        }

        ImGui::BeginDisabled(!dllAvailable);
        if (ImGui::Checkbox("Activar Reflex 2 Frame Warp (Enabled)", &enabled))
        {
            config->Reflex2Enabled = enabled;
            Reflex2Bridge::SetEnabledHint(enabled);
        }
        ImGui::EndDisabled();
        helpMarker("Reproyecta el backbuffer D3D12 justo antes de Present con la rotacion mas reciente del raton.\n"
                   "Requiere nvngx_latewarp.dll. Por defecto apagado (0 overhead).");

        ImGui::BeginDisabled(!dllAvailable);

        static constexpr const char* kCamSources[] = { "Auto (Streamline -> Universal)", "Streamline", "Universal (MV)" };
        int camSource = std::clamp(config->Reflex2CameraSource.value_or_default(), 0, 2);
        if (ImGui::Combo("CameraSource", &camSource, kCamSources, IM_ARRAYSIZE(kCamSources)))
            config->Reflex2CameraSource = camSource;
        helpMarker("Auto usa poses exactas de Streamline si existen y cae a Universal (8x8 MV Probe) en juegos sin SL.");

        float drawAhead = std::clamp(config->Reflex2DrawAhead.value_or_default(), 0.0f, 1.0f);
        bool edDrawAhead = ImGui::SliderFloat("DrawAhead (0.0..1.0)", &drawAhead, 0.0f, 1.0f, "%.2f");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##r2_draw_ahead"))
        {
            drawAhead = 0.0f;
            edDrawAhead = true;
        }
        if (edDrawAhead)
            config->Reflex2DrawAhead = std::clamp(drawAhead, 0.0f, 1.0f);
        helpMarker("Predictor cinematico de velocidad/frenada sobre Raw Input (solo recomendado en single-player offline).");

        float gunMeters = std::clamp(config->Reflex2FirstPersonGunMaskMeters.value_or_default(), 0.0f, 2.0f);
        bool edGun = ImGui::SliderFloat("FirstPersonGunMaskMeters", &gunMeters, 0.0f, 2.0f, "%.2f m");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##r2_gun_mask"))
        {
            gunMeters = 0.75f;
            edGun = true;
        }
        if (edGun)
            config->Reflex2FirstPersonGunMaskMeters = std::clamp(gunMeters, 0.0f, 2.0f);
        helpMarker("Mascara de profundidad para armas/manos en 1a persona (0.0 desactiva, defecto 0.75 m).");

        bool thirdPerson = config->Reflex2ThirdPersonCharMask.value_or_default();
        if (ImGui::Checkbox("ThirdPersonCharMask", &thirdPerson))
            config->Reflex2ThirdPersonCharMask = thirdPerson;
        helpMarker("Protege al personaje en 3a persona estimando distancia de pivote orbital + mascara residual MV.");

        ImGui::SameLine();
        bool autoHud = config->Reflex2AutoStaticHud.value_or_default();
        if (ImGui::Checkbox("AutoStaticHud", &autoHud))
            config->Reflex2AutoStaticHud = autoHud;
        helpMarker("Bloquea temporalmente el HUD estatico en 1x cuando el juego no entrega buffer HUD-less.");

        int mirrorPad = std::clamp(config->Reflex2MirrorEdgePadPx.value_or_default(), 0, 128);
        bool edPad = ImGui::SliderInt("MirrorEdgePadPx (0..128)", &mirrorPad, 0, 128, "%d px");
        ImGui::SameLine();
        if (ImGui::SmallButton("R##r2_mirror_pad"))
        {
            mirrorPad = 0;
            edPad = true;
        }
        if (edPad)
            config->Reflex2MirrorEdgePadPx = std::clamp((mirrorPad + 4) & ~7, 0, 128);
        helpMarker("Relleno especular de bordes (multiplos de 8 px) para evitar franjas vacias en giros rapidos.");

        static constexpr const char* kFgTiming[] = { "Auto", "Original (Burst)", "Spaced (Live)" };
        int fgTiming = std::clamp(config->Reflex2FgTimingMode.value_or_default(), 0, 2);
        if (ImGui::Combo("FgTimingMode", &fgTiming, kFgTiming, IM_ARRAYSIZE(kFgTiming)))
            config->Reflex2FgTimingMode = fgTiming;
        helpMarker("Modo de cadencia cuando Frame Generation 2x/3x/4x esta activo.");

        ImGui::EndDisabled();
        ImGui::PopID();
        ImGui::TreePop();
    }
}

} // namespace DlssNr
