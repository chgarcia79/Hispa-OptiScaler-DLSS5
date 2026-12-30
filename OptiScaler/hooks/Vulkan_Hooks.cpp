#include "pch.h"

#include "Vulkan_Hooks.h"

#include <Util.h>
#include <Config.h>
#include <SysUtils.h>

#include <menu/menu_overlay_vk.h>
#include <proxies/KernelBase_Proxy.h>
#include <proxies/Streamline_Proxy.h>
#include <upscaler_time/UpscalerTime_Vk.h>

#include <misc/FrameLimit.h>
#include <misc/FrameLimitPolicy.h>
#include "Reflex_Hooks.h"
#include "Xell_Hooks.h"

#include <spoofing/Vulkan_Spoofing.h>

#include <vulkan/vulkan.hpp>

#include <dlssnr/DlssNr_VkExtensions.h>
#include <dlssnr/NrFp8_Vk.h>

#include <detours/detours.h>
#include <misc/IdentifyGpu.h>

#include <format>
#include <intrin.h>

#pragma intrinsic(_ReturnAddress)

#include "Hook_Utils.h"

// for menu rendering
static VkDevice _device = VK_NULL_HANDLE;
static VkInstance _instance = VK_NULL_HANDLE;
static VkPhysicalDevice _PD = VK_NULL_HANDLE;
static HWND _hwnd = nullptr;

static std::mutex _vkPresentMutex;

PFN_vkCreateDevice o_vkCreateDevice = nullptr;
PFN_vkCreateInstance o_vkCreateInstance = nullptr;
PFN_vkCreateWin32SurfaceKHR o_vkCreateWin32SurfaceKHR = nullptr;
PFN_vkQueuePresentKHR o_QueuePresentKHR = nullptr;
PFN_vkCreateSwapchainKHR o_CreateSwapchainKHR = nullptr;
static PFN_vkGetInstanceProcAddr o_vkGetInstanceProcAddr = nullptr;
static PFN_vkGetDeviceProcAddr o_vkGetDeviceProcAddr = nullptr;

// Presents and swap chain creation are caught at multiple layers: the pointer handed out by
// vkGetDeviceProcAddr, the loader's export, and a detour on the driver entry. Re-entrancy guards
// ensure that when multiple layers fire on the same call stack (e.g., driver 617.42), PresentFrame
// and CreateSwapchainFor execute once while driver 621.01+ and OBS graphics-hook64.dll stay covered.
static PFN_vkQueuePresentKHR _presentTarget = nullptr; // Driver function as returned, before the detour
static PFN_vkQueuePresentKHR o_QueuePresentLoader = nullptr;
static PFN_vkCreateSwapchainKHR _createSwapchainTarget = nullptr;
static PFN_vkCreateSwapchainKHR o_CreateSwapchainLoader = nullptr;
static thread_local bool _insideCreateSwapchain = false;
static thread_local bool _insidePresent = false;
static std::atomic<uint64_t> _presentCount = 0;

struct ScopedThreadFlag
{
    bool& flag;
    explicit ScopedThreadFlag(bool& f) : flag(f) { flag = true; }
    ~ScopedThreadFlag() { flag = false; }
};

// Those aren't hooked, just grabbed for use
static PFN_vkGetPhysicalDeviceFeatures2 o_vkGetPhysicalDeviceFeatures2 = nullptr;
PFN_vkCreateSemaphore VulkanHooks::o_vkCreateSemaphore = nullptr;
PFN_vkSignalSemaphore VulkanHooks::o_vkSignalSemaphore = nullptr;
PFN_vkAntiLagUpdateAMD VulkanHooks::o_vkAntiLagUpdateAMD = nullptr;

// Forward declaration
static VkResult hkvkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo);
static VkResult hkvkQueuePresentDevice(VkQueue queue, const VkPresentInfoKHR* pPresentInfo);
static VkResult hkvkQueuePresentLoader(VkQueue queue, const VkPresentInfoKHR* pPresentInfo);
static VkResult hkvkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
                                       const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain);
static VkResult hkvkCreateSwapchainDevice(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
                                          const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain);
static VkResult hkvkCreateSwapchainLoader(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
                                          const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain);

static void HookDevice(VkDevice InDevice)
{
    if (o_CreateSwapchainKHR != nullptr || State::Instance().vulkanSkipHooks)
        return;

    LOG_FUNC();

    const auto presentTarget = (PFN_vkQueuePresentKHR) (vkGetDeviceProcAddr(InDevice, "vkQueuePresentKHR"));
    o_QueuePresentKHR = presentTarget;
    const auto createSwapchainTarget =
        (PFN_vkCreateSwapchainKHR) (vkGetDeviceProcAddr(InDevice, "vkCreateSwapchainKHR"));
    o_CreateSwapchainKHR = createSwapchainTarget;

    if (o_CreateSwapchainKHR)
    {
        LOG_DEBUG("Hooking VkDevice");

        // Hook
        DetourTransactionBegin();
        DetourUpdateThread(GetCurrentThread());

        if (o_QueuePresentKHR != nullptr)
            DetourAttach(&(PVOID&) o_QueuePresentKHR, hkvkQueuePresentKHR);

        if (o_CreateSwapchainKHR != nullptr)
            DetourAttach(&(PVOID&) o_CreateSwapchainKHR, hkvkCreateSwapchainKHR);

        auto detourResult = DetourTransactionCommit();
        if (detourResult != NO_ERROR)
        {
            LOG_ERROR("Failed to hook VkDevice, error code: {:X}", detourResult);
            o_QueuePresentKHR = nullptr;
            o_CreateSwapchainKHR = nullptr;
        }

        // Set last, so the lookups above are not redirected to our own function
        _presentTarget = presentTarget;
        _createSwapchainTarget = createSwapchainTarget;
        if (Config::Instance()->VulkanDualLayerPresentHook.value_or_default() &&
            (_presentTarget != nullptr || _createSwapchainTarget != nullptr))
        {
            State::Instance().vulkanDualLayerHookActive.store(true, std::memory_order_relaxed);
        }

        LOG_INFO("vkQueuePresentKHR at {:X} in {}", (size_t) presentTarget, Util::WhoIsTheCaller(presentTarget));
    }
}

VALIDATE_HOOK(hkvkCreateWin32SurfaceKHR, PFN_vkCreateWin32SurfaceKHR)
static VkResult hkvkCreateWin32SurfaceKHR(VkInstance instance, const VkWin32SurfaceCreateInfoKHR* pCreateInfo,
                                          const VkAllocationCallbacks* pAllocator, VkSurfaceKHR* pSurface)
{
    LOG_FUNC();

    auto result = o_vkCreateWin32SurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);

    auto procHwnd = Util::GetProcessWindow();
    LOG_DEBUG("procHwnd: {0:X}, swapchain hwnd: {1:X}", (UINT64) procHwnd, (UINT64) pCreateInfo->hwnd);

    if (result == VK_SUCCESS && !State::Instance().vulkanSkipHooks)
    {
        MenuOverlayVk::DestroyVulkanObjects(false);

        _instance = instance;
        State::Instance().VulkanInstance = instance;
        LOG_DEBUG("_instance captured: {0:X}", (UINT64) _instance);
        _hwnd = pCreateInfo->hwnd;
        LOG_DEBUG("_hwnd captured: {0:X}", (UINT64) _hwnd);
    }

    LOG_FUNC_RESULT(result);

    return result;
}

VALIDATE_HOOK(hkvkCreateInstance, PFN_vkCreateInstance)
static VkResult hkvkCreateInstance(const VkInstanceCreateInfo* pCreateInfo, const VkAllocationCallbacks* pAllocator,
                                   VkInstance* pInstance)
{
    LOG_FUNC();

    VkInstanceCreateInfo localCreateInfo {};
    memcpy(&localCreateInfo, pCreateInfo, sizeof(VkInstanceCreateInfo));

    VulkanSpoofing::hkvkCreateInstance(&localCreateInfo, pAllocator, pInstance);

    VkResult result;
    {
        ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
        result = o_vkCreateInstance(&localCreateInfo, pAllocator, pInstance);
    }

    if (result == VK_SUCCESS)
    {
        if (!State::Instance().creatingD3DDevice && !StreamlineProxy::IsInitializing())
        {
            State::Instance().VulkanInstance = *pInstance;
            LOG_DEBUG("State::Instance().VulkanInstance captured: {0:X}", (UINT64) State::Instance().VulkanInstance);
        }

#ifdef VULKAN_DEBUG_LAYER
        auto address = vkGetInstanceProcAddr(State::Instance().VulkanInstance, "vkCreateDebugUtilsMessengerEXT");
        auto vkCreateDebugUtilsMessengerEXT = (PFN_vkCreateDebugUtilsMessengerEXT) address;
        VkDebugUtilsMessengerEXT debugMessenger;
        vkCreateDebugUtilsMessengerEXT(State::Instance().VulkanInstance, &VulkanSpoofing::debugCreateInfo, nullptr,
                                       &debugMessenger);
#endif
    }

    // Disabled to prevent unnecessary object release
    // if (result == VK_SUCCESS && !State::Instance().vulkanSkipHooks)
    //{
    //     MenuOverlayVk::DestroyVulkanObjects(false);
    // }

    LOG_FUNC_RESULT(result);

    return result;
}

VALIDATE_HOOK(hkvkCreateDevice, PFN_vkCreateDevice)
static VkResult hkvkCreateDevice(VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo* pCreateInfo,
                                 const VkAllocationCallbacks* pAllocator, VkDevice* pDevice)
{
    LOG_FUNC();

    // If another thread is starting OptiScaler's own Streamline session right now, wait out that load (bounded to 5 s)
    // before entering driver device creation so concurrent slInit / NGX module loads do not race vkCreateDevice.
    if (State::Instance().activeFgOutput == FGOutput::DLSSG && !State::Instance().vulkanSkipHooks &&
        !State::Instance().creatingD3DDevice && !StreamlineProxy::IsInitializing() &&
        State::Instance().d3d12Devices.empty())
    {
        StreamlineProxy::WaitForOtherLoad();
    }

    VkDeviceCreateInfo localCreteInfo {};
    memcpy(&localCreteInfo, pCreateInfo, sizeof(VkDeviceCreateInfo));

    // Check support for AntiLag before spoof
    VkPhysicalDeviceFeatures2 features2 = {};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;

    VkPhysicalDeviceAntiLagFeaturesAMD antiLagFeatures = {};
    antiLagFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ANTI_LAG_FEATURES_AMD;

    features2.pNext = &antiLagFeatures;

    if (o_vkGetPhysicalDeviceFeatures2)
    {
        o_vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
        State::Instance().vkAntiLagSupported = antiLagFeatures.antiLag != 0;
    }

    VulkanSpoofing::hkvkCreateDevice(physicalDevice, &localCreteInfo, pAllocator, pDevice);

    // Neural Rendering on Vulkan without a D3D12 bridge, or the reason it cannot be.
    //
    // The model needs two NVIDIA vendor extensions to load its kernels, a game never asks for them,
    // and a device's extension list cannot be changed after creation. This is the only moment it can
    // be arranged. Reported either way: if the answer is no, the log says so here rather than leaving
    // a create failure three layers down to be explained.
    //
    // Only appended when the feature is switched on, and only what the physical device already
    // offers -- asking for an extension a driver does not have makes vkCreateDevice fail and the game
    // not start.
    DlssNr::VkExt::Merged nrExtensions;
    VkDeviceCreateInfo fallbackCreateInfo = localCreteInfo;

    VkPhysicalDeviceBufferDeviceAddressFeatures nrBdaFeatures {};
    nrBdaFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
    nrBdaFeatures.bufferDeviceAddress = VK_TRUE;

    VkPhysicalDeviceBufferDeviceAddressFeaturesEXT nrExtBdaFeatures {};
    nrExtBdaFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT;
    nrExtBdaFeatures.bufferDeviceAddress = VK_TRUE;

    VkPhysicalDeviceFeatures nrLocalEnabledFeatures {};
    bool nrAdjusted = false;
    bool nrExtBdaActive = false;

    const bool gameExtAddress =
        DlssNr::VkExt::ListHas(localCreteInfo.ppEnabledExtensionNames, localCreteInfo.enabledExtensionCount,
                               VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    const auto pnextInfo = DlssNr::VkExt::InspectPNextChain(localCreteInfo.pNext);

    if (Config::Instance()->DlssNrEnabled.value_or_default())
    {
        const auto supported = DlssNr::VkExt::SupportedDeviceExtensions(
            o_vkGetInstanceProcAddr, State::Instance().VulkanInstance, physicalDevice);

        nrExtensions.names.assign(localCreteInfo.ppEnabledExtensionNames,
                                  localCreteInfo.ppEnabledExtensionNames + localCreteInfo.enabledExtensionCount);

        std::string present, added, missing;

        for (const char* want : DlssNr::VkExt::kDevice)
        {
            // VK_EXT_buffer_device_address and VK_KHR_buffer_device_address are mutually exclusive in Vulkan.
            if (gameExtAddress && std::string(want) == VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME)
            {
                present += std::string(present.empty() ? "" : ", ") + VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME;
                continue;
            }

            const bool already =
                DlssNr::VkExt::ListHas(nrExtensions.names.data(), (uint32_t) nrExtensions.names.size(), want);

            if (already)
                present += std::string(present.empty() ? "" : ", ") + want;
            else if (!DlssNr::VkExt::Contains(supported, want))
                missing += std::string(missing.empty() ? "" : ", ") + want;
            else
            {
                nrExtensions.names.push_back(want);
                added += std::string(added.empty() ? "" : ", ") + want;
            }
        }

        if (!added.empty())
        {
            localCreteInfo.ppEnabledExtensionNames = nrExtensions.names.data();
            localCreteInfo.enabledExtensionCount = (uint32_t) nrExtensions.names.size();
            nrAdjusted = true;
        }

        auto getFeatures2 = o_vkGetPhysicalDeviceFeatures2;
        if (getFeatures2 == nullptr && o_vkGetInstanceProcAddr != nullptr &&
            State::Instance().VulkanInstance != VK_NULL_HANDLE)
        {
            getFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2) o_vkGetInstanceProcAddr(
                State::Instance().VulkanInstance, "vkGetPhysicalDeviceFeatures2");
        }

        bool addressSupported = false;
        bool storageExtendedSupported = false;
        if (getFeatures2 != nullptr)
        {
            VkPhysicalDeviceBufferDeviceAddressFeatures queryKhr {};
            queryKhr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
            VkPhysicalDeviceBufferDeviceAddressFeaturesEXT queryExt {};
            queryExt.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT;

            VkPhysicalDeviceFeatures2 queryFeatures {};
            queryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            queryFeatures.pNext = gameExtAddress ? static_cast<void*>(&queryExt) : static_cast<void*>(&queryKhr);
            getFeatures2(physicalDevice, &queryFeatures);

            addressSupported =
                (gameExtAddress ? queryExt.bufferDeviceAddress : queryKhr.bufferDeviceAddress) == VK_TRUE;
            storageExtendedSupported = (queryFeatures.features.shaderStorageImageExtendedFormats == VK_TRUE);
        }

        const bool khrAddressListed =
            !gameExtAddress &&
            DlssNr::VkExt::ListHas(localCreteInfo.ppEnabledExtensionNames, localCreteInfo.enabledExtensionCount,
                                   VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);

        bool chainedKhrBda = false;
        bool chainedExtBda = false;
        if (!pnextInfo.vulkan12Features && !pnextInfo.bufferDeviceAddressFeatures && addressSupported &&
            !gameExtAddress && khrAddressListed)
        {
            nrBdaFeatures.pNext = const_cast<void*>(localCreteInfo.pNext);
            localCreteInfo.pNext = &nrBdaFeatures;
            chainedKhrBda = true;
            nrAdjusted = true;
            added += std::string(added.empty() ? "" : ", ") + "bufferDeviceAddress";
        }
        else if (!pnextInfo.bufferDeviceAddressFeatures && addressSupported && gameExtAddress)
        {
            nrExtBdaFeatures.pNext = const_cast<void*>(localCreteInfo.pNext);
            localCreteInfo.pNext = &nrExtBdaFeatures;
            chainedExtBda = true;
            nrAdjusted = true;
            added += std::string(added.empty() ? "" : ", ") + "bufferDeviceAddress (EXT)";
        }

        if (!pnextInfo.features2 && storageExtendedSupported)
        {
            if (localCreteInfo.pEnabledFeatures != nullptr)
                nrLocalEnabledFeatures = *localCreteInfo.pEnabledFeatures;

            if (nrLocalEnabledFeatures.shaderStorageImageExtendedFormats != VK_TRUE)
            {
                nrLocalEnabledFeatures.shaderStorageImageExtendedFormats = VK_TRUE;
                localCreteInfo.pEnabledFeatures = &nrLocalEnabledFeatures;
                nrAdjusted = true;
                added += std::string(added.empty() ? "" : ", ") + "shaderStorageImageExtendedFormats";
            }
        }

        const bool bdaActive = pnextInfo.bufferDeviceAddressEnabled || chainedKhrBda || chainedExtBda;
        nrExtBdaActive = gameExtAddress && bdaActive;

        LOG_INFO("DLSS-NR Vulkan: device offers {} extensions. game already enabled: [{}]. added here: "
                 "[{}]. NOT AVAILABLE: [{}] (ext_bda={})",
                 supported.size(), present.empty() ? "none" : present, added.empty() ? "none" : added,
                 missing.empty() ? "none" : missing, nrExtBdaActive);

        if (!missing.empty())
            LOG_WARN("DLSS-NR Vulkan: the native path is not possible on this device -- the model's kernels "
                     "cannot be loaded without the extensions listed as NOT AVAILABLE");
    }
    else
    {
        nrExtBdaActive = gameExtAddress && pnextInfo.bufferDeviceAddressEnabled;
    }

    auto result = o_vkCreateDevice(physicalDevice, &localCreteInfo, pAllocator, pDevice);
    if (result != VK_SUCCESS && nrAdjusted)
    {
        LOG_WARN("DLSS-NR Vulkan: vkCreateDevice failed with {} after NGX adjustments; retrying unadjusted createInfo",
                 (int) result);
        nrExtBdaActive = gameExtAddress && pnextInfo.bufferDeviceAddressEnabled;
        result = o_vkCreateDevice(physicalDevice, &fallbackCreateInfo, pAllocator, pDevice);
    }

    if (result == VK_SUCCESS && pDevice != nullptr)
    {
        DlssNr::VkExt::RecordDeviceExtAddress(*pDevice, nrExtBdaActive);
        DlssNr::VkExt::RecordHostDevice(*pDevice, nrExtBdaActive);
        if (nrExtBdaActive && Config::Instance()->DlssNrEnabled.value_or_default())
            DlssNr::Fp8Vk::HookDevice(physicalDevice, *pDevice, vkGetDeviceProcAddr);
    }

    if (Config::Instance()->DlssNrEnabled.value_or_default())
        LOG_INFO("DLSS-NR Vulkan: vkCreateDevice returned {} with {} extensions requested", (int) result,
                 localCreteInfo.enabledExtensionCount);

    if (result == VK_SUCCESS && Config::Instance()->OverlayMenu.value_or_default())
    {
        if (!State::Instance().vulkanSkipHooks && !StreamlineProxy::IsInitializing())
        {
            // Disabled to prevent unnecessary object release
            // MenuOverlayVk::DestroyVulkanObjects(false);

            HookDevice(*pDevice);

            if (!State::Instance().creatingD3DDevice)
            {
                _PD = physicalDevice;
                LOG_DEBUG("_PD captured: {0:X}", (UINT64) _PD);
                _device = *pDevice;
                LOG_DEBUG("_device captured: {0:X}", (UINT64) _device);
            }
        }

        ScopedSkipSpoofingGlobal skipSpoofingGlobal {};

        VkPhysicalDeviceIDProperties idProps {};
        idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;

        VkPhysicalDeviceProperties2 props2 {};
        props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props2.pNext = &idProps;

        vkGetPhysicalDeviceProperties2(physicalDevice, &props2);

        if (idProps.deviceLUIDValid == VK_TRUE)
        {
            auto primaryGpu = IdentifyGpu::getPrimaryGpu();
            auto luid = (PLUID) idProps.deviceLUID;
            if (!IsEqualLUID(*luid, primaryGpu.luid))
                LOG_WARN("VkDevice created with non-primary GPU");
        }
    }

    if (State::Instance().vkAntiLagSupported)
    {
        if (result == VK_SUCCESS && o_vkGetDeviceProcAddr)
        {
            VulkanHooks::o_vkAntiLagUpdateAMD =
                (PFN_vkAntiLagUpdateAMD) o_vkGetDeviceProcAddr(*pDevice, "vkAntiLagUpdateAMD");
        }
        else
        {
            State::Instance().vkAntiLagSupported = false;
            LOG_WARN("Vulkan AntiLag can't be enabled");
        }
    }

#ifdef USE_QUEUE_SUBMIT_2_KHR
    if (result == VK_SUCCESS)
        hkvkGetDeviceProcAddr(*pDevice, "vkQueueSubmit2KHR");
#endif

    LOG_FUNC_RESULT(result);

    return result;
}

// Does the per-frame work once, then continues into `next`. Whichever level sees the present first
// runs this; the levels below it on the same thread only pass through.
static VkResult PresentFrame(VkQueue queue, const VkPresentInfoKHR* pPresentInfo, PFN_vkQueuePresentKHR next)
{
    LOG_FUNC();
    _presentCount.fetch_add(1, std::memory_order_relaxed);

    // get upscaler time
    UpscalerTimeVk::ReadUpscalingTime(_device);

    // ??? TODO: if we are hooking dxvk's vulkan calls then this present call could be either coming from dxvk or from a
    // native vk game
    if (!IdentifyGpu::getPrimaryGpu().usesDxvk)
        State::Instance().swapchainApi = Vulkan;

    // vkd3d-proton reaches this Vulkan present and LocalPresent for the same D3D12 frame. LocalPresent
    // already ticks the feature, so skip this second tick to avoid double-ticking.
    if (State::Instance().swapchainApi != DX12)
    {
        if (auto currentFeature = State::Instance().currentFeature; currentFeature != nullptr)
            currentFeature->TickFrozenCheck();
    }

    VkPresentInfoKHR localPresentInfo {};
    memcpy(&localPresentInfo, pPresentInfo, sizeof(VkPresentInfoKHR));

    // render menu if needed
    if (!MenuOverlayVk::QueuePresent(queue, &localPresentInfo))
    {
        LOG_ERROR("QueuePresent: false!");
        return VK_ERROR_OUT_OF_DATE_KHR;
    }

    ReflexHooks::update(false, true);

    // original call
    VkResult result;
    {
        ScopedVulkanCreatingSC scopedVulkanCreatingSC {};
        ScopedThreadFlag insideGuard(_insidePresent);
        result = next(queue, &localPresentInfo);
    }

    // State::frameCount was only advanced by the wrapped DXGI swap chain, so in a native Vulkan game
    // it stayed 0 forever and anything keyed on it never saw a frame go by.
    if (State::Instance().swapchainApi == Vulkan)
        State::Instance().frameCount++;

    // Unsure about Vulkan Reflex fps limit and if that could be causing an issue here
    if (!FrameLimitPolicy::ShouldSkipSoftwareInSwapchain(false, XellHooks::canLimit(),
                                                          ReflexHooks::dlssgFrameCountToGenerate()))
        FrameLimit::sleep(false);

    LOG_FUNC_RESULT(result);
    return result;
}

VALIDATE_HOOK(hkvkQueuePresentKHR, PFN_vkQueuePresentKHR)
static VkResult hkvkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo)
{
    if (_insidePresent)
        return o_QueuePresentKHR(queue, pPresentInfo);

    static std::once_flag logged;
    std::call_once(logged, [] { LOG_INFO("present reached through the driver detour"); });

    return PresentFrame(queue, pPresentInfo, o_QueuePresentKHR);
}

VALIDATE_HOOK(hkvkQueuePresentDevice, PFN_vkQueuePresentKHR)
static VkResult hkvkQueuePresentDevice(VkQueue queue, const VkPresentInfoKHR* pPresentInfo)
{
    if (_insidePresent)
        return _presentTarget(queue, pPresentInfo);

    static std::once_flag logged;
    std::call_once(logged, [] { LOG_INFO("present reached through the device pointer"); });

    return PresentFrame(queue, pPresentInfo, _presentTarget);
}

VALIDATE_HOOK(hkvkQueuePresentLoader, PFN_vkQueuePresentKHR)
static VkResult hkvkQueuePresentLoader(VkQueue queue, const VkPresentInfoKHR* pPresentInfo)
{
    if (_insidePresent)
        return o_QueuePresentLoader(queue, pPresentInfo);

    static std::once_flag logged;
    std::call_once(logged, [] { LOG_INFO("present reached through the Vulkan loader"); });

    return PresentFrame(queue, pPresentInfo, o_QueuePresentLoader);
}

void VulkanHooks::CheckPresentAlive()
{
    constexpr int EvaluatesWithoutPresent = 300;

    static std::atomic<uint64_t> lastPresent = 0;
    static std::atomic<int> missed = 0;

    const auto current = _presentCount.load(std::memory_order_relaxed);
    if (lastPresent.exchange(current, std::memory_order_relaxed) != current)
    {
        missed.store(0, std::memory_order_relaxed);
        return;
    }

    if (_presentTarget == nullptr || missed.fetch_add(1, std::memory_order_relaxed) != EvaluatesWithoutPresent)
        return;

    const auto* code = reinterpret_cast<const uint8_t*>(_presentTarget);
    std::string bytes;
    for (int i = 0; i < 16; ++i)
        bytes += std::format("{:02X} ", code[i]);

    const uint8_t* jump = nullptr;
    if (code[0] == 0xE9)
        jump = code + 5 + *reinterpret_cast<const int32_t*>(code + 1);
    else if (code[0] == 0xFF && code[1] == 0x25)
        jump = *reinterpret_cast<const uint8_t* const*>(code + 6 + *reinterpret_cast<const int32_t*>(code + 2));

    const auto now = o_vkGetDeviceProcAddr != nullptr && _device != VK_NULL_HANDLE
                         ? (size_t) o_vkGetDeviceProcAddr(_device, "vkQueuePresentKHR")
                         : 0;

    LOG_WARN("no present seen for {} upscaler calls ({} presents in total), the menu and DLSS-NR cannot run. "
             "Driver entry {:X}: {}, jumps to {}, vkGetDeviceProcAddr now returns {:X}",
             EvaluatesWithoutPresent, current, (size_t) _presentTarget, bytes,
             jump != nullptr ? Util::WhoIsTheCaller((void*) jump) : "nothing", now);
}

// Same scheme as PresentFrame
static VkResult CreateSwapchainFor(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
                                   const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain,
                                   PFN_vkCreateSwapchainKHR next, const char* level)
{
    LOG_FUNC();

    ScopedVulkanCreatingSC scopedVulkanCreatingSC {};
    VkResult result = VK_SUCCESS;
    {
        ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
        ScopedThreadFlag insideGuard(_insideCreateSwapchain);
        result = next(device, pCreateInfo, pAllocator, pSwapchain);
    }

    if (result == VK_SUCCESS && device != VK_NULL_HANDLE && pCreateInfo != nullptr && *pSwapchain != VK_NULL_HANDLE &&
        !State::Instance().vulkanSkipHooks)
    {
        State::Instance().screenWidth = static_cast<float>(pCreateInfo->imageExtent.width);
        State::Instance().screenHeight = static_cast<float>(pCreateInfo->imageExtent.height);

        // The same question the DXGI side asks: what does one unit of this buffer mean?
        //
        // EXTENDED_SRGB_LINEAR is scRGB, 1.0 = 80 nits. HDR10_ST2084 is PQ, 1.0 = 10000 nits. Both
        // are absolute, so in either the white point is arithmetic rather than a reading -- which
        // matters most for the games that supply no exposure texture, since nothing else answers for
        // them. Logged, not yet used.
        {
            static VkColorSpaceKHR lastSpace = (VkColorSpaceKHR) -1;

            if (pCreateInfo->imageColorSpace != lastSpace)
            {
                lastSpace = pCreateInfo->imageColorSpace;

                const char* name = "other";
                const char* meaning = "relative -- no scale to be had";

                switch (pCreateInfo->imageColorSpace)
                {
                case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT:
                    name = "scRGB (extended sRGB, linear)";
                    meaning = "absolute: 1.0 = 80 nits, so 203-nit paper white = 2.5375";
                    break;
                case VK_COLOR_SPACE_HDR10_ST2084_EXT:
                    name = "PQ / ST.2084 (HDR10)";
                    meaning = "absolute: 1.0 = 10000 nits, so 203-nit paper white = 0.0203";
                    break;
                case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR:
                    name = "sRGB (SDR)";
                    break;
                case VK_COLOR_SPACE_HDR10_HLG_EXT:
                    name = "HLG";
                    break;
                default:
                    break;
                }

                LOG_INFO("DLSS-NR: swapchain colour space {} -- {} ({}), format {}",
                         (int) pCreateInfo->imageColorSpace, name, meaning, (int) pCreateInfo->imageFormat);
            }
        }

        LOG_DEBUG("if (result == VK_SUCCESS && device != VK_NULL_HANDLE && pCreateInfo != nullptr && pSwapchain != "
                  "VK_NULL_HANDLE)");

        LOG_INFO("swapchain {:X} created through the {}, {}x{}", (UINT64) *pSwapchain, level,
                 pCreateInfo->imageExtent.width, pCreateInfo->imageExtent.height);

        _device = device;
        LOG_DEBUG("_device captured: {0:X}", (UINT64) _device);

        MenuOverlayVk::CreateSwapchain(device, _PD, _instance, _hwnd, pCreateInfo, pAllocator, pSwapchain);
    }

    LOG_FUNC_RESULT(result);
    return result;
}

VALIDATE_HOOK(hkvkCreateSwapchainKHR, PFN_vkCreateSwapchainKHR)
static VkResult hkvkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
                                       const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain)
{
    if (_insideCreateSwapchain)
        return o_CreateSwapchainKHR(device, pCreateInfo, pAllocator, pSwapchain);

    return CreateSwapchainFor(device, pCreateInfo, pAllocator, pSwapchain, o_CreateSwapchainKHR, "driver detour");
}

VALIDATE_HOOK(hkvkCreateSwapchainDevice, PFN_vkCreateSwapchainKHR)
static VkResult hkvkCreateSwapchainDevice(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
                                          const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain)
{
    if (_insideCreateSwapchain)
        return _createSwapchainTarget(device, pCreateInfo, pAllocator, pSwapchain);

    return CreateSwapchainFor(device, pCreateInfo, pAllocator, pSwapchain, _createSwapchainTarget, "device pointer");
}

VALIDATE_HOOK(hkvkCreateSwapchainLoader, PFN_vkCreateSwapchainKHR)
static VkResult hkvkCreateSwapchainLoader(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
                                          const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSwapchain)
{
    if (_insideCreateSwapchain)
        return o_CreateSwapchainLoader(device, pCreateInfo, pAllocator, pSwapchain);

    return CreateSwapchainFor(device, pCreateInfo, pAllocator, pSwapchain, o_CreateSwapchainLoader, "Vulkan loader");
}

VALIDATE_HOOK(hkvkGetInstanceProcAddr, PFN_vkGetInstanceProcAddr)
PFN_vkVoidFunction hkvkGetInstanceProcAddr(VkInstance instance, const char* pName)
{
    auto orgFunc = o_vkGetInstanceProcAddr(instance, pName);

    if (orgFunc == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;

    auto procName = std::string(pName);

    if (procName == std::string("vkCreateInstance"))
    {
        if (o_vkCreateInstance == nullptr)
            o_vkCreateInstance = (PFN_vkCreateInstance) orgFunc;

        LOG_DEBUG("vkCreateInstance");
        return (PFN_vkVoidFunction) hkvkCreateInstance;
    }
    else if (procName == std::string("vkCreateDevice"))
    {
        if (o_vkCreateDevice == nullptr)
            o_vkCreateDevice = (PFN_vkCreateDevice) orgFunc;

        LOG_DEBUG("vkCreateDevice");
        return (PFN_vkVoidFunction) hkvkCreateDevice;
    }

    auto result = VulkanSpoofing::hkvkGetInstanceProcAddr(orgFunc, pName);
    if (result != VK_NULL_HANDLE)
        return result;

    return orgFunc;
}

VALIDATE_HOOK(hkvkGetDeviceProcAddr, PFN_vkGetDeviceProcAddr)
PFN_vkVoidFunction hkvkGetDeviceProcAddr(VkDevice device, const char* pName)
{
    auto orgFunc = o_vkGetDeviceProcAddr(device, pName);

    if (orgFunc == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;

    auto procName = std::string(pName);

    if (procName == std::string("vkCreateInstance"))
    {
        if (o_vkCreateInstance == nullptr)
            o_vkCreateInstance = (PFN_vkCreateInstance) orgFunc;

        LOG_DEBUG("vkCreateInstance");
        return (PFN_vkVoidFunction) hkvkCreateInstance;
    }
    else if (procName == std::string("vkCreateDevice"))
    {
        if (o_vkCreateDevice == nullptr)
            o_vkCreateDevice = (PFN_vkCreateDevice) orgFunc;

        LOG_DEBUG("vkCreateDevice");
        return (PFN_vkVoidFunction) hkvkCreateDevice;
    }

    if (Config::Instance()->VulkanDualLayerPresentHook.value_or_default())
    {
        if (_presentTarget != nullptr && (PFN_vkQueuePresentKHR) orgFunc == _presentTarget)
        {
            LOG_DEBUG("vkQueuePresentKHR, caller: {}", Util::WhoIsTheCaller(_ReturnAddress()));
            return (PFN_vkVoidFunction) hkvkQueuePresentDevice;
        }

        if (_createSwapchainTarget != nullptr && (PFN_vkCreateSwapchainKHR) orgFunc == _createSwapchainTarget)
        {
            LOG_DEBUG("vkCreateSwapchainKHR, caller: {}", Util::WhoIsTheCaller(_ReturnAddress()));
            return (PFN_vkVoidFunction) hkvkCreateSwapchainDevice;
        }
    }

    auto result = VulkanSpoofing::hkvkGetDeviceProcAddr(orgFunc, pName);
    if (result != VK_NULL_HANDLE)
        return result;

    return orgFunc;
}

void VulkanHooks::Hook(HMODULE vulkan1)
{
    if (vulkanModule == nullptr)
        vulkanModule = vulkan1;

    VulkanSpoofing::HookForVulkanSpoofing(vulkan1);
    VulkanSpoofing::HookForVulkanExtensionSpoofing(vulkan1);
    VulkanSpoofing::HookForVulkanVRAMSpoofing(vulkan1);

    if (o_vkCreateDevice != nullptr)
        return;

    FARPROC address = nullptr;

    o_vkCreateDevice = (PFN_vkCreateDevice) KernelBaseProxy::GetProcAddress_()(vulkan1, "vkCreateDevice");
    o_vkCreateInstance = (PFN_vkCreateInstance) KernelBaseProxy::GetProcAddress_()(vulkan1, "vkCreateInstance");

    address = KernelBaseProxy::GetProcAddress_()(vulkan1, "vkGetInstanceProcAddr");
    o_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr) address;

    address = KernelBaseProxy::GetProcAddress_()(vulkan1, "vkGetDeviceProcAddr");
    o_vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr) address;

    address = KernelBaseProxy::GetProcAddress_()(vulkan1, "vkCreateWin32SurfaceKHR");
    o_vkCreateWin32SurfaceKHR = (PFN_vkCreateWin32SurfaceKHR) address;

    // address = KernelBaseProxy::GetProcAddress_()(vulkan1, "vkCmdPipelineBarrier");
    // o_vkCmdPipelineBarrier = (PFN_vkCmdPipelineBarrier) address;

    address = KernelBaseProxy::GetProcAddress_()(vulkan1, "vkGetPhysicalDeviceFeatures2");
    o_vkGetPhysicalDeviceFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2) address;

    address = KernelBaseProxy::GetProcAddress_()(vulkan1, "vkCreateSemaphore");
    o_vkCreateSemaphore = (PFN_vkCreateSemaphore) address;

    address = KernelBaseProxy::GetProcAddress_()(vulkan1, "vkSignalSemaphore");
    o_vkSignalSemaphore = (PFN_vkSignalSemaphore) address;

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    if (o_vkCreateDevice != nullptr)
        DetourAttach(&(PVOID&) o_vkCreateDevice, hkvkCreateDevice);

    if (o_vkGetInstanceProcAddr != nullptr)
        DetourAttach(&(PVOID&) o_vkGetInstanceProcAddr, hkvkGetInstanceProcAddr);

    if (o_vkGetDeviceProcAddr != nullptr)
        DetourAttach(&(PVOID&) o_vkGetDeviceProcAddr, hkvkGetDeviceProcAddr);

    if (o_vkCreateInstance != nullptr)
        DetourAttach(&(PVOID&) o_vkCreateInstance, hkvkCreateInstance);

    if (o_vkCreateWin32SurfaceKHR != nullptr)
        DetourAttach(&(PVOID&) o_vkCreateWin32SurfaceKHR, hkvkCreateWin32SurfaceKHR);

    // if (o_vkCmdPipelineBarrier != nullptr)
    //     DetourAttach(&(PVOID&) o_vkCmdPipelineBarrier, hkvkCmdPipelineBarrier);

    auto detourResult = DetourTransactionCommit();
    if (detourResult != NO_ERROR)
    {
        LOG_ERROR("Failed to hook Vulkan, error code: {:X}", detourResult);
        o_vkCreateDevice = nullptr;
        o_vkCreateInstance = nullptr;
        o_vkGetInstanceProcAddr = nullptr;
        o_vkGetDeviceProcAddr = nullptr;
        o_vkCreateWin32SurfaceKHR = nullptr;
        // o_vkCmdPipelineBarrier = nullptr;
    }

    if (Config::Instance()->VulkanDualLayerPresentHook.value_or_default())
    {
        // Separate transactions: the loader's stubs are tiny, and failing to detour one must not take the
        // other hooks down.
        o_CreateSwapchainLoader =
            (PFN_vkCreateSwapchainKHR) KernelBaseProxy::GetProcAddress_()(vulkan1, "vkCreateSwapchainKHR");

        if (o_CreateSwapchainLoader != nullptr)
        {
            DetourTransactionBegin();
            DetourUpdateThread(GetCurrentThread());
            DetourAttach(&(PVOID&) o_CreateSwapchainLoader, hkvkCreateSwapchainLoader);

            detourResult = DetourTransactionCommit();
            if (detourResult != NO_ERROR)
            {
                LOG_WARN("Failed to hook the loader's vkCreateSwapchainKHR, error code: {:X}", detourResult);
                o_CreateSwapchainLoader = nullptr;
            }
        }

        o_QueuePresentLoader =
            (PFN_vkQueuePresentKHR) KernelBaseProxy::GetProcAddress_()(vulkan1, "vkQueuePresentKHR");

        if (o_QueuePresentLoader != nullptr)
        {
            DetourTransactionBegin();
            DetourUpdateThread(GetCurrentThread());
            DetourAttach(&(PVOID&) o_QueuePresentLoader, hkvkQueuePresentLoader);

            detourResult = DetourTransactionCommit();
            if (detourResult != NO_ERROR)
            {
                LOG_WARN("Failed to hook the loader's vkQueuePresentKHR, error code: {:X}", detourResult);
                o_QueuePresentLoader = nullptr;
            }
        }

        if (o_QueuePresentLoader != nullptr || o_CreateSwapchainLoader != nullptr)
            State::Instance().vulkanDualLayerHookActive.store(true, std::memory_order_relaxed);
    }
}

void VulkanHooks::Unhook()
{
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    if (o_QueuePresentLoader != nullptr)
        DetourDetach(&(PVOID&) o_QueuePresentLoader, hkvkQueuePresentLoader);

    if (o_CreateSwapchainLoader != nullptr)
        DetourDetach(&(PVOID&) o_CreateSwapchainLoader, hkvkCreateSwapchainLoader);

    if (o_QueuePresentKHR != nullptr)
        DetourDetach(&(PVOID&) o_QueuePresentKHR, hkvkQueuePresentKHR);

    if (o_CreateSwapchainKHR != nullptr)
        DetourDetach(&(PVOID&) o_CreateSwapchainKHR, hkvkCreateSwapchainKHR);

    if (o_vkCreateDevice != nullptr)
        DetourDetach(&(PVOID&) o_vkCreateDevice, hkvkCreateDevice);

    if (o_vkCreateInstance != nullptr)
        DetourDetach(&(PVOID&) o_vkCreateInstance, hkvkCreateInstance);

    if (o_vkCreateWin32SurfaceKHR != nullptr)
        DetourDetach(&(PVOID&) o_vkCreateWin32SurfaceKHR, hkvkCreateWin32SurfaceKHR);

    // if (o_vkCmdPipelineBarrier != nullptr)
    //     DetourDetach(&(PVOID&) o_vkCmdPipelineBarrier, hkvkCmdPipelineBarrier);

    auto detourResult = DetourTransactionCommit();
    if (detourResult != NO_ERROR)
    {
        LOG_ERROR("Failed to unhook Vulkan, error code: {:X}", detourResult);
    }
    else
    {
        o_QueuePresentKHR = nullptr;
        o_QueuePresentLoader = nullptr;
        o_CreateSwapchainLoader = nullptr;
        o_CreateSwapchainKHR = nullptr;
        _presentTarget = nullptr;
        _createSwapchainTarget = nullptr;
        o_vkCreateDevice = nullptr;
        o_vkCreateInstance = nullptr;
        o_vkGetInstanceProcAddr = nullptr;
        o_vkGetDeviceProcAddr = nullptr;
        o_vkCreateWin32SurfaceKHR = nullptr;
        State::Instance().vulkanDualLayerHookActive.store(false, std::memory_order_relaxed);
        // o_vkCmdPipelineBarrier = nullptr;
    }
}
