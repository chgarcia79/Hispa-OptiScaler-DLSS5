#include "pch.h"
#include "DlssNrFeature_Vk.h"

#include <Config.h>
#include <State.h>
#include <menu/menu_common.h>

#include "DlssNr.h"
#include "DlssNr_DriverGate.h"
#include "DlssNr_ExposureScan.h"
#include "DlssNr_MenuImageAdjustSection.h"
#include "DlssNr_MenuDepthFadeSection.h"
#include "DlssNr_MenuStabilitySection.h"
#include "DlssNr_MenuNvfp4Section.h"
#include "DlssNr_MenuFoveation3ZoneSection.h"
#include "DlssNr_MenuPerPassScalingSection.h"
#include "DlssNr_MenuAnamorphicResolveSection.h"
#include "DlssNr_MenuDynamicGovernorSection.h"
#include "DlssNr_MenuDirectSrSection.h"
#include "DlssNr_MenuWeightsCompareSection.h"
#include "DlssNr_MenuPresetsCalibrateSection.h"
#include "DlssNr_MenuPassShortcutsSection.h"
#include "DlssNr_MenuDiagnosticsSection.h"
#include "DlssNr_MenuExposureGuardSection.h"
#include "DlssNr_MenuRuntimeGuardsSection.h"
#include "DlssNr_MenuLowLatencySection.h"
#include "DlssNr_MenuStuttometerSection.h"
#include <reflex2/Menu_Reflex2Section.h>
#include "DlssNr_ModelParameters.h"
#include "DlssNr_SteadyValue.h"

#include <imgui/imgui.h>

#include <string>
#include <unordered_map>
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

// The "(?)" marker every control carries, matching the rest of the menu.
static void HelpMarker(const char* tip)
{
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");

    if (ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
        ImGui::TextUnformatted(tip);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// A slider that only writes its value when the handle is released.
//
// Some controls -- intensity, the structure and tone strengths -- are read by the model once, when
// the feature is built, so changing one rebuilds the whole feature. Writing on every pixel of a drag
// meant a rebuild per frame, felt as the picture hitching while you scrub. The slider still tracks
// live under the cursor; only the commit that triggers the rebuild waits for release. Cheap controls
// that are just shader constants (detail, colour, paper white) do not use this -- they can afford to
// apply live.
static bool DeferredSlider(const char* label, CustomOptional<float>* opt, float mn, float mx,
                           float def, const char* fmt = "%.2f")
{
    static std::unordered_map<std::string, float> pending;

    auto it = pending.find(label);
    float value = it != pending.end() ? it->second : opt->value_or_default();
    bool changed = false;

    if (ImGui::SliderFloat(label, &value, mn, mx, fmt))
        pending[label] = value;

    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        auto committed = pending.find(label);

        if (committed != pending.end())
        {
            *opt = std::clamp(committed->second, mn, mx);
            pending.erase(committed);
            changed = true;
        }
    }

    ImGui::SameLine();

    const std::string resetId = std::string("Reset##") + label;
    if (ImGui::SmallButton(resetId.c_str()))
    {
        *opt = def;
        pending.erase(std::string(label));   // drop any in-flight drag so the reset actually sticks
        changed = true;
    }

    return changed;
}

void RenderMenu(Config* config, float menuResScale)
{

    // DLSS Neural Rendering -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("DLSS 5 - Neural Rendering (HispaGameControl)"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        const bool driverBlocked = DlssNr::DriverGate::Blocked();
        const bool gameNativeRunning = DlssNr::GameNr::IsGameNativeNrRunning();
        RenderGameNativeNrBanner();

        bool enabled = config->DlssNrEnabled.value_or_default();
        ImGui::BeginDisabled((driverBlocked && !enabled) || gameNativeRunning);
        if (ImGui::Checkbox("Activar Neural Rendering (DLSS 5)", &enabled))
            config->DlssNrEnabled = enabled;
        ImGui::EndDisabled();

        HelpMarker("Sintetiza microdetalle y reconstruccion neuronal en la salida del escalador,\n"
                   "antes de la generacion de fotogramas.\n\n"
                   "Requiere dos archivos junto a OptiScaler:\n"
                   "  nvngx_dlssnr.dll       Modelo de NVIDIA (~165 MB)\n"
                   "  nvngx.dll_dlssnr.dll   Forwarder puente (~108 KB)");

        if (driverBlocked)
        {
            const std::string gateMsg = DlssNr::DriverGate::BlockedMessage(DlssNr::DriverGate::DetectedVersion());
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", gateMsg.c_str());
        }
        else if (enabled && State::Instance().activeFgOutput == FGOutput::DLSSG)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f),
                               "DLSS-G activo: Neural Rendering procesa el fotograma antes de Frame Generation.");
        }

        ImGui::TextDisabled("Se puede activar/desactivar con tecla en Keybinds (\"Neural Rendering\").");

        if (const auto quickPresets = Presets::List(); !quickPresets.empty())
        {
            static int quickIdx = 0;
            if (quickIdx >= static_cast<int>(quickPresets.size()))
                quickIdx = 0;
            std::vector<const char*> qNames;
            qNames.reserve(quickPresets.size());
            for (const auto& s : quickPresets)
                qNames.push_back(s.c_str());
            ImGui::SetNextItemWidth(220.0f);
            ImGui::Combo("##QuickPresetTop", &quickIdx, qNames.data(), static_cast<int>(qNames.size()));
            ImGui::SameLine();
            if (ImGui::SmallButton("Cargar Preset##Top"))
                Presets::Load(quickPresets[static_cast<size_t>(quickIdx)], *config);
        }

        bool applyModel = config->DlssNrApplyModel.value_or_default();
        if (ImGui::Checkbox("Aplicar modelo de IA (Neural Model)", &applyModel))
            config->DlssNrApplyModel = applyModel;

        HelpMarker("Aplica la edicion del modelo neuronal sobre la imagen.\n"
                   "Desactivado muestra la imagen limpia del escalador sin pausar el modelo,\n"
                   "ideal para usarlo junto a Congelar fotograma.");

        bool reserveAtStart = config->DlssNrReserveAtStart.value_or_default();
        if (ImGui::Checkbox("Reserve NR Network at Startup", &reserveAtStart))
            config->DlssNrReserveAtStart = reserveAtStart;
        HelpMarker("Cuando esta desactivado (defecto recomendado), espera a que la resolucion de render/trabajo\n"
                   "del escalador se estabilice antes de alojar la red neuronal en VRAM, evitando construirla\n"
                   "primero a tamano pantalla y reconstruirla despues a tamano render.");

        // Either backend. The two keep separate state, and on a native Vulkan game the D3D12 side
        // is never touched -- so asking only that one reports "waiting for the upscaler" over a pass
        // that is demonstrably running.
        const bool vulkan = DlssNr::IsRunningVk();

        // Turning the pass off does not release the model, so the feature handle stays alive and
        // IsRunning keeps answering yes. Reporting a cost from that was wrong in the way that matters
        // most: the toggle is how anyone A/Bs this, so the one moment the number is read is the one
        // moment it describes the frame before last.
        if (!enabled)
        {
            ImGui::TextDisabled("Off. The model stays loaded, so turning this back on is immediate.");
        }
        else if (!DlssNr::IsRunning() && !vulkan)
        {
            const char* reason = DlssNr::FailureReason();

            if (reason[0] != 0)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "Off for this session: %s.", reason);
                ImGui::SameLine();

                if (ImGui::SmallButton("Retry"))
                    DlssNr::RetryAfterFailure();
            }
            else if (enabled)
                ImGui::TextUnformatted("Waiting for the upscaler to run.");
        }
        else
        {
            // The cost belongs here rather than only in the upscaler's breakdown: that tooltip needs
            // OptiScaler's own upscaler to have run, and with native DLSS passing through there is
            // nothing in it to hang this off.
            // Either backend's timer. They measure the same thing by different means, and only one
            // of them is running.
            static DlssNr::SteadyValue s_steadyGpuMs;
            const auto rawMs = vulkan ? DlssNr::LastGpuTimeVk() : DlssNr::LastGpuTime();
            const auto ms = s_steadyGpuMs.UpdateOptional(rawMs, config->DlssNrSteadyTimerMs.value_or_default());

            // With "Apply the model" off the pass STILL RUNS (so Hold-frame A/B can toggle its edit on
            // a frozen frame) -- it only outputs the clean frame. So the cost is real, and saying so
            // stops the reading looking like a bug. Enable Neural Rendering off is what zeroes it.
            const char* runSuffix =
                !config->DlssNrApplyModel.value_or_default() ? "  (model running, edit hidden)" : "";

            if (ms.has_value())
                ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1.0f), "Running%s - %.2f ms per frame%s",
                                   vulkan ? " natively on Vulkan" : "", ms.value(), runSuffix);
            else if (vulkan)
                // Measured but not yet read: the first few frames are still in the query ring.
                ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1.0f), "Running natively on Vulkan - %llu frames%s",
                                   DlssNr::FramesVk(), runSuffix);
            else
                ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1.0f), "Running.%s", runSuffix);

            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("The whole pass: the staging copies and the resolve as well as the"
                                  "\nmodel. Timing only the model would flatter the number."
                                  "\n\nCompare it against the frame time at the bottom of this window to"
                                  "\nsee what it is costing you.");
        }

        RenderDx12StabilityTelemetry(vulkan);

        ImGui::Spacing();
        ImGui::PushItemWidth(220.0f * menuResScale);

        // Any percentage, rather than a handful of steps somebody chose in advance. The lower bound
        // is 25%: below that the model is working on so little of the picture that its answer no
        // longer survives being enlarged onto it.
        // Applied when the handle is let go, not while it is moving.
        //
        // Every distinct value here is a different working size, and a different working size tears
        // down the scratch textures and rebuilds the model. Writing it on each pixel of a drag meant
        // dozens of rebuilds in a second, which is felt as the whole frame hitching. The slider still
        // reads live; only the commit waits.
        static int pendingScale = -1;

        int scalePercent = pendingScale >= 0
                               ? pendingScale
                               : (int) lroundf(config->DlssNrWorkingScale.value_or_default() * 100.0f);

        if (ImGui::SliderInt("Resolucion del modelo IA", &scalePercent, 25, 200, "%d%%"))
            pendingScale = scalePercent;

        if (ImGui::IsItemDeactivatedAfterEdit() && pendingScale >= 0)
        {
            config->DlssNrWorkingScale = std::clamp(pendingScale, 25, 200) / 100.0f;
            pendingScale = -1;
        }

        if (scalePercent > 100)
            ImGui::TextDisabled("Supersampling Neuronal %.2fx: el modelo opera por ENCIMA de nativo,\n"
                                "luego se reescala con filtro. Maxima nitidez en RTX 5090.",
                                scalePercent / 100.0f);

        if (scalePercent > 100)
        {
            static const char* dsNames[] = { "FSR1", "Bicubic", "Catmull-Rom", "Lanczos2",
                                             "Lanczos3", "Kaiser2", "Kaiser3", "MAGIC" };
            int ds = (int) config->DlssNrScalingDownscaler.value_or_default();
            if (ds < 0 || ds >= IM_ARRAYSIZE(dsNames))
                ds = (int) Scaler::Lanczos3;

            if (ImGui::Combo("Filtro de Reescalado (Downscaler NR)", &ds, dsNames, IM_ARRAYSIZE(dsNames)))
                config->DlssNrScalingDownscaler = (Scaler) ds;

            HelpMarker("Filtro que promedia la respuesta del modelo por encima de nativo a la resolucion de pantalla.\n"
                       "Lanczos3 y Kaiser3 mantienen la maxima nitidez y detalle fino sin artefactos.");
        }

        HelpMarker("What fraction of the frame the model works at. Cost falls with the square of"
                       "\nthis, so half resolution is roughly a quarter of the time."
                       "\n\nThe frame is never reduced. Only the model's contribution is computed small"
                       "\nand enlarged, so the picture underneath is untouched whatever this says."
                       "\n\nWhat it trades: the shading the model adds is broad and survives enlargement;"
                       "\nthe fine structure it synthesises does not, and softens. Worth having when the"
                       "\npass costs more than you want to pay for the detail it returns."
                       "\n\nThe frame itself stays at full detail whatever this says -- only the"
                       "\nmodel's own work is done small.");

        // Meaningful only when the model runs BELOW the frame's size. At 100% -- and above, where
        // supersampling composites its down-legged answer at native -- the residual collapses to the
        // model's own picture and the two modes are identical, so the control says so by going grey.
        {
            const bool reduced = config->DlssNrWorkingScale.value_or_default() < 0.999f;

            if (!reduced)
                ImGui::BeginDisabled();

            static const char* enlargeNames[] = { "Classic", "Matched residual" };
            int enlarge = config->DlssNrTransfer.value_or_default() == 1 ? 1 : 0;

            if (ImGui::Combo("Enlargement", &enlarge, enlargeNames, IM_ARRAYSIZE(enlargeNames)))
                config->DlssNrTransfer = (uint32_t) enlarge;

            if (!reduced)
                ImGui::EndDisabled();

            HelpMarker("How the model's work is brought back up when it ran below the frame's size."
                       "\n\nClassic composes the model's small picture directly against the full-size"
                       "\nframe. Those two disagree by the shrink's blur as well as by the model's edit,"
                       "\nand the composition cannot tell them apart -- it reads the blur as brightness"
                       "\nthe frame has and the model never saw. The lower the model resolution the"
                       "\nlarger that error, and it is the colour shift that shows up at 50%."
                       "\n\nMatched residual carries up only the model's difference and lays it on the"
                       "\nframe's own proxy, so both pictures being compared are full size and the only"
                       "\nthing that came from the small raster is the edit itself."
                       "\n\nNo effect at 100% or above: there is no residual to carry and the two are"
                       "\nidentical (supersampling brings its answer down to frame size before this)."
                       "\n\nFrom hhkbble's multi-pass work on this fork.");
        }

        ImGui::SeparatorText("Fuerza e Intensidad");

        float transfer = config->DlssNrTransferStrength.value_or_default();
        if (ImGui::SliderFloat("Fuerza de detalle (Detail)", &transfer, 0.0f, 2.0f, "%.2f"))
            config->DlssNrTransferStrength = transfer;

        ImGui::SameLine();
        if (ImGui::SmallButton("Reset##detail"))
            config->DlssNrTransferStrength = 1.0f;

        HelpMarker("Cuanto se acerca el fotograma a la salida del modelo de IA.\n"
                   "0 = Mantiene la salida exacta del escalador.\n"
                   "1 = Imagen procesada por la red neuronal al 100%.\n"
                   "> 1 = Acentua el efecto de la IA.");

        float colour = config->DlssNrColourStrength.value_or_default();
        if (ImGui::SliderFloat("Fuerza de color (Colour)", &colour, 0.0f, 4.0f, "%.2f"))
            config->DlssNrColourStrength = colour;

        ImGui::SameLine();
        if (ImGui::SmallButton("Reset##colour"))
            config->DlssNrColourStrength = 1.0f;

        HelpMarker("Intensidad del color aportado por el modelo neuronal.\n"
                   "0 = Mantiene exactamente el tono y tono original del juego.\n"
                   "1 = Color de la red neuronal adaptado.\n"
                   "> 1 = Mayor saturacion y viveza en altas luces.");

        static const char* reversibleNames[] = { "Desactivado (Soft knee)", "Neutwo proxy + compuesto",
                                                 "Neutwo proxy + reemplazo", "Proxy Hibrido + compuesto (Recomendado)",
                                                 "Proxy Hibrido + reemplazo" };
        int reversible = (int) config->DlssNrReversibleMode.value_or_default();
        if (reversible < 0 || reversible > 4)
            reversible = 0;
        if (ImGui::Combo("Proxy Reversible HDR (Anti-quemado)", &reversible, reversibleNames,
                         IM_ARRAYSIZE(reversibleNames)))
            config->DlssNrReversibleMode = (uint32_t) reversible;

        HelpMarker("Controla como se alimentan las luces altas a la red neuronal.\n"
                   "Proxy Hibrido + compuesto evita que los neones o reflejos brillantes\n"
                   "se quemen o salgan en blanco y negro sin alterar los tonos medios.");

        ImGui::SeparatorText("Modelo Neuronal IA");

        ImGui::TextUnformatted("Se aplica al compilar el modelo de IA en GPU.");

        RenderNvfp4PresetSelector(config, HelpMarker);

        // HelpMarker for v310.9.16.0 presets rendered above.

        static const char* nrStyleNames[] = { "Estandar (Standard)", "Natural", "Cinematografico (Cinematic)" };
        int style = (int) config->DlssNrStyle.value_or_default();

        if (style > 2)
            style = 2;

        if (ImGui::Combo("Estilo visual (Style)", &style, nrStyleNames, IM_ARRAYSIZE(nrStyleNames)))
            config->DlssNrStyle = (uint32_t) style;

        int modelPasses = (int) std::clamp(config->DlssNrPasses.value_or_default(), 1u, 10u);
        if (ImGui::SliderInt("Pasadas del modelo IA (1..10)", &modelPasses, 1, 10))
            config->DlssNrPasses = (uint32_t) std::clamp(modelPasses, 1, 10);
        HelpMarker("Ejecuta de 1 a 10 pasadas secuenciales del modelo neuronal DLSS 5.\n"
                   "Cada pasada adicional puede heredar el Preset/Estilo de la Pasada 1 o usar uno propio.");

        if (config->DlssNrPasses.value_or_default() > 1 && ImGui::TreeNode("Overrides por Pasada (Pasadas 2..10)"))
        {
            static const char* passPresetNames[] = {
                "Auto (Heredar Pasada 1)",
                "Quality (Honest Tench)",
                "Performance (Small FP8, +40% FPS)"
            };
            static const char* passStyleNames[] = {
                "Auto (Heredar Pasada 1)",
                "Estandar (Standard)",
                "Natural",
                "Cinematografico (Cinematic)"
            };
            CustomOptional<uint32_t>* const passPresets[9] = {
                &config->DlssNrPass2Preset, &config->DlssNrPass3Preset, &config->DlssNrPass4Preset,
                &config->DlssNrPass5Preset, &config->DlssNrPass6Preset, &config->DlssNrPass7Preset,
                &config->DlssNrPass8Preset, &config->DlssNrPass9Preset, &config->DlssNrPass10Preset
            };
            CustomOptional<uint32_t>* const passStyles[9] = {
                &config->DlssNrPass2Style, &config->DlssNrPass3Style, &config->DlssNrPass4Style,
                &config->DlssNrPass5Style, &config->DlssNrPass6Style, &config->DlssNrPass7Style,
                &config->DlssNrPass8Style, &config->DlssNrPass9Style, &config->DlssNrPass10Style
            };
            const uint32_t totalPasses = std::clamp(config->DlssNrPasses.value_or_default(), 1u, 10u);
            for (uint32_t passNum = 2; passNum <= totalPasses; ++passNum)
            {
                char presetLabel[48];
                char styleLabel[48];
                std::snprintf(presetLabel, sizeof(presetLabel), "Pasada %u - Preset IA", passNum);
                std::snprintf(styleLabel, sizeof(styleLabel), "Pasada %u - Estilo", passNum);

                auto* presetOpt = passPresets[passNum - 2];
                RenderNvfp4PassPresetCombo(presetLabel, config, passNum - 2, presetOpt);

                auto* styleOpt = passStyles[passNum - 2];
                int pStyle = (int) std::min(styleOpt->value_or_default(), 3u);
                if (ImGui::Combo(styleLabel, &pStyle, passStyleNames, IM_ARRAYSIZE(passStyleNames)))
                    *styleOpt = (uint32_t) pStyle;
            }
            ImGui::TreePop();
        }
        if (false)
            config->DlssNrStyle = (uint32_t) style;

        HelpMarker("The model's own processing profiles."
                   "\n\nDefault (standard): the strongest. Boosts local contrast and deepens"
                   "\nlighting, and can oversaturate or look stylised -- most of what reads as"
                   "\n'the model changed my game's look' is this profile."
                   "\n\nNatural: the same detail work with a gentler hand. Keeps skin tones and"
                   "\ntonal balance closer to what the game rendered."
                   "\n\nCinematic: tones down the shine and over-processing for a film-like look."
                   "\n\nRead when the model is built, so a change rebuilds it after a moment. The"
                   "\nnames come from community testing; NVIDIA ships no names in the binaries.");

        DeferredSlider("Intensity", &config->DlssNrIntensity, 0.0f, 2.0f, 1.0f);

        HelpMarker("The model's own strength control, applied inside it. Distinct from detail"
                       "\nstrength above, which scales the result afterwards.");

        DeferredSlider("Local structure", &config->DlssNrLocalStructure, 0.0f, 2.0f, 1.0f);

        DeferredSlider("Local tone", &config->DlssNrLocalTone, 0.0f, 2.0f, 1.0f);


        DeferredSlider("Skin structure", &config->DlssNrSkinStructure, -1.0f, 2.0f, -1.0f);

        HelpMarker("-1 means follow local structure, and is the model's own default -- it is not a"
                       "\nstrength of zero. 0 and above set skin independently of the rest of the frame.");

        bool autoMask = config->DlssNrAutoMask.value_or_default();
        if (ImGui::Checkbox("Auto skin mask", &autoMask))
            config->DlssNrAutoMask = autoMask;

        HelpMarker("Lets the model find skin itself rather than treating the frame uniformly.");

        const unsigned int curPass1Preset = (unsigned int) config->DlssNrPreset.value_or_default();
        const bool pass1External = DlssNr::Nvfp4::UsesNativeHost(curPass1Preset) ||
                                   State::Instance().dlssNrPass1UsesExternalEngine.load(std::memory_order_relaxed);
        const bool canReadSkin = DlssNr::SupportsReadSkinFromModel(!vulkan, pass1External);
        bool readSkin = config->DlssNrReadSkinFromModel.value_or_default();
        ImGui::BeginDisabled(!canReadSkin && !readSkin);
        if (ImGui::Checkbox("Read skin from the model", &readSkin))
            config->DlssNrReadSkinFromModel = readSkin;
        ImGui::EndDisabled();
        HelpMarker("Lee la mascara interna de piel generada por la red neuronal de NVIDIA (DLSS 5 DX12)\n"
                   "en lugar de usar una heuristica de color externa.");
        const bool startedReadSkin = State::Instance().dlssNrReadSkinObserved.load(std::memory_order_relaxed)
                                         ? State::Instance().dlssNrStartedWithReadSkinFromModel.load(std::memory_order_relaxed)
                                         : readSkin;
        const char* skinNotice = DlssNr::ReadSkinFromModelNotice(readSkin, startedReadSkin, !vulkan, pass1External);
        if (skinNotice != nullptr && skinNotice[0] != '\0')
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "  %s", skinNotice);

        bool matchGuides = config->DlssNrMatchGuides.value_or_default();
        if (ImGui::Checkbox("Ajustar guias Depth/Motion a escala interna (MatchGuides DX12)", &matchGuides))
            config->DlssNrMatchGuides = matchGuides;
        HelpMarker("Reescala Depth (R32F) y Motion Vectors (RG32F) con muestreo nearest-point a la resolucion\n"
                   "de trabajo del modelo para alinear los bordes con el color de entrada.");

        bool renderMotionScale = config->DlssNrRenderMotionScale.value_or_default();
        if (ImGui::Checkbox("Escala precisa de vectores de movimiento (RenderMotionScale)", &renderMotionScale))
            config->DlssNrRenderMotionScale = renderMotionScale;
        HelpMarker("Convierte MVScale respecto al subrect de renderizado real o resolucion de salida del escalador.");

        ImGui::SeparatorText("Colour");

        ImGui::TextDisabled("The model was trained on finished, sRGB-encoded frames. The upscaler's\n"
                            "output is not one: it is linear and open-ended. These decide how it is\n"
                            "mapped into something the model recognises. A frame the game reports as\n"
                            "already tone-mapped is passed over untouched and none of this applies.");

        {
        // Logarithmic, because the useful range is not linear. A quarter to 240: the low end because
        // a frame the game already tone mapped wants roughly 1, the high end because there is no
        // principled ceiling -- this is a divisor on an open-ended linear buffer, and how far up a
        // given game needs to go is a property of that game's exposure, not of anything we can bound.
        // One tester was still improving at 100. A linear slider over that span would spend nine
        // tenths of its travel on values nobody needs and never reach the ones they do.
        // One dropdown, because there is one answer.
        //
        // This was two checkboxes that could both be on, and every attempt to stop that was a patch
        // on a shape that should not have existed. Greying deadlocked -- each disabled the other, so
        // once both were set the only way out was a button the notice never mentioned. Clearing
        // worked but silently undid a setting somebody had made. Both were ways to stop an illegal
        // state being REACHED; a single choice cannot reach it, because there is only one value to
        // be in.
        //
        // Each option also says whether it can actually do anything in THIS game, in colour, so the
        // choice is made on what is available rather than on what sounds best.
        {
            const auto ex = DlssNr::GameExposureStatus();
            const bool vk = DlssNr::IsRunningVk();
            const bool haveExposure = vk ? DlssNr::ExposureOfferedVk() : ex.everOffered;

            const float anchorNow = DlssNr::ExposureScan::BestValue();
            const bool haveAnchor = !DlssNr::ExposureScan::Anchors().empty();

            static const char* sourceNames[] = { "Paper white only", "The game's own exposure",
                                                 "A buffer the scan found" };

            int source = (int) config->DlssNrWhitePointSource.value_or_default();

            if (source < 0 || source > 2)
                source = 0;

            if (ImGui::Combo("White point from", &source, sourceNames, IM_ARRAYSIZE(sourceNames)))
            {
                config->DlssNrWhitePointSource = (uint32_t) source;

                // Nothing else to set. The scan asks the source whether it is wanted, so choosing
                // it here is the whole of switching it on -- there is no second flag to keep in
                // step, and so no way for the two to disagree.
            }

            HelpMarker("Where the number that divides the frame comes from."
                           "\n\nPaper white only -- the slider below and nothing else. Right for a"
                           "\ngame whose exposure never moves, wrong the moment it does: one"
                           "\nconstant cannot serve a cave and a field."
                           "\n\nThe game's own exposure -- read from the texture the game hands"
                           "\nthe upscaler. The best source there is, because it is decided"
                           "\nupstream and nothing this pass does can move it. Not every game"
                           "\nsupplies one."
                           "\n\nA buffer the scan found -- for games that compute an exposure and"
                           "\nnever pass it on. A GUESS: candidates are matched by shape, and in"
                           "\nGTA V the best one tracks the real exposure but at its own scale,"
                           "\nwhich the anchor's ratio cancels. Needs anchoring once, and checking"
                           "\nafterwards.");

            // Availability, in colour, for the option currently chosen.
            if (source == 1)
            {
                if (!vk && ex.seenFrames == 0)
                    ImGui::TextDisabled("Waiting for a frame...");
                else if (!haveExposure)
                    ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                       "This game supplies no exposure -- paper white is in use. Try "
                                       "the scan instead.");
                else if (vk)
                    ImGui::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                                       "This game supplies an exposure and it is being read.");
                else if (ex.exposure > 1e-6f)
                {
                    const float trim =
                        std::clamp(config->DlssNrWhitePointTrim.value_or_default(), 0.25f, 4.0f);
                    ImGui::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                                       "Game exposure %.4f  ->  white point %.2f%s", ex.exposure,
                                       ex.preExposure / ex.exposure * trim,
                                       ex.offeredNow ? "" : "  (held: absent this frame)");
                }
                else
                    ImGui::TextDisabled("Reading the exposure...");
            }
            else if (source == 2)
            {
                // "Nothing found" and "found several, none of them moving" are different states,
                // and this said the first for both. In GTA V the log carried eight candidates while
                // the panel claimed there were none, which reads as the scan being broken when what
                // it actually needs is for the light to change.
                if (anchorNow <= 0.0f)
                {
                    const unsigned int watching = (unsigned int) DlssNr::ExposureScan::Report().size();

                    if (watching == 0)
                        ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                           "Nothing in this game is shaped like an exposure.");
                    else
                        ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                           "Watching %u, none moving yet -- go between light and shade.",
                                           watching);
                }
                else if (!haveAnchor)
                    ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                       "Found one. Set paper white below until the picture looks "
                                       "right, then press Anchor here.");
                // Once anchored, the scan -> white point readout sits above the sliders below; it is
                // not repeated up here.
            }
            else if (haveExposure)
            {
                ImGui::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                                   "This game supplies an exposure -- the option above would use it.");
            }
        }






        // A measured suggestion for paper white used to sit here and has been withdrawn.
        //
        // It took the 90th percentile of per-tile peak luminance from the untouched frame, which is a
        // statement about scene content rather than about the buffer's scale. In Nioh 3, where the
        // right answer is about 240, it offered 8 -- because most tiles are shadow and the percentile
        // sits wherever most tiles are. The guard meant to catch that compared each tile against the
        // frame's own brightest, which is scale-free and therefore passes on a black screen: the same
        // relative-threshold mistake the white point meter was removed for, made a second time.
        //
        // A wrong number offered confidently is worse than no number, so nothing is offered. What
        // replaces it has to be a measurement of the game's own exposure rather than of its scenery:
        // the exposure texture where a game supplies one, and otherwise the ratio between the
        // scene-referred buffer and the finished frame, which is that exposure by definition.

        // Two controls, not one control with two meanings.
        //
        // These are different quantities. The manual path wants an absolute divisor on an open-ended
        // linear buffer -- Nioh 3 needs about 240 -- and the exposure path wants a multiplier on a
        // number the game already supplied, where 1 is correct and anything far from it says the read
        // is wrong rather than that somebody prefers it.
        //
        // They used to share one stored value, narrowed to 0.25..4 when the toggle was on. That kept
        // a ruinous value unreachable but left two worse problems: moving the slider in one mode
        // silently destroyed the number found in the other, and there was no way back to "just take
        // the game's answer" short of knowing that the number for it was 1. Separate values fix both.
        // Switching modes is now non-destructive in both directions.
        // The trim belongs to both automatic sources, since both end in "the game's number times a
        // little". Only the manual source gets the absolute slider.
        // One slider per source, each remembering its own number.
        //
        // A trim on the game's exposure and a trim on a buffer the scan found are trims on different
        // things, and a value found against one means nothing against the other. Sharing them meant
        // changing source silently carried a number across, so a picture that had been tuned came
        // back wrong for a reason nothing on screen explained.
        //
        // The scan before it is anchored is the exception, and it has to be: anchoring captures an
        // absolute white point, so there must be an absolute slider to set. Showing a trim there
        // asked people to "set paper white below" next to a control that was not paper white.
        const int wpSource = (int) config->DlssNrWhitePointSource.value_or_default();

        // Which anchor row the paper-white slider edits, or -1 for the live unanchored point. Menu-
        // local and not persisted; the anchor block below sets it when a row is clicked. Declared
        // here because both the slider (this block) and the table (below) read it in the same frame.
        static int selectedAnchor = -1;
        auto anchors = DlssNr::ExposureScan::Anchors();
        if (selectedAnchor >= (int) anchors.size())
            selectedAnchor = -1;

        if (wpSource == 2)
        {
            const bool editingRow = selectedAnchor >= 0 && selectedAnchor < (int) anchors.size();

            // The single scan -> white point readout, above the sliders it explains.
            if (!anchors.empty())
            {
                const float liveScan = DlssNr::ExposureScan::BestValue();

                if (liveScan > 0.0f)
                {
                    const float w = DlssNr::ExposureScan::AnchoredWhitePoint(
                        liveScan, config->DlssNrScanInverted.value_or_default(),
                        config->DlssNrScanTrim.value_or_default());

                    ImGui::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                                       "Scan %.5f  ->  white point %.2f   (%u point%s)", liveScan, w,
                                       (unsigned) anchors.size(), anchors.size() == 1 ? "" : "s");
                }
            }

            // Paper white shows only when there is a point to set: before the first anchor, or when a
            // row is selected to edit. Once points exist and none is selected, the white point is fixed
            // by the anchors and only the trim adjusts the live picture -- so the trim takes the
            // slider's place, the same shape as the game-exposure source.
            const bool showPaperWhite = anchors.empty() || editingRow;

            if (showPaperWhite)
            {
                float pw = editingRow ? anchors[selectedAnchor].white
                                      : config->DlssNrWhitePointScale.value_or_default();

                char lbl[48];
                if (editingRow)
                    snprintf(lbl, sizeof(lbl), "Paper white (editing point %d)", selectedAnchor + 1);
                else
                    snprintf(lbl, sizeof(lbl), "Paper white");

                if (ImGui::SliderFloat(lbl, &pw, 0.25f, 2000.0f, "%.2fx", ImGuiSliderFlags_Logarithmic))
                {
                    if (editingRow)
                    {
                        DlssNr::ExposureScan::AnchorSetWhite(selectedAnchor, pw);
                        config->DlssNrScanAnchors = DlssNr::ExposureScan::SerializeAnchors();
                    }
                    else
                        config->DlssNrWhitePointScale = pw;
                }

                HelpMarker("The white point for the selected calibration point, or -- with no row"
                               "\nselected -- the value the next Anchor press captures."
                               "\n\nSet it until the picture looks right here, then Anchor. Move to very"
                               "\ndifferent light and do it again: two points fix the buffer's real"
                               "\nrelationship and the white point holds between them. Click a row below"
                               "\nto come back and adjust that point; click it again to let go.");
            }

            // The trim multiplies the interpolated result, and in the steady state it is the control
            // that stands in for paper white: adjust it until the picture looks right in the current
            // light, then Anchor bakes that trimmed value into a new point and resets the trim to 1.
            if (!anchors.empty())
            {
                float trim = config->DlssNrScanTrim.value_or_default();

                if (ImGui::SliderFloat("Trim (x the scan)", &trim, 0.25f, 4.0f, "%.2fx",
                                       ImGuiSliderFlags_Logarithmic))
                    config->DlssNrScanTrim = std::clamp(trim, 0.25f, 4.0f);

                ImGui::SameLine();

                if (ImGui::SmallButton("Reset##scantrim"))
                    config->DlssNrScanTrim = 1.0f;

                HelpMarker("A multiplier on the scan's white point, and the control you adjust between"
                               "\nanchor points: dial it until the picture looks right in the current"
                               "\nlight, then press Anchor here -- it captures the trimmed value as a new"
                               "\npoint and resets the trim to 1.");
            }
        }
        else if (wpSource == 1)
        {
            const bool ofScan = false;

            float trim = ofScan ? config->DlssNrScanTrim.value_or_default()
                                : config->DlssNrWhitePointTrim.value_or_default();

            if (ImGui::SliderFloat(ofScan ? "Trim (x the scan)" : "Trim (x the game's exposure)", &trim,
                                   0.25f, 4.0f, "%.2fx", ImGuiSliderFlags_Logarithmic))
            {
                if (ofScan)
                    config->DlssNrScanTrim = std::clamp(trim, 0.25f, 4.0f);
                else
                    config->DlssNrWhitePointTrim = std::clamp(trim, 0.25f, 4.0f);
            }

            ImGui::SameLine();

            // Deliberately always present rather than greyed at 1. The point of it is that the safe
            // value is one click away without having to know what the safe value is.
            if (ImGui::SmallButton("Reset##wptrim"))
            {
                if (ofScan)
                    config->DlssNrScanTrim = 1.0f;
                else
                    config->DlssNrWhitePointTrim = 1.0f;
            }

            HelpMarker("A multiplier on the exposure the game supplied. 1.00x takes its number"
                           "\nexactly, and that is the right answer here."
                           "\n\nThis is not a fudge factor. If a game needs the trim far from 1 to look"
                           "\nright, that is evidence the exposure being read is wrong for that game,"
                           "\nnot that the game wants trimming. Somewhere around 0.8 to 1.25 is honest"
                           "\ntuning; reaching for 4 means something upstream is broken and the trim is"
                           "\nhiding it."
                           "\n\nYour manual paper white is kept separately and comes back untouched if"
                           "\nyou switch the option above off.");
        }
        else
        {
            // Logarithmic, because the useful range is not linear. A quarter to 2000: the low end
            // because a frame the game already tone mapped wants roughly 1, the high end because
            // there is no principled ceiling -- this is a divisor on an open-ended linear buffer, and
            // how far up a given game needs to go is a property of that game's exposure rather than
            // of anything that can be bounded here. One tester was still improving at 100.
            float wpScale = config->DlssNrWhitePointScale.value_or_default();

            if (ImGui::SliderFloat("Paper white", &wpScale, 0.25f, 2000.0f, "%.2fx",
                                   ImGuiSliderFlags_Logarithmic))
                config->DlssNrWhitePointScale = wpScale;

        HelpMarker("What the frame is divided by before the model sees it. There is no other white"
                       "\npoint; this is the whole of it."
                       "\n\nThe model was trained on finished frames where white sits at 1. The"
                       "\nupscaler's output is linear and open-ended, so something has to say where"
                       "\nwhite is -- and where the game's DLSS buffer is linear HDR, that number is"
                       "\nrarely anywhere near 1. Measured in Monster Hunter Wilds it takes 16 or more"
                       "\nbefore the model's detail reaches the frame at all, and the value that suits"
                       "\na shaded camp is still too small for the same game out in daylight."
                       "\n\nToo low and almost every pixel trips the soft knee: the model is shown a"
                       "\nflat near-white picture, its answer is scaled away, and only its hue"
                       "\nsurvives -- which reads as a colour cast rather than as lost detail. Too"
                       "\nhigh and it is shown an underexposed one, its answer degrades, and this same"
                       "\nnumber multiplies that error on the way out."
                       "\n\nRaise it until the picture stops improving. Past that point it does not"
                       "\nplateau, it gets worse in the other direction."
                       "\n\nThis was once a multiplier on a measured white point. The measurement is"
                       "\ngone: it read scene brightness rather than where white belongs, handed the"
                       "\nmodel a picture three times too dark, and left the highlight path nothing to"
                       "\ngive back."
                       "\n\nAt strength zero the frame is still bit-identical whatever this says.");
        }

        // Highlight guard, directly under the white point / trim -- it bounds the model's edit and
        // belongs with the exposure controls it works alongside.
        float maxRatio = config->DlssNrMaxRatio.value_or_default();
        if (ImGui::SliderFloat("Highlight guard", &maxRatio, 1.0f, 8.0f, "%.1fx"))
            config->DlssNrMaxRatio = maxRatio;

        ImGui::SameLine();
        if (ImGui::SmallButton("Reset##guard"))
            config->DlssNrMaxRatio = 2.0f;

        HelpMarker("The most the pass may move any pixel, as a multiple of what it already was, in"
                       "\nboth directions -- a pixel may not be brightened past this nor darkened past"
                       "\nits reciprocal. Lights are where the model has least to say and rescaling its"
                       "\nanswer does the most damage; 2x leaves detail intact while stopping a strip"
                       "\nlight turning into a string of coloured cells. Raise it only if bright areas"
                       "\nlook clipped.");

        // Directly under the white point, because that is the number it moves and the number the
        // anchor captures. It used to sit under Inspect, a whole section away from the slider it
        // reads, which left "Anchor here" looking like a control for something else entirely.
        {
            // No checkbox here any more.
            //
            // The dropdown above says whether the scan is the white point's source, and that is
            // the only reason anybody using this would want it running. A second control could
            // only agree with the dropdown or contradict it, and both were on offer: it began as
            // a redundant question and became a way to switch off the thing the chosen source
            // depended on.
            //
            // The ini key survives as a developer override for the one case a user has no reason
            // to want -- running the scan in a game that supplies a REAL exposure, so the log can
            // compare the two. That is validation, and validation does not need a widget.
            //
            // Worth keeping written down, since the panel no longer says it: the scan matches
            // buffers by SHAPE, and shape is a weak filter. In GTA V -- a game that supplies a
            // real exposure, so the right answer sat visible beside it -- the best candidate was
            // a 1x1 R32_FLOAT that climbed in a straight line for seventeen minutes while the
            // true exposure held still. Their ratio moved 14x. That is an accumulator, not an
            // eye adaptation.

                // Only where it means something. The lamp reads the scan, so offering it beside a
                // white point that comes from the game's own exposure is offering a control that
                // cannot light up.
                bool meter = config->DlssNrScanMeter.value_or_default();

                if (config->DlssNrWhitePointSource.value_or_default() == 2 &&
                    ImGui::Checkbox("Show the light meter on screen", &meter))
                    config->DlssNrScanMeter = meter;

                HelpMarker("A lamp in the corner: red for dark, green for full light, and the"
                               "\nshades between, with the reading beside it."
                               "\n\nIt is how you see at a glance that the scan is TRACKING rather"
                               "\nthan merely running. Walk into shade and it should slide toward"
                               "\nred; step out and it should go green. If it moves the wrong way,"
                               "\nthat is what the setting above is for."
                               "\n\nPurely a readout. It changes nothing.");

            // Shown when the scan is actually running, whichever way it got switched on.
            if (DlssNr::ExposureScan::Scanning())
            {
                // Anchoring: one press, then it never needs touching again.
                //
                // The absolute white point cannot come out of a buffer whose units are unknown.
                // Every value AFTER the first can: only the ratio against the anchor is used, so
                // whatever the number means, it cancels. That is why this is a button and not a
                // measurement -- the one thing a person can supply that no amount of cleverness
                // can is "this looks right to me".
                int which = 0;
                float low = 0.0f, high = 0.0f;
                const float live = DlssNr::ExposureScan::BestValue(&which, &low, &high);

                const bool isSource = config->DlssNrWhitePointSource.value_or_default() == 2;

                // Anchor captures (currentScan, currentPaperWhite) and ADDS a row -- it does not
                // replace. One row is the old single-anchor ratio law; add a second in different
                // light and the white point is interpolated between the points, so it holds across
                // the whole range instead of only near one anchor. Greyed unless the scan is the
                // chosen source and it currently has a value to capture.
                ImGui::BeginDisabled(live <= 0.0f || !isSource);

                if (ImGui::Button("Anchor here"))
                {
                    // What to capture. Before the first point, the paper white above (an absolute value
                    // with the wide range a fresh game needs). After that, the EFFECTIVE white point the
                    // picture is showing right now -- the interpolated value times the Trim the user just
                    // dialed in -- so a second point in different light captures the trimmed look, not a
                    // frozen paper white (which would make two equal whites and a flat, non-tracking
                    // curve). The trim is reset afterwards: the new point, which the picture now passes
                    // through exactly, must not be multiplied by it a second time.
                    const float captureWhite =
                        anchors.empty()
                            ? std::max(0.01f, config->DlssNrWhitePointScale.value_or_default())
                            : std::max(0.01f, DlssNr::ExposureScan::AnchoredWhitePoint(
                                                  live, config->DlssNrScanInverted.value_or_default(),
                                                  config->DlssNrScanTrim.value_or_default()));

                    if (DlssNr::ExposureScan::AnchorAdd(live, captureWhite))
                    {
                        config->DlssNrScanAnchors = DlssNr::ExposureScan::SerializeAnchors();
                        config->DlssNrScanTrim = 1.0f;
                        selectedAnchor = -1;
                    }
                }

                ImGui::EndDisabled();

                HelpMarker("Make the picture look right, then press this -- it captures the current look"
                               "\nas a point. For the first point use the Paper white slider above; for"
                               "\nevery point after, move to different light and use the Trim, which the"
                               "\nAnchor then bakes into a new point."
                               "\n\nThe first press calibrates one point -- the white point then"
                               "\nfollows the scan by ratio from there, as before. Walk into very"
                               "\ndifferent light, set paper white again, and press it again: the"
                               "\nsecond point pins down the buffer's real curve and everything"
                               "\nbetween the two is right, not just near one anchor. Up to eight."
                               "\n\nThe table is per game and shareable: one person calibrates a game"
                               "\nand the numbers are the same for everyone who takes the profile.");

                if (!isSource)
                    ImGui::TextDisabled("(the scan is only watching -- the white point above comes "
                                        "from somewhere else)");

                if (!anchors.empty())
                {
                    // The row nearest the live scan value (in log space) is the one driving the
                    // picture right now; mark it so the user can see which calibration is in effect.
                    int active = 0;
                    float bestDist = 1e30f;
                    const float liveLog = std::log(std::max(live, 1e-6f));

                    for (size_t i = 0; i < anchors.size(); ++i)
                    {
                        const float d =
                            std::fabs(std::log(std::max(anchors[i].scan, 1e-6f)) - liveLog);
                        if (d < bestDist)
                        {
                            bestDist = d;
                            active = (int) i;
                        }
                    }

                    for (size_t i = 0; i < anchors.size(); ++i)
                    {
                        ImGui::PushID((int) i);

                        // Delete first, so its click is never swallowed by the row-wide Selectable.
                        if (ImGui::SmallButton("x"))
                        {
                            DlssNr::ExposureScan::AnchorRemove((int) i);
                            config->DlssNrScanAnchors = DlssNr::ExposureScan::SerializeAnchors();
                            if (selectedAnchor == (int) i)
                                selectedAnchor = -1;
                            else if (selectedAnchor > (int) i)
                                --selectedAnchor;
                            ImGui::PopID();
                            continue;
                        }

                        ImGui::SameLine();

                        const bool sel = (int) i == selectedAnchor;
                        char row[96];
                        snprintf(row, sizeof(row), "%s scan %.4f  ->  white %.2f%s",
                                 ((int) i == active && isSource) ? ">" : "  ", anchors[i].scan,
                                 anchors[i].white, sel ? "   [editing]" : "");

                        // Click selects the row (slider edits it); click again deselects (slider
                        // returns to the live unanchored point).
                        if (ImGui::Selectable(row, sel))
                            selectedAnchor = sel ? -1 : (int) i;

                        ImGui::PopID();
                    }

                    ImGui::TextDisabled("Click a row to edit it with the slider above; click it again"
                                        " to control the live point. > is the point in use now.");
                }

                // The direction flag only means anything with a single point; with two or more the
                // direction the white point moves is already fixed by the data.
                if (anchors.size() == 1)
                {
                    bool inverted = config->DlssNrScanInverted.value_or_default();
                    if (ImGui::Checkbox("The number runs the other way", &inverted))
                        config->DlssNrScanInverted = inverted;

                    HelpMarker("Flip this if the picture gets worse in the direction it should be"
                                   "\ngetting better. Most engines store an exposure that falls as"
                                   "\nthe scene brightens; some store its reciprocal, and a buffer"
                                   "\nfound by shape does not say which. Add a second anchor point in"
                                   "\ndifferent light and this is decided for you, so it disappears.");
                }

                // The scan -> white point readout is shown above the sliders now, not here.

                // Everything below is read-out rather than control: what the scan is looking at and
                // how to tell whether it found the right thing. Folded away because the two decisions
                // that matter -- anchor, and which way the number runs -- are above it.
                if (ImGui::TreeNode("Advanced"))
                {

                    const auto found = DlssNr::ExposureScan::Report();
                    const char* why = DlssNr::ExposureScan::Status();

                    if (found.empty())
                    {
                        ImGui::TextDisabled("%s", why != nullptr && why[0] != 0
                                                      ? why
                                                      : "nothing matched yet.");
                    }
                    else
                    {
                        for (size_t i = 0; i < found.size(); ++i)
                        {
                            const auto& c = found[i];

                            if (c.reads == 0)
                            {
                                ImGui::TextDisabled("%zu. %s -- not read yet", i + 1, c.shape.c_str());
                                continue;
                            }

                            // Moving is the whole signal, so it is the thing that is coloured.
                            ImGui::TextColored(c.moves ? ImVec4(0.45f, 0.8f, 0.45f, 1.0f)
                                                       : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                                               "%zu. %s = %.5f  (seen %.5f..%.5f) %s", i + 1,
                                               c.shape.c_str(), c.latest, c.lowest, c.highest,
                                               c.moves ? "MOVES" : "flat so far");
                        }

                        ImGui::TextDisabled("Walk from shade into daylight. A real exposure moves.");
                        ImGui::TextDisabled("One that only ever climbs is a counter, not an exposure.");
                    }

                    ImGui::TreePop();
                }
            }
        }
        }

        ImGui::SeparatorText("Tuning Neuronal (v1.0.4-dev12 / Pre-SR, Denoise-First 1:1, Detail Reuse & RenoDX Quality)");

        static const char* qualityProfileNames[] = {
            "Default (Estandar)",
            "Anti-Sombra Movil (Caras y Paisajes)",
            "Piel Natural / Cinematicas",
            "Ray Reconstruction Estable (UE5 / PT)",
            "Nitidez Paisajes (Con Anti-Halo)",
            "Path Tracing Denoise-First 1:1 (Cyberpunk PT / Witcher 3)",
            "Ultra-FPS Cadencia Temporal 1:2 (+45% FPS)",
            "Personalizado (Ajuste Manual)"
        };
        const uint32_t rawProfile = config->DlssNrQualityProfile.value_or_default();
        int qProfile = (rawProfile == 5u && !config->DlssNrDenoiseFirst.value_or_default())
                           ? 7
                           : (int) std::min(rawProfile, 7u);
        if (ImGui::Combo("Perfil de Estabilidad y Sombras", &qProfile, qualityProfileNames, IM_ARRAYSIZE(qualityProfileNames)))
        {
            config->DlssNrQualityProfile = (uint32_t) qProfile;
            if (qProfile == 0)
            {
                config->DlssNrDenoiseFirst = false;
                config->DlssNrDetailReuseEnabled = false;
                config->DlssNrHaloSuppression = 0.0f;
                config->DlssNrHaloBrightSuppression = 0.0f;
                config->DlssNrHaloRadius = 2.0f;
                config->DlssNrHistoryRejection = false;
                config->DlssNrResidualConfidenceSensitivity = 0.0f;
                config->DlssNrMaxRatio = 2.0f;
                config->DlssNrSkinStructure = -1.0f;
                config->DlssNrAntiStarvation = false;
                config->DlssNrResidualEdgeGuiding = true;
                config->DlssNrResidualEdgeStrength = 1.00f;
            }
            else if (qProfile == 1)
            {
                config->DlssNrDenoiseFirst = false;
                config->DlssNrAntiStarvation = true;
                config->DlssNrHaloSuppression = 0.35f;
                config->DlssNrHaloBrightSuppression = 0.25f;
                config->DlssNrHaloRadius = 2.0f;
                config->DlssNrSkinStructure = 0.45f;
                config->DlssNrMaxRatio = 1.50f;
                config->DlssNrHistoryRejection = true;
                config->DlssNrResidualConfidenceSensitivity = 0.25f;
                config->DlssNrResidualEdgeGuiding = true;
                config->DlssNrResidualEdgeStrength = 1.00f;
            }
            else if (qProfile == 2)
            {
                config->DlssNrDenoiseFirst = false;
                config->DlssNrAutoMask = true;
                config->DlssNrSkinStructure = 0.30f;
                config->DlssNrLocalStructure = 1.15f;
                config->DlssNrHaloSuppression = 0.25f;
                config->DlssNrHaloBrightSuppression = 0.15f;
                config->DlssNrMaxRatio = 1.60f;
                config->DlssNrResidualEdgeGuiding = true;
                config->DlssNrResidualEdgeStrength = 0.85f;
            }
            else if (qProfile == 3)
            {
                config->DlssNrDenoiseFirst = false;
                config->DlssNrPreSR = true;
                config->DlssNrResidualAcrossRr = true;
                config->DlssNrResidualAcrossRrBlend = 0.06f;
                config->DlssNrHistoryRejection = true;
                config->DlssNrResidualConfidenceSensitivity = 0.35f;
                config->DlssNrHaloSuppression = 0.20f;
                config->DlssNrHaloBrightSuppression = 0.30f;
                config->DlssNrResidualEdgeGuiding = true;
                config->DlssNrResidualEdgeStrength = 1.00f;
            }
            else if (qProfile == 4)
            {
                config->DlssNrDenoiseFirst = false;
                config->DlssNrTransferStrength = 1.15f;
                config->DlssNrLocalStructure = 1.30f;
                config->DlssNrHaloSuppression = 0.45f;
                config->DlssNrHaloBrightSuppression = 0.20f;
                config->DlssNrHaloRadius = 2.0f;
                config->DlssNrMaxRatio = 1.80f;
                config->DlssNrResidualEdgeGuiding = true;
                config->DlssNrResidualEdgeStrength = 1.00f;
            }
            else if (qProfile == 5)
            {
                config->DlssNrPreSR = true;
                config->DlssNrResidualAcrossRr = false;
                config->DlssNrDenoiseFirst = true;
                config->DlssNrDenoiseFirstStrength = 1.00f;
                config->DlssNrAntiStarvation = true;
                config->DlssNrHaloSuppression = 0.25f;
                config->DlssNrHaloBrightSuppression = 0.20f;
                config->DlssNrResidualEdgeGuiding = true;
                config->DlssNrResidualEdgeStrength = 1.00f;
            }
            else if (qProfile == 6)
            {
                config->DlssNrPreset = 2u;
                config->DlssNrDetailReuseEnabled = true;
                config->DlssNrDetailReuseInterval = 2u;
                config->DlssNrDetailReuseBlend = 0.85f;
                config->DlssNrDetailReuseMotionReject = 0.50f;
                config->DlssNrResidualEdgeGuiding = true;
                config->DlssNrResidualEdgeStrength = 1.00f;
            }
        }
        HelpMarker("Selector rapido de perfiles visuales (0..7):\n"
                   "- Default: Valores neutros originales.\n"
                   "- Anti-Sombra Movil: Elimina hervidero de sombra en caras y paisajes.\n"
                   "- Piel Natural: Suaviza sombras en primeros planos.\n"
                   "- Ray Reconstruction Estable: Acumulacion temporal ResidualAcrossRR.\n"
                   "- Nitidez Paisajes: Realce de detalle con supresion de halos.\n"
                   "- Path Tracing Denoise-First 1:1: Limpia ruido PT 1:1 antes de NR y transfiere el ratio con jitter.\n"
                   "- Ultra-FPS Cadencia Temporal 1:2: Reproyecta detalle neural cada 2 fotogramas (+35%..+45% FPS).");

        bool denoiseFirst = config->DlssNrDenoiseFirst.value_or_default();
        if (ImGui::Checkbox("Denoise First 1:1 antes de NR (Anti-Ruido Path Tracing)", &denoiseFirst))
        {
            config->DlssNrDenoiseFirst = denoiseFirst;
            config->DlssNrQualityProfile = 7u;
        }
        HelpMarker("Evalua un pase NGX 1:1 privado a resolucion interna antes de DLSS-NR, alimenta al modelo\n"
                   "con imagen limpia y transfiere el ratio neural desplazado por jitter antes del escalador / RR.");

        ImGui::BeginDisabled(!denoiseFirst);
        float dfPct = config->DlssNrDenoiseFirstStrength.value_or_default() * 100.0f;
        if (ImGui::SliderFloat("Fuerza Denoise-First (%)", &dfPct, 0.0f, 200.0f, "%.0f%%"))
        {
            config->DlssNrDenoiseFirstStrength = std::clamp(dfPct / 100.0f, 0.0f, 2.0f);
            config->DlssNrQualityProfile = 7u;
        }
        ImGui::EndDisabled();

        bool detailReuse = config->DlssNrDetailReuseEnabled.value_or_default();
        if (ImGui::Checkbox("Reutilizar detalle neural entre fotogramas (Boost FPS)", &detailReuse))
        {
            config->DlssNrDetailReuseEnabled = detailReuse;
            config->DlssNrQualityProfile = 7u;
        }
        HelpMarker("Evalua nvngx_dlssnr.dll cada N fotogramas y reproyecta el microdetalle neural con Motion Vectors\n"
                   "y rechazo de desoclusiones por Depth en los fotogramas intermedios (+35%..+45% FPS).");

        ImGui::BeginDisabled(!detailReuse);
        static const char* reuseCadenceNames[] = {
            "Cada 2 fotogramas (1:2 - Balanceado)",
            "Cada 3 fotogramas (1:3 - Maximo FPS)"
        };
        int cadenceIdx = (config->DlssNrDetailReuseInterval.value_or_default() >= 3u) ? 1 : 0;
        if (ImGui::Combo("Cadencia IA", &cadenceIdx, reuseCadenceNames, IM_ARRAYSIZE(reuseCadenceNames)))
        {
            config->DlssNrDetailReuseInterval = (cadenceIdx == 1) ? 3u : 2u;
            config->DlssNrQualityProfile = 7u;
        }

        float reuseBlendPct = config->DlssNrDetailReuseBlend.value_or_default() * 100.0f;
        if (ImGui::SliderFloat("Mezcla de detalle reutilizado (%)", &reuseBlendPct, 0.0f, 100.0f, "%.0f%%"))
        {
            config->DlssNrDetailReuseBlend = std::clamp(reuseBlendPct / 100.0f, 0.0f, 1.0f);
            config->DlssNrQualityProfile = 7u;
        }

        float motionRejectPct = config->DlssNrDetailReuseMotionReject.value_or_default() * 100.0f;
        if (ImGui::SliderFloat("Rechazo anti-ghosting en movimiento (%)", &motionRejectPct, 0.0f, 100.0f, "%.0f%%"))
        {
            config->DlssNrDetailReuseMotionReject = std::clamp(motionRejectPct / 100.0f, 0.0f, 1.0f);
            config->DlssNrQualityProfile = 7u;
        }
        ImGui::EndDisabled();

        bool preSr = config->DlssNrPreSR.value_or_default();
        if (ImGui::Checkbox("Pre-SR Multipass Mode", &preSr))
            config->DlssNrPreSR = preSr;
        HelpMarker("Evalua el modelo de red neuronal a resolucion interna base antes de reescalar.\n"
                   "Elimina parpadeos en vegetacion y sombras, y reduce el consumo de GPU.");

        if (preSr)
        {
            int passes = (int) std::clamp(config->DlssNrPasses.value_or_default(), 1u, 10u);
            if (ImGui::SliderInt("DLSS-NR Pre-SR Passes", &passes, 1, 10))
                config->DlssNrPasses = (uint32_t) std::clamp(passes, 1, 10);
            HelpMarker("Numero de pasadas de evaluacion de la red neuronal DLSS 5 a resolucion base (1..10):\n"
                       "1 Pasada: Maximo rendimiento y respuesta ultra-rapida.\n"
                       "2-3 Pasadas: Balance optimo entre estabilidad y nitidez.\n"
                       "4-10 Pasadas: Compuesto multipasada avanzado con Preset/Estilo independiente por pasada.");

            bool residualAcrossRr = config->DlssNrResidualAcrossRr.value_or_default();
            if (ImGui::Checkbox("Preserve Pre-SR across Ray Reconstruction (ResidualAcrossRR)", &residualAcrossRr))
                config->DlssNrResidualAcrossRr = residualAcrossRr;
            HelpMarker("En juegos con DLSS-D (Ray Reconstruction), captura el delta Pre-SR y lo reaplica\n"
                       "con acumulacion temporal tras el upscale para evitar que RR lave el efecto.");

            if (residualAcrossRr)
            {
                float rrBlend = config->DlssNrResidualAcrossRrBlend.value_or_default();
                if (ImGui::SliderFloat("RR Residual Temporal Blend", &rrBlend, 0.01f, 1.00f, "%.2f"))
                    config->DlssNrResidualAcrossRrBlend = std::clamp(rrBlend, 0.01f, 1.00f);
                HelpMarker("Peso del fotograma actual en la historia temporal del residual tras Ray Reconstruction (0.08 recomendado).");

                bool histReject = config->DlssNrHistoryRejection.value_or_default();
                if (ImGui::Checkbox("Rechazar historial obsoleto (History Rejection)", &histReject))
                {
                    config->DlssNrHistoryRejection = histReject;
                    config->DlssNrQualityProfile = 7u;
                }
                HelpMarker("Recorta las ediciones antiguas a la vecindad 3x3 actual y descarta el historial cuando\n"
                           "cambia la iluminacion subyacente, eliminando estelas de sombra en caras y paisajes.");

                float confSens = config->DlssNrResidualConfidenceSensitivity.value_or_default();
                if (ImGui::SliderFloat("Sensibilidad de confianza del historial", &confSens, 0.0f, 2.0f, "%.2f"))
                {
                    config->DlssNrResidualConfidenceSensitivity = std::clamp(confSens, 0.0f, 2.0f);
                    config->DlssNrQualityProfile = 7u;
                }
                HelpMarker("Adapta la velocidad de mezcla temporal segun la diferencia respecto al historial (0 = desactivado).");
            }
        }

        bool antiStarv = config->DlssNrAntiStarvation.value_or_default();
        if (ImGui::Checkbox("Highlight Anti-Starvation", &antiStarv))
            config->DlssNrAntiStarvation = antiStarv;
        HelpMarker("Clamp logaritmico que previene la saturacion extrema del modelo neural en fuentes\n"
                   "de luz intensa (sol directo, fuego, explosiones), evitando halos oscuros y parpadeos.");

        float expBal = config->DlssNrExposureBalance.value_or_default();
        if (ImGui::SliderFloat("Exposure Balance", &expBal, 0.1f, 3.0f, "%.2fx"))
            config->DlssNrExposureBalance = std::clamp(expBal, 0.1f, 3.0f);
        HelpMarker("Calibra el balance de exposicion multipunto antes de la conversion OkLab.");

        float nrWeight = config->DlssNrWeight.value_or_default();
        if (ImGui::SliderFloat("Neural Blend Weight", &nrWeight, 0.0f, 1.0f, "%.2f"))
            config->DlssNrWeight = std::clamp(nrWeight, 0.0f, 1.0f);
        HelpMarker("Intensidad de mezcla del resultado neural frente al fotograma nativo.");

        if (ImGui::TreeNode("Supresion de Halos y Sombras (RenoDX Look)"))
        {
            float haloSupp = config->DlssNrHaloSuppression.value_or_default();
            if (ImGui::SliderFloat("Bordes oscuros junto a luces (Halo Suppression)", &haloSupp, 0.0f, 1.0f, "%.2f"))
            {
                config->DlssNrHaloSuppression = std::clamp(haloSupp, 0.0f, 1.0f);
                config->DlssNrQualityProfile = 7u;
            }
            float haloBright = config->DlssNrHaloBrightSuppression.value_or_default();
            if (ImGui::SliderFloat("Bordes oscuros junto a sombras (Bright Suppression)", &haloBright, 0.0f, 1.0f, "%.2f"))
            {
                config->DlssNrHaloBrightSuppression = std::clamp(haloBright, 0.0f, 1.0f);
                config->DlssNrQualityProfile = 7u;
            }
            float haloRad = config->DlssNrHaloRadius.value_or_default();
            if (ImGui::SliderFloat("Radio del filtro (pixeles NR)", &haloRad, 1.0f, 4.0f, "%.0f"))
            {
                config->DlssNrHaloRadius = std::clamp(haloRad, 1.0f, 4.0f);
                config->DlssNrQualityProfile = 7u;
            }
            if (ImGui::SmallButton("Restaurar filtro de halos"))
            {
                config->DlssNrHaloSuppression = 0.0f;
                config->DlssNrHaloBrightSuppression = 0.0f;
                config->DlssNrHaloRadius = 2.0f;
            }
            HelpMarker("Corrige los bordes oscuros (dark-rims) y estabiliza las bandas finas/medias de sombra\n"
                       "alrededor de rostros y objetos de alto contraste sin alterar la iluminacion general.");
            ImGui::TreePop();
        }

        // Estabilidad DX12, guiado de bordes (ResidualEdgeGuiding) y convivencia nativa (UnlockGameNR,
        // KeepModelOnFormatFlip, IsolateMainFeature, GpuSafeRetire).
        const auto& stRef = State::Instance();
        uint32_t fovOutW = stRef.dlssNrActiveOutputWidth.load(std::memory_order_relaxed);
        uint32_t fovOutH = stRef.dlssNrActiveOutputHeight.load(std::memory_order_relaxed);
        if ((fovOutW == 0 || fovOutH == 0) && stRef.currentFeature != nullptr)
        {
            fovOutW = stRef.currentFeature->DisplayWidth();
            fovOutH = stRef.currentFeature->DisplayHeight();
        }
        if (fovOutW == 0 || fovOutH == 0)
        {
            fovOutW = stRef.screenWidth > 1.0f ? static_cast<uint32_t>(stRef.screenWidth) : 1920u;
            fovOutH = stRef.screenHeight > 1.0f ? static_cast<uint32_t>(stRef.screenHeight) : 1080u;
        }
        const bool fovBeforeSR =
            config->DlssNrPreSR.value_or_default() || stRef.dlssNrRunBeforeSR.load(std::memory_order_relaxed);

        RenderFoveation3ZoneSection(config, fovOutW, fovOutH, fovBeforeSR, true);
        RenderPerPassScalingSection(config, HelpMarker);
        RenderAnamorphicResolveSection(config, HelpMarker);
        RenderDynamicGovernorSection(config, HelpMarker);
        RenderDirectSrSection(config, HelpMarker);
        RenderDev9StabilitySection(config, HelpMarker);
        RenderDev10DepthFadeSection(config, HelpMarker);
        RenderWeightsCompareSection(config, HelpMarker);
        RenderPresetsCalibrateSection(config, HelpMarker);
        RenderPassShortcutsSection(config, HelpMarker);
        RenderDiagnosticsSection(config, HelpMarker);
        RenderExposureGuardSection(config, HelpMarker);
        RenderRuntimeGuardsSection(config, HelpMarker);
        RenderLowLatencySection(config, HelpMarker);
        RenderReflex2Section(config, HelpMarker);
        RenderStuttometerSection(config, HelpMarker);

        ImGui::SeparatorText("Comparativa A/B");

        // Freeze the frame the model works on, so a setting change re-renders it in place
        bool held = config->DlssNrHoldFrame.value_or_default();
        if (ImGui::Checkbox("Congelar fotograma (Hold frame)", &held))
            config->DlssNrHoldFrame = held;

        HelpMarker("Pausa la escena del juego en caliente para ajustar los parametros de IA y ver la diferencia en vivo.\n"
                   "Cierra el menu y sigue pausado; desmarca la casilla para continuar jugando normalmente.");

        static const char* compareNames[] = { "Desactivado", "Lado a lado (Side by side)", "Cortinilla (Wipe)" };
        int compare = (int) config->DlssNrCompare.value_or_default();
        if (ImGui::Combo("Modo comparativa", &compare, compareNames, IM_ARRAYSIZE(compareNames)))
            config->DlssNrCompare = (uint32_t) compare;

        HelpMarker("Muestra la comparativa con y sin el modelo de DLSS 5 en pantalla.\n"
                   "Cortinilla (Wipe) corta la pantalla por la mitad para ver el antes y el despues.");

        if (compare != 0)
        {
            bool swap = config->DlssNrCompareSwap.value_or_default();
            if (ImGui::Checkbox("Invertir lados (Swap sides)", &swap))
                config->DlssNrCompareSwap = swap;

            bool tags = config->DlssNrCompareTags.value_or_default();
            if (ImGui::Checkbox("Etiquetar lados en pantalla", &tags))
                config->DlssNrCompareTags = tags;

            HelpMarker("Writes which side is which onto the frame itself, so a screenshot still"
                           "\nsays so after it has left this machine. Drawn into the picture's own"
                           "\nplane: in the wipe the split reveals and hides the label exactly as it"
                           "\ndoes the images, and there is nothing to drag. Swap sides moves the"
                           "\nlabels with their pictures.");

            if (tags)
            {
                float tagScale = config->DlssNrTagScale.value_or_default();
                if (ImGui::SliderFloat("Label size", &tagScale, 0.5f, 5.0f, "%.1fx"))
                    config->DlssNrTagScale = std::clamp(tagScale, 0.5f, 5.0f);
            }

            HelpMarker("Puts the edited frame on the other side."
                           "\n\nWorth doing once you have decided which you prefer: the eye is not"
                           "\neven-handed about left and right, and a difference can read as an"
                           "\nimprovement purely from where it sits. If the same side still wins after"
                           "\nswapping, it is the pass you are seeing and not the placement.");
        }

        if (compare == 1)
        {
            float zoom = config->DlssNrCompareZoom.value_or_default();
            if (ImGui::SliderFloat("Zoom", &zoom, 1.0f, 2.0f, "%.2f"))
                config->DlssNrCompareZoom = std::clamp(zoom, 1.0f, 2.0f);

            HelpMarker("How much of the frame each half shows."
                           "\n\nA half is half as wide as the frame and just as tall, so the frame"
                           "\ncannot fill it and keep its shape."
                           "\n\nAt 1 the whole frame is there at its right proportions, with bars above"
                           "\nand below. At 2 the half is filled and the sides are cropped away"
                           "\ninstead. Anything between trades one for the other.");
        }

        if (compare == 2)
        {
            float split = config->DlssNrCompareSplit.value_or_default();
            if (ImGui::SliderFloat("Split", &split, 0.0f, 1.0f, "%.2f"))
                config->DlssNrCompareSplit = std::clamp(split, 0.0f, 1.0f);

            HelpMarker("Where the wipe cuts. Left of it is the frame as the upscaler produced it,"
                           "\nright of it is the frame the model edited.");
        }

        DlssNr::MenuImageAdjust::RenderSection(config);
        ImGui::Spacing();

        static const char* debugNames[] = { "Off", "Proxy (what the model sees)", "Model output (raw)",
                                            "Difference (amplified)", "Depth Fade Mask" };
        int debugView = (int) config->DlssNrDebugView.value_or_default();
        if (ImGui::Combo("Debug view", &debugView, debugNames, IM_ARRAYSIZE(debugNames)))
            config->DlssNrDebugView = (uint32_t) debugView;

        HelpMarker("Proxy is the picture handed to the model -- if that looks wrong, the white point"
                       "\nis wrong and nothing downstream can be judged."
                       "\n\nDifference shows what the model actually changed, amplified twenty times and"
                       "\ncentred on grey. A flat grey frame there means it is doing nothing."
                       "\n\nDepth Fade Mask displays the live greyscale depth attenuation weight (0..1)"
                       "\ncomputed from Near/Far/Sky controls and Reverse-Z polarity.");

        ImGui::PopItemWidth();
    }
}

} // namespace DlssNr

