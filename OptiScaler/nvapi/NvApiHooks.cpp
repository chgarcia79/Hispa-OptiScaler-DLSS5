#include "pch.h"
#include "NvApiHooks.h"
#include <NvApiDriverSettings.h>

#include "State.h"
#include <Config.h>

#include <proxies/KernelBase_Proxy.h>

#include <detours/detours.h>
#include <misc/IdentifyGpu.h>
#include <low_latency/input/input_reflex.h>
#include <dlssnr/NrNvfp4.h>
#include <dlssnr/NrPassBorrow.h>
#include <framegen/dlssg/DlssgPresetPolicy.h>
#include <framegen/dlssg/AdaMfgCeiling.h>

#include <atomic>
#include <cwctype>
#include <filesystem>
#include <intrin.h>

#pragma intrinsic(_ReturnAddress)

namespace
{
constexpr NvU32 kStreamlineOtaOverrideId = 0x10E41E06;

std::wstring ToLowerW(std::wstring_view s)
{
    std::wstring out(s);
    for (auto& ch : out)
        ch = static_cast<wchar_t>(std::towlower(ch));
    return out;
}

bool IsOptiOwnStreamlineCaller(const void* returnAddress)
{
    if (returnAddress == nullptr)
        return false;

    HMODULE caller = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(returnAddress), &caller) ||
        caller == nullptr)
        return false;

    const auto& state = State::Instance();
    if (caller == state.optiSlInterposer || caller == state.optiSlCommon || caller == state.optiSlDLSSG ||
        caller == state.optiSlReflex || caller == state.optiSlPCL || caller == state.optiDLSSG)
        return true;

    std::wstring fullPath(32768, L'\0');
    const DWORD len = GetModuleFileNameW(caller, fullPath.data(), static_cast<DWORD>(fullPath.size()));
    if (len == 0 || len >= fullPath.size())
        return false;
    fullPath.resize(len);

    const std::filesystem::path callerFsPath = std::filesystem::path(fullPath).lexically_normal();
    const std::wstring fileName = ToLowerW(callerFsPath.filename().wstring());

    // Private Streamline DLL naming (f5low / OptiScaler private copies)
    if (fileName == L"xefg_slinterposer.dll" || fileName.rfind(L"sl.xefg_", 0) == 0)
        return true;

    // Any DLL loaded from OptiScaler's own streamline folder (including sl.*.dll)
    auto* cfg = Config::Instance();
    if (cfg != nullptr && cfg->MainDllPath.has_value())
    {
        const std::filesystem::path ownSlDir =
            (std::filesystem::path(cfg->MainDllPath.value()) / L"streamline").lexically_normal();
        const std::wstring callerLower = ToLowerW(callerFsPath.wstring());
        std::wstring dirLower = ToLowerW(ownSlDir.wstring());
        if (!dirLower.empty() && dirLower.back() != L'\\' && dirLower.back() != L'/')
            dirLower.push_back(L'\\');

        if (!dirLower.empty() && callerLower.rfind(dirLower, 0) == 0)
            return true;
    }

    return false;
}
} // namespace

// #define LOG_ALL_DRS_GET_CALLS

#ifdef LOG_ALL_DRS_GET_CALLS
#include <magic_enum.hpp>
#endif

NvAPI_Status __stdcall NvApiHooks::hkNvAPI_GPU_GetArchInfo(NvPhysicalGpuHandle hPhysicalGpu,
                                                           NV_GPU_ARCH_INFO* pGpuArchInfo)
{
    if (!o_NvAPI_GPU_GetArchInfo)
    {
        LOG_DEBUG("nullptr");
        return NVAPI_ERROR;
    }

    const auto status = o_NvAPI_GPU_GetArchInfo(hPhysicalGpu, pGpuArchInfo);

    if (status == NVAPI_OK && pGpuArchInfo)
    {
        if (pGpuArchInfo->architecture_id <= NV_GPU_ARCHITECTURE_GP100)
        {
            // Check if values were volatile, override them if so
            // if (!Config::Instance()->StreamlineSpoofing.value_for_config().has_value())
            //    Config::Instance()->StreamlineSpoofing.set_volatile_value(true);

            if (!Config::Instance()->DisableFlipMetering.value_for_config().has_value())
                Config::Instance()->DisableFlipMetering.set_volatile_value(true);
        }

        LOG_DEBUG("Original arch: {0:X} impl: {1:X} rev: {2:X}!", pGpuArchInfo->architecture,
                  pGpuArchInfo->implementation, pGpuArchInfo->revision);

        // for DLSS on 16xx cards
        // Can't spoof ada for DLSSG here as that breaks DLSS/DLSSD
        if (pGpuArchInfo->architecture == NV_GPU_ARCHITECTURE_TU100 &&
            pGpuArchInfo->implementation > NV_GPU_ARCH_IMPLEMENTATION_TU106)
        {
            pGpuArchInfo->implementation = NV_GPU_ARCH_IMPLEMENTATION_TU106;
            LOG_INFO("Spoofed arch: {0:X} impl: {1:X} rev: {2:X}!", pGpuArchInfo->architecture,
                     pGpuArchInfo->implementation, pGpuArchInfo->revision);
        }
    }

    return status;
}

NvAPI_Status __stdcall NvApiHooks::hkNvAPI_DRS_GetSetting(NvDRSSessionHandle hSession, NvDRSProfileHandle hProfile,
                                                          NvU32 settingId, NVDRS_SETTING* pSetting)
{
    if (!o_NvAPI_DRS_GetSetting)
        return NVAPI_ERROR;

    auto result = o_NvAPI_DRS_GetSetting(hSession, hProfile, settingId, pSetting);

    if (settingId == kStreamlineOtaOverrideId && pSetting != nullptr && pSetting->version == NVDRS_SETTING_VER)
    {
        if (Config::Instance()->StreamlineSkipNvidiaAppOverride.value_or_default())
        {
            pSetting->settingType = NVDRS_DWORD_TYPE;
            pSetting->u32CurrentValue = 0;
            State::Instance().dlssOtaOverrideBlockedCount.fetch_add(1, std::memory_order_relaxed);
            return NVAPI_OK;
        }

        // PR #484: Keep OptiScaler's own Streamline stack instead of NVIDIA App OTA override plugins.
        // Only answers 0 for callers inside OptiScaler's own streamline folder / own sl.*.dll; the game keeps its setting.
        if (Config::Instance()->DlssGIgnoreDriverOtaOverride.value_or_default() &&
            State::Instance().activeFgOutput == FGOutput::DLSSG &&
            State::Instance().activeFgNvngx == FGNvngxReplacement::None &&
            result == NVAPI_OK && pSetting->settingType == NVDRS_DWORD_TYPE && pSetting->u32CurrentValue != 0 &&
            IsOptiOwnStreamlineCaller(_ReturnAddress()))
        {
            pSetting->settingId = kStreamlineOtaOverrideId;
            pSetting->settingType = NVDRS_DWORD_TYPE;
            pSetting->u32CurrentValue = 0;
            State::Instance().dlssOtaOverrideBlockedCount.fetch_add(1, std::memory_order_relaxed);

            static std::atomic<bool> s_otaOverrideBlockedLogged { false };
            if (!s_otaOverrideBlockedLogged.exchange(true, std::memory_order_relaxed))
            {
                LOG_INFO("DLSS-G: Ignored NVIDIA driver Streamline OTA override (0x10E41E06) for OptiScaler's own "
                         "Streamline module; keeping local Streamline stack");
            }

            return NVAPI_OK;
        }
    }

    if (settingId == DlssgPresetPolicy::kSettingId && pSetting != nullptr)
    {
        const auto parsedPreset = DlssgPresetPolicy::Parse(Config::Instance()->DlssgPreset.value_or("auto"));
        if (parsedPreset.has_value() && *parsedPreset != DlssgPresetPolicy::Preset::Auto)
        {
            const auto action = DlssgPresetPolicy::Classify(
                static_cast<int32_t>(result), pSetting != nullptr, pSetting->version, NVDRS_SETTING_VER,
                static_cast<uint32_t>(pSetting->settingType));
            if (action == DlssgPresetPolicy::Action::OverwriteValue ||
                action == DlssgPresetPolicy::Action::FillMissing)
            {
                pSetting->settingType = NVDRS_DWORD_TYPE;
                pSetting->u32CurrentValue = static_cast<NvU32>(*parsedPreset);
                State::Instance().dlssgAppliedPreset = DlssgPresetPolicy::Name(*parsedPreset);
                return NVAPI_OK;
            }
        }
        else
        {
            State::Instance().dlssgAppliedPreset.clear();
        }
    }

    if (pSetting && result == NVAPI_OK)
    {
#ifdef LOG_ALL_DRS_GET_CALLS
        LOG_TRACE("settingId: {:X}, settingLocation: {}, isCurrentPredefined: {}", settingId,
                  magic_enum::enum_name(pSetting->settingLocation), pSetting->isCurrentPredefined,
                  pSetting->isPredefinedValid);

        switch (pSetting->settingType)
        {
        case NVDRS_DWORD_TYPE:
            LOG_TRACE("    u32CurrentValue: {}, u32PredefinedValue: {}", pSetting->u32CurrentValue,
                      pSetting->u32PredefinedValue);
            break;
        case NVDRS_BINARY_TYPE:
            LOG_TRACE("    binary data");
            break;
        case NVDRS_STRING_TYPE:
            LOG_TRACE("    NVDRS_STRING_TYPE");
            break;
        case NVDRS_WSTRING_TYPE:
        {
            std::wstring wstrCurrentValue(reinterpret_cast<const wchar_t*>(pSetting->wszCurrentValue));
            std::wstring wstrPredefinedValue(reinterpret_cast<const wchar_t*>(pSetting->wszPredefinedValue));

            LOG_TRACE(L"    wszCurrentValue: {}, wszPredefinedValue: {}", wstrCurrentValue, wstrPredefinedValue);
            break;
        }
        }
#endif

        // TODO: maybe check those values and inform if they are being overridden externally

        // const auto dmfgFpsTarget = Config::Instance()->FGDLSSGFramerateTargetDMFG.value_or_default();
        // if (settingId == NGX_DLSSG_MODE_ID && dmfgFpsTarget != 0)
        //{
        //     pSetting->settingId = settingId;
        //     // constexpr auto name = L"NGX_DLSSG_MODE_ID";
        //     // memcpy_s(pSetting->settingName, sizeof(pSetting->settingName), name, sizeof(*name) * wcslen(name));
        //     pSetting->settingType = NVDRS_DWORD_TYPE;
        //     pSetting->isCurrentPredefined = 0;
        //     pSetting->u32CurrentValue = NGX_DLSSG_MODE_DEFAULT;

        //    LOG_DEBUG("Set NGX_DLSSG_MODE_ID to {}", pSetting->u32CurrentValue);
        //}

        // if (settingId == NGX_DLSSG_DYNAMIC_TARGET_FRAME_RATE_ID && dmfgFpsTarget != 0)
        //{
        //     pSetting->settingId = settingId;
        //     // constexpr auto name = L"NGX_DLSSG_DYNAMIC_TARGET_FRAME_RATE_ID";
        //     // memcpy_s(pSetting->settingName, sizeof(pSetting->settingName), name, sizeof(*name) * wcslen(name));
        //     pSetting->settingType = NVDRS_DWORD_TYPE;
        //     pSetting->isCurrentPredefined = 0;
        //     pSetting->u32CurrentValue = dmfgFpsTarget;

        //    LOG_DEBUG("Set NGX_DLSSG_DYNAMIC_TARGET_FRAME_RATE_ID to {}", pSetting->u32CurrentValue);
        //}

        // if (settingId == NGX_DLSSG_DYNAMIC_MULTI_FRAME_COUNT_MAX_ID && dmfgFpsTarget != 0)
        //{
        //     pSetting->settingId = settingId;
        //     // constexpr auto name = L"NGX_DLSSG_DYNAMIC_MULTI_FRAME_COUNT_MAX_ID";
        //     // memcpy_s(pSetting->settingName, sizeof(pSetting->settingName), name, sizeof(*name) * wcslen(name));
        //     pSetting->settingType = NVDRS_DWORD_TYPE;
        //     pSetting->isCurrentPredefined = 0;
        //     pSetting->u32CurrentValue = NGX_DLSSG_DYNAMIC_MULTI_FRAME_COUNT_MAX_DEFAULT;

        //    LOG_DEBUG("Set NGX_DLSSG_DYNAMIC_MULTI_FRAME_COUNT_MAX_ID to {}", pSetting->u32CurrentValue);
        //}

        if (settingId == NGX_DLSSG_DYNAMIC_MULTI_FRAME_COUNT_MAX_ID)
        {
            const int ceiling = Config::Instance()->DlssgMaxFramesCeiling.value_or_default();
            if (ceiling >= 2 && ceiling < 6)
            {
                const uint32_t maxGen = static_cast<uint32_t>(ceiling - 1);
                if (pSetting->u32CurrentValue > maxGen)
                    pSetting->u32CurrentValue = maxGen;
            }
        }

        // Making sure DLSSG is not set to force off
        if (settingId == NGX_DLSSG_MODE_ID)
        {
            if (State::Instance().activeFgOutput == FGOutput::DLSSG)
            {
                pSetting->u32CurrentValue = NGX_DLSSG_MODE_DISABLED;
            }
        }

        if (settingId == NGX_DLSS_SR_OVERRIDE_RENDER_PRESET_SELECTION_ID)
        {
            State::Instance().dlssRenderPresetExternal = pSetting->u32CurrentValue;

            State::Instance().dlssPresetsOverriddenExternally =
                pSetting->u32CurrentValue != NGX_DLSS_SR_OVERRIDE_RENDER_PRESET_SELECTION_OFF;

            // Report no override, we will handle presets from now on
            pSetting->u32CurrentValue = NGX_DLSS_SR_OVERRIDE_RENDER_PRESET_SELECTION_OFF;

            LOG_DEBUG("DLSS External override: {}", State::Instance().dlssRenderPresetExternal);
        }

        if (settingId == NGX_DLSS_RR_OVERRIDE_RENDER_PRESET_SELECTION_ID)
        {
            State::Instance().dlssdRenderPresetExternal = pSetting->u32CurrentValue;

            State::Instance().dlssdPresetsOverriddenExternally =
                pSetting->u32CurrentValue != NGX_DLSS_RR_OVERRIDE_RENDER_PRESET_SELECTION_OFF;

            // Report no override, we will handle presets from now on
            pSetting->u32CurrentValue = NGX_DLSS_RR_OVERRIDE_RENDER_PRESET_SELECTION_OFF;

            LOG_DEBUG("DLSSD External override: {}", State::Instance().dlssdRenderPresetExternal);
        }

        if (settingId == NGX_DLSS_RR_OVERRIDE_SCALING_RATIO_ID || settingId == NGX_DLSS_SR_OVERRIDE_SCALING_RATIO_ID)
        {
            if (Config::Instance()->UpscaleRatioOverrideEnabled.value_or_default())
            {
                auto ratio = Config::Instance()->UpscaleRatioOverrideValue.value_or_default();
                auto ratioPercentage = (uint32_t) std::round(100.f / ratio);

                // Uses the clamp from SR for RR but it should be fine
                ratioPercentage = std::clamp(ratioPercentage, (uint32_t) NGX_DLSS_SR_OVERRIDE_SCALING_RATIO_MIN,
                                             (uint32_t) NGX_DLSS_SR_OVERRIDE_SCALING_RATIO_MAX);

                pSetting->u32CurrentValue = ratioPercentage;
            }
        }
    }

    return result;
}

void* __stdcall NvApiHooks::hkNvAPI_QueryInterface(unsigned int InterfaceId)
{
    if (!o_NvAPI_QueryInterface)
        if (Config::Instance()->UseFakenvapi.value_or_default())
            o_NvAPI_QueryInterface = (PFN_NvApi_QueryInterface) fakenvapi::queryInterface;
        else
            return nullptr;

    auto primaryGpu = IdentifyGpu::getPrimaryGpu();

    // Disable flip metering
    if (InterfaceId == GET_ID(NvAPI_D3D12_SetFlipConfig) &&
        Config::Instance()->DisableFlipMetering.value_or(primaryGpu.vendorId != VendorId::Nvidia))
    {
        LOG_INFO("FlipMetering is disabled!");
        return nullptr;
    }

    if (InterfaceId == GET_ID(NvAPI_D3D_SetSleepMode) || InterfaceId == GET_ID(NvAPI_D3D_Sleep) ||
        InterfaceId == GET_ID(NvAPI_D3D_GetLatency) || InterfaceId == GET_ID(NvAPI_D3D_SetLatencyMarker) ||
        InterfaceId == GET_ID(NvAPI_D3D12_SetAsyncFrameMarker) || InterfaceId == GET_ID(NvAPI_Vulkan_GetLatency) ||
        InterfaceId == GET_ID(NvAPI_Vulkan_SetLatencyMarker) || InterfaceId == GET_ID(NvAPI_Vulkan_SetSleepMode)
#ifdef LOW_LATENCY_INPUTS
        || InterfaceId == GET_ID(NvAPI_D3D_GetSleepStatus)
#endif
    )
    {
#ifdef LOW_LATENCY_INPUTS
        if (InterfaceId == GET_ID(NvAPI_D3D_SetSleepMode))
            return InputReflex::D3D_SetSleepMode;
        if (InterfaceId == GET_ID(NvAPI_D3D_GetSleepStatus))
            return InputReflex::D3D_GetSleepStatus;
        else if (InterfaceId == GET_ID(NvAPI_D3D_Sleep))
            return InputReflex::D3D_Sleep;
        else if (InterfaceId == GET_ID(NvAPI_D3D_GetLatency))
            return InputReflex::D3D_GetLatency;
        else if (InterfaceId == GET_ID(NvAPI_D3D_SetLatencyMarker))
            return InputReflex::D3D_SetLatencyMarker;
        else if (InterfaceId == GET_ID(NvAPI_D3D12_SetAsyncFrameMarker))
            return InputReflex::D3D12_SetAsyncFrameMarker;
#endif

        // LOG_DEBUG("counter: {}, hookReflex()", qiCounter);
        ReflexHooks::hookReflex(o_NvAPI_QueryInterface);
        return ReflexHooks::getHookedReflex(InterfaceId);
    }

    ReflexHooks::hookReflex(o_NvAPI_QueryInterface);

    const auto functionPointer = o_NvAPI_QueryInterface(InterfaceId);

    if (functionPointer)
    {
        if (InterfaceId == GET_ID(NvAPI_GPU_GetArchInfo))
        {
            o_NvAPI_GPU_GetArchInfo = reinterpret_cast<decltype(&NvAPI_GPU_GetArchInfo)>(functionPointer);
            return &hkNvAPI_GPU_GetArchInfo;
        }
        if (InterfaceId == GET_ID(NvAPI_DRS_GetSetting))
        {
            o_NvAPI_DRS_GetSetting = reinterpret_cast<decltype(&NvAPI_DRS_GetSetting)>(functionPointer);
            return &hkNvAPI_DRS_GetSetting;
        }
    }

    // LOG_DEBUG("counter: {} functionPointer: {:X}", qiCounter, (size_t)functionPointer);

    return NrPassBorrow::WrapInterface(InterfaceId, DlssNr::Nvfp4::WrapNvapi(InterfaceId, functionPointer));
}

// Requires HMODULE to make sure nvapi is loaded before calling this function
void NvApiHooks::Hook(HMODULE nvapiModule)
{
    if (o_NvAPI_QueryInterface != nullptr)
        return;

    if (nvapiModule == nullptr)
    {
        LOG_ERROR("Hook called with a nullptr nvapi module");
        return;
    }

    LOG_DEBUG("Trying to hook NvApi");

    o_NvAPI_QueryInterface =
        (PFN_NvApi_QueryInterface) KernelBaseProxy::GetProcAddress_()(nvapiModule, "nvapi_QueryInterface");

    LOG_DEBUG("OriginalNvAPI_QueryInterface = {0:X}", (unsigned long long) o_NvAPI_QueryInterface);

    if (o_NvAPI_QueryInterface != nullptr)
    {
        LOG_INFO("NvAPI_QueryInterface found, hooking!");

        constexpr bool leanMode = true;
        if (fakenvapi::isUsingAsMainNvapi())
            fakenvapi::init(!leanMode);
        else if (State::Instance().activeFgOutput == FGOutput::XeFG)
            fakenvapi::init(leanMode);

        DetourTransactionBegin();
        DetourUpdateThread(GetCurrentThread());
        DetourAttach(&(PVOID&) o_NvAPI_QueryInterface, hkNvAPI_QueryInterface);
        auto detourResult = DetourTransactionCommit();
        if (detourResult != NO_ERROR)
        {
            LOG_ERROR("Failed to hook NvAPI_QueryInterface: {:X}", detourResult);
            o_NvAPI_QueryInterface = nullptr;
        }
        else
        {
            DlssNr::Nvfp4::SetDriverQuery(reinterpret_cast<void*>(o_NvAPI_QueryInterface));
        }
    }
}

void NvApiHooks::Unhook()
{
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    if (o_NvAPI_QueryInterface != nullptr)
        DetourDetach(&(PVOID&) o_NvAPI_QueryInterface, hkNvAPI_QueryInterface);

    auto detourResult = DetourTransactionCommit();
    if (detourResult != NO_ERROR)
    {
        LOG_ERROR("Failed to unhook NvAPI_QueryInterface: {:X}", detourResult);
    }
    else
    {
        o_NvAPI_QueryInterface = nullptr;
    }
}
