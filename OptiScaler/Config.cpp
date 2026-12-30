#include "pch.h"

#include "Config.h"
#include "State.h"

#include "Util.h"

#include "nvapi/fakenvapi.h"
#include <hooks/Streamline_Hooks.h>
#include <misc/IdentifyGpu.h>

#include <SimpleIni.h>
#include <cmath>
#include <format>

static CSimpleIniA ini;

static inline int64_t GetTicks()
{
    LARGE_INTEGER ticks;

    if (!QueryPerformanceCounter(&ticks))
        return 0;

    return ticks.QuadPart;
}

static inline bool isInteger(const std::string& str, int& value)
{
    std::istringstream iss(str);
    return (iss >> value) && iss.eof();
}

static inline bool isUInt(const std::string& str, uint32_t& value)
{
    std::istringstream iss(str);
    return (iss >> value) && iss.eof();
}

static inline bool isFloat(const std::string& str, float& value)
{
    std::istringstream iss(str);
    return (iss >> value) && iss.eof();
}

Config::Config()
{
    absoluteFileName = Util::DllPath().parent_path() / fileName;
    Reload(absoluteFileName);
}

bool Config::Reload(std::filesystem::path iniPath)
{
    auto pathWStr = iniPath.wstring();

    LOG_INFO("Trying to load ini from: {0}", wstring_to_string(pathWStr));
    if (ini.LoadFile(iniPath.c_str()) == SI_OK)
    {
        State::Instance().nvngxIniDetected = exists(iniPath.parent_path() / "nvngx.ini");
        _log.clear();

        // Upscalers
        {
            // transform converts only when optional has a value
            Dx11Upscaler.set_from_config(readString("Upscalers", "Dx11Upscaler", true).transform(CodeToUpscaler));
            Dx12Upscaler.set_from_config(readString("Upscalers", "Dx12Upscaler", true).transform(CodeToUpscalerFfx));
            VulkanUpscaler.set_from_config(
                readString("Upscalers", "VulkanUpscaler", true).transform(CodeToUpscalerFfx));
            DlssAutoSizeRecovery.set_from_config(readBool("Upscalers", "DlssAutoSizeRecovery"));
        }

        // Frame Generation
        {
            FGEnabled.set_from_config(readBool("FrameGen", "Enabled"));
            FGNativePassthrough.set_from_config(readBool("FrameGen", "NativePassthrough"));
            FGDebugView.set_from_config(readBool("FrameGen", "DebugView"));

            if (auto FGInputString = readString("FrameGen", "FGInput"); FGInputString.has_value())
            {
                if (lstrcmpiA(FGInputString.value().c_str(), "nofg") == 0)
                    FGInput.set_from_config(FGInput::NoFG);
                else if (lstrcmpiA(FGInputString.value().c_str(), "upscaler") == 0)
                    FGInput.set_from_config(FGInput::Upscaler);
                else if (lstrcmpiA(FGInputString.value().c_str(), "nvngxfg") == 0)
                    FGInput.set_from_config(FGInput::NvngxFG);
                else if (lstrcmpiA(FGInputString.value().c_str(), "dlssg") == 0)
                    FGInput.set_from_config(FGInput::DLSSG);
                else if (lstrcmpiA(FGInputString.value().c_str(), "fsrfg") == 0)
                    FGInput.set_from_config(FGInput::FSRFG);
                else if (lstrcmpiA(FGInputString.value().c_str(), "fsrfg30") == 0)
                    FGInput.set_from_config(FGInput::FSRFG30);

                if (lstrcmpiA(FGInputString.value().c_str(), "nukems") == 0)
                {
                    FGInput.set_from_config(FGInput::NvngxFG);
                    ini.SetValue("FrameGen", "FGNvngxReplacement", "nukems");
                }
            }

            if (auto FGOutputString = readString("FrameGen", "FGOutput");
                FGInput.value_or_default() != FGInput::NvngxFG && FGOutputString.has_value())
            {
                if (lstrcmpiA(FGOutputString.value().c_str(), "nofg") == 0)
                    FGOutput.set_from_config(FGOutput::NoFG);
                else if (lstrcmpiA(FGOutputString.value().c_str(), "fsrfg") == 0)
                    FGOutput.set_from_config(FGOutput::FSRFG);
                else if (lstrcmpiA(FGOutputString.value().c_str(), "xefg") == 0)
                    FGOutput.set_from_config(FGOutput::XeFG);
                else if (lstrcmpiA(FGOutputString.value().c_str(), "dlssg") == 0)
                    FGOutput.set_from_config(FGOutput::DLSSG);
            }

            const bool canUseNvngxReplacement =
                FGInput.value_or_default() == FGInput::NvngxFG || FGOutput.value_or_default() == FGOutput::DLSSG;

            if (auto FGNvngxReplacementString = readString("FrameGen", "FGNvngxReplacement");
                canUseNvngxReplacement && FGNvngxReplacementString.has_value())
            {
                if (lstrcmpiA(FGNvngxReplacementString.value().c_str(), "none") == 0)
                    FGNvngxReplacement.set_from_config(FGNvngxReplacement::None);
                else if (lstrcmpiA(FGNvngxReplacementString.value().c_str(), "nukems") == 0)
                    FGNvngxReplacement.set_from_config(FGNvngxReplacement::Nukems);
                else if (lstrcmpiA(FGNvngxReplacementString.value().c_str(), "arturs") == 0)
                    FGNvngxReplacement.set_from_config(FGNvngxReplacement::Arturs);
                else if (lstrcmpiA(FGNvngxReplacementString.value().c_str(), "ffx") == 0)
                    FGNvngxReplacement.set_from_config(FGNvngxReplacement::FFX);
                else if (lstrcmpiA(FGNvngxReplacementString.value().c_str(), "combo") == 0)
                    FGNvngxReplacement.set_from_config(FGNvngxReplacement::Combo);
            }

            if (auto forceXell = readBool("fakenvapi", "ForceXeLL"); forceXell.has_value() && forceXell.value())
            {
                FGInput.set_volatile_value(FGInput::ForceXeLL);
                FGOutput.set_volatile_value(FGOutput::XeFG);
            }

            auto ftInput = readInt("FrameGen", "FTInput");
            if (ftInput.has_value() && ftInput.value() >= 0 &&
                ftInput.value() <= (FGOutput.value_or_default() == FGOutput::XeFG ? 2 : 1))
            {
                FTInput.set_from_config(static_cast<FrameTimeSource>(ftInput.value()));
            }

            FGDrawUIOverFG.set_from_config(readBool("FrameGen", "DrawUIOverFG"));
            FGUIPremultipliedAlpha.set_from_config(readBool("FrameGen", "UIPremultipliedAlpha"));
            FGDisableHudless.set_from_config(readBool("FrameGen", "DisableHudless"));
            FGDisableUI.set_from_config(readBool("FrameGen", "DisableUI"));
            FGSkipReset.set_from_config(readBool("FrameGen", "SkipReset"));
            FGRectLeft.set_from_config(readInt("FrameGen", "RectLeft"));
            FGRectTop.set_from_config(readInt("FrameGen", "RectTop"));
            FGRectWidth.set_from_config(readInt("FrameGen", "RectWidth"));
            FGRectHeight.set_from_config(readInt("FrameGen", "RectHeight"));

            FGAllowedFrameAhead.set_from_config(readInt("FrameGen", "AllowedFrameAhead"));
            if (FGAllowedFrameAhead.has_value() && (FGAllowedFrameAhead.value() < 1 || FGAllowedFrameAhead.value() > 3))
                FGAllowedFrameAhead.reset();

            FGDepthValidNow.set_from_config(readBool("FrameGen", "DepthValidNow"));
            FGVelocityValidNow.set_from_config(readBool("FrameGen", "VelocityValidNow"));
            FGHudlessValidNow.set_from_config(readBool("FrameGen", "HudlessValidNow"));
            FGOnlyAcceptFirstHudless.set_from_config(readBool("FrameGen", "OnlyAcceptFirstHudless"));
            FGPreserveSwapChain.set_from_config(readBool("FrameGen", "PreserveSwapChain"));
            FGSkipResizeBuffers.set_from_config(readBool("FrameGen", "SkipResizeBuffers"));
            FGSkipForeignSwapChain.set_from_config(readBool("FrameGen", "SkipForeignSwapChain"));
            FGModifyBufferState.set_from_config(readBool("FrameGen", "ModifyBufferState"));
            FGModifySCIndex.set_from_config(readBool("FrameGen", "ModifySCIndex"));
            FGHudCutoff.set_from_config(readFloat("FrameGen", "HudCutoff"));
        }

        // FSR FG
        {
            FGDebugTearLines.set_from_config(readBool("FSRFG", "DebugTearLines"));
            FGDebugResetLines.set_from_config(readBool("FSRFG", "DebugResetLines"));
            FGDebugPacingLines.set_from_config(readBool("FSRFG", "DebugPacingLines"));
            FGAsync.set_from_config(readBool("FSRFG", "AllowAsync"));
            FGUseMutexForSwapchain.set_from_config(readBool("FSRFG", "UseMutexForSwapchain"));
            FGFramePacingTuning.set_from_config(readBool("FSRFG", "FramePacingTuning"));
            FGFPTSafetyMarginInMs.set_from_config(readFloat("FSRFG", "FPTSafetyMarginInMs"));
            FGFPTVarianceFactor.set_from_config(readFloat("FSRFG", "FPTVarianceFactor"));
            FGFPTAllowHybridSpin.set_from_config(readBool("FSRFG", "FPTHybridSpin"));
            FGFPTHybridSpinTime.set_from_config(readInt("FSRFG", "FPTHybridSpinTime"));
            FGFPTAllowWaitForSingleObjectOnFence.set_from_config(readBool("FSRFG", "FPTWaitForSingleObjectOnFence"));
            FSRFGEnableWatermark.set_from_config(readBool("FSRFG", "EnableWatermark"));
        }

        // OptiFG
        {
            FGDisableHUDFix.set_from_config(readBool("OptiFG", "DisableHUDFix"));
            FGHUDFix.set_from_config(readBool("OptiFG", "HUDFix"));
            FGHUDLimit.set_from_config(readInt("OptiFG", "HUDLimit"));
            FGHUDFixExtended.set_from_config(readBool("OptiFG", "HUDFixExtended"));
            FGImmediateCapture.set_from_config(readBool("OptiFG", "HUDFixImmediate"));
            FGUseShards.set_from_config(readBool("OptiFG", "UseShards"));
            FGAlwaysTrackHeaps.set_from_config(readBool("OptiFG", "AlwaysTrackHeaps"));
            FGResourceBlocking.set_from_config(readBool("OptiFG", "ResourceBlocking"));
            FGMakeDepthCopy.set_from_config(readBool("OptiFG", "MakeDepthCopy"));
            FGMakeMVCopy.set_from_config(readBool("OptiFG", "MakeMVCopy"));
            FGHudfixDisableRTV.set_from_config(readBool("OptiFG", "HudfixDisableRTV"));
            FGHudfixDisableSRV.set_from_config(readBool("OptiFG", "HudfixDisableSRV"));
            FGHudfixDisableUAV.set_from_config(readBool("OptiFG", "HudfixDisableUAV"));
            FGHudfixDisableOM.set_from_config(readBool("OptiFG", "HudfixDisableOM"));
            FGHudfixDisableDispatch.set_from_config(readBool("OptiFG", "HudfixDisableDispatch"));
            FGHudfixDisableDI.set_from_config(readBool("OptiFG", "HudfixDisableDI"));
            FGHudfixDisableDII.set_from_config(readBool("OptiFG", "HudfixDisableDII"));
            FGHudfixDisableSCR.set_from_config(readBool("OptiFG", "HudfixDisableSCR"));
            FGHudfixDisableSGR.set_from_config(readBool("OptiFG", "HudfixDisableSGR"));

            FGEnableDepthScale.set_from_config(readBool("OptiFG", "EnableDepthScale"));
            FGDepthScaleMax.set_from_config(readFloat("OptiFG", "DepthScaleMax"));

            FGDontUseSwapchainBuffers.set_from_config(readBool("OptiFG", "HUDFixDontUseSwapchainBuffers"));
            FGRelaxedResolutionCheck.set_from_config(readBool("OptiFG", "HUDFixRelaxedResolutionCheck"));

            FGResourceFlip.set_from_config(readBool("OptiFG", "ResourceFlip"));
            FGResourceFlipOffset.set_from_config(readBool("OptiFG", "ResourceFlipOffset"));

            FGAlwaysCaptureFSRFGSwapchain.set_from_config(readBool("OptiFG", "AlwaysCaptureFSRFGSwapchain"));
            
            // HispaOptiScaler v1.0.3-dev1: FrameGen Depth Scaling for Ray Reconstruction
            auto scaleDepth = readBool("FrameGen", "ScaleDepthForRR");
            if (!scaleDepth.has_value())
                scaleDepth = readBool("OptiFG", "ScaleDepthForRR");
            FGScaleDepthForRR.set_from_config(scaleDepth);

            auto depthScaleFactor = readFloat("FrameGen", "DepthScaleFactor");
            if (!depthScaleFactor.has_value())
                depthScaleFactor = readFloat("OptiFG", "DepthScaleFactor");
            if (depthScaleFactor.has_value() && depthScaleFactor.value() >= 0.1f && depthScaleFactor.value() <= 10.0f)
                FGDepthScaleFactor.set_from_config(depthScaleFactor);
        }

        {
            FGXeFGInterpolationCount.set_from_config(readInt("XeFG", "InterpolationCount"));
            if (FGXeFGInterpolationCount.has_value() &&
                (FGXeFGInterpolationCount.value() < 1 || FGXeFGInterpolationCount.value() > 5))
                FGXeFGInterpolationCount.reset();

            FGXeFGIgnoreInitChecks.set_from_config(readBool("XeFG", "IgnoreInitChecks"));
            FGXeFGUIComposition.set_from_config(readBool("XeFG", "UIComposition"));
            FGXeFGDepthInverted.set_from_config(readBool("XeFG", "DepthInverted"));
            FGXeFGJitteredMV.set_from_config(readBool("XeFG", "JitteredMV"));
            FGXeFGHighResMV.set_from_config(readBool("XeFG", "HighResMV"));
            FGXeFGDebugView.set_from_config(readBool("XeFG", "DebugView"));
            FGXeFGForceBorderless.set_from_config(readBool("XeFG", "ForceBorderless"));
            XeFGDepthResample.set_from_config(readBool("XeFG", "DepthResample"));
            XeFGPaceWithFpsCap.set_from_config(readBool("XeFG", "PaceWithFpsCap"));
            if (auto sceneTh = readFloat("XeFG", "SceneChangeThreshold");
                sceneTh.has_value() && std::isfinite(sceneTh.value()))
                XeFGSceneChangeThreshold.set_from_config(std::clamp(sceneTh.value(), 0.05f, 1.00f));

            auto xeMfgDyn = readBool("XeMFG", "DynamicMFG");
            if (!xeMfgDyn.has_value())
                xeMfgDyn = readBool("XeFG", "DynamicMFG");
            XeMfgDynamic.set_from_config(xeMfgDyn);

            auto xeMfgTarget = readInt("XeMFG", "DynamicTargetFps");
            if (!xeMfgTarget.has_value())
                xeMfgTarget = readInt("XeFG", "DynamicTargetFps");
            if (xeMfgTarget.has_value())
                XeMfgDynamicTargetFps.set_from_config(std::clamp(xeMfgTarget.value(), 0, 360));

            auto xeMfgForceUi = readBool("XeMFG", "ForceUIRecomposition");
            if (!xeMfgForceUi.has_value())
                xeMfgForceUi = readBool("XeFG", "ForceUIRecomposition");
            XeMfgForceUiRecomposition.set_from_config(xeMfgForceUi);
        }

        {
            FGDLSSGInterpolationCount.set_from_config(readInt("DLSSG", "InterpolationCount"));
            if (FGDLSSGInterpolationCount.has_value() &&
                (FGDLSSGInterpolationCount.value() < 1 || FGDLSSGInterpolationCount.value() > 6))
                FGDLSSGInterpolationCount.reset();

            FGDLSSGUseGamesReflexMarkers.set_from_config(readBool("DLSSG", "UseGamesReflexMarkers"));

            FGDLSSGOverrideInterpolationCount.set_from_config(readInt("DLSSG", "OverrideInterpolationCount"));
            if (FGDLSSGOverrideInterpolationCount.has_value() &&
                (FGDLSSGOverrideInterpolationCount.value() < 0 || FGDLSSGOverrideInterpolationCount.value() > 6))
                FGDLSSGOverrideInterpolationCount.reset();

            FGDLSSGFramerateTargetDMFG.set_from_config(readFloat("DLSSG", "FramerateTargetDMFG"));
            FGDLSSGOverrideForceDMFG.set_from_config(readBool("DLSSG", "OverrideForceDMFG"));
            FGDLSSGForceDMFG.set_from_config(readBool("DLSSG", "ForceDMFG"));
            DlssGIgnoreDriverOtaOverride.set_from_config(readBool("DLSSG", "IgnoreDriverOtaOverride"));
        }

        // FSR FG Inputs
        {
            FSRFGSkipConfigForHudless.set_from_config(readBool("FSRFGInputs", "SkipConfigForHudless"));
            FSRFGSkipDispatchForHudless.set_from_config(readBool("FSRFGInputs", "SkipDispatchForHudless"));
        }

        // Framerate
        {
            FramerateLimit.set_from_config(readFloat("Framerate", "FramerateLimit"));
            FpsLimitLiveApply.set_from_config(readBool("Framerate", "LiveApply"));
            FpsLimitSingleReflexOwner.set_from_config(readBool("Framerate", "SingleReflexOwner"));
            FpsLimitUseFgMultiplier.set_from_config(readBool("Framerate", "UseFgMultiplier"));
            FpsLimitDeJitter.set_from_config(readBool("Framerate", "DeJitter"));
            FpsLimitDeJitterWindow.set_from_config(readInt("Framerate", "DeJitterWindow"));
        }

        // FSR Common
        {
            FsrVerticalFov.set_from_config(readFloat("FSR", "VerticalFov"));
            FsrHorizontalFov.set_from_config(readFloat("FSR", "HorizontalFov"));
            FsrCameraNear.set_from_config(readFloat("FSR", "CameraNear"));
            FsrCameraFar.set_from_config(readFloat("FSR", "CameraFar"));
            FsrUseFsrInputValues.set_from_config(readBool("FSR", "UseFsrInputValues"));
        }

        // FSR
        {
            FsrVelocity.set_from_config(readFloat("FSR", "VelocityFactor"));
            FsrReactiveScale.set_from_config(readFloat("FSR", "ReactiveScale"));
            FsrShadingScale.set_from_config(readFloat("FSR", "ShadingScale"));
            FsrAccAddPerFrame.set_from_config(readFloat("FSR", "AccAddPerFrame"));
            FsrMinDisOccAcc.set_from_config(readFloat("FSR", "MinDisOccAcc"));
            FsrDebugView.set_from_config(readBool("FSR", "DebugView"));
            FfxUpscalerIndex.set_from_config(readInt("FSR", "UpscalerIndex"));
            FfxFGIndex.set_from_config(readInt("FSR", "FGIndex"));
            FsrUseMaskForTransparency.set_from_config(readBool("FSR", "UseReactiveMaskForTransparency"));
            DlssReactiveMaskBias.set_from_config(readFloat("FSR", "DlssReactiveMaskBias"));

            if (auto v = readEnum<FSR4Support>("FSR", "Fsr4ForceModel"))
                Fsr4ForceModel.set_from_config(*v);
            else
                Fsr4ForceModel.reset();

            Fsr4EnableWatermark.set_from_config(readBool("FSR", "Fsr4EnableWatermark"));
            Fsr4DoNotLoadAmdxc64.set_from_config(readBool("FSR", "Fsr4DoNotLoadAmdxc64"));

            if (auto setting = readInt("FSR", "Fsr4Preset"); setting.has_value() && setting >= 0 && setting <= 5)
                Fsr4Preset.set_from_config(setting);

            FsrNonLinearColorSpace.set_from_config(readBool("FSR", "FsrNonLinearColorSpace"));
            FsrNonLinearPQ.set_from_config(readBool("FSR", "FsrNonLinearPQ"));
            FsrNonLinearSRGB.set_from_config(readBool("FSR", "FsrNonLinearSRGB"));
            FsrAgilitySDKUpgrade.set_from_config(readBool("FSR", "FsrAgilitySDKUpgrade"));

            // Only sRGB or PQ should be enabled
            if (FsrNonLinearPQ.has_value() && FsrNonLinearPQ.value())
                FsrNonLinearSRGB.reset();
            else if (FsrNonLinearSRGB.has_value() && FsrNonLinearSRGB.value())
                FsrNonLinearPQ.reset();

            if (FsrNonLinearPQ.has_value() || FsrNonLinearSRGB.has_value())
                FsrNonLinearColorSpace.set_volatile_value(true);
        }

        // XeSS
        {
            BuildPipelines.set_from_config(readBool("XeSS", "BuildPipelines"));
            NetworkModel.set_from_config(readInt("XeSS", "NetworkModel"));
            CreateHeaps.set_from_config(readBool("XeSS", "CreateHeaps"));
        }

        // DLSS
        {
            // Don't enable again if set false because of no nvngx found
            DLSSEnabled.set_from_config(readBool("DLSS", "Enabled"));

            // --- DLSS 5 Neural Rendering (OptiScaler/dlssnr) ---
            DlssNrEnabled.set_from_config(readBool("DlssNr", "Enabled"));
            DlssNrUnlockGameNR.set_from_config(readBool("DlssNr", "UnlockGameNR"));
            DlssNrPreload.set_from_config(readBool("DlssNr", "Preload"));
            DlssNrKeepModelOnFormatFlip.set_from_config(readBool("DlssNr", "KeepModelOnFormatFlip"));
            DlssNrGpuSafeRetire.set_from_config(readBool("DlssNr", "GpuSafeRetire"));
            DlssNrIsolateMainFeature.set_from_config(readBool("DlssNr", "IsolateMainFeature"));
            DlssNrResidualEdgeGuiding.set_from_config(readBool("DlssNr", "ResidualEdgeGuiding"));
            DlssNrResidualEdgeStrength.set_from_config(readFloat("DlssNr", "ResidualEdgeStrength"));
            DlssNrToggleKey.set_from_config(readInt("DlssNr", "ToggleKey"));
            DlssNrTransferStrength.set_from_config(readFloat("DlssNr", "TransferStrength"));
            DlssNrColourStrength.set_from_config(readFloat("DlssNr", "ColourStrength"));
            DlssNrMaxRatio.set_from_config(readFloat("DlssNr", "MaxRatio"));
            DlssNrTransfer.set_from_config(readUInt("DlssNr", "Transfer"));

            DlssNrWhitePointFromExposure.set_from_config(readBool("DlssNr", "WhitePointFromExposure"));
            DlssNrProbeD3D11.set_from_config(readBool("DlssNr", "ProbeD3D11"));
            DlssNrDebugView.set_from_config(readUInt("DlssNr", "DebugView"));
            DlssNrCompare.set_from_config(readUInt("DlssNr", "Compare"));
            DlssNrCompareSplit.set_from_config(readFloat("DlssNr", "CompareSplit"));
            DlssNrCompareZoom.set_from_config(readFloat("DlssNr", "CompareZoom"));
            DlssNrCompareSwap.set_from_config(readBool("DlssNr", "CompareSwap"));
            DlssNrCompareTags.set_from_config(readBool("DlssNr", "CompareTags"));
            DlssNrTagScale.set_from_config(readFloat("DlssNr", "TagScale"));
            DlssNrWorkingScale.set_from_config(readFloat("DlssNr", "WorkingScale"));

            if (auto v = readEnum<Scaler>("DlssNr", "ScalingDownscaler"))
                DlssNrScalingDownscaler.set_from_config(*v);
            else
                DlssNrScalingDownscaler.reset();
            DlssNrProxyProbe.set_from_config(readBool("DlssNr", "ProxyProbe"));
            DlssNrUseProxy.set_from_config(readBool("DlssNr", "UseProxy"));
            DlssNrInitDiscardGuard.set_from_config(readBool("DlssNr", "InitDiscardGuard"));
            DlssNrInitMaxDiscards.set_from_config(readInt("DlssNr", "InitMaxDiscards"));
            DlssNrFp8Enabled.set_from_config(readBool("DlssNr", "Fp8Enabled"));
            DlssNrInt8Enabled.set_from_config(readBool("DlssNr", "Int8Enabled"));
            DlssNrVulkanModelsEnabled.set_from_config(readBool("DlssNr", "VulkanModelsEnabled"));
            DlssNrCompareOtherModel.set_from_config(readUInt("DlssNr", "CompareOtherModel"));
            DlssNrWeightsSet.set_from_config(readString("DlssNr", "WeightsSet"));
            DlssNrWeightsSetA.set_from_config(readString("DlssNr", "WeightsSetA"));
            DlssNrWeightsSetB.set_from_config(readString("DlssNr", "WeightsSetB"));
            DlssNrPresetBWeightsSet.set_from_config(readString("DlssNr", "PresetBWeightsSet"));
            DlssNrReserveAtStart.set_from_config(readBool("DlssNr", "ReserveAtStart"));
            DlssNrReadSkinFromModel.set_from_config(readBool("DlssNr", "ReadSkinFromModel"));
            if (!DlssNrWeightsSetA.has_value() && !DlssNrWeightsSetB.has_value() && DlssNrWeightsSet.has_value())
            {
                const auto& oldSet = DlssNrWeightsSet.value();
                if (!oldSet.empty() && oldSet != "auto" && oldSet != "AUTO")
                {
                    DlssNrWeightsSetA = oldSet;
                    DlssNrWeightsSetB = oldSet;
                }
            }
            if (!DlssNrPresetBWeightsSet.has_value() && DlssNrWeightsSetB.has_value() &&
                !DlssNrWeightsSetB.value().empty())
            {
                DlssNrPresetBWeightsSet = DlssNrWeightsSetB.value();
            }
            else if (DlssNrPresetBWeightsSet.has_value() && !DlssNrWeightsSetB.has_value())
            {
                const auto& pb = DlssNrPresetBWeightsSet.value();
                if (!pb.empty() && pb != "auto" && pb != "AUTO" && pb != "default" && pb != "Default")
                    DlssNrWeightsSetB = pb;
            }
            DlssNrCalibratorEnabled.set_from_config(readBool("DlssNr", "CalibratorEnabled"));
            DlssNrCalibratorSkinOpt.set_from_config(readBool("DlssNr", "CalibratorSkinOpt"));
            DlssNrAutoFreeVram.set_from_config(readBool("DlssNr", "AutoFreeVram"));
            DlssNrAutoFreeVramDelaySec.set_from_config(readInt("DlssNr", "AutoFreeVramDelaySec"));
            DlssNrDetailReuseAntiTrail.set_from_config(readBool("DlssNr", "DetailReuseAntiTrail"));
            OptiFgClearGameDlssgHooks.set_from_config(readBool("FrameGen", "OptiFgClearGameDlssgHooks"));
            DlssgPreset.set_from_config(readString("DLSSG", "DlssgPreset"));
            DlssgMaxFramesCeiling.set_from_config(readInt("DLSSG", "DlssgMaxFramesCeiling"));
            OverlayLockPrimaryWindow.set_from_config(readBool("Menu", "OverlayLockPrimaryWindow"));
            DlssNrStreamlineNativeBridge.set_from_config(readBool("DlssNr", "StreamlineNativeBridge"));
            DeferredFeatureRelease.set_from_config(readBool("Dx12", "DeferredFeatureRelease"));
            StreamlineDisableOta.set_from_config(readBool("NvApi", "DisableOTA"));
            StreamlineSkipNvidiaAppOverride.set_from_config(readBool("NvApi", "SkipNvidiaAppOverride"));
            OptiSharpenPreset.set_from_config(readInt("CAS", "OptiSharpenPreset"));
            OptiSharpenHdrLimiter.set_from_config(readFloat("CAS", "OptiSharpenHdrLimiter"));
            DlssNrScanExposure.set_from_config(readBool("DlssNr", "ScanExposure"));
            DlssNrWhitePointSource.set_from_config(readUInt("DlssNr", "WhitePointSource"));

            // Migrate the retired flag only when the new key was genuinely absent, which is why this
            // has to run AFTER the read above -- set_from_config assigns only into an empty optional,
            // so an ini that carries both keys keeps its explicit WhitePointSource.
            if (!DlssNrWhitePointSource.has_value() && DlssNrWhitePointFromExposure.has_value())
                DlssNrWhitePointSource = DlssNrWhitePointFromExposure.value() ? 1u : 0u;
            DlssNrScanMeter.set_from_config(readBool("DlssNr", "ScanMeter"));
            DlssNrScanTrim.set_from_config(readFloat("DlssNr", "ScanTrim"));
            DlssNrPasses.set_from_config(readUInt("DlssNr", "Passes"));
            DlssNrScanAnchorValue.set_from_config(readFloat("DlssNr", "ScanAnchorValue"));
            DlssNrScanAnchorWhitePoint.set_from_config(readFloat("DlssNr", "ScanAnchorWhitePoint"));
            DlssNrScanAnchors.set_from_config(readString("DlssNr", "ScanAnchors"));
            DlssNrScanInverted.set_from_config(readBool("DlssNr", "ScanInverted"));
            DlssNrWhitePointTrim.set_from_config(readFloat("DlssNr", "WhitePointTrim"));
            DlssNrAutoCapture.set_from_config(readBool("DlssNr", "AutoCapture"));
            DlssNrWhitePointScale.set_from_config(readFloat("DlssNr", "WhitePointScale"));
            DlssNrPreset.set_from_config(readUInt("DlssNr", "Preset"));
            DlssNrIntensity.set_from_config(readFloat("DlssNr", "Intensity"));
            DlssNrStyle.set_from_config(readUInt("DlssNr", "Style"));
            DlssNrLocalStructure.set_from_config(readFloat("DlssNr", "LocalStructure"));
            DlssNrLocalTone.set_from_config(readFloat("DlssNr", "LocalTone"));
            DlssNrSkinStructure.set_from_config(readFloat("DlssNr", "SkinStructure"));
            DlssNrAutoMask.set_from_config(readBool("DlssNr", "AutoMask"));
            DlssNrReversibleMode.set_from_config(readUInt("DlssNr", "ReversibleMode"));
            DlssNrApplyModel.set_from_config(readBool("DlssNr", "ApplyModel"));
            DlssNrHoldFrame.set_from_config(readBool("DlssNr", "HoldFrame"));
            DlssNrPreSR.set_from_config(readBool("DlssNr", "PreSR"));
            DlssNrResidualAcrossRr.set_from_config(readBool("DlssNr", "ResidualAcrossRR"));
            DlssNrResidualAcrossRrBlend.set_from_config(readFloat("DlssNr", "ResidualAcrossRRBlend"));
            DlssNrAntiStarvation.set_from_config(readBool("DlssNr", "AntiStarvation"));
            DlssNrExposureBalance.set_from_config(readFloat("DlssNr", "ExposureBalance"));
            DlssNrWeight.set_from_config(readFloat("DlssNr", "Weight"));
            DlssNrPass2Preset.set_from_config(readUInt("DlssNr", "Pass2Preset"));
            DlssNrPass2Style.set_from_config(readUInt("DlssNr", "Pass2Style"));
            DlssNrPass3Preset.set_from_config(readUInt("DlssNr", "Pass3Preset"));
            DlssNrPass3Style.set_from_config(readUInt("DlssNr", "Pass3Style"));
            DlssNrPass4Preset.set_from_config(readUInt("DlssNr", "Pass4Preset"));
            DlssNrPass4Style.set_from_config(readUInt("DlssNr", "Pass4Style"));
            DlssNrPass5Preset.set_from_config(readUInt("DlssNr", "Pass5Preset"));
            DlssNrPass5Style.set_from_config(readUInt("DlssNr", "Pass5Style"));
            DlssNrPass6Preset.set_from_config(readUInt("DlssNr", "Pass6Preset"));
            DlssNrPass6Style.set_from_config(readUInt("DlssNr", "Pass6Style"));
            DlssNrPass7Preset.set_from_config(readUInt("DlssNr", "Pass7Preset"));
            DlssNrPass7Style.set_from_config(readUInt("DlssNr", "Pass7Style"));
            DlssNrPass8Preset.set_from_config(readUInt("DlssNr", "Pass8Preset"));
            DlssNrPass8Style.set_from_config(readUInt("DlssNr", "Pass8Style"));
            DlssNrPass9Preset.set_from_config(readUInt("DlssNr", "Pass9Preset"));
            DlssNrPass9Style.set_from_config(readUInt("DlssNr", "Pass9Style"));
            DlssNrPass10Preset.set_from_config(readUInt("DlssNr", "Pass10Preset"));
            DlssNrPass10Style.set_from_config(readUInt("DlssNr", "Pass10Style"));
            DlssNrPass2Reapply.set_from_config(readBool("DlssNr", "Pass2Reapply"));
            DlssNrPass3Reapply.set_from_config(readBool("DlssNr", "Pass3Reapply"));
            DlssNrReapplyGain.set_from_config(readFloat("DlssNr", "ReapplyGain"));
            DlssNrFoveation3Zone.set_from_config(readBool("DlssNr", "Foveation3Zone"));
            if (auto fp = readInt("DlssNr", "FoveationPreset"); fp.has_value())
                DlssNrFoveationPreset.set_from_config(std::clamp(fp.value(), 0, 3));
            DlssNrFoveationAutoAspect.set_from_config(readBool("DlssNr", "FoveationAutoAspect"));
            DlssNrFoveationCenterX.set_from_config(readFloat("DlssNr", "FoveationCenterX"));
            DlssNrFoveationCenterY.set_from_config(readFloat("DlssNr", "FoveationCenterY"));
            DlssNrFoveationContourX.set_from_config(readFloat("DlssNr", "FoveationContourX"));
            DlssNrFoveationContourY.set_from_config(readFloat("DlssNr", "FoveationContourY"));
            DlssNrFoveationContourScale.set_from_config(readFloat("DlssNr", "FoveationContourScale"));
            DlssNrFoveationEdgeFade.set_from_config(readFloat("DlssNr", "FoveationEdgeFade"));
            DlssNrFoveationOffsetX.set_from_config(readFloat("DlssNr", "FoveationOffsetX"));
            DlssNrFoveationOffsetY.set_from_config(readFloat("DlssNr", "FoveationOffsetY"));
            if (auto fsz = readInt("DlssNr", "FoveationShowZones"); fsz.has_value())
                DlssNrFoveationShowZones.set_from_config(std::clamp(fsz.value(), 0, 2));
            DlssNrHardwareSubrectRoiEnabled.set_from_config(readBool("DlssNr", "HardwareSubrectRoi"));
            if (auto fpl = readInt("DlssNr", "FoveationPlacement"); fpl.has_value())
                DlssNrFoveationPlacement.set_from_config(std::clamp(fpl.value(), 0, 2));
            DlssNrAnamorphicEnabled.set_from_config(readBool("DlssNr", "AnamorphicScaling"));
            if (auto sx = readFloat("DlssNr", "AnamorphicScaleX"); sx.has_value())
                DlssNrScaleX.set_from_config(std::clamp(sx.value(), 0.34f, 2.00f));
            if (auto sy = readFloat("DlssNr", "AnamorphicScaleY"); sy.has_value())
                DlssNrScaleY.set_from_config(std::clamp(sy.value(), 0.34f, 2.00f));
            DlssNrLockAspectRatio.set_from_config(readBool("DlssNr", "AnamorphicLockRatio"));
            DlssNrInPlaceResolveEnabled.set_from_config(readBool("DlssNr", "InPlaceResolve"));
            DlssNrDepthSilhouetteEnabled.set_from_config(readBool("DlssNr", "DepthSilhouettePreservation"));
            if (auto dss = readFloat("DlssNr", "DepthSilhouetteStrength"); dss.has_value())
                DlssNrDepthSilhouetteStrength.set_from_config(std::clamp(dss.value(), 0.0f, 1.0f));
            if (auto det = readFloat("DlssNr", "DepthEdgeThreshold"); det.has_value())
                DlssNrDepthEdgeThreshold.set_from_config(std::clamp(det.value(), 0.001f, 0.050f));
            DlssNrGovernorEnabled.set_from_config(readBool("DlssNr", "DynamicGovernorEnabled"));
            DlssNrGovernorFgAware.set_from_config(readBool("DlssNr", "DynamicGovernorFgAware"));
            if (auto gtf = readFloat("DlssNr", "DynamicGovernorTargetFps"); gtf.has_value())
                DlssNrGovernorTargetFps.set_from_config(std::clamp(gtf.value(), 30.0f, 240.0f));
            if (auto gmin = readFloat("DlssNr", "DynamicGovernorMinScale"); gmin.has_value())
                DlssNrGovernorMinScale.set_from_config(std::clamp(gmin.value(), 0.34f, 1.00f));
            if (auto gmax = readFloat("DlssNr", "DynamicGovernorMaxScale"); gmax.has_value())
                DlssNrGovernorMaxScale.set_from_config(std::clamp(gmax.value(), 0.50f, 2.00f));
            if (auto gst = readFloat("DlssNr", "DynamicGovernorStep"); gst.has_value())
                DlssNrGovernorStep.set_from_config(std::clamp(gst.value(), 0.01f, 0.15f));
            if (auto gdh = readFloat("DlssNr", "DynamicGovernorDropHoldSec"); gdh.has_value())
                DlssNrGovernorDropHoldSec.set_from_config(std::clamp(gdh.value(), 0.2f, 5.0f));
            if (auto gch = readFloat("DlssNr", "DynamicGovernorClimbHoldSec"); gch.has_value())
                DlssNrGovernorClimbHoldSec.set_from_config(std::clamp(gch.value(), 0.5f, 10.0f));
            if (auto sm = readInt("DlssNr", "SuperiorMode"); sm.has_value())
                DlssNrSuperiorMode.set_from_config(std::clamp(sm.value(), 0, 2));
            DlssNrSuperiorJitter.set_from_config(readBool("DlssNr", "SuperiorJitter"));
            if (auto sdp = readInt("DlssNr", "SuperiorDirectSrPerf"); sdp.has_value())
                DlssNrSuperiorDirectSrPerf.set_from_config(std::clamp(sdp.value(), 0, 3));
            if (auto sds = readFloat("DlssNr", "SuperiorDirectSrSharpness"); sds.has_value())
                DlssNrSuperiorDirectSrSharpness.set_from_config(std::clamp(sds.value(), 0.0f, 1.0f));
            if (auto snd = readFloat("DlssNr", "SuperiorNativeDetail"); snd.has_value())
                DlssNrSuperiorNativeDetail.set_from_config(std::clamp(snd.value(), 0.0f, 1.0f));
            DlssNrSpatialCompression.set_from_config(readBool("DlssNr", "SpatialCompression"));
            DlssNrSpatialCenterX.set_from_config(readFloat("DlssNr", "SpatialCenterX"));
            DlssNrSpatialCenterY.set_from_config(readFloat("DlssNr", "SpatialCenterY"));
            DlssNrSpatialWorkX.set_from_config(readFloat("DlssNr", "SpatialWorkX"));
            DlssNrSpatialWorkY.set_from_config(readFloat("DlssNr", "SpatialWorkY"));
            DlssNrSpatialOffsetX.set_from_config(readFloat("DlssNr", "SpatialOffsetX"));
            DlssNrSpatialOffsetY.set_from_config(readFloat("DlssNr", "SpatialOffsetY"));
            DlssNrSpatialShiftX.set_from_config(readFloat("DlssNr", "SpatialShiftX"));
            DlssNrSpatialShiftY.set_from_config(readFloat("DlssNr", "SpatialShiftY"));
            DlssNrSpatialSmoothCurve.set_from_config(readBool("DlssNr", "SpatialSmoothCurve"));
            DlssNrVitReuseCopyFp8.set_from_config(readBool("DlssNr", "VitReuseCopyFp8"));
            DlssNrImageExposure.set_from_config(readFloat("DlssNr", "NrExposure"));
            DlssNrImageBrightness.set_from_config(readFloat("DlssNr", "NrBrightness"));
            DlssNrImageContrast.set_from_config(readFloat("DlssNr", "NrContrast"));
            DlssNrImageGamma.set_from_config(readFloat("DlssNr", "NrGamma"));
            DlssNrImageSaturation.set_from_config(readFloat("DlssNr", "NrSaturation"));
            DlssNrSpatialShowCenter.set_from_config(readBool("DlssNr", "SpatialShowCenter"));
            DlssNrSpatialShowWork.set_from_config(readBool("DlssNr", "SpatialShowWork"));
            for (unsigned int i = 0; i < std::size(DlssNrPassOverrides); ++i)
            {
                auto& p = DlssNrPassOverrides[i];
                const unsigned int n = i + 2;
                p.reapply.set_from_config(readBool("DlssNr", std::format("Pass{}Reapply", n)));
                p.borrowTransformer.set_from_config(readBool("DlssNr", std::format("Pass{}BorrowTransformer", n)));
                p.borrowBelow.set_from_config(readBool("DlssNr", std::format("Pass{}BorrowBelow", n)));
                p.borrowLevel.set_from_config(readUInt("DlssNr", std::format("Pass{}BorrowLevel", n)));
                p.workingScale.set_from_config(readFloat("DlssNr", std::format("Pass{}WorkingScale", n)));
                if (auto pds = readEnum<Scaler>("DlssNr", std::format("Pass{}ScalingDownscaler", n)))
                    p.scalingDownscaler.set_from_config(*pds);
                else
                    p.scalingDownscaler.reset();
                p.transfer.set_from_config(readUInt("DlssNr", std::format("Pass{}Transfer", n)));
                p.privateUpscaler.set_from_config(readInt("DlssNr", std::format("Pass{}PrivateUpscaler", n)));
                p.intensity.set_from_config(readFloat("DlssNr", std::format("Pass{}Intensity", n)));
                p.structure.set_from_config(readFloat("DlssNr", std::format("Pass{}LocalStructure", n)));
                p.tone.set_from_config(readFloat("DlssNr", std::format("Pass{}LocalTone", n)));
                p.skin.set_from_config(readFloat("DlssNr", std::format("Pass{}SkinStructure", n)));
                p.autoMask.set_from_config(readBool("DlssNr", std::format("Pass{}AutoMask", n)));
                p.spatialCompression.set_from_config(readBool("DlssNr", std::format("Pass{}SpatialCompression", n)));
                p.spatialCenterX.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialCenterX", n)));
                p.spatialCenterY.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialCenterY", n)));
                p.spatialWorkX.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialWorkX", n)));
                p.spatialWorkY.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialWorkY", n)));
                p.spatialOffsetX.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialOffsetX", n)));
                p.spatialOffsetY.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialOffsetY", n)));
                p.spatialShiftX.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialShiftX", n)));
                p.spatialShiftY.set_from_config(readFloat("DlssNr", std::format("Pass{}SpatialShiftY", n)));
            }
            if (DlssNrPass2Reapply.has_value())
                DlssNrPassOverrides[0].reapply = DlssNrPass2Reapply.value();
            else if (DlssNrPassOverrides[0].reapply.has_value())
                DlssNrPass2Reapply = DlssNrPassOverrides[0].reapply.value();
            if (DlssNrPass3Reapply.has_value())
                DlssNrPassOverrides[1].reapply = DlssNrPass3Reapply.value();
            else if (DlssNrPassOverrides[1].reapply.has_value())
                DlssNrPass3Reapply = DlssNrPassOverrides[1].reapply.value();
            DlssNrMatchGuides.set_from_config(readBool("DlssNr", "MatchGuides"));
            DlssNrRenderMotionScale.set_from_config(readBool("DlssNr", "RenderMotionScale"));
            DlssNrQualityProfile.set_from_config(readUInt("DlssNr", "QualityProfile"));
            DlssNrHistoryRejection.set_from_config(readBool("DlssNr", "HistoryRejection"));
            DlssNrResidualConfidenceSensitivity.set_from_config(readFloat("DlssNr", "ResidualConfidenceSensitivity"));
            DlssNrHaloSuppression.set_from_config(readFloat("DlssNr", "HaloSuppression"));
            DlssNrHaloBrightSuppression.set_from_config(readFloat("DlssNr", "HaloBrightSuppression"));
            DlssNrHaloRadius.set_from_config(readFloat("DlssNr", "HaloRadius"));
            DlssNrDenoiseFirst.set_from_config(readBool("DlssNr", "DenoiseFirst"));
            if (auto s = readFloat("DlssNr", "DenoiseFirstStrength"); s.has_value())
                DlssNrDenoiseFirstStrength.set_from_config(std::clamp(s.value(), 0.0f, 2.0f));
            DlssNrDetailReuseEnabled.set_from_config(readBool("DlssNr", "DetailReuseEnabled"));
            if (auto ri = readUInt("DlssNr", "DetailReuseInterval"); ri.has_value())
                DlssNrDetailReuseInterval.set_from_config(std::clamp(ri.value(), 2u, 3u));
            DlssNrAllowMipmapSubresource.set_from_config(readBool("DlssNr", "AllowMipmapSubresource"));
            DlssNrOptionalDepth.set_from_config(readBool("DlssNr", "OptionalDepth"));
            DlssNrGameFrameAge.set_from_config(readBool("DlssNr", "GameFrameAge"));
            if (auto rb = readFloat("DlssNr", "DetailReuseBlend"); rb.has_value())
                DlssNrDetailReuseBlend.set_from_config(std::clamp(rb.value(), 0.0f, 1.0f));
            if (auto rm = readFloat("DlssNr", "DetailReuseMotionReject"); rm.has_value())
                DlssNrDetailReuseMotionReject.set_from_config(std::clamp(rm.value(), 0.0f, 1.0f));
            DlssNrNativeBlend.set_from_config(readBool("DlssNr", "NativeBlend"));
            DlssNrDepthFadeEnabled.set_from_config(readBool("DlssNr", "DepthFadeEnabled"));
            if (auto rz = readUInt("DlssNr", "DepthFadeReverseZMode"); rz.has_value())
                DlssNrDepthFadeReverseZMode.set_from_config(std::clamp(rz.value(), 0u, 2u));
            if (auto ns = readFloat("DlssNr", "DepthFadeNearStrength"); ns.has_value() && ns.value() >= -1e9f && ns.value() <= 1e9f)
                DlssNrDepthFadeNearStrength.set_from_config(std::clamp(ns.value(), 0.0f, 1.0f));
            if (auto fs = readFloat("DlssNr", "DepthFadeFarStrength"); fs.has_value() && fs.value() >= -1e9f && fs.value() <= 1e9f)
                DlssNrDepthFadeFarStrength.set_from_config(std::clamp(fs.value(), 0.0f, 1.0f));
            if (auto ss = readFloat("DlssNr", "DepthFadeSkyStrength"); ss.has_value() && ss.value() >= -1e9f && ss.value() <= 1e9f)
                DlssNrDepthFadeSkyStrength.set_from_config(std::clamp(ss.value(), 0.0f, 1.0f));
            if (auto nd = readFloat("DlssNr", "DepthFadeNearDepth"); nd.has_value() && nd.value() >= -1e9f && nd.value() <= 1e9f)
                DlssNrDepthFadeNearDepth.set_from_config(std::clamp(nd.value(), 0.0001f, 0.9999f));
            if (auto fd = readFloat("DlssNr", "DepthFadeFarDepth"); fd.has_value() && fd.value() >= -1e9f && fd.value() <= 1e9f)
                DlssNrDepthFadeFarDepth.set_from_config(std::clamp(fd.value(), 0.0001f, 1.0f));
            if (auto st = readUInt("DlssNr", "SteadyTimerMs"); st.has_value())
                DlssNrSteadyTimerMs.set_from_config(std::clamp(st.value(), 0u, 2000u));
            DlssNrAutoExposureSearch.set_from_config(readBool("DlssNr", "AutoExposureSearch"));
            DlssNrExposureCommittedOnly.set_from_config(readBool("DlssNr", "ExposureCommittedOnly"));
            DlssNrExposureChurnGuard.set_from_config(readBool("DlssNr", "ExposureChurnGuard"));
            if (auto cl = readInt("DlssNr", "ExposureChurnLimit"); cl.has_value())
                DlssNrExposureChurnLimit.set_from_config(std::clamp(cl.value(), 32, 512));
            DlssNrNativeFgReflexPassthrough.set_from_config(readBool("DlssNr", "NativeFgReflexPassthrough"));
            if (DlssNrNativeFgReflexPassthrough.value_or_default() && !FGNativePassthrough.has_value())
                FGNativePassthrough.set_volatile_value(true);
            UseGenericAppIdWithDlss.set_from_config(readBool("DLSS", "UseGenericAppIdWithDlss"));

            RenderPresetOverride.set_from_config(readBool("DLSS", "RenderPresetOverride"));

            constexpr size_t presetCount = 17;

            if (auto setting = readInt("DLSS", "RenderPresetForAll");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                RenderPresetForAll.set_from_config(setting);

            if (auto setting = readInt("DLSS", "RenderPresetDLAA");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                RenderPresetDLAA.set_from_config(setting);

            if (auto setting = readInt("DLSS", "RenderPresetUltraQuality");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                RenderPresetUltraQuality.set_from_config(setting);

            if (auto setting = readInt("DLSS", "RenderPresetQuality");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                RenderPresetQuality.set_from_config(setting);

            if (auto setting = readInt("DLSS", "RenderPresetBalanced");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                RenderPresetBalanced.set_from_config(setting);

            if (auto setting = readInt("DLSS", "RenderPresetPerformance");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                RenderPresetPerformance.set_from_config(setting);

            if (auto setting = readInt("DLSS", "RenderPresetUltraPerformance");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                RenderPresetUltraPerformance.set_from_config(setting);
        }
        // DLSSD
        {
            // Don't enable again if set false because of no nvngx found
            DLSSDRenderPresetOverride.set_from_config(readBool("DLSSD", "RenderPresetOverride"));

            constexpr size_t presetCount = 7;

            if (auto setting = readInt("DLSSD", "RenderPresetForAll");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                DLSSDRenderPresetForAll.set_from_config(setting);

            if (auto setting = readInt("DLSSD", "RenderPresetDLAA");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                DLSSDRenderPresetDLAA.set_from_config(setting);

            if (auto setting = readInt("DLSSD", "RenderPresetUltraQuality");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                DLSSDRenderPresetUltraQuality.set_from_config(setting);

            if (auto setting = readInt("DLSSD", "RenderPresetQuality");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                DLSSDRenderPresetQuality.set_from_config(setting);

            if (auto setting = readInt("DLSSD", "RenderPresetBalanced");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                DLSSDRenderPresetBalanced.set_from_config(setting);

            if (auto setting = readInt("DLSSD", "RenderPresetPerformance");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                DLSSDRenderPresetPerformance.set_from_config(setting);

            if (auto setting = readInt("DLSSD", "RenderPresetUltraPerformance");
                setting.has_value() && setting >= 0 && (setting < presetCount || setting == NV_PRESET_LATEST))
                DLSSDRenderPresetUltraPerformance.set_from_config(setting);
        }

        // HispaOptiScaler v1.0.3-dev1: RayReconstruction, PreSR, SkinPreservation
        {
            auto rrEnabled = readBool("RayReconstruction", "Enabled");
            if (!rrEnabled.has_value())
                rrEnabled = readBool("DLSSD", "Enabled");
            RREnabled.set_from_config(rrEnabled);

            auto rrPresetStr = readString("RayReconstruction", "OverridePreset");
            if (!rrPresetStr.has_value())
                rrPresetStr = readString("DLSSD", "OverridePreset");
            if (rrPresetStr.has_value())
            {
                std::string s = rrPresetStr.value();
                if (s == "D" || s == "d")
                    RROverridePreset.set_from_config(4);
                else if (s == "E" || s == "e")
                    RROverridePreset.set_from_config(5);
                else if (s == "F" || s == "f")
                    RROverridePreset.set_from_config(6);
                else if (s == "Default" || s == "default" || s == "auto")
                    RROverridePreset.set_from_config(0);
                else
                {
                    int pVal = 0;
                    if (isInteger(s, pVal) && pVal >= 0 && pVal <= 7)
                        RROverridePreset.set_from_config(pVal);
                }
            }

            auto rrRatio = readFloat("RayReconstruction", "RRScalingRatio");
            if (!rrRatio.has_value())
                rrRatio = readFloat("RayReconstruction", "ScalingRatio");
            if (!rrRatio.has_value())
                rrRatio = readFloat("DLSSD", "RRScalingRatio");
            if (rrRatio.has_value() && rrRatio.value() >= 0.25f && rrRatio.value() <= 2.0f)
                RRScalingRatio.set_from_config(rrRatio);

            auto autoBarriers = readBool("RayReconstruction", "AutoResourceBarriers");
            if (!autoBarriers.has_value())
                autoBarriers = readBool("DLSSD", "AutoResourceBarriers");
            AutoResourceBarriers.set_from_config(autoBarriers);

            auto preSRModeStr = readString("PreSR", "Mode");
            if (preSRModeStr.has_value())
            {
                std::string m = preSRModeStr.value();
                if (m == "Off" || m == "off" || m == "0")
                    PreSRMode.set_from_config(0);
                else if (m == "Pre-SR" || m == "pre-sr" || m == "1")
                    PreSRMode.set_from_config(1);
                else if (m == "Hybrid" || m == "hybrid" || m == "2")
                    PreSRMode.set_from_config(2);
            }
            else
            {
                auto preSRModeInt = readInt("PreSR", "Mode");
                if (preSRModeInt.has_value() && preSRModeInt.value() >= 0 && preSRModeInt.value() <= 2)
                    PreSRMode.set_from_config(preSRModeInt.value());
            }

            auto preSRBlend = readFloat("PreSR", "BlendIntensity");
            if (preSRBlend.has_value() && preSRBlend.value() >= 0.0f && preSRBlend.value() <= 1.0f)
                PreSRBlendIntensity.set_from_config(preSRBlend);

            SkinPreservationEnable.set_from_config(readBool("SkinPreservation", "Enable"));
            auto skinStrength = readFloat("SkinPreservation", "SkinDetailStrength");
            if (skinStrength.has_value() && skinStrength.value() >= 0.0f && skinStrength.value() <= 1.0f)
                SkinDetailStrength.set_from_config(skinStrength);

            // HispaOptiScaler v1.0.4-dev1: DLSS Core Upstream
            DLSSMVJitterCorrection.set_from_config(readBool("DLSS", "MVJitterCorrection"));
            auto dlssPreset = readInt("DLSS", "OverridePreset");
            if (dlssPreset.has_value() && dlssPreset.value() >= 0 && dlssPreset.value() <= 7)
                DLSSOverridePreset.set_from_config(dlssPreset.value());
        }

        // NvngxFG
        {
            if (auto setting = readBool("Nukems", "MakeDepthCopy"); setting.has_value() && setting.value())
                NvngxFGMakeDepthCopy.set_from_config(setting); // For compat with older config
            else
                NvngxFGMakeDepthCopy.set_from_config(readBool("NvngxFG", "MakeDepthCopy"));

            NvngxFGDispatchFlags.set_from_config(readUInt("NvngxFG", "DispatchFlags"));
            NvngxFGShowDebug.set_from_config(readBool("NvngxFG", "ShowDebug"));
            NvngxFGDisableHudless.set_from_config(readBool("NvngxFG", "DisableHudless"));
        }

        // Logging
        {
            LogToFile.set_from_config(readBool("Log", "LogToFile"));
            LogLevel.set_from_config(readInt("Log", "LogLevel"));
            LogToConsole.set_from_config(readBool("Log", "LogToConsole"));
            LogToDebug.set_from_config(readBool("Log", "LogToDebug"));
            LogToNGX.set_from_config(readBool("Log", "LogToNGX"));
            OpenConsole.set_from_config(readBool("Log", "OpenConsole"));
            DebugWait.set_from_config(readBool("Log", "DebugWait"));
            LogSingleFile.set_from_config(readBool("Log", "SingleFile"));
            LogAsync.set_from_config(readBool("Log", "LogAsync"));
            LogAsyncThreads.set_from_config(readInt("Log", "LogAsyncThreads"));
            CaptureStreamlineLog.set_from_config(readBool("Log", "CaptureStreamlineLog"));

            {
                auto setting = readString("Log", "LogFileName", false);

                if (setting.has_value() && setting.value().empty())
                    setting = std::nullopt;

                auto path = std::filesystem::path(setting.value_or(wstring_to_string(LogFileName.value_or_default())));
                auto filenameStem = path.stem();

                auto filename =
                    std::filesystem::path(LogSingleFile.value_or_default()
                                              ? filenameStem.wstring() + L".log"
                                              : filenameStem.wstring() + L"_" + std::to_wstring(GetTicks()) + L".log");

                if (setting.has_value())
                {
                    if (path.has_root_path())
                        LogFileName.set_from_config((path.parent_path() / filename).wstring());
                    else
                        LogFileName.set_from_config((Util::DllPath().parent_path() / filename).wstring());
                }
                else
                {
                    if (path.has_root_path())
                        LogFileName.set_volatile_value((path.parent_path() / filename).wstring());
                    else
                        LogFileName.set_volatile_value((Util::DllPath().parent_path() / filename).wstring());
                }
            }
        }

        // Sharpness
        {
            SharpnessShader.set_from_config(readString("Sharpness", "Shader", true).transform(CodeToSharpnessShader));
            OverrideSharpness.set_from_config(readBool("Sharpness", "OverrideSharpness"));

            if (auto setting = readFloat("Sharpness", "Sharpness"); setting.has_value())
                Sharpness.set_from_config(std::clamp(setting.value(), 0.0f, 1.3f));
        }

        // Menu
        {
            if (auto setting = readFloat("Menu", "Scale"); setting.has_value())
                MenuScale.set_from_config(std::clamp(setting.value(), 0.5f, 2.0f));

            // Don't enable again if set false because of Linux issue
            OverlayMenu.set_from_config(readBool("Menu", "OverlayMenu"));
            ShortcutKey.set_from_config(readInt("Menu", "ShortcutKey"));
            ExtendedLimits.set_from_config(readBool("Menu", "ExtendedLimits"));
            ShowFps.set_from_config(readBool("Menu", "ShowFps"));
            UseHQFont.set_from_config(readBool("Menu", "UseHQFont"));
            DisableSplash.set_from_config(readBool("Menu", "DisableSplash"));

            if (auto setting = readUInt("Menu", "FpsOverlayPos"); setting.has_value())
            {
                FpsOverlayPosition.set_from_config(
                    (FpsOverlayPos) std::clamp(setting.value(), 0U, FpsOverlayPos_COUNT - 1));
            }

            if (auto setting = readUInt("Menu", "FpsOverlayType"); setting.has_value())
            {
                FpsOverlayType.set_from_config((FpsOverlay) std::clamp(setting.value(), 0U, FpsOverlay_COUNT - 1));
            }

            FpsShortcutKey.set_from_config(readInt("Menu", "FpsShortcutKey"));
            FpsCycleShortcutKey.set_from_config(readInt("Menu", "FpsCycleShortcutKey"));
            FpsOverlayHorizontal.set_from_config(readBool("Menu", "FpsOverlayHorizontal"));

            if (auto setting = readFloat("Menu", "FpsOverlayAlpha"); setting.has_value())
                FpsOverlayAlpha.set_from_config(std::clamp(setting.value(), 0.0f, 1.0f));

            if (auto setting = readFloat("Menu", "FpsScale"); setting.has_value())
                FpsScale.set_from_config(std::clamp(setting.value(), 0.5f, 2.0f));

            ShowReflexInputLatency.set_from_config(readBool("Menu", "ShowReflexInputLatency"));
            if (auto setting = readInt("Menu", "ReflexLatencyAvgSamples"); setting.has_value())
                ReflexLatencyAvgSamples.set_from_config(std::clamp(setting.value(), 1, 32));

            FontSize.set_from_config(readFloat("Menu", "FontSize"));
            TTFFontPath.set_from_config(readWString("Menu", "TTFFontPath"));

            FGShortcutKey.set_from_config(readInt("Menu", "FGShortcutKey"));

            LightTheme.set_from_config(readBool("Menu", "LightTheme"));
            OverlaysUseTheme.set_from_config(readBool("Menu", "OverlaysUseTheme"));
            MenuAccentColorR.set_from_config(readFloat("Menu", "AccentColorR"));
            MenuAccentColorG.set_from_config(readFloat("Menu", "AccentColorG"));
            MenuAccentColorB.set_from_config(readFloat("Menu", "AccentColorB"));
            MenuBGColorR.set_from_config(readFloat("Menu", "BGColorR"));
            MenuBGColorG.set_from_config(readFloat("Menu", "BGColorG"));
            MenuBGColorB.set_from_config(readFloat("Menu", "BGColorB"));
            MenuBGColorA.set_from_config(readFloat("Menu", "BGColorA"));
            MenuPassClicksToGameWindow.set_from_config(readBool("Menu", "PassClicksToGameWindow"));
        }

        // Vulkan
        {
            VulkanDualLayerPresentHook.set_from_config(readBool("Vulkan", "DualLayerPresentHook"));
            if (auto wms = readInt("Vulkan", "MenuDrawWatchdogMs"); wms.has_value())
                VulkanMenuDrawWatchdogMs.set_from_config(std::clamp(wms.value(), 200, 2000));
        }

        // Stuttometer
        {
            StuttometerAutoStart.set_from_config(readBool("Stuttometer", "AutoStartOnLaunch"));
            if (auto sp = readInt("Stuttometer", "Preset"); sp.has_value())
                StuttometerPreset.set_from_config(std::clamp(sp.value(), 0, 3));
            if (auto sm = readFloat("Stuttometer", "SpikeMultiplier");
                sm.has_value() && std::isfinite(sm.value()))
                StuttometerSpikeMultiplier.set_from_config(std::clamp(sm.value(), 1.2f, 6.0f));
            if (auto md = readFloat("Stuttometer", "MinSpikeDeltaMs");
                md.has_value() && std::isfinite(md.value()))
                StuttometerMinSpikeDeltaMs.set_from_config(std::clamp(md.value(), 1.0f, 30.0f));
            StuttometerTransitionSalience.set_from_config(readBool("Stuttometer", "TransitionSalience"));
            StuttometerAudioTrigger.set_from_config(readBool("Stuttometer", "AudioTrigger"));
        }

        // Hooks
        {
            HookOriginalNvngxOnly.set_from_config(readBool("Hooks", "HookOriginalNvngxOnly"));
            EarlyHooking.set_from_config(readBool("Hooks", "EarlyHooking"));
            UseNtdllHooks.set_from_config(readBool("Hooks", "UseNtdllHooks"));
        }

        // RCAS
        {
            RcasEnabled.set_from_config(readBool("CAS", "Enabled"));

            MotionSharpnessEnabled.set_from_config(readBool("CAS", "MotionSharpnessEnabled"));

            if (auto setting = readFloat("CAS", "MotionSharpness"); setting.has_value())
                MotionSharpness.set_from_config(std::clamp(setting.value(), -1.3f, 1.3f));

            if (auto setting = readFloat("CAS", "MotionThreshold"); setting.has_value())
                MotionThreshold.set_from_config(std::clamp(setting.value(), 0.0f, 100.0f));

            if (auto setting = readFloat("CAS", "MotionScaleLimit"); setting.has_value())
                MotionScaleLimit.set_from_config(std::clamp(setting.value(), 0.01f, 100.0f));

            ContrastEnabled.set_from_config(readBool("CAS", "ContrastEnabled"));
            if (auto setting = readFloat("CAS", "Contrast"); setting.has_value())
                Contrast.set_from_config(std::clamp(setting.value(), -2.0f, 2.0f));

            DADepthScale.set_from_config(readFloat("CAS", "DADepthScale"));
            DADepthBias.set_from_config(readFloat("CAS", "DADepthBias"));
            DAClampOutput.set_from_config(readBool("CAS", "DAClampOutput"));

            if (auto setting = readInt("CAS", "BabaNeuralModel"); setting.has_value())
                BabaNeuralModel.set_from_config(std::clamp(setting.value(), 0, 1));
            if (auto setting = readFloat("CAS", "BabaNeuralEdgeResponse"); setting.has_value())
                BabaNeuralEdgeResponse.set_from_config(std::clamp(setting.value(), -1.0f, 1.0f));
            if (auto setting = readInt("CAS", "BabaNeuralDebugView"); setting.has_value())
                BabaNeuralDebugView.set_from_config(std::clamp(setting.value(), 0, 2));
            if (auto setting = readInt("CAS", "BabaNeuralLinearMode"); setting.has_value())
                BabaNeuralLinearMode.set_from_config(std::clamp(setting.value(), 0, 2));

            if (auto setting = readInt("CAS", "OptiSharpenModel"); setting.has_value())
                OptiSharpenModel.set_from_config(std::clamp(setting.value(), 0, 5));
            if (auto setting = readInt("CAS", "OptiSharpenDebugView"); setting.has_value())
                OptiSharpenDebugView.set_from_config(std::clamp(setting.value(), 0, 2));

            MotionSharpnessDebug.set_from_config(readBool("CAS", "SharpenerDebug"));
        }

        // Magnifier
        {
            MagnifierEnabled.set_from_config(readBool("Magnifier", "Enabled"));

            if (auto setting = readFloat("Magnifier", "Size"); setting.has_value())
                MagnifierSize.set_from_config(std::clamp(setting.value(), 0.0f, 100.0f));

            if (auto setting = readInt("Magnifier", "ZoomFactor"); setting.has_value())
                MagnifierZoomFactor.set_from_config(std::clamp(setting.value(), 2, 20));

            if (auto setting = readFloat("Magnifier", "BorderSize"); setting.has_value())
                MagnifierBorderSize.set_from_config(std::clamp(setting.value(), 0.0f, 2.0f));

            if (auto setting = readFloat("Magnifier", "CursorOffsetX"); setting.has_value())
                MagnifierCursorOffsetX.set_from_config(std::clamp(setting.value(), -1000.f, 1000.f));
            if (auto setting = readFloat("Magnifier", "CursorOffsetY"); setting.has_value())
                MagnifierCursorOffsetY.set_from_config(std::clamp(setting.value(), -1000.f, 1000.f));

            if (auto setting = readFloat("Magnifier", "StaticPosX"); setting.has_value())
                MagnifierStaticPosX.set_from_config(std::clamp(setting.value(), 0.0f, 100.0f));
            if (auto setting = readFloat("Magnifier", "StaticPosY"); setting.has_value())
                MagnifierStaticPosY.set_from_config(std::clamp(setting.value(), 0.0f, 100.0f));
        }

        // Output Scaling
        {
            OutputScalingEnabled.set_from_config(readBool("OutputScaling", "Enabled"));

            if (auto v = readEnum<Scaler>("OutputScaling", "Downscaler"))
                OutputScalingDownscaler.set_from_config(*v);
            else
                OutputScalingDownscaler.reset();

            if (auto setting = readFloat("OutputScaling", "Multiplier"); setting.has_value())
                OutputScalingMultiplier.set_from_config(std::clamp(setting.value(), 0.5f, 3.0f));
        }

        // Init Flags
        {
            AutoExposure.set_from_config(readBool("InitFlags", "AutoExposure"));
            HDR.set_from_config(readBool("InitFlags", "HDR"));
            DepthInverted.set_from_config(readBool("InitFlags", "DepthInverted"));
            JitterCancellation.set_from_config(readBool("InitFlags", "JitterCancellation"));
            DisplayResolution.set_from_config(readBool("InitFlags", "DisplayResolution"));
            DisableReactiveMask.set_from_config(readBool("InitFlags", "DisableReactiveMask"));
        }

        // DRS
        {
            DrsMinOverrideEnabled.set_from_config(readBool("DRS", "DrsMinOverrideEnabled"));
            DrsMaxOverrideEnabled.set_from_config(readBool("DRS", "DrsMaxOverrideEnabled"));
        }

        // Upscale Ratio Override
        {
            UpscaleRatioOverrideEnabled.set_from_config(readBool("UpscaleRatio", "UpscaleRatioOverrideEnabled"));
            UpscaleRatioOverrideValue.set_from_config(readFloat("UpscaleRatio", "UpscaleRatioOverrideValue"));
        }

        // Quality Overrides
        {
            QualityRatioOverrideEnabled.set_from_config(readBool("QualityOverrides", "QualityRatioOverrideEnabled"));
            QualityRatio_DLAA.set_from_config(readFloat("QualityOverrides", "QualityRatioDLAA"));
            QualityRatio_UltraQuality.set_from_config(readFloat("QualityOverrides", "QualityRatioUltraQuality"));
            QualityRatio_Quality.set_from_config(readFloat("QualityOverrides", "QualityRatioQuality"));
            QualityRatio_Balanced.set_from_config(readFloat("QualityOverrides", "QualityRatioBalanced"));
            QualityRatio_Performance.set_from_config(readFloat("QualityOverrides", "QualityRatioPerformance"));
            QualityRatio_UltraPerformance.set_from_config(
                readFloat("QualityOverrides", "QualityRatioUltraPerformance"));
        }

        // Anisotropy
        {
            if (auto setting = readInt("Anisotropy", "AnisotropyOverride");
                setting.has_value() && setting.value() <= 16 && setting.value() >= 1)
                AnisotropyOverride.set_from_config(setting);

            if (AnisotropyOverride.has_value() && (AnisotropyOverride.value() > 16 || AnisotropyOverride.value() < 1))
                AnisotropyOverride.reset();

            AnisotropySkipPointFilter.set_from_config(readBool("Anisotropy", "SkipPointFilter"));
            AnisotropyModifyComp.set_from_config(readBool("Anisotropy", "AFModifyComparison"));
            AnisotropyModifyMinMax.set_from_config(readBool("Anisotropy", "AFModifyMinMax"));
        }

        // Mipmap
        {
            if (auto setting = readFloat("Mipmap", "MipmapBiasOverride");
                setting.has_value() && setting.value() <= 15.0 && setting.value() >= -15.0)
                MipmapBiasOverride.set_from_config(setting);

            // Unsure if that's needed but it resets invalid MipmapBiasOverride on config reload
            // Unexpected place for it but could be playing a role
            if (MipmapBiasOverride.has_value() &&
                (MipmapBiasOverride.value() > 15.0 || MipmapBiasOverride.value() < -15.0))
                MipmapBiasOverride.reset();

            MipmapBiasFixedOverride.set_from_config(readBool("Mipmap", "MipmapBiasFixedOverride"));
            MipmapBiasScaleOverride.set_from_config(readBool("Mipmap", "MipmapBiasScaleOverride"));
            MipmapBiasOverrideAll.set_from_config(readBool("Mipmap", "MipmapBiasOverrideAll"));
        }

        // Process Filter
        {
            ProcessExclusionList.set_from_config(readWString("ProcessFilter", "ProcessExclusionList", true));
            TargetProcess.set_from_config(readWString("ProcessFilter", "TargetProcessName", true));
        }

        // Hotfixes
        {
            CheckForUpdate.set_from_config(readBool("Hotfix", "CheckForUpdate"));
            DisableOverlays.set_from_config(readBool("Hotfix", "DisableOverlays"));

            SimulateWaitableObject.set_from_config(readBool("Hotfix", "SimulateWaitableObject"));

            RoundInternalResolution.set_from_config(readInt("Hotfix", "RoundInternalResolution"));

            RestoreComputeSignature.set_from_config(readBool("Hotfix", "RestoreComputeSignature"));
            RestoreGraphicSignature.set_from_config(readBool("Hotfix", "RestoreGraphicSignature"));
            ExtendedStateRestore.set_from_config(readBool("Hotfix", "ExtendedStateRestore"));
            PreferDedicatedGpu.set_from_config(readBool("Hotfix", "PreferDedicatedGpu"));
            PreferFirstDedicatedGpu.set_from_config(readBool("Hotfix", "PreferFirstDedicatedGpu"));
            SkipFirstFrames.set_from_config(readInt("Hotfix", "SkipFirstFrames"));
            UsePrecompiledShaders.set_from_config(readBool("Hotfix", "UsePrecompiledShaders"));
            ColorResourceBarrier.set_from_config(readInt("Hotfix", "ColorResourceBarrier"));
            MVResourceBarrier.set_from_config(readInt("Hotfix", "MotionVectorResourceBarrier"));
            DepthResourceBarrier.set_from_config(readInt("Hotfix", "DepthResourceBarrier"));
            MaskResourceBarrier.set_from_config(readInt("Hotfix", "ColorMaskResourceBarrier"));
            ExposureResourceBarrier.set_from_config(readInt("Hotfix", "ExposureResourceBarrier"));
            OutputResourceBarrier.set_from_config(readInt("Hotfix", "OutputResourceBarrier"));
            CreateD3D12DeviceForLuma.set_from_config(readBool("Hotfix", "CreateD3D12DeviceForLuma"));
        }

        // Dx11 with Dx12
        {
            Dx11DelayedInit.set_from_config(readInt("Dx11withDx12", "UseDelayedInit"));
            DontUseNTShared.set_from_config(readBool("Dx11withDx12", "DontUseNTShared"));
        }

        // NvApi
        {
            DisableFlipMetering.set_from_config(readBool("NvApi", "DisableFlipMetering"));
        }

        // Spoofing
        {
            DxgiSpoofing.set_from_config(readBool("Spoofing", "Dxgi"));
            DxgiFactoryWrapping.set_from_config(readBool("Spoofing", "DxgiFactoryWrapping"));
            DxgiBlacklist.set_from_config(readString("Spoofing", "DxgiBlacklist"));
            DxgiVRAM.set_from_config(readInt("Spoofing", "DxgiVRAM"));
            VulkanSpoofing.set_from_config(readBool("Spoofing", "Vulkan"));
            VulkanExtensionSpoofing.set_from_config(readBool("Spoofing", "VulkanExtensionSpoofing"));
            VulkanVRAM.set_from_config(readInt("Spoofing", "VulkanVRAM"));
            SpoofedGPUName.set_from_config(readWString("Spoofing", "SpoofedGPUName"));
            StreamlineSpoofing.set_from_config(readBool("Spoofing", "StreamlineSpoofing"));
            SpoofHAGS.set_from_config(readBool("Spoofing", "SpoofHAGS"));
            SpoofFeatureLevel.set_from_config(readBool("Spoofing", "D3DFeatureLevel"));
            SpoofedVendorId.set_from_config(readUInt("Spoofing", "SpoofedVendorId"));
            SpoofedDeviceId.set_from_config(readUInt("Spoofing", "SpoofedDeviceId"));
            TargetVendorId.set_from_config(readUInt("Spoofing", "TargetVendorId"));
            TargetDeviceId.set_from_config(readUInt("Spoofing", "TargetDeviceId"));
            UESpoofIntelAtomics64.set_from_config(readBool("Spoofing", "UEIntelAtomics"));
            SpoofRegistry.set_from_config(readBool("Spoofing", "Registry"));
            SpoofedDriver.set_from_config(readWString("Spoofing", "RegistryDriver"));
            SpoofUser32.set_from_config(readBool("Spoofing", "User32"));

            // Enable HAGS when DLSS-G will be used
            if (!SpoofHAGS.has_value())
            {
                SpoofHAGS.set_volatile_value(FGInput.value_or_default() == FGInput::NvngxFG ||
                                             FGInput.value_or_default() == FGInput::DLSSG);
            }
        }

        // fakenvapi
        {
            UseFakenvapi.set_from_config(readBool("fakenvapi", "UseFakenvapi"));
            ForceXeLL.set_from_config(readBool("fakenvapi", "ForceXeLL"));
            FN_ForceLatencyFlex.set_from_config(readBool("fakenvapi", "ForceLatencyFlex"));

            if (auto v = readEnum<LFXMode>("fakenvapi", "LatencyFlexMode"))
                FN_LatencyFlexMode.set_from_config(*v);
            else
                FN_LatencyFlexMode.reset();

            if (auto v = readEnum<ForceReflex>("fakenvapi", "ForceReflex"))
                FN_ForceReflex.set_from_config(*v);
            else
                FN_ForceReflex.reset();

            // DMFG is a mess with our reflex implementations, disable by default
            if (FGDLSSGOverrideForceDMFG.value_or_default() && !FN_ForceReflex.has_value())
                FN_ForceReflex.set_volatile_value(ForceReflex::ForceDisable);

            if (auto llIn = readString("fakenvapi", "LowLatencyInput"); llIn.has_value())
            {
                if (lstrcmpiA(llIn->c_str(), "game") == 0 || lstrcmpiA(llIn->c_str(), "none") == 0)
                    LowLatencyInput.set_from_config(LowLatencyInput::None);
                else if (lstrcmpiA(llIn->c_str(), "reflex") == 0)
                    LowLatencyInput.set_from_config(LowLatencyInput::Reflex);
                else if (lstrcmpiA(llIn->c_str(), "antilag2") == 0)
                    LowLatencyInput.set_from_config(LowLatencyInput::AntiLag2);
                else if (lstrcmpiA(llIn->c_str(), "xell") == 0)
                    LowLatencyInput.set_from_config(LowLatencyInput::XeLL);
                else if (lstrcmpiA(llIn->c_str(), "uelowlatency") == 0)
                    LowLatencyInput.set_from_config(LowLatencyInput::UeLowLatency);
            }
        }

        // Reflex 2 Frame Warp (optiscaler-reflex2 v0.7.3)
        {
            if (auto en = readBool("Reflex2", "Enabled"); en.has_value())
                Reflex2Enabled.set_from_config(en);
            else
                Reflex2Enabled.set_from_config(readBool("Reflex2", "FrameWarp"));

            if (auto cs = readInt("Reflex2", "CameraSource"); cs.has_value())
                Reflex2CameraSource.set_from_config(std::clamp(cs.value(), 0, 2));
            if (auto da = readFloat("Reflex2", "DrawAhead"); da.has_value() && std::isfinite(da.value()))
                Reflex2DrawAhead.set_from_config(std::clamp(da.value(), 0.0f, 1.0f));
            if (auto gm = readFloat("Reflex2", "FirstPersonGunMaskMeters"); gm.has_value() && std::isfinite(gm.value()))
                Reflex2FirstPersonGunMaskMeters.set_from_config(std::clamp(gm.value(), 0.0f, 2.0f));
            else if (auto gmLegacy = readFloat("Reflex2", "GunMaskDistanceMeters");
                     gmLegacy.has_value() && std::isfinite(gmLegacy.value()))
                Reflex2FirstPersonGunMaskMeters.set_from_config(std::clamp(gmLegacy.value(), 0.0f, 2.0f));
            Reflex2ThirdPersonCharMask.set_from_config(readBool("Reflex2", "ThirdPersonCharMask"));
            Reflex2AutoStaticHud.set_from_config(readBool("Reflex2", "AutoStaticHud"));
            if (auto mp = readInt("Reflex2", "MirrorEdgePadPx"); mp.has_value())
                Reflex2MirrorEdgePadPx.set_from_config(std::clamp((mp.value() + 4) & ~7, 0, 128));
            if (auto tm = readInt("Reflex2", "FgTimingMode"); tm.has_value())
                Reflex2FgTimingMode.set_from_config(std::clamp(tm.value(), 0, 2));
            Reflex2UseHudless.set_from_config(readBool("Reflex2", "UseHudless"));
            Reflex2ForceHudlessIn1x.set_from_config(readBool("Reflex2", "ForceHudlessIn1x"));
            if (auto lr = readFloat("Reflex2", "LatencyReduction"); lr.has_value() && std::isfinite(lr.value()))
                Reflex2LatencyReduction.set_from_config(std::clamp(lr.value(), 0.0f, 1.0f));
            if (auto id = readFloat("Reflex2", "InputDelayMs"); id.has_value() && std::isfinite(id.value()))
                Reflex2InputDelayMs.set_from_config(std::clamp(id.value(), 0.0f, 30.0f));
            if (auto ma = readFloat("Reflex2", "MaxAngleDeg"); ma.has_value() && std::isfinite(ma.value()))
                Reflex2MaxAngleDeg.set_from_config(std::clamp(ma.value(), 2.0f, 30.0f));
            Reflex2EdgeBlur.set_from_config(readBool("Reflex2", "EdgeBlur"));
            if (auto eb = readFloat("Reflex2", "EdgeBlurStrength"); eb.has_value() && std::isfinite(eb.value()))
                Reflex2EdgeBlurStrength.set_from_config(std::clamp(eb.value(), 0.1f, 1.5f));
            if (auto oz = readFloat("Reflex2", "OverscanZoomIn"); oz.has_value() && std::isfinite(oz.value()))
                Reflex2OverscanZoomIn.set_from_config(std::clamp(oz.value(), 0.0f, 0.15f));
            Reflex2AutoSensitivity.set_from_config(readBool("Reflex2", "AutoSensitivity"));
            Reflex2SkipWhenCameraStill.set_from_config(readBool("Reflex2", "SkipWhenCameraStill"));
        }

        // Inputs
        {
            EnableDlssInputs.set_from_config(readBool("Inputs", "EnableDlssInputs"));
            EnableXeSSInputs.set_from_config(readBool("Inputs", "EnableXeSSInputs"));
            XeSSUnrealDepthMvFix.set_from_config(readBool("Inputs", "XeSSUnrealDepthMvFix"));

            EnableFsr2Inputs.set_from_config(readBool("Inputs", "EnableFsr2Inputs"));
            UseFsr2Inputs.set_from_config(readBool("Inputs", "UseFsr2Inputs"));
            UseFsr2Dx11Inputs.set_from_config(readBool("Inputs", "UseFsr2Dx11Inputs"));
            UseFsr2VulkanInputs.set_from_config(readBool("Inputs", "UseFsr2VulkanInputs"));
            Fsr2Pattern.set_from_config(readBool("Inputs", "Fsr2Pattern"));

            EnableFsr3Inputs.set_from_config(readBool("Inputs", "EnableFsr3Inputs"));
            UseFsr3Inputs.set_from_config(readBool("Inputs", "UseFsr3Inputs"));
            Fsr3Pattern.set_from_config(readBool("Inputs", "Fsr3Pattern"));

            EnableFfxInputs.set_from_config(readBool("Inputs", "EnableFfxInputs"));
            UseFfxInputs.set_from_config(readBool("Inputs", "UseFfxInputs"));
            EnableHotSwapping.set_from_config(readBool("Inputs", "EnableHotSwapping"));
        }

        // Plugins
        {
            PluginPath.set_from_config(readWString("Plugins", "Path"));
            LoadSpecialK.set_from_config(readBool("Plugins", "LoadSpecialK"));
            LoadReShade.set_from_config(readBool("Plugins", "LoadReShade"));
            LoadCustomAmdxc64OnRdna2.set_from_config(readBool("Plugins", "LoadCustomAmdxc64OnRdna2"));
            LoadAsiPlugins.set_from_config(readBool("Plugins", "LoadAsiPlugins"));
            LateAsiPluginsDelay.set_from_config(readInt("Plugins", "LateAsiPluginsDelay"));
        }

        // HDR
        {
            ForceHDR.set_from_config(readBool("HDR", "ForceHDR"));
            UseHDR10.set_from_config(readBool("HDR", "UseHDR10"));
            SkipColorSpace.set_from_config(readBool("HDR", "SkipColorSpace"));
        }

        // V-Sync
        {
            OverrideVsync.set_from_config(readBool("V-Sync", "OverrideVsync"));
            ForceVsync.set_from_config(readBool("V-Sync", "ForceVsync"));
            VsyncInterval.set_from_config(readInt("V-Sync", "SyncInterval"));
        }

        // Libraries
        {
            MainDllPath.set_from_config(readWString("Libraries", "OptiDllPath"));

            NvngxPath.set_from_config(readWString("Libraries", "NvngxPath"));
            NVNGX_DLSS_Library.set_from_config(readWString("Libraries", "NvngxDlssPath"));
            DLSSFeaturePath.set_from_config(readWString("Libraries", "NvngxFeaturePath"));
            NvapiDllPath.set_from_config(readWString("Libraries", "NvapiPath"));

            FfxDx12Path.set_from_config(readWString("Libraries", "FfxDx12Path"));
            FfxDx12SRPath.set_from_config(readWString("Libraries", "FfxDx12SRPath"));
            FfxDx12FGPath.set_from_config(readWString("Libraries", "FfxDx12FGPath"));
            FfxDx12RRPath.set_from_config(readWString("Libraries", "FfxDx12RRPath"));
            FfxDx12RCPath.set_from_config(readWString("Libraries", "FfxDx12RCPath"));
            FfxVkPath.set_from_config(readWString("Libraries", "FfxVkPath"));

            XeSSLibrary.set_from_config(readWString("Libraries", "XeSSPath"));
            XeSSLibrary.set_from_config(readWString("Libraries", "XeFGPath"));
            XeSSLibrary.set_from_config(readWString("Libraries", "XeLLPath"));
            XeSSDx11Library.set_from_config(readWString("Libraries", "XeSSDx11Path"));
        }

        // Reading old configs for compatibility reasons
        {
            _DONTUSE_Fsr4ForceEnableInt8.set_from_config(readBool("FSR", "Fsr4ForceEnableInt8"));
        }

        return true;
    }

    return false;
}

bool Config::LoadFromPath(const wchar_t* InPath)
{
    std::filesystem::path iniPath(InPath);
    auto newPath = iniPath / fileName;

    if (Reload(newPath))
    {
        absoluteFileName = newPath;
        return true;
    }

    return false;
}

std::string GetBoolValue(std::optional<bool> value)
{
    if (!value.has_value())
        return "auto";

    return value.value() ? "true" : "false";
}

template <typename T> std::string GetIntValue(std::optional<T> value, bool getHex = false)
{
    if (!value.has_value())
        return "auto";

    if constexpr (std::is_enum_v<T>)
    {
        using Underlying = std::underlying_type_t<T>;
        Underlying v = static_cast<Underlying>(value.value());

        if (getHex)
            return std::format("{:#x}", v);

        return std::to_string(v);
    }
    else
    {
        if (getHex)
            return std::format("{:#x}", value.value());

        return std::to_string(value.value());
    }
}

std::string GetFloatValue(std::optional<float> value)
{
    if (!value.has_value())
        return "auto";

    return std::to_string(value.value());
}

bool Config::SaveIni()
{
    // Upscalers
    {
        auto SaveUpscaler = [&](const char* key, auto& upscalerSetting)
        {
            std::string value = upscalerSetting.value_for_config()
                                    .transform(UpscalerToCode) // Turn enum into string
                                    .value_or("auto");

            ini.SetValue("Upscalers", key, value.c_str());
        };

        SaveUpscaler("Dx11Upscaler", Instance()->Dx11Upscaler);
        SaveUpscaler("Dx12Upscaler", Instance()->Dx12Upscaler);
        SaveUpscaler("VulkanUpscaler", Instance()->VulkanUpscaler);
        ini.SetValue("Upscalers", "DlssAutoSizeRecovery",
                     GetBoolValue(Instance()->DlssAutoSizeRecovery.value_for_config()).c_str());
    }

    // Frame Generation
    {
        ini.SetValue("FrameGen", "Enabled", GetBoolValue(Instance()->FGEnabled.value_for_config()).c_str());
        ini.SetValue("FrameGen", "NativePassthrough", GetBoolValue(Instance()->FGNativePassthrough.value_for_config()).c_str());
        ini.SetValue("FrameGen", "DebugView", GetBoolValue(Instance()->FGDebugView.value_for_config()).c_str());
        std::string FGInputString = "auto";
        if (auto FGInputHeld = Instance()->FGInput.value_for_config(); FGInputHeld.has_value())
        {
            if (FGInputHeld.value() == FGInput::NoFG)
                FGInputString = "NoFG";
            else if (FGInputHeld.value() == FGInput::Upscaler)
                FGInputString = "Upscaler";
            else if (FGInputHeld.value() == FGInput::NvngxFG)
                FGInputString = "NvngxFG";
            else if (FGInputHeld.value() == FGInput::DLSSG)
                FGInputString = "DLSSG";
            else if (FGInputHeld.value() == FGInput::FSRFG)
                FGInputString = "FSRFG";
            else if (FGInputHeld.value() == FGInput::FSRFG30)
                FGInputString = "FSRFG30";
        }
        ini.SetValue("FrameGen", "FGInput", FGInputString.c_str());

        std::string FGOutputString = "auto";
        if (auto FGOutputHeld = Instance()->FGOutput.value_for_config(); FGOutputHeld.has_value())
        {
            if (FGOutputHeld.value() == FGOutput::NoFG)
                FGOutputString = "NoFG";
            else if (FGOutputHeld.value() == FGOutput::FSRFG)
                FGOutputString = "FSRFG";
            else if (FGOutputHeld.value() == FGOutput::XeFG)
                FGOutputString = "XeFG";
            else if (FGOutputHeld.value() == FGOutput::DLSSG)
                FGOutputString = "DLSSG";
        }
        ini.SetValue("FrameGen", "FGOutput", FGOutputString.c_str());

        std::string FGNvngxReplacementString = "auto";
        if (auto FGNvngxReplacementHeld = Instance()->FGNvngxReplacement.value_for_config();
            FGNvngxReplacementHeld.has_value())
        {
            if (FGNvngxReplacementHeld.value() == FGNvngxReplacement::None)
                FGNvngxReplacementString = "None";
            else if (FGNvngxReplacementHeld.value() == FGNvngxReplacement::Nukems)
                FGNvngxReplacementString = "Nukems";
            else if (FGNvngxReplacementHeld.value() == FGNvngxReplacement::Arturs)
                FGNvngxReplacementString = "Arturs";
            else if (FGNvngxReplacementHeld.value() == FGNvngxReplacement::FFX)
                FGNvngxReplacementString = "FFX";
            else if (FGNvngxReplacementHeld.value() == FGNvngxReplacement::Combo)
                FGNvngxReplacementString = "Combo";
        }
        ini.SetValue("FrameGen", "FGNvngxReplacement", FGNvngxReplacementString.c_str());

        std::optional<int> ftInput;
        if (Instance()->FTInput.has_value())
            ftInput = (int) Instance()->FTInput.value();

        ini.SetValue("FrameGen", "FTInput", GetIntValue(ftInput).c_str());
        ini.SetValue("FrameGen", "DrawUIOverFG", GetBoolValue(Instance()->FGDrawUIOverFG.value_for_config()).c_str());
        ini.SetValue("FrameGen", "UIPremultipliedAlpha",
                     GetBoolValue(Instance()->FGUIPremultipliedAlpha.value_for_config()).c_str());
        ini.SetValue("FrameGen", "DisableHudless",
                     GetBoolValue(Instance()->FGDisableHudless.value_for_config()).c_str());
        ini.SetValue("FrameGen", "DisableUI", GetBoolValue(Instance()->FGDisableUI.value_for_config()).c_str());
        ini.SetValue("FrameGen", "SkipReset", GetBoolValue(Instance()->FGSkipReset.value_for_config()).c_str());
        ini.SetValue("FrameGen", "RectLeft", GetIntValue(Instance()->FGRectLeft.value_for_config()).c_str());
        ini.SetValue("FrameGen", "RectTop", GetIntValue(Instance()->FGRectTop.value_for_config()).c_str());
        ini.SetValue("FrameGen", "RectWidth", GetIntValue(Instance()->FGRectWidth.value_for_config()).c_str());
        ini.SetValue("FrameGen", "RectHeight", GetIntValue(Instance()->FGRectHeight.value_for_config()).c_str());
        ini.SetValue("FrameGen", "AllowedFrameAhead",
                     GetIntValue(Instance()->FGAllowedFrameAhead.value_for_config()).c_str());
        ini.SetValue("FrameGen", "DepthValidNow", GetBoolValue(Instance()->FGDepthValidNow.value_for_config()).c_str());
        ini.SetValue("FrameGen", "VelocityValidNow",
                     GetBoolValue(Instance()->FGVelocityValidNow.value_for_config()).c_str());
        ini.SetValue("FrameGen", "HudlessValidNow",
                     GetBoolValue(Instance()->FGHudlessValidNow.value_for_config()).c_str());
        ini.SetValue("FrameGen", "OnlyAcceptFirstHudless",
                     GetBoolValue(Instance()->FGOnlyAcceptFirstHudless.value_for_config()).c_str());
        ini.SetValue("FrameGen", "PreserveSwapChain",
                     GetBoolValue(Instance()->FGPreserveSwapChain.value_for_config()).c_str());
        ini.SetValue("FrameGen", "SkipResizeBuffers",
                     GetBoolValue(Instance()->FGSkipResizeBuffers.value_for_config()).c_str());
        ini.SetValue("FrameGen", "SkipForeignSwapChain",
                     GetBoolValue(Instance()->FGSkipForeignSwapChain.value_for_config()).c_str());
        ini.SetValue("FrameGen", "ModifyBufferState",
                     GetBoolValue(Instance()->FGModifyBufferState.value_for_config()).c_str());
        ini.SetValue("FrameGen", "ModifySCIndex", GetBoolValue(Instance()->FGModifySCIndex.value_for_config()).c_str());
        ini.SetValue("FrameGen", "HudCutoff", GetFloatValue(Instance()->FGHudCutoff.value_for_config()).c_str());
    }

    // FSR FG output
    {
        ini.SetValue("FSRFG", "DebugTearLines", GetBoolValue(Instance()->FGDebugTearLines.value_for_config()).c_str());
        ini.SetValue("FSRFG", "DebugResetLines",
                     GetBoolValue(Instance()->FGDebugResetLines.value_for_config()).c_str());
        ini.SetValue("FSRFG", "DebugPacingLines",
                     GetBoolValue(Instance()->FGDebugPacingLines.value_for_config()).c_str());
        ini.SetValue("FSRFG", "AllowAsync", GetBoolValue(Instance()->FGAsync.value_for_config()).c_str());
        ini.SetValue("FSRFG", "UseMutexForSwapchain",
                     GetBoolValue(Instance()->FGUseMutexForSwapchain.value_for_config()).c_str());
        ini.SetValue("FSRFG", "FramePacingTuning",
                     GetBoolValue(Instance()->FGFramePacingTuning.value_for_config()).c_str());
        ini.SetValue("FSRFG", "FPTSafetyMarginInMs",
                     GetFloatValue(Instance()->FGFPTSafetyMarginInMs.value_for_config()).c_str());
        ini.SetValue("FSRFG", "FPTVarianceFactor",
                     GetFloatValue(Instance()->FGFPTVarianceFactor.value_for_config()).c_str());
        ini.SetValue("FSRFG", "FPTHybridSpin",
                     GetBoolValue(Instance()->FGFPTAllowHybridSpin.value_for_config()).c_str());
        ini.SetValue("FSRFG", "FPTHybridSpinTime",
                     GetIntValue(Instance()->FGFPTHybridSpinTime.value_for_config()).c_str());
        ini.SetValue("FSRFG", "FPTWaitForSingleObjectOnFence",
                     GetBoolValue(Instance()->FGFPTAllowWaitForSingleObjectOnFence.value_for_config()).c_str());
        ini.SetValue("FSRFG", "EnableWatermark",
                     GetBoolValue(Instance()->FSRFGEnableWatermark.value_for_config()).c_str());
    }

    // XeFG output
    {
        ini.SetValue("XeFG", "InterpolationCount",
                     GetIntValue(Instance()->FGXeFGInterpolationCount.value_for_config()).c_str());
        ini.SetValue("XeFG", "IgnoreInitChecks",
                     GetBoolValue(Instance()->FGXeFGIgnoreInitChecks.value_for_config()).c_str());
        ini.SetValue("XeFG", "UIComposition", GetBoolValue(Instance()->FGXeFGUIComposition.value_for_config()).c_str());
        ini.SetValue("XeFG", "DepthInverted", GetBoolValue(Instance()->FGXeFGDepthInverted.value_for_config()).c_str());
        ini.SetValue("XeFG", "JitteredMV", GetBoolValue(Instance()->FGXeFGJitteredMV.value_for_config()).c_str());
        ini.SetValue("XeFG", "HighResMV", GetBoolValue(Instance()->FGXeFGHighResMV.value_for_config()).c_str());
        ini.SetValue("XeFG", "DebugView", GetBoolValue(Instance()->FGXeFGDebugView.value_for_config()).c_str());
        ini.SetValue("XeFG", "ForceBorderless",
                     GetBoolValue(Instance()->FGXeFGForceBorderless.value_for_config()).c_str());
        ini.SetValue("XeFG", "DepthResample",
                     GetBoolValue(Instance()->XeFGDepthResample.value_for_config()).c_str());
        ini.SetValue("XeFG", "PaceWithFpsCap",
                     GetBoolValue(Instance()->XeFGPaceWithFpsCap.value_for_config()).c_str());
        ini.SetValue("XeFG", "SceneChangeThreshold",
                     GetFloatValue(Instance()->XeFGSceneChangeThreshold.value_for_config()).c_str());
        ini.SetValue("XeMFG", "DynamicMFG",
                     GetBoolValue(Instance()->XeMfgDynamic.value_for_config()).c_str());
        ini.SetValue("XeMFG", "DynamicTargetFps",
                     GetIntValue(Instance()->XeMfgDynamicTargetFps.value_for_config()).c_str());
        ini.SetValue("XeMFG", "ForceUIRecomposition",
                     GetBoolValue(Instance()->XeMfgForceUiRecomposition.value_for_config()).c_str());
    }

    {
        ini.SetValue("DLSSG", "InterpolationCount",
                     GetIntValue(Instance()->FGDLSSGInterpolationCount.value_for_config()).c_str());
        ini.SetValue("DLSSG", "UseGamesReflexMarkers",
                     GetBoolValue(Instance()->FGDLSSGUseGamesReflexMarkers.value_for_config()).c_str());
        ini.SetValue("DLSSG", "OverrideInterpolationCount",
                     GetIntValue(Instance()->FGDLSSGOverrideInterpolationCount.value_for_config()).c_str());
        ini.SetValue("DLSSG", "FramerateTargetDMFG",
                     GetFloatValue(Instance()->FGDLSSGFramerateTargetDMFG.value_for_config()).c_str());
        ini.SetValue("DLSSG", "OverrideForceDMFG",
                     GetBoolValue(Instance()->FGDLSSGOverrideForceDMFG.value_for_config()).c_str());
        ini.SetValue("DLSSG", "ForceDMFG", GetBoolValue(Instance()->FGDLSSGForceDMFG.value_for_config()).c_str());
        ini.SetValue("DLSSG", "IgnoreDriverOtaOverride",
                     GetBoolValue(Instance()->DlssGIgnoreDriverOtaOverride.value_for_config()).c_str());
    }

    // OptiFG
    {
        ini.SetValue("OptiFG", "DisableHUDFix", GetBoolValue(Instance()->FGDisableHUDFix.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HUDFix", GetBoolValue(Instance()->FGHUDFix.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HUDLimit", GetIntValue(Instance()->FGHUDLimit.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HUDFixExtended", GetBoolValue(Instance()->FGHUDFixExtended.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HUDFixImmediate",
                     GetBoolValue(Instance()->FGImmediateCapture.value_for_config()).c_str());
        ini.SetValue("OptiFG", "UseShards", GetBoolValue(Instance()->FGUseShards.value_for_config()).c_str());
        ini.SetValue("OptiFG", "AlwaysTrackHeaps",
                     GetBoolValue(Instance()->FGAlwaysTrackHeaps.value_for_config()).c_str());
        ini.SetValue("OptiFG", "ResourceBlocking",
                     GetBoolValue(Instance()->FGResourceBlocking.value_for_config()).c_str());
        ini.SetValue("OptiFG", "MakeDepthCopy", GetBoolValue(Instance()->FGMakeDepthCopy.value_for_config()).c_str());
        ini.SetValue("OptiFG", "MakeMVCopy", GetBoolValue(Instance()->FGMakeMVCopy.value_for_config()).c_str());

        ini.SetValue("OptiFG", "HudfixDisableRTV",
                     GetBoolValue(Instance()->FGHudfixDisableRTV.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableSRV",
                     GetBoolValue(Instance()->FGHudfixDisableSRV.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableUAV",
                     GetBoolValue(Instance()->FGHudfixDisableUAV.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableOM",
                     GetBoolValue(Instance()->FGHudfixDisableOM.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableDispatch",
                     GetBoolValue(Instance()->FGHudfixDisableDispatch.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableDI",
                     GetBoolValue(Instance()->FGHudfixDisableDI.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableDII",
                     GetBoolValue(Instance()->FGHudfixDisableDII.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableSCR",
                     GetBoolValue(Instance()->FGHudfixDisableSCR.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HudfixDisableSGR",
                     GetBoolValue(Instance()->FGHudfixDisableSGR.value_for_config()).c_str());

        ini.SetValue("OptiFG", "EnableDepthScale",
                     GetBoolValue(Instance()->FGEnableDepthScale.value_for_config()).c_str());
        ini.SetValue("OptiFG", "DepthScaleMax", GetFloatValue(Instance()->FGDepthScaleMax.value_for_config()).c_str());
        ini.SetValue("OptiFG", "ScaleDepthForRR",
                     GetBoolValue(Instance()->FGScaleDepthForRR.value_for_config()).c_str());
        ini.SetValue("OptiFG", "DepthScaleFactor",
                     GetFloatValue(Instance()->FGDepthScaleFactor.value_for_config()).c_str());

        ini.SetValue("OptiFG", "HUDFixDontUseSwapchainBuffers",
                     GetBoolValue(Instance()->FGDontUseSwapchainBuffers.value_for_config()).c_str());
        ini.SetValue("OptiFG", "HUDFixRelaxedResolutionCheck",
                     GetBoolValue(Instance()->FGRelaxedResolutionCheck.value_for_config()).c_str());
        ini.SetValue("OptiFG", "ResourceFlip", GetBoolValue(Instance()->FGResourceFlip.value_for_config()).c_str());
        ini.SetValue("OptiFG", "ResourceFlipOffset",
                     GetBoolValue(Instance()->FGResourceFlipOffset.value_for_config()).c_str());

        ini.SetValue("OptiFG", "AlwaysCaptureFSRFGSwapchain",
                     GetBoolValue(Instance()->FGAlwaysCaptureFSRFGSwapchain.value_for_config()).c_str());
    }

    // FSR FG Inputs
    {
        ini.SetValue("FSRFGInputs", "SkipConfigForHudless",
                     GetBoolValue(Instance()->FSRFGSkipConfigForHudless.value_for_config()).c_str());
        ini.SetValue("FSRFGInputs", "SkipDispatchForHudless",
                     GetBoolValue(Instance()->FSRFGSkipDispatchForHudless.value_for_config()).c_str());
    }

    // Framerate
    {
        ini.SetValue("Framerate", "FramerateLimit",
                     GetFloatValue(Instance()->FramerateLimit.value_for_config()).c_str());
        ini.SetValue("Framerate", "LiveApply",
                     GetBoolValue(Instance()->FpsLimitLiveApply.value_for_config()).c_str());
        ini.SetValue("Framerate", "SingleReflexOwner",
                     GetBoolValue(Instance()->FpsLimitSingleReflexOwner.value_for_config()).c_str());
        ini.SetValue("Framerate", "UseFgMultiplier",
                     GetBoolValue(Instance()->FpsLimitUseFgMultiplier.value_for_config()).c_str());
        ini.SetValue("Framerate", "DeJitter",
                     GetBoolValue(Instance()->FpsLimitDeJitter.value_for_config()).c_str());
        ini.SetValue("Framerate", "DeJitterWindow",
                     GetIntValue(Instance()->FpsLimitDeJitterWindow.value_for_config()).c_str());
    }

    // Output Scaling
    {
        ini.SetValue("OutputScaling", "Enabled",
                     GetBoolValue(Instance()->OutputScalingEnabled.value_for_config()).c_str());
        ini.SetValue("OutputScaling", "Multiplier",
                     GetFloatValue(Instance()->OutputScalingMultiplier.value_for_config()).c_str());
        ini.SetValue("OutputScaling", "Downscaler", GetIntValue(Instance()->OutputScalingDownscaler).c_str());
    }

    // FSR common
    {
        ini.SetValue("FSR", "VerticalFov", GetFloatValue(Instance()->FsrVerticalFov.value_for_config()).c_str());
        ini.SetValue("FSR", "HorizontalFov", GetFloatValue(Instance()->FsrHorizontalFov.value_for_config()).c_str());
        ini.SetValue("FSR", "CameraNear", GetFloatValue(Instance()->FsrCameraNear.value_for_config()).c_str());
        ini.SetValue("FSR", "CameraFar", GetFloatValue(Instance()->FsrCameraFar.value_for_config()).c_str());
        ini.SetValue("FSR", "UseFsrInputValues",
                     GetBoolValue(Instance()->FsrUseFsrInputValues.value_for_config()).c_str());
    }

    // FSR
    {
        ini.SetValue("FSR", "VelocityFactor", GetFloatValue(Instance()->FsrVelocity.value_for_config()).c_str());
        ini.SetValue("FSR", "ReactiveScale", GetFloatValue(Instance()->FsrReactiveScale.value_for_config()).c_str());
        ini.SetValue("FSR", "ShadingScale", GetFloatValue(Instance()->FsrShadingScale.value_for_config()).c_str());
        ini.SetValue("FSR", "AccAddPerFrame", GetFloatValue(Instance()->FsrAccAddPerFrame.value_for_config()).c_str());
        ini.SetValue("FSR", "MinDisOccAcc", GetFloatValue(Instance()->FsrMinDisOccAcc.value_for_config()).c_str());
        ini.SetValue("FSR", "DebugView", GetBoolValue(Instance()->FsrDebugView.value_for_config()).c_str());
        ini.SetValue("FSR", "UpscalerIndex", GetIntValue(Instance()->FfxUpscalerIndex.value_for_config()).c_str());
        ini.SetValue("FSR", "FGIndex", GetIntValue(Instance()->FfxFGIndex.value_for_config()).c_str());
        ini.SetValue("FSR", "UseReactiveMaskForTransparency",
                     GetBoolValue(Instance()->FsrUseMaskForTransparency.value_for_config()).c_str());
        ini.SetValue("FSR", "DlssReactiveMaskBias",
                     GetFloatValue(Instance()->DlssReactiveMaskBias.value_for_config()).c_str());
        ini.SetValue("FSR", "Fsr4ForceModel", GetIntValue(Instance()->Fsr4ForceModel.value_for_config()).c_str());
        ini.SetValue("FSR", "Fsr4Preset", GetIntValue(Instance()->Fsr4Preset.value_for_config()).c_str());
        ini.SetValue("FSR", "Fsr4EnableWatermark",
                     GetBoolValue(Instance()->Fsr4EnableWatermark.value_for_config()).c_str());
        ini.SetValue("FSR", "Fsr4DoNotLoadAmdxc64",
                     GetBoolValue(Instance()->Fsr4DoNotLoadAmdxc64.value_for_config()).c_str());
        ini.SetValue("FSR", "FsrNonLinearColorSpace",
                     GetBoolValue(Instance()->FsrNonLinearColorSpace.value_for_config()).c_str());
        ini.SetValue("FSR", "FsrNonLinearPQ", GetBoolValue(Instance()->FsrNonLinearPQ.value_for_config()).c_str());
        ini.SetValue("FSR", "FsrNonLinearSRGB", GetBoolValue(Instance()->FsrNonLinearSRGB.value_for_config()).c_str());
        ini.SetValue("FSR", "FsrAgilitySDKUpgrade",
                     GetBoolValue(Instance()->FsrAgilitySDKUpgrade.value_for_config()).c_str());
    }

    // XeSS
    {
        ini.SetValue("XeSS", "BuildPipelines", GetBoolValue(Instance()->BuildPipelines.value_for_config()).c_str());
        ini.SetValue("XeSS", "CreateHeaps", GetBoolValue(Instance()->CreateHeaps.value_for_config()).c_str());
        ini.SetValue("XeSS", "NetworkModel", GetIntValue(Instance()->NetworkModel.value_for_config()).c_str());
    }

    // DLSS
    {
        ini.SetValue("DLSS", "Enabled", GetBoolValue(Instance()->DLSSEnabled.value_for_config()).c_str());

    // --- DLSS 5 Neural Rendering (OptiScaler/dlssnr) ---
    ini.SetValue("DlssNr", "Enabled", GetBoolValue(Instance()->DlssNrEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "UnlockGameNR",
                 GetBoolValue(Instance()->DlssNrUnlockGameNR.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Preload", GetBoolValue(Instance()->DlssNrPreload.value_for_config()).c_str());
    ini.SetValue("DlssNr", "KeepModelOnFormatFlip",
                 GetBoolValue(Instance()->DlssNrKeepModelOnFormatFlip.value_for_config()).c_str());
    ini.SetValue("DlssNr", "GpuSafeRetire",
                 GetBoolValue(Instance()->DlssNrGpuSafeRetire.value_for_config()).c_str());
    ini.SetValue("DlssNr", "IsolateMainFeature",
                 GetBoolValue(Instance()->DlssNrIsolateMainFeature.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ResidualEdgeGuiding",
                 GetBoolValue(Instance()->DlssNrResidualEdgeGuiding.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ResidualEdgeStrength",
                 GetFloatValue(Instance()->DlssNrResidualEdgeStrength.value_for_config()).c_str());
    {
        auto toggle = Instance()->DlssNrToggleKey.value_for_config();
        ini.SetValue("DlssNr", "ToggleKey", GetIntValue(toggle, toggle > 0).c_str());
    }
    ini.SetValue("DlssNr", "TransferStrength",
                 GetFloatValue(Instance()->DlssNrTransferStrength.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ColourStrength",
                 GetFloatValue(Instance()->DlssNrColourStrength.value_for_config()).c_str());
    ini.SetValue("DlssNr", "MaxRatio", GetFloatValue(Instance()->DlssNrMaxRatio.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Transfer", GetIntValue(Instance()->DlssNrTransfer.value_for_config()).c_str());

    ini.SetValue("DlssNr", "ProbeD3D11",
                 GetBoolValue(Instance()->DlssNrProbeD3D11.value_for_config()).c_str());
    ini.SetValue("DlssNr", "WhitePointFromExposure",
                 GetBoolValue(Instance()->DlssNrWhitePointFromExposure.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DebugView", GetIntValue(Instance()->DlssNrDebugView.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Compare", GetIntValue(Instance()->DlssNrCompare.value_for_config()).c_str());
    ini.SetValue("DlssNr", "CompareSplit",
                 GetFloatValue(Instance()->DlssNrCompareSplit.value_for_config()).c_str());
    ini.SetValue("DlssNr", "CompareZoom",
                 GetFloatValue(Instance()->DlssNrCompareZoom.value_for_config()).c_str());
    ini.SetValue("DlssNr", "CompareSwap",
                 GetBoolValue(Instance()->DlssNrCompareSwap.value_for_config()).c_str());
    ini.SetValue("DlssNr", "CompareTags",
                 GetBoolValue(Instance()->DlssNrCompareTags.value_for_config()).c_str());
    ini.SetValue("DlssNr", "TagScale",
                 GetFloatValue(Instance()->DlssNrTagScale.value_for_config()).c_str());
    ini.SetValue("DlssNr", "WorkingScale", GetFloatValue(Instance()->DlssNrWorkingScale.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ScalingDownscaler", GetIntValue(Instance()->DlssNrScalingDownscaler).c_str());
    ini.SetValue("DlssNr", "AutoCapture", GetBoolValue(Instance()->DlssNrAutoCapture.value_for_config()).c_str());

    // These were read every launch but never written, so nothing set through the menu survived a
    // restart -- the white-point source, both trims, the anchor, the pass count and the rest all
    // reset to default on the next run.
    ini.SetValue("DlssNr", "WhitePointSource", GetIntValue(Instance()->DlssNrWhitePointSource.value_for_config()).c_str());
    ini.SetValue("DlssNr", "WhitePointTrim", GetFloatValue(Instance()->DlssNrWhitePointTrim.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ScanTrim", GetFloatValue(Instance()->DlssNrScanTrim.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ScanAnchorValue", GetFloatValue(Instance()->DlssNrScanAnchorValue.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ScanAnchorWhitePoint", GetFloatValue(Instance()->DlssNrScanAnchorWhitePoint.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ScanAnchors", Instance()->DlssNrScanAnchors.value_for_config_or("").c_str());
    ini.SetValue("DlssNr", "ScanInverted", GetBoolValue(Instance()->DlssNrScanInverted.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ScanMeter", GetBoolValue(Instance()->DlssNrScanMeter.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Passes", GetIntValue(Instance()->DlssNrPasses.value_for_config()).c_str());
    ini.SetValue("DlssNr", "UseProxy", GetBoolValue(Instance()->DlssNrUseProxy.value_for_config()).c_str());
    ini.SetValue("DlssNr", "InitDiscardGuard", GetBoolValue(Instance()->DlssNrInitDiscardGuard.value_for_config()).c_str());
    ini.SetValue("DlssNr", "InitMaxDiscards", GetIntValue(Instance()->DlssNrInitMaxDiscards.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Fp8Enabled", GetBoolValue(Instance()->DlssNrFp8Enabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Int8Enabled", GetBoolValue(Instance()->DlssNrInt8Enabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "VulkanModelsEnabled",
                 GetBoolValue(Instance()->DlssNrVulkanModelsEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "CompareOtherModel",
                 GetIntValue(Instance()->DlssNrCompareOtherModel.value_for_config()).c_str());
    ini.SetValue("DlssNr", "WeightsSet", Instance()->DlssNrWeightsSet.value_for_config_or("").c_str());
    ini.SetValue("DlssNr", "WeightsSetA", Instance()->DlssNrWeightsSetA.value_for_config_or("").c_str());
    ini.SetValue("DlssNr", "WeightsSetB", Instance()->DlssNrWeightsSetB.value_for_config_or("").c_str());
    ini.SetValue("DlssNr", "PresetBWeightsSet", Instance()->DlssNrPresetBWeightsSet.value_for_config_or("auto").c_str());
    ini.SetValue("DlssNr", "ReserveAtStart", GetBoolValue(Instance()->DlssNrReserveAtStart.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ReadSkinFromModel", GetBoolValue(Instance()->DlssNrReadSkinFromModel.value_for_config()).c_str());
    ini.SetValue("DlssNr", "CalibratorEnabled", GetBoolValue(Instance()->DlssNrCalibratorEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "CalibratorSkinOpt", GetBoolValue(Instance()->DlssNrCalibratorSkinOpt.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AutoFreeVram", GetBoolValue(Instance()->DlssNrAutoFreeVram.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AutoFreeVramDelaySec", GetIntValue(Instance()->DlssNrAutoFreeVramDelaySec.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DetailReuseAntiTrail", GetBoolValue(Instance()->DlssNrDetailReuseAntiTrail.value_for_config()).c_str());
    ini.SetValue("FrameGen", "OptiFgClearGameDlssgHooks", GetBoolValue(Instance()->OptiFgClearGameDlssgHooks.value_for_config()).c_str());
    ini.SetValue("DLSSG", "DlssgPreset", Instance()->DlssgPreset.value_for_config_or("auto").c_str());
    ini.SetValue("DLSSG", "DlssgMaxFramesCeiling", GetIntValue(Instance()->DlssgMaxFramesCeiling.value_for_config()).c_str());
    ini.SetValue("Menu", "OverlayLockPrimaryWindow", GetBoolValue(Instance()->OverlayLockPrimaryWindow.value_for_config()).c_str());
    ini.SetValue("DlssNr", "StreamlineNativeBridge", GetBoolValue(Instance()->DlssNrStreamlineNativeBridge.value_for_config()).c_str());
    ini.SetValue("Dx12", "DeferredFeatureRelease", GetBoolValue(Instance()->DeferredFeatureRelease.value_for_config()).c_str());
    ini.SetValue("NvApi", "DisableOTA", GetBoolValue(Instance()->StreamlineDisableOta.value_for_config()).c_str());
    ini.SetValue("NvApi", "SkipNvidiaAppOverride", GetBoolValue(Instance()->StreamlineSkipNvidiaAppOverride.value_for_config()).c_str());
    ini.SetValue("CAS", "OptiSharpenPreset", GetIntValue(Instance()->OptiSharpenPreset.value_for_config()).c_str());
    ini.SetValue("CAS", "OptiSharpenHdrLimiter", GetFloatValue(Instance()->OptiSharpenHdrLimiter.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ProxyProbe", GetBoolValue(Instance()->DlssNrProxyProbe.value_for_config()).c_str());
    // ScanExposure is a developer override with no menu control; persist it so a set ini keeps it.
    ini.SetValue("DlssNr", "ScanExposure", GetBoolValue(Instance()->DlssNrScanExposure.value_for_config()).c_str());
    ini.SetValue("DlssNr", "WhitePointScale",
                 GetFloatValue(Instance()->DlssNrWhitePointScale.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Preset", GetIntValue(Instance()->DlssNrPreset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Intensity", GetFloatValue(Instance()->DlssNrIntensity.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Style", GetIntValue(Instance()->DlssNrStyle.value_for_config()).c_str());
    ini.SetValue("DlssNr", "LocalStructure",
                 GetFloatValue(Instance()->DlssNrLocalStructure.value_for_config()).c_str());
    ini.SetValue("DlssNr", "LocalTone", GetFloatValue(Instance()->DlssNrLocalTone.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SkinStructure",
                 GetFloatValue(Instance()->DlssNrSkinStructure.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AutoMask", GetBoolValue(Instance()->DlssNrAutoMask.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ReversibleMode", GetIntValue(Instance()->DlssNrReversibleMode.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ApplyModel", GetBoolValue(Instance()->DlssNrApplyModel.value_for_config()).c_str());
    ini.SetValue("DlssNr", "HoldFrame", GetBoolValue(Instance()->DlssNrHoldFrame.value_for_config()).c_str());
    ini.SetValue("DlssNr", "PreSR", GetBoolValue(Instance()->DlssNrPreSR.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ResidualAcrossRR", GetBoolValue(Instance()->DlssNrResidualAcrossRr.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ResidualAcrossRRBlend", GetFloatValue(Instance()->DlssNrResidualAcrossRrBlend.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AntiStarvation", GetBoolValue(Instance()->DlssNrAntiStarvation.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ExposureBalance", GetFloatValue(Instance()->DlssNrExposureBalance.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Weight", GetFloatValue(Instance()->DlssNrWeight.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass2Preset", GetIntValue(Instance()->DlssNrPass2Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass2Style", GetIntValue(Instance()->DlssNrPass2Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass3Preset", GetIntValue(Instance()->DlssNrPass3Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass3Style", GetIntValue(Instance()->DlssNrPass3Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass4Preset", GetIntValue(Instance()->DlssNrPass4Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass4Style", GetIntValue(Instance()->DlssNrPass4Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass5Preset", GetIntValue(Instance()->DlssNrPass5Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass5Style", GetIntValue(Instance()->DlssNrPass5Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass6Preset", GetIntValue(Instance()->DlssNrPass6Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass6Style", GetIntValue(Instance()->DlssNrPass6Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass7Preset", GetIntValue(Instance()->DlssNrPass7Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass7Style", GetIntValue(Instance()->DlssNrPass7Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass8Preset", GetIntValue(Instance()->DlssNrPass8Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass8Style", GetIntValue(Instance()->DlssNrPass8Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass9Preset", GetIntValue(Instance()->DlssNrPass9Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass9Style", GetIntValue(Instance()->DlssNrPass9Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass10Preset", GetIntValue(Instance()->DlssNrPass10Preset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass10Style", GetIntValue(Instance()->DlssNrPass10Style.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ReapplyGain", GetFloatValue(Instance()->DlssNrReapplyGain.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialCompression", GetBoolValue(Instance()->DlssNrSpatialCompression.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialCenterX", GetFloatValue(Instance()->DlssNrSpatialCenterX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialCenterY", GetFloatValue(Instance()->DlssNrSpatialCenterY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialWorkX", GetFloatValue(Instance()->DlssNrSpatialWorkX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialWorkY", GetFloatValue(Instance()->DlssNrSpatialWorkY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialOffsetX", GetFloatValue(Instance()->DlssNrSpatialOffsetX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialOffsetY", GetFloatValue(Instance()->DlssNrSpatialOffsetY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialShiftX", GetFloatValue(Instance()->DlssNrSpatialShiftX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialShiftY", GetFloatValue(Instance()->DlssNrSpatialShiftY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialSmoothCurve", GetBoolValue(Instance()->DlssNrSpatialSmoothCurve.value_for_config()).c_str());
    ini.SetValue("DlssNr", "VitReuseCopyFp8", GetBoolValue(Instance()->DlssNrVitReuseCopyFp8.value_for_config()).c_str());
    ini.SetValue("DlssNr", "NrExposure", GetFloatValue(Instance()->DlssNrImageExposure.value_for_config()).c_str());
    ini.SetValue("DlssNr", "NrBrightness", GetFloatValue(Instance()->DlssNrImageBrightness.value_for_config()).c_str());
    ini.SetValue("DlssNr", "NrContrast", GetFloatValue(Instance()->DlssNrImageContrast.value_for_config()).c_str());
    ini.SetValue("DlssNr", "NrGamma", GetFloatValue(Instance()->DlssNrImageGamma.value_for_config()).c_str());
    ini.SetValue("DlssNr", "NrSaturation", GetFloatValue(Instance()->DlssNrImageSaturation.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialShowCenter", GetBoolValue(Instance()->DlssNrSpatialShowCenter.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SpatialShowWork", GetBoolValue(Instance()->DlssNrSpatialShowWork.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Foveation3Zone", GetBoolValue(Instance()->DlssNrFoveation3Zone.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationPreset", GetIntValue(Instance()->DlssNrFoveationPreset.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationAutoAspect", GetBoolValue(Instance()->DlssNrFoveationAutoAspect.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationCenterX", GetFloatValue(Instance()->DlssNrFoveationCenterX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationCenterY", GetFloatValue(Instance()->DlssNrFoveationCenterY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationContourX", GetFloatValue(Instance()->DlssNrFoveationContourX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationContourY", GetFloatValue(Instance()->DlssNrFoveationContourY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationContourScale", GetFloatValue(Instance()->DlssNrFoveationContourScale.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationEdgeFade", GetFloatValue(Instance()->DlssNrFoveationEdgeFade.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationOffsetX", GetFloatValue(Instance()->DlssNrFoveationOffsetX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationOffsetY", GetFloatValue(Instance()->DlssNrFoveationOffsetY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationShowZones", GetIntValue(Instance()->DlssNrFoveationShowZones.value_for_config()).c_str());
    ini.SetValue("DlssNr", "HardwareSubrectRoi", GetBoolValue(Instance()->DlssNrHardwareSubrectRoiEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "FoveationPlacement", GetIntValue(Instance()->DlssNrFoveationPlacement.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AnamorphicScaling", GetBoolValue(Instance()->DlssNrAnamorphicEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AnamorphicScaleX", GetFloatValue(Instance()->DlssNrScaleX.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AnamorphicScaleY", GetFloatValue(Instance()->DlssNrScaleY.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AnamorphicLockRatio", GetBoolValue(Instance()->DlssNrLockAspectRatio.value_for_config()).c_str());
    ini.SetValue("DlssNr", "InPlaceResolve", GetBoolValue(Instance()->DlssNrInPlaceResolveEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthSilhouettePreservation", GetBoolValue(Instance()->DlssNrDepthSilhouetteEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthSilhouetteStrength", GetFloatValue(Instance()->DlssNrDepthSilhouetteStrength.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthEdgeThreshold", GetFloatValue(Instance()->DlssNrDepthEdgeThreshold.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorEnabled", GetBoolValue(Instance()->DlssNrGovernorEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorFgAware", GetBoolValue(Instance()->DlssNrGovernorFgAware.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorTargetFps", GetFloatValue(Instance()->DlssNrGovernorTargetFps.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorMinScale", GetFloatValue(Instance()->DlssNrGovernorMinScale.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorMaxScale", GetFloatValue(Instance()->DlssNrGovernorMaxScale.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorStep", GetFloatValue(Instance()->DlssNrGovernorStep.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorDropHoldSec", GetFloatValue(Instance()->DlssNrGovernorDropHoldSec.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DynamicGovernorClimbHoldSec", GetFloatValue(Instance()->DlssNrGovernorClimbHoldSec.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SuperiorMode", GetIntValue(Instance()->DlssNrSuperiorMode.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SuperiorJitter", GetBoolValue(Instance()->DlssNrSuperiorJitter.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SuperiorDirectSrPerf", GetIntValue(Instance()->DlssNrSuperiorDirectSrPerf.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SuperiorDirectSrSharpness", GetFloatValue(Instance()->DlssNrSuperiorDirectSrSharpness.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SuperiorNativeDetail", GetFloatValue(Instance()->DlssNrSuperiorNativeDetail.value_for_config()).c_str());
    if (Instance()->DlssNrPass2Reapply.has_value())
        Instance()->DlssNrPassOverrides[0].reapply = Instance()->DlssNrPass2Reapply.value();
    else if (Instance()->DlssNrPassOverrides[0].reapply.has_value())
        Instance()->DlssNrPass2Reapply = Instance()->DlssNrPassOverrides[0].reapply.value();
    if (Instance()->DlssNrPass3Reapply.has_value())
        Instance()->DlssNrPassOverrides[1].reapply = Instance()->DlssNrPass3Reapply.value();
    else if (Instance()->DlssNrPassOverrides[1].reapply.has_value())
        Instance()->DlssNrPass3Reapply = Instance()->DlssNrPassOverrides[1].reapply.value();
    for (unsigned int i = 0; i < std::size(Instance()->DlssNrPassOverrides); ++i)
    {
        auto& p = Instance()->DlssNrPassOverrides[i];
        const unsigned int n = i + 2;
        ini.SetValue("DlssNr", std::format("Pass{}Reapply", n).c_str(), GetBoolValue(p.reapply.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}BorrowTransformer", n).c_str(), GetBoolValue(p.borrowTransformer.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}BorrowBelow", n).c_str(), GetBoolValue(p.borrowBelow.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}BorrowLevel", n).c_str(), GetIntValue(p.borrowLevel.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}WorkingScale", n).c_str(), GetFloatValue(p.workingScale.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}ScalingDownscaler", n).c_str(), GetIntValue(p.scalingDownscaler.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}Transfer", n).c_str(), GetIntValue(p.transfer.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}PrivateUpscaler", n).c_str(), GetIntValue(p.privateUpscaler.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}Intensity", n).c_str(), GetFloatValue(p.intensity.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}LocalStructure", n).c_str(), GetFloatValue(p.structure.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}LocalTone", n).c_str(), GetFloatValue(p.tone.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SkinStructure", n).c_str(), GetFloatValue(p.skin.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}AutoMask", n).c_str(), GetBoolValue(p.autoMask.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialCompression", n).c_str(), GetBoolValue(p.spatialCompression.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialCenterX", n).c_str(), GetFloatValue(p.spatialCenterX.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialCenterY", n).c_str(), GetFloatValue(p.spatialCenterY.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialWorkX", n).c_str(), GetFloatValue(p.spatialWorkX.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialWorkY", n).c_str(), GetFloatValue(p.spatialWorkY.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialOffsetX", n).c_str(), GetFloatValue(p.spatialOffsetX.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialOffsetY", n).c_str(), GetFloatValue(p.spatialOffsetY.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialShiftX", n).c_str(), GetFloatValue(p.spatialShiftX.value_for_config()).c_str());
        ini.SetValue("DlssNr", std::format("Pass{}SpatialShiftY", n).c_str(), GetFloatValue(p.spatialShiftY.value_for_config()).c_str());
    }
    ini.SetValue("DlssNr", "Pass2Reapply", GetBoolValue(Instance()->DlssNrPass2Reapply.value_for_config()).c_str());
    ini.SetValue("DlssNr", "Pass3Reapply", GetBoolValue(Instance()->DlssNrPass3Reapply.value_for_config()).c_str());
    ini.SetValue("DlssNr", "MatchGuides", GetBoolValue(Instance()->DlssNrMatchGuides.value_for_config()).c_str());
    ini.SetValue("DlssNr", "RenderMotionScale", GetBoolValue(Instance()->DlssNrRenderMotionScale.value_for_config()).c_str());
    ini.SetValue("DlssNr", "QualityProfile", GetIntValue(Instance()->DlssNrQualityProfile.value_for_config()).c_str());
    ini.SetValue("DlssNr", "HistoryRejection", GetBoolValue(Instance()->DlssNrHistoryRejection.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ResidualConfidenceSensitivity", GetFloatValue(Instance()->DlssNrResidualConfidenceSensitivity.value_for_config()).c_str());
    ini.SetValue("DlssNr", "HaloSuppression", GetFloatValue(Instance()->DlssNrHaloSuppression.value_for_config()).c_str());
    ini.SetValue("DlssNr", "HaloBrightSuppression", GetFloatValue(Instance()->DlssNrHaloBrightSuppression.value_for_config()).c_str());
    ini.SetValue("DlssNr", "HaloRadius", GetFloatValue(Instance()->DlssNrHaloRadius.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DenoiseFirst", GetBoolValue(Instance()->DlssNrDenoiseFirst.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DenoiseFirstStrength", GetFloatValue(Instance()->DlssNrDenoiseFirstStrength.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DetailReuseEnabled", GetBoolValue(Instance()->DlssNrDetailReuseEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DetailReuseInterval", GetIntValue(Instance()->DlssNrDetailReuseInterval.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AllowMipmapSubresource", GetBoolValue(Instance()->DlssNrAllowMipmapSubresource.value_for_config()).c_str());
    ini.SetValue("DlssNr", "OptionalDepth", GetBoolValue(Instance()->DlssNrOptionalDepth.value_for_config()).c_str());
    ini.SetValue("DlssNr", "GameFrameAge", GetBoolValue(Instance()->DlssNrGameFrameAge.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DetailReuseBlend", GetFloatValue(Instance()->DlssNrDetailReuseBlend.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DetailReuseMotionReject", GetFloatValue(Instance()->DlssNrDetailReuseMotionReject.value_for_config()).c_str());
    ini.SetValue("DlssNr", "NativeBlend", GetBoolValue(Instance()->DlssNrNativeBlend.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthFadeEnabled", GetBoolValue(Instance()->DlssNrDepthFadeEnabled.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthFadeReverseZMode", GetIntValue(Instance()->DlssNrDepthFadeReverseZMode.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthFadeNearStrength", GetFloatValue(Instance()->DlssNrDepthFadeNearStrength.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthFadeFarStrength", GetFloatValue(Instance()->DlssNrDepthFadeFarStrength.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthFadeSkyStrength", GetFloatValue(Instance()->DlssNrDepthFadeSkyStrength.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthFadeNearDepth", GetFloatValue(Instance()->DlssNrDepthFadeNearDepth.value_for_config()).c_str());
    ini.SetValue("DlssNr", "DepthFadeFarDepth", GetFloatValue(Instance()->DlssNrDepthFadeFarDepth.value_for_config()).c_str());
    ini.SetValue("DlssNr", "SteadyTimerMs", GetIntValue(Instance()->DlssNrSteadyTimerMs.value_for_config()).c_str());
    ini.SetValue("DlssNr", "AutoExposureSearch",
                 GetBoolValue(Instance()->DlssNrAutoExposureSearch.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ExposureCommittedOnly",
                 GetBoolValue(Instance()->DlssNrExposureCommittedOnly.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ExposureChurnGuard",
                 GetBoolValue(Instance()->DlssNrExposureChurnGuard.value_for_config()).c_str());
    ini.SetValue("DlssNr", "ExposureChurnLimit",
                 GetIntValue(Instance()->DlssNrExposureChurnLimit.value_for_config()).c_str());
    ini.SetValue("DlssNr", "NativeFgReflexPassthrough",
                 GetBoolValue(Instance()->DlssNrNativeFgReflexPassthrough.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetOverride",
                     GetBoolValue(Instance()->RenderPresetOverride.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetForAll",
                     GetIntValue(Instance()->RenderPresetForAll.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetDLAA", GetIntValue(Instance()->RenderPresetDLAA.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetUltraQuality",
                     GetIntValue(Instance()->RenderPresetUltraQuality.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetQuality",
                     GetIntValue(Instance()->RenderPresetQuality.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetBalanced",
                     GetIntValue(Instance()->RenderPresetBalanced.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetPerformance",
                     GetIntValue(Instance()->RenderPresetPerformance.value_for_config()).c_str());
        ini.SetValue("DLSS", "RenderPresetUltraPerformance",
                     GetIntValue(Instance()->RenderPresetUltraPerformance.value_for_config()).c_str());
        ini.SetValue("DLSS", "UseGenericAppIdWithDlss",
                     GetBoolValue(Instance()->UseGenericAppIdWithDlss.value_for_config()).c_str());
    }

    // DLSSD
    {
        ini.SetValue("DLSSD", "RenderPresetOverride",
                     GetBoolValue(Instance()->DLSSDRenderPresetOverride.value_for_config()).c_str());
        ini.SetValue("DLSSD", "RenderPresetForAll",
                     GetIntValue(Instance()->DLSSDRenderPresetForAll.value_for_config()).c_str());
        ini.SetValue("DLSSD", "RenderPresetDLAA",
                     GetIntValue(Instance()->DLSSDRenderPresetDLAA.value_for_config()).c_str());
        ini.SetValue("DLSSD", "RenderPresetUltraQuality",
                     GetIntValue(Instance()->DLSSDRenderPresetUltraQuality.value_for_config()).c_str());
        ini.SetValue("DLSSD", "RenderPresetQuality",
                     GetIntValue(Instance()->DLSSDRenderPresetQuality.value_for_config()).c_str());
        ini.SetValue("DLSSD", "RenderPresetBalanced",
                     GetIntValue(Instance()->DLSSDRenderPresetBalanced.value_for_config()).c_str());
        ini.SetValue("DLSSD", "RenderPresetPerformance",
                     GetIntValue(Instance()->DLSSDRenderPresetPerformance.value_for_config()).c_str());
        ini.SetValue("DLSSD", "RenderPresetUltraPerformance",
                     GetIntValue(Instance()->DLSSDRenderPresetUltraPerformance.value_for_config()).c_str());
    }

    // RayReconstruction
    {
        ini.SetValue("RayReconstruction", "Enabled",
                     GetBoolValue(Instance()->RREnabled.value_for_config()).c_str());
        int rrPreset = Instance()->RROverridePreset.value_for_config().value_or(0);
        const char* presetStr = (rrPreset == 4) ? "D" : (rrPreset == 5) ? "E" : (rrPreset == 6) ? "F" : "auto";
        ini.SetValue("RayReconstruction", "OverridePreset", presetStr);
        ini.SetValue("RayReconstruction", "RRScalingRatio",
                     GetFloatValue(Instance()->RRScalingRatio.value_for_config()).c_str());
        ini.SetValue("RayReconstruction", "AutoResourceBarriers",
                     GetBoolValue(Instance()->AutoResourceBarriers.value_for_config()).c_str());
    }

    // PreSR
    {
        int psrMode = Instance()->PreSRMode.value_for_config().value_or(1);
        const char* modeStr = (psrMode == 0) ? "Off" : (psrMode == 2) ? "Hybrid" : "Pre-SR";
        ini.SetValue("PreSR", "Mode", modeStr);
        ini.SetValue("PreSR", "BlendIntensity",
                     GetFloatValue(Instance()->PreSRBlendIntensity.value_for_config()).c_str());
    }

    // SkinPreservation
    {
        ini.SetValue("SkinPreservation", "Enable",
                     GetBoolValue(Instance()->SkinPreservationEnable.value_for_config()).c_str());
        ini.SetValue("SkinPreservation", "SkinDetailStrength",
                     GetFloatValue(Instance()->SkinDetailStrength.value_for_config()).c_str());
    }

    // DLSS Core Upstream v1.0.4-dev1
    {
        ini.SetValue("DLSS", "MVJitterCorrection",
                     GetBoolValue(Instance()->DLSSMVJitterCorrection.value_for_config()).c_str());
        ini.SetValue("DLSS", "OverridePreset",
                     GetIntValue(Instance()->DLSSOverridePreset.value_for_config()).c_str());
    }

    // NvngxFG
    {
        ini.SetValue("NvngxFG", "MakeDepthCopy",
                     GetBoolValue(Instance()->NvngxFGMakeDepthCopy.value_for_config()).c_str());
        ini.SetValue("NvngxFG", "DispatchFlags",
                     GetIntValue(Instance()->NvngxFGDispatchFlags.value_for_config(), true).c_str());
        ini.SetValue("NvngxFG", "ShowDebug", GetBoolValue(Instance()->NvngxFGShowDebug.value_for_config()).c_str());
        ini.SetValue("NvngxFG", "DisableHudless",
                     GetBoolValue(Instance()->NvngxFGDisableHudless.value_for_config()).c_str());
    }

    // Sharpness
    {
        std::string shader = SharpnessShader.value_for_config()
                                 .transform(SharpnessShaderToCode) // Turn enum into string
                                 .value_or("auto");

        ini.SetValue("Sharpness", "Shader", shader.c_str());

        ini.SetValue("Sharpness", "OverrideSharpness",
                     GetBoolValue(Instance()->OverrideSharpness.value_for_config()).c_str());
        ini.SetValue("Sharpness", "Sharpness", GetFloatValue(Instance()->Sharpness.value_for_config()).c_str());
    }

    // CAS
    {
        ini.SetValue("CAS", "Enabled", GetBoolValue(Instance()->RcasEnabled.value_for_config()).c_str());

        ini.SetValue("CAS", "MotionSharpnessEnabled",
                     GetBoolValue(Instance()->MotionSharpnessEnabled.value_for_config()).c_str());
        ini.SetValue("CAS", "MotionSharpness", GetFloatValue(Instance()->MotionSharpness.value_for_config()).c_str());
        ini.SetValue("CAS", "MotionThreshold", GetFloatValue(Instance()->MotionThreshold.value_for_config()).c_str());
        ini.SetValue("CAS", "MotionScaleLimit", GetFloatValue(Instance()->MotionScaleLimit.value_for_config()).c_str());

        ini.SetValue("CAS", "ContrastEnabled", GetBoolValue(Instance()->ContrastEnabled.value_for_config()).c_str());
        ini.SetValue("CAS", "Contrast", GetFloatValue(Instance()->Contrast.value_for_config()).c_str());

        ini.SetValue("CAS", "DADepthScale", GetFloatValue(Instance()->DADepthScale.value_for_config()).c_str());
        ini.SetValue("CAS", "DADepthBias", GetFloatValue(Instance()->DADepthBias.value_for_config()).c_str());
        ini.SetValue("CAS", "DAClampOutput", GetBoolValue(Instance()->DAClampOutput.value_for_config()).c_str());

        ini.SetValue("CAS", "BabaNeuralModel", GetIntValue(Instance()->BabaNeuralModel.value_for_config()).c_str());
        ini.SetValue("CAS", "BabaNeuralEdgeResponse",
                     GetFloatValue(Instance()->BabaNeuralEdgeResponse.value_for_config()).c_str());
        ini.SetValue("CAS", "BabaNeuralDebugView",
                     GetIntValue(Instance()->BabaNeuralDebugView.value_for_config()).c_str());
        ini.SetValue("CAS", "BabaNeuralLinearMode",
                     GetIntValue(Instance()->BabaNeuralLinearMode.value_for_config()).c_str());
        ini.SetValue("CAS", "OptiSharpenModel", GetIntValue(Instance()->OptiSharpenModel.value_for_config()).c_str());
        ini.SetValue("CAS", "OptiSharpenDebugView",
                     GetIntValue(Instance()->OptiSharpenDebugView.value_for_config()).c_str());

        ini.SetValue("CAS", "SharpenerDebug",
                     GetBoolValue(Instance()->MotionSharpnessDebug.value_for_config()).c_str());
    }

    // Magnifier
    {
        ini.SetValue("Magnifier", "Enabled", GetBoolValue(Instance()->MagnifierEnabled.value_for_config()).c_str());

        ini.SetValue("Magnifier", "Size", GetFloatValue(Instance()->MagnifierSize.value_for_config()).c_str());
        ini.SetValue("Magnifier", "ZoomFactor",
                     GetIntValue(Instance()->MagnifierZoomFactor.value_for_config()).c_str());

        ini.SetValue("Magnifier", "BorderSize",
                     GetFloatValue(Instance()->MagnifierBorderSize.value_for_config()).c_str());
        ini.SetValue("Magnifier", "CursorOffsetX",
                     GetFloatValue(Instance()->MagnifierCursorOffsetX.value_for_config()).c_str());
        ini.SetValue("Magnifier", "CursorOffsetY",
                     GetFloatValue(Instance()->MagnifierCursorOffsetY.value_for_config()).c_str());

        ini.SetValue("Magnifier", "StaticPosX",
                     GetFloatValue(Instance()->MagnifierStaticPosX.value_for_config()).c_str());
        ini.SetValue("Magnifier", "StaticPosY",
                     GetFloatValue(Instance()->MagnifierStaticPosY.value_for_config()).c_str());
    }

    // Menu
    {
        ini.SetValue("Menu", "Scale", GetFloatValue(Instance()->MenuScale).c_str());
        ini.SetValue("Menu", "OverlayMenu", GetBoolValue(Instance()->OverlayMenu.value_for_config()).c_str());

        auto setting = Instance()->ShortcutKey.value_for_config();
        ini.SetValue("Menu", "ShortcutKey",
                     GetIntValue(Instance()->ShortcutKey.value_for_config(), setting > 0).c_str());

        ini.SetValue("Menu", "ExtendedLimits", GetBoolValue(Instance()->ExtendedLimits.value_for_config()).c_str());
        ini.SetValue("Menu", "ShowFps", GetBoolValue(Instance()->ShowFps.value_for_config()).c_str());
        ini.SetValue("Menu", "UseHQFont", GetBoolValue(Instance()->UseHQFont.value_for_config()).c_str());
        ini.SetValue("Menu", "DisableSplash", GetBoolValue(Instance()->DisableSplash.value_for_config()).c_str());

        setting = Instance()->FGShortcutKey.value_for_config();
        ini.SetValue("Menu", "FGShortcutKey",
                     GetIntValue(Instance()->FGShortcutKey.value_for_config(), setting > 0).c_str());

        setting = Instance()->FpsShortcutKey.value_for_config();
        ini.SetValue("Menu", "FpsShortcutKey",
                     GetIntValue(Instance()->FpsShortcutKey.value_for_config(), setting > 0).c_str());

        setting = Instance()->FpsCycleShortcutKey.value_for_config();
        ini.SetValue("Menu", "FpsCycleShortcutKey",
                     GetIntValue(Instance()->FpsCycleShortcutKey.value_for_config(), setting > 0).c_str());

        ini.SetValue("Menu", "FpsOverlayPos", GetIntValue(Instance()->FpsOverlayPosition.value_for_config()).c_str());
        ini.SetValue("Menu", "FpsOverlayType", GetIntValue(Instance()->FpsOverlayType.value_for_config()).c_str());
        ini.SetValue("Menu", "FpsOverlayHorizontal",
                     GetBoolValue(Instance()->FpsOverlayHorizontal.value_for_config()).c_str());
        ini.SetValue("Menu", "FpsOverlayAlpha", GetFloatValue(Instance()->FpsOverlayAlpha.value_for_config()).c_str());
        ini.SetValue("Menu", "FpsScale", GetFloatValue(Instance()->FpsScale.value_for_config()).c_str());
        ini.SetValue("Menu", "ShowReflexInputLatency",
                     GetBoolValue(Instance()->ShowReflexInputLatency.value_for_config()).c_str());
        ini.SetValue("Menu", "ReflexLatencyAvgSamples",
                     GetIntValue(Instance()->ReflexLatencyAvgSamples.value_for_config()).c_str());
        ini.SetValue("Menu", "FontSize", GetFloatValue(Instance()->FontSize.value_for_config()).c_str());
        ini.SetValue("Menu", "TTFFontPath",
                     wstring_to_string(Instance()->TTFFontPath.value_for_config_or(L"auto")).c_str());

        ini.SetValue("Menu", "LightTheme", GetBoolValue(Instance()->LightTheme.value_for_config()).c_str());
        ini.SetValue("Menu", "OverlaysUseTheme", GetBoolValue(Instance()->OverlaysUseTheme.value_for_config()).c_str());
        ini.SetValue("Menu", "AccentColorR", GetFloatValue(Instance()->MenuAccentColorR.value_for_config()).c_str());
        ini.SetValue("Menu", "AccentColorG", GetFloatValue(Instance()->MenuAccentColorG.value_for_config()).c_str());
        ini.SetValue("Menu", "AccentColorB", GetFloatValue(Instance()->MenuAccentColorB.value_for_config()).c_str());
        ini.SetValue("Menu", "BGColorR", GetFloatValue(Instance()->MenuBGColorR.value_for_config()).c_str());
        ini.SetValue("Menu", "BGColorG", GetFloatValue(Instance()->MenuBGColorG.value_for_config()).c_str());
        ini.SetValue("Menu", "BGColorB", GetFloatValue(Instance()->MenuBGColorB.value_for_config()).c_str());
        ini.SetValue("Menu", "BGColorA", GetFloatValue(Instance()->MenuBGColorA.value_for_config()).c_str());
        ini.SetValue("Menu", "PassClicksToGameWindow",
                     GetBoolValue(Instance()->MenuPassClicksToGameWindow.value_for_config()).c_str());
    }

    // Vulkan
    {
        ini.SetValue("Vulkan", "DualLayerPresentHook",
                     GetBoolValue(Instance()->VulkanDualLayerPresentHook.value_for_config()).c_str());
        ini.SetValue("Vulkan", "MenuDrawWatchdogMs",
                     GetIntValue(Instance()->VulkanMenuDrawWatchdogMs.value_for_config()).c_str());
    }

    // Stuttometer
    {
        ini.SetValue("Stuttometer", "AutoStartOnLaunch",
                     GetBoolValue(Instance()->StuttometerAutoStart.value_for_config()).c_str());
        ini.SetValue("Stuttometer", "Preset",
                     GetIntValue(Instance()->StuttometerPreset.value_for_config()).c_str());
        ini.SetValue("Stuttometer", "SpikeMultiplier",
                     GetFloatValue(Instance()->StuttometerSpikeMultiplier.value_for_config()).c_str());
        ini.SetValue("Stuttometer", "MinSpikeDeltaMs",
                     GetFloatValue(Instance()->StuttometerMinSpikeDeltaMs.value_for_config()).c_str());
        ini.SetValue("Stuttometer", "TransitionSalience",
                     GetBoolValue(Instance()->StuttometerTransitionSalience.value_for_config()).c_str());
        ini.SetValue("Stuttometer", "AudioTrigger",
                     GetBoolValue(Instance()->StuttometerAudioTrigger.value_for_config()).c_str());
    }

    // Hooks
    {
        ini.SetValue("Hooks", "HookOriginalNvngxOnly",
                     GetBoolValue(Instance()->HookOriginalNvngxOnly.value_for_config()).c_str());
        ini.SetValue("Hooks", "EarlyHooking", GetBoolValue(Instance()->EarlyHooking.value_for_config()).c_str());
        ini.SetValue("Hooks", "UseNtdllHooks", GetBoolValue(Instance()->UseNtdllHooks.value_for_config()).c_str());
    }

    // InitFlags
    {
        ini.SetValue("InitFlags", "AutoExposure", GetBoolValue(Instance()->AutoExposure.value_for_config()).c_str());
        ini.SetValue("InitFlags", "HDR", GetBoolValue(Instance()->HDR.value_for_config()).c_str());
        ini.SetValue("InitFlags", "DepthInverted", GetBoolValue(Instance()->DepthInverted.value_for_config()).c_str());
        ini.SetValue("InitFlags", "JitterCancellation",
                     GetBoolValue(Instance()->JitterCancellation.value_for_config()).c_str());
        ini.SetValue("InitFlags", "DisplayResolution",
                     GetBoolValue(Instance()->DisplayResolution.value_for_config()).c_str());
        ini.SetValue("InitFlags", "DisableReactiveMask",
                     GetBoolValue(Instance()->DisableReactiveMask.value_for_config()).c_str());
    }

    // Upscale Ratio Override
    {
        ini.SetValue("UpscaleRatio", "UpscaleRatioOverrideEnabled",
                     GetBoolValue(Instance()->UpscaleRatioOverrideEnabled.value_for_config()).c_str());
        ini.SetValue("UpscaleRatio", "UpscaleRatioOverrideValue",
                     GetFloatValue(Instance()->UpscaleRatioOverrideValue.value_for_config()).c_str());
    }

    // Quality Overrides
    {
        ini.SetValue("QualityOverrides", "QualityRatioOverrideEnabled",
                     GetBoolValue(Instance()->QualityRatioOverrideEnabled.value_for_config()).c_str());
        ini.SetValue("QualityOverrides", "QualityRatioDLAA",
                     GetFloatValue(Instance()->QualityRatio_DLAA.value_for_config()).c_str());
        ini.SetValue("QualityOverrides", "QualityRatioUltraQuality",
                     GetFloatValue(Instance()->QualityRatio_UltraQuality.value_for_config()).c_str());
        ini.SetValue("QualityOverrides", "QualityRatioQuality",
                     GetFloatValue(Instance()->QualityRatio_Quality.value_for_config()).c_str());
        ini.SetValue("QualityOverrides", "QualityRatioBalanced",
                     GetFloatValue(Instance()->QualityRatio_Balanced.value_for_config()).c_str());
        ini.SetValue("QualityOverrides", "QualityRatioPerformance",
                     GetFloatValue(Instance()->QualityRatio_Performance.value_for_config()).c_str());
        ini.SetValue("QualityOverrides", "QualityRatioUltraPerformance",
                     GetFloatValue(Instance()->QualityRatio_UltraPerformance.value_for_config()).c_str());
    }

    // Anisotropy
    {
        ini.SetValue("Anisotropy", "AnisotropyOverride",
                     GetIntValue(Instance()->AnisotropyOverride.value_for_config()).c_str());
        ini.SetValue("Anisotropy", "ModifyComparison",
                     GetBoolValue(Instance()->AnisotropyModifyComp.value_for_config()).c_str());
        ini.SetValue("Anisotropy", "ModifyMinMax",
                     GetBoolValue(Instance()->AnisotropyModifyMinMax.value_for_config()).c_str());
        ini.SetValue("Anisotropy", "SkipPointFilter",
                     GetBoolValue(Instance()->AnisotropySkipPointFilter.value_for_config()).c_str());
    }

    // Mipmap
    {
        ini.SetValue("Mipmap", "MipmapBiasOverride",
                     GetFloatValue(Instance()->MipmapBiasOverride.value_for_config()).c_str());
        ini.SetValue("Mipmap", "MipmapBiasOverrideAll",
                     GetBoolValue(Instance()->MipmapBiasOverrideAll.value_for_config()).c_str());
        ini.SetValue("Mipmap", "MipmapBiasFixedOverride",
                     GetBoolValue(Instance()->MipmapBiasFixedOverride.value_for_config()).c_str());
        ini.SetValue("Mipmap", "MipmapBiasScaleOverride",
                     GetBoolValue(Instance()->MipmapBiasScaleOverride.value_for_config()).c_str());
    }

    // Process Filter
    {
        ini.SetValue("ProcessFilter", "TargetProcessName",
                     wstring_to_string(Instance()->TargetProcess.value_for_config_or(L"auto")).c_str());
        ini.SetValue("ProcessFilter", "ProcessExclusionList",
                     wstring_to_string(Instance()->ProcessExclusionList.value_for_config_or(L"auto")).c_str());
    }

    // Hotfixes
    {
        ini.SetValue("Hotfix", "CreateD3D12DeviceForLuma",
                     GetBoolValue(Instance()->CreateD3D12DeviceForLuma.value_for_config()).c_str());
        ini.SetValue("Hotfix", "CheckForUpdate", GetBoolValue(Instance()->CheckForUpdate.value_for_config()).c_str());
        ini.SetValue("Hotfix", "SimulateWaitableObject",
                     GetBoolValue(Instance()->SimulateWaitableObject.value_for_config()).c_str());
        ini.SetValue("Hotfix", "DisableOverlays", GetBoolValue(Instance()->DisableOverlays.value_for_config()).c_str());

        ini.SetValue("Hotfix", "RoundInternalResolution",
                     GetIntValue(Instance()->RoundInternalResolution.value_for_config()).c_str());

        ini.SetValue("Hotfix", "RestoreComputeSignature",
                     GetBoolValue(Instance()->RestoreComputeSignature.value_for_config()).c_str());
        ini.SetValue("Hotfix", "RestoreGraphicSignature",
                     GetBoolValue(Instance()->RestoreGraphicSignature.value_for_config()).c_str());
        ini.SetValue("Hotfix", "ExtendedStateRestore",
                     GetBoolValue(Instance()->ExtendedStateRestore.value_for_config()).c_str());
        ini.SetValue("Hotfix", "SkipFirstFrames", GetIntValue(Instance()->SkipFirstFrames.value_for_config()).c_str());

        ini.SetValue("Hotfix", "UsePrecompiledShaders",
                     GetBoolValue(Instance()->UsePrecompiledShaders.value_for_config()).c_str());
        ini.SetValue("Hotfix", "PreferDedicatedGpu",
                     GetBoolValue(Instance()->PreferDedicatedGpu.value_for_config()).c_str());
        ini.SetValue("Hotfix", "PreferFirstDedicatedGpu",
                     GetBoolValue(Instance()->PreferFirstDedicatedGpu.value_for_config()).c_str());

        ini.SetValue("Hotfix", "ColorResourceBarrier",
                     GetIntValue(Instance()->ColorResourceBarrier.value_for_config()).c_str());
        ini.SetValue("Hotfix", "MotionVectorResourceBarrier",
                     GetIntValue(Instance()->MVResourceBarrier.value_for_config()).c_str());
        ini.SetValue("Hotfix", "DepthResourceBarrier",
                     GetIntValue(Instance()->DepthResourceBarrier.value_for_config()).c_str());
        ini.SetValue("Hotfix", "ColorMaskResourceBarrier",
                     GetIntValue(Instance()->MaskResourceBarrier.value_for_config()).c_str());
        ini.SetValue("Hotfix", "ExposureResourceBarrier",
                     GetIntValue(Instance()->ExposureResourceBarrier.value_for_config()).c_str());
        ini.SetValue("Hotfix", "OutputResourceBarrier",
                     GetIntValue(Instance()->OutputResourceBarrier.value_for_config()).c_str());
    }

    // Dx11 with Dx12
    {
        ini.SetValue("Dx11withDx12", "DontUseNTShared",
                     GetBoolValue(Instance()->DontUseNTShared.value_for_config()).c_str());
    }

    // Logging
    {
        ini.SetValue("Log", "LogToFile", GetBoolValue(Instance()->LogToFile.value_for_config()).c_str());
        ini.SetValue("Log", "LogLevel", GetIntValue(Instance()->LogLevel.value_for_config()).c_str());
        ini.SetValue("Log", "LogToConsole", GetBoolValue(Instance()->LogToConsole.value_for_config()).c_str());
        ini.SetValue("Log", "LogToDebug", GetBoolValue(Instance()->LogToDebug.value_for_config()).c_str());
        ini.SetValue("Log", "LogToNGX", GetBoolValue(Instance()->LogToNGX.value_for_config()).c_str());
        ini.SetValue("Log", "OpenConsole", GetBoolValue(Instance()->OpenConsole.value_for_config()).c_str());
        ini.SetValue("Log", "SingleFile", GetBoolValue(Instance()->LogSingleFile.value_for_config()).c_str());
        ini.SetValue("Log", "LogFileName",
                     wstring_to_string(Instance()->LogFileName.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Log", "LogAsync", GetBoolValue(Instance()->LogAsync.value_for_config()).c_str());
        ini.SetValue("Log", "LogAsyncThreads", GetIntValue(Instance()->LogAsyncThreads.value_for_config()).c_str());
        ini.SetValue("Log", "CaptureStreamlineLog",
                     GetBoolValue(Instance()->CaptureStreamlineLog.value_for_config()).c_str());
    }

    // NvApi
    {
        ini.SetValue("NvApi", "DisableFlipMetering",
                     GetBoolValue(Instance()->DisableFlipMetering.value_for_config()).c_str());
    }

    // DRS
    {
        ini.SetValue("DRS", "DrsMinOverrideEnabled",
                     GetBoolValue(Instance()->DrsMinOverrideEnabled.value_for_config()).c_str());
        ini.SetValue("DRS", "DrsMaxOverrideEnabled",
                     GetBoolValue(Instance()->DrsMaxOverrideEnabled.value_for_config()).c_str());
    }

    // Spoofing
    {
        ini.SetValue("Spoofing", "Dxgi", GetBoolValue(Instance()->DxgiSpoofing.value_for_config()).c_str());
        ini.SetValue("Spoofing", "DxgiFactoryWrapping",
                     GetBoolValue(Instance()->DxgiFactoryWrapping.value_for_config()).c_str());
        ini.SetValue("Spoofing", "DxgiBlacklist", Instance()->DxgiBlacklist.value_for_config_or("auto").c_str());
        ini.SetValue("Spoofing", "Vulkan", GetBoolValue(Instance()->VulkanSpoofing.value_for_config()).c_str());
        ini.SetValue("Spoofing", "VulkanExtensionSpoofing",
                     GetBoolValue(Instance()->VulkanExtensionSpoofing.value_for_config()).c_str());
        ini.SetValue("Spoofing", "VulkanVRAM", GetIntValue(Instance()->VulkanVRAM.value_for_config()).c_str());
        ini.SetValue("Spoofing", "DxgiVRAM", GetIntValue(Instance()->DxgiVRAM.value_for_config()).c_str());
        ini.SetValue("Spoofing", "SpoofedGPUName",
                     wstring_to_string(Instance()->SpoofedGPUName.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Spoofing", "StreamlineSpoofing",
                     GetBoolValue(Instance()->StreamlineSpoofing.value_for_config()).c_str());
        ini.SetValue("Spoofing", "SpoofHAGS", GetBoolValue(Instance()->SpoofHAGS.value_for_config()).c_str());
        ini.SetValue("Spoofing", "D3DFeatureLevel",
                     GetBoolValue(Instance()->SpoofFeatureLevel.value_for_config()).c_str());
        ini.SetValue("Spoofing", "UEIntelAtomics",
                     GetBoolValue(Instance()->UESpoofIntelAtomics64.value_for_config()).c_str());
        ini.SetValue("Spoofing", "SpoofedVendorId",
                     GetIntValue(Instance()->SpoofedVendorId.value_for_config(), true).c_str());
        ini.SetValue("Spoofing", "SpoofedDeviceId",
                     GetIntValue(Instance()->SpoofedDeviceId.value_for_config(), true).c_str());
        ini.SetValue("Spoofing", "TargetVendorId",
                     GetIntValue(Instance()->TargetVendorId.value_for_config(), true).c_str());
        ini.SetValue("Spoofing", "TargetDeviceId",
                     GetIntValue(Instance()->TargetDeviceId.value_for_config(), true).c_str());
        ini.SetValue("Spoofing", "Registry", GetBoolValue(Instance()->SpoofRegistry.value_for_config()).c_str());
        ini.SetValue("Spoofing", "RegistryDriver",
                     wstring_to_string(Instance()->SpoofedDriver.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Spoofing", "User32", GetBoolValue(Instance()->SpoofUser32.value_for_config()).c_str());
    }

    // Plugins
    {

        ini.SetValue("Plugins", "Path", wstring_to_string(Instance()->PluginPath.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Plugins", "LoadSpecialK", GetBoolValue(Instance()->LoadSpecialK.value_for_config()).c_str());
        ini.SetValue("Plugins", "LoadReShade", GetBoolValue(Instance()->LoadReShade.value_for_config()).c_str());
        ini.SetValue("Plugins", "LoadCustomAmdxc64OnRdna2",
                     GetBoolValue(Instance()->LoadCustomAmdxc64OnRdna2.value_for_config()).c_str());
        ini.SetValue("Plugins", "LoadAsiPlugins", GetBoolValue(Instance()->LoadAsiPlugins.value_for_config()).c_str());
        ini.SetValue("Plugins", "LateAsiPluginsDelay",
                     GetIntValue(Instance()->LateAsiPluginsDelay.value_for_config()).c_str());
    }

    // fakenvapi
    {
        ini.SetValue("fakenvapi", "UseFakenvapi", GetBoolValue(Instance()->UseFakenvapi.value_for_config()).c_str());
        ini.SetValue("fakenvapi", "ForceXeLL", GetBoolValue(Instance()->ForceXeLL.value_for_config()).c_str());
        ini.SetValue("fakenvapi", "ForceLatencyFlex",
                     GetBoolValue(Instance()->FN_ForceLatencyFlex.value_for_config()).c_str());
        ini.SetValue("fakenvapi", "LatencyFlexMode",
                     GetIntValue(Instance()->FN_LatencyFlexMode.value_for_config()).c_str());
        ini.SetValue("fakenvapi", "ForceReflex", GetIntValue(Instance()->FN_ForceReflex.value_for_config()).c_str());
        std::string llInputStr = "auto";
        if (auto llHeld = Instance()->LowLatencyInput.value_for_config(); llHeld.has_value())
        {
            if (llHeld.value() == LowLatencyInput::None)
                llInputStr = "game";
            else if (llHeld.value() == LowLatencyInput::Reflex)
                llInputStr = "reflex";
            else if (llHeld.value() == LowLatencyInput::AntiLag2)
                llInputStr = "antilag2";
            else if (llHeld.value() == LowLatencyInput::XeLL)
                llInputStr = "xell";
            else if (llHeld.value() == LowLatencyInput::UeLowLatency)
                llInputStr = "uelowlatency";
        }
        ini.SetValue("fakenvapi", "LowLatencyInput", llInputStr.c_str());
    }

    // Reflex 2 Frame Warp
    {
        ini.SetValue("Reflex2", "Enabled", GetBoolValue(Instance()->Reflex2Enabled.value_for_config()).c_str());
        ini.SetValue("Reflex2", "CameraSource",
                     GetIntValue(Instance()->Reflex2CameraSource.value_for_config()).c_str());
        ini.SetValue("Reflex2", "DrawAhead",
                     GetFloatValue(Instance()->Reflex2DrawAhead.value_for_config()).c_str());
        ini.SetValue("Reflex2", "FirstPersonGunMaskMeters",
                     GetFloatValue(Instance()->Reflex2FirstPersonGunMaskMeters.value_for_config()).c_str());
        ini.SetValue("Reflex2", "ThirdPersonCharMask",
                     GetBoolValue(Instance()->Reflex2ThirdPersonCharMask.value_for_config()).c_str());
        ini.SetValue("Reflex2", "AutoStaticHud",
                     GetBoolValue(Instance()->Reflex2AutoStaticHud.value_for_config()).c_str());
        ini.SetValue("Reflex2", "MirrorEdgePadPx",
                     GetIntValue(Instance()->Reflex2MirrorEdgePadPx.value_for_config()).c_str());
        ini.SetValue("Reflex2", "FgTimingMode",
                     GetIntValue(Instance()->Reflex2FgTimingMode.value_for_config()).c_str());
        ini.SetValue("Reflex2", "UseHudless", GetBoolValue(Instance()->Reflex2UseHudless.value_for_config()).c_str());
        ini.SetValue("Reflex2", "ForceHudlessIn1x",
                     GetBoolValue(Instance()->Reflex2ForceHudlessIn1x.value_for_config()).c_str());
        ini.SetValue("Reflex2", "LatencyReduction",
                     GetFloatValue(Instance()->Reflex2LatencyReduction.value_for_config()).c_str());
        ini.SetValue("Reflex2", "InputDelayMs",
                     GetFloatValue(Instance()->Reflex2InputDelayMs.value_for_config()).c_str());
        ini.SetValue("Reflex2", "MaxAngleDeg",
                     GetFloatValue(Instance()->Reflex2MaxAngleDeg.value_for_config()).c_str());
        ini.SetValue("Reflex2", "EdgeBlur", GetBoolValue(Instance()->Reflex2EdgeBlur.value_for_config()).c_str());
        ini.SetValue("Reflex2", "EdgeBlurStrength",
                     GetFloatValue(Instance()->Reflex2EdgeBlurStrength.value_for_config()).c_str());
        ini.SetValue("Reflex2", "OverscanZoomIn",
                     GetFloatValue(Instance()->Reflex2OverscanZoomIn.value_for_config()).c_str());
        ini.SetValue("Reflex2", "AutoSensitivity",
                     GetBoolValue(Instance()->Reflex2AutoSensitivity.value_for_config()).c_str());
        ini.SetValue("Reflex2", "SkipWhenCameraStill",
                     GetBoolValue(Instance()->Reflex2SkipWhenCameraStill.value_for_config()).c_str());
    }

    // inputs
    {
        ini.SetValue("Inputs", "EnableDlssInputs",
                     GetBoolValue(Instance()->EnableDlssInputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "EnableXeSSInputs",
                     GetBoolValue(Instance()->EnableXeSSInputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "XeSSUnrealDepthMvFix",
                     GetBoolValue(Instance()->XeSSUnrealDepthMvFix.value_for_config()).c_str());
        ini.SetValue("Inputs", "UseFsr2Inputs", GetBoolValue(Instance()->UseFsr2Inputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "UseFsr2Dx11Inputs",
                     GetBoolValue(Instance()->UseFsr2Dx11Inputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "UseFsr2VulkanInputs",
                     GetBoolValue(Instance()->UseFsr2VulkanInputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "Fsr2Pattern", GetBoolValue(Instance()->Fsr2Pattern.value_for_config()).c_str());
        ini.SetValue("Inputs", "UseFsr3Inputs", GetBoolValue(Instance()->UseFsr3Inputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "Fsr3Pattern", GetBoolValue(Instance()->Fsr3Pattern.value_for_config()).c_str());
        ini.SetValue("Inputs", "UseFfxInputs", GetBoolValue(Instance()->UseFfxInputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "EnableHotSwapping",
                     GetBoolValue(Instance()->EnableHotSwapping.value_for_config()).c_str());

        ini.SetValue("Inputs", "EnableFsr2Inputs",
                     GetBoolValue(Instance()->EnableFsr2Inputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "EnableFsr3Inputs",
                     GetBoolValue(Instance()->EnableFsr3Inputs.value_for_config()).c_str());
        ini.SetValue("Inputs", "EnableFfxInputs", GetBoolValue(Instance()->EnableFfxInputs.value_for_config()).c_str());
    }

    // V-Sync
    {
        ini.SetValue("V-Sync", "OverrideVsync", GetBoolValue(Instance()->OverrideVsync.value_for_config()).c_str());
        ini.SetValue("V-Sync", "ForceVsync", GetBoolValue(Instance()->ForceVsync.value_for_config()).c_str());
        ini.SetValue("V-Sync", "SyncInterval", GetIntValue(Instance()->VsyncInterval.value_for_config()).c_str());

        if (Instance()->VsyncInterval.has_value())
        {
            if (Instance()->VsyncInterval.value() < 0 || Instance()->VsyncInterval.value() > 3)
                Instance()->VsyncInterval.reset();
        }
    }

    // Libraries
    {
        ini.SetValue("Libraries", "OptiDllPath",
                     wstring_to_string(Instance()->MainDllPath.value_for_config_or(L"auto")).c_str());

        ini.SetValue("Libraries", "NvngxPath",
                     wstring_to_string(Instance()->NvngxPath.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "NvngxFeaturePath",
                     wstring_to_string(Instance()->DLSSFeaturePath.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "NvngxDlssPath",
                     wstring_to_string(Instance()->NVNGX_DLSS_Library.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "NvapiPath",
                     wstring_to_string(Instance()->NvapiDllPath.value_for_config_or(L"auto")).c_str());

        ini.SetValue("Libraries", "FfxDx12Path",
                     wstring_to_string(Instance()->FfxDx12Path.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "FfxDx12SRPath",
                     wstring_to_string(Instance()->FfxDx12SRPath.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "FfxDx12FGPath",
                     wstring_to_string(Instance()->FfxDx12FGPath.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "FfxDx12RRPath",
                     wstring_to_string(Instance()->FfxDx12RRPath.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "FfxDx12RCPath",
                     wstring_to_string(Instance()->FfxDx12RCPath.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "FfxVkPath",
                     wstring_to_string(Instance()->FfxVkPath.value_for_config_or(L"auto")).c_str());

        ini.SetValue("Libraries", "XeSSPath",
                     wstring_to_string(Instance()->XeSSLibrary.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "XeFGPath",
                     wstring_to_string(Instance()->XeFGLibrary.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "XeLLPath",
                     wstring_to_string(Instance()->XeLLLibrary.value_for_config_or(L"auto")).c_str());
        ini.SetValue("Libraries", "XeSSDx11Path",
                     wstring_to_string(Instance()->XeSSDx11Library.value_for_config_or(L"auto")).c_str());
    }

    // Old configs, just delete them
    {
        ini.Delete("FSR", "Fsr4ForceEnableInt8");
        ini.Delete("Nukems", "MakeDepthCopy", true);
    }

    auto pathWStr = absoluteFileName.wstring();

    LOG_INFO("Trying to save ini to: {0}", wstring_to_string(pathWStr));

    return ini.SaveFile(absoluteFileName.wstring().c_str()) >= 0;
}

bool Config::SaveXeFG()
{
    ini.SetValue("XeFG", "DepthInverted", GetBoolValue(Instance()->FGXeFGDepthInverted.value_for_config()).c_str());
    ini.SetValue("XeFG", "JitteredMV", GetBoolValue(Instance()->FGXeFGJitteredMV.value_for_config()).c_str());
    ini.SetValue("XeFG", "HighResMV", GetBoolValue(Instance()->FGXeFGHighResMV.value_for_config()).c_str());
    ini.SetValue("XeFG", "DepthResample", GetBoolValue(Instance()->XeFGDepthResample.value_for_config()).c_str());
    ini.SetValue("XeFG", "SceneChangeThreshold",
                 GetFloatValue(Instance()->XeFGSceneChangeThreshold.value_for_config()).c_str());
    ini.SetValue("XeMFG", "DynamicMFG", GetBoolValue(Instance()->XeMfgDynamic.value_for_config()).c_str());
    ini.SetValue("XeMFG", "DynamicTargetFps", GetIntValue(Instance()->XeMfgDynamicTargetFps.value_for_config()).c_str());
    ini.SetValue("XeMFG", "ForceUIRecomposition", GetBoolValue(Instance()->XeMfgForceUiRecomposition.value_for_config()).c_str());

    auto pathWStr = absoluteFileName.wstring();
    LOG_INFO("Trying to save ini to: {0}", wstring_to_string(pathWStr));

    return ini.SaveFile(absoluteFileName.wstring().c_str()) >= 0;
}

void Config::CheckUpscalerFiles()
{
    if (!State::Instance().nvngxExists)
        State::Instance().nvngxExists = std::filesystem::exists(Util::ExePath().parent_path() / L"nvngx.dll");

    if (!State::Instance().nvngxExists)
        State::Instance().nvngxExists = std::filesystem::exists(Util::ExePath().parent_path() / L"_nvngx.dll");

    if (!State::Instance().nvngxExists)
    {
        State::Instance().nvngxExists = GetModuleHandle(L"nvngx.dll") != nullptr;

        if (!State::Instance().nvngxExists)
            State::Instance().nvngxExists = GetModuleHandle(L"_nvngx.dll") != nullptr;

        if (State::Instance().nvngxExists)
            LOG_INFO("nvngx.dll found in memory");
        else
            LOG_WARN("nvngx.dll not found!");
    }
    else
    {
        LOG_INFO("nvngx.dll found in game folder");
    }

    if (auto nvngxReplacement = Util::FindFilePath(Util::DllPath().remove_filename(), "nvngx_dlss.dll");
        nvngxReplacement.has_value())
    {
        State::Instance().nvngxReplacement = nvngxReplacement.value().wstring();
    }

    State::Instance().libxessExists = std::filesystem::exists(Util::ExePath().parent_path() / L"libxess.dll");
    if (!State::Instance().libxessExists)
    {
        State::Instance().libxessExists = GetModuleHandle(L"libxess.dll") != nullptr;

        if (State::Instance().libxessExists)
            LOG_INFO("libxess.dll found in memory");
        else
            LOG_WARN("libxess.dll not found!");
    }
    else
    {
        LOG_INFO("libxess.dll found in game folder");
    }
}

std::vector<std::string> Config::GetConfigLog() { return _log; }

std::optional<std::string> Config::readString(std::string section, std::string key, bool lowercase)
{
    std::string value = ini.GetValue(section.c_str(), key.c_str(), "auto");

    std::string lower = value;
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return std::tolower(c); });

    if (lower == "auto")
        return std::nullopt;

    _log.push_back(std::format("{}.{}: {}", section, key, value));

    return lowercase ? lower : value;
}

std::optional<std::wstring> Config::readWString(std::string section, std::string key, bool lowercase)
{
    std::string value = ini.GetValue(section.c_str(), key.c_str(), "auto");

    std::string lower = value;
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return std::tolower(c); });

    if (lower == "auto")
        return std::nullopt;

    _log.push_back(std::format("{}.{}: {}", section, key, value));

    return lowercase ? string_to_wstring(lower) : string_to_wstring(value);
}

std::optional<float> Config::readFloat(std::string section, std::string key)
{
    auto value = readString(section, key);

    try
    {
        float result;

        if (value.has_value() && isFloat(value.value(), result))
            return result;

        return std::nullopt;
    }
    catch (const std::bad_optional_access&) // missing or auto value
    {
        return std::nullopt;
    }
    catch (const std::invalid_argument&) // invalid float string for std::stof
    {
        return std::nullopt;
    }
    catch (const std::out_of_range&) // out of range for 32 bit float
    {
        return std::nullopt;
    }
}

std::optional<int> Config::readInt(std::string section, std::string key)
{
    auto value = readString(section, key);
    if (!value.has_value())
        return std::nullopt;

    const auto& s = *value;
    try
    {
        size_t idx = 0;
        int result;

        // detect hex prefix
        if (s.size() > 2 && (s[0] == '0') && (s[1] == 'x' || s[1] == 'X'))
        {
            result = std::stoi(s, &idx, 16);
        }
        else
        {
            result = std::stoi(s, &idx, 10);
        }

        // ensure we consumed the whole string
        if (idx == s.size())
            return result;
        else
            return std::nullopt;
    }
    catch (const std::bad_optional_access&) // missing or auto value
    {
        return std::nullopt;
    }
    catch (const std::invalid_argument&) // invalid float string for std::stof
    {
        return std::nullopt;
    }
    catch (const std::out_of_range&) // out// out of range for 32 bit float
    {
        return std::nullopt;
    }
}

std::optional<uint32_t> Config::readUInt(std::string section, std::string key)
{
    auto value = readString(section, key);
    if (!value.has_value())
        return std::nullopt;

    const auto& s = *value;
    try
    {
        size_t idx = 0;
        int result;

        // detect hex prefix
        if (s.size() > 2 && (s[0] == '0') && (s[1] == 'x' || s[1] == 'X'))
        {
            result = std::stoi(s, &idx, 16);
        }
        else
        {
            result = std::stoi(s, &idx, 10);
        }

        // ensure we consumed the whole string
        if (idx == s.size())
            return result;
        else
            return std::nullopt;
    }
    catch (const std::bad_optional_access&) // missing or auto value
    {
        return std::nullopt;
    }
    catch (const std::invalid_argument&) // invalid float string for std::stof
    {
        return std::nullopt;
    }
    catch (const std::out_of_range&) // out// out of range for 32 bit float
    {
        return std::nullopt;
    }
}

std::optional<bool> Config::readBool(std::string section, std::string key)
{
    auto value = readString(section, key, true);
    if (value == "true")
        return true;
    else if (value == "false")
        return false;

    return std::nullopt;
}

// Only use for unsigned enums that have Enum::Count as the last entry
template <typename Enum> std::optional<Enum> Config::readEnum(std::string section, std::string key)
{
    static_assert(std::is_enum_v<Enum>, "Enum type required");

    auto value = readUInt(section, key);
    if (!value.has_value())
        return std::nullopt;

    using Underlying = std::underlying_type_t<Enum>;

    if (*value < static_cast<Underlying>(Enum::Count))
        return static_cast<Enum>(*value);

    return std::nullopt;
}

Config* Config::Instance()
{
    if (!_config)
        _config = new Config();

    return _config;
}

bool Config::FGShouldScaleDepth() const
{
    if (FGScaleDepthForRR.has_value())
        return FGScaleDepthForRR.value();

    if (FGEnableDepthScale.has_value())
        return FGEnableDepthScale.value();

    // Auto mode: enable if Ray Reconstruction (DLSS-D) is active
    return State::Instance().dlssdActive;
}
