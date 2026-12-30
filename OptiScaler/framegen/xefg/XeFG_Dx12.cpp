#include "pch.h"
#include "XeFG_Dx12.h"
#include "XeMfgLoader.h"
#include "XeFGPacing.h"
#include "XeFGPacingPolicy.h"
#include <Util.h>
#include <hooks/FpsLimitSync.h>
#include <hudfix/Hudfix_Dx12.h>
#include <menu/menu_overlay_dx.h>
#include <resource_tracking/ResTrack_dx12.h>

#include <nvapi/fakenvapi.h>
#include <low_latency/ll_util.h>

#include <magic_enum.hpp>

#include <DirectXMath.h>
#include <cmath>

using namespace DirectX;

void XeFG_Dx12::xefgLogCallback(const char* message, xefg_swapchain_logging_level_t level, void* userData)
{
    switch (level)
    {
    case XEFG_SWAPCHAIN_LOGGING_LEVEL_DEBUG:
        spdlog::debug("XeFG Log: {}", message);
        return;

    case XEFG_SWAPCHAIN_LOGGING_LEVEL_INFO:
        spdlog::info("XeFG Log: {}", message);
        return;

    case XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING:
        spdlog::warn("XeFG Log: {}", message);
        return;

    default:
        spdlog::error("XeFG Log: {}", message);
        return;
    }
}

bool XeFG_Dx12::CreateSwapchainContext(ID3D12Device* device)
{
    if (XeFGProxy::Module() == nullptr && !XeFGProxy::InitXeFG())
    {
        LOG_ERROR("XeFG proxy can't find libxess_fg.dll!");
        return false;
    }

    auto createResult = false;
    auto xellAcquired = false;

#ifndef DONT_USE_XMX
    ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif // !DONT_USE_XMX

    do
    {
        auto result = XeFGProxy::D3D12CreateContext()(device, &_swapChainContext);

        if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            LOG_ERROR("D3D12CreateContext error: {} ({})", magic_enum::enum_name(result), (UINT) result);
            return false;
        }

        LOG_INFO("XeFG context created");
        _uiPolicy.Reset();
        _uiComposition = false;
        _dynamicCount.Reset();
        result = XeFGProxy::SetLoggingCallback()(_swapChainContext, XEFG_SWAPCHAIN_LOGGING_LEVEL_DEBUG, xefgLogCallback,
                                                 nullptr);

        if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            LOG_ERROR("SetLoggingCallback error: {} ({})", magic_enum::enum_name(result), (UINT) result);
        }

#ifndef LOW_LATENCY_INPUTS
        // Force fakenvapi to create XeLL for us
        if (fakenvapi::forceMode(device, LowLatencyMode::XeLL))
        {
            xell_sleep_params_t sleepParams = {};
            sleepParams.bLowLatencyMode = true;
            sleepParams.bLowLatencyBoost = false;
            sleepParams.minimumIntervalUs = 0;

            auto xellResult =
                XeLLProxy::SetSleepMode()((xell_context_handle_t) fakenvapi::getCurrentContext(), &sleepParams);
            if (xellResult != XELL_RESULT_SUCCESS)
            {
                LOG_ERROR("SetSleepMode error: {} ({})", magic_enum::enum_name(xellResult), (UINT) xellResult);
                return false;
            }

            result = XeFGProxy::SetLatencyReduction()(_swapChainContext, fakenvapi::getCurrentContext());

            if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
            {
                LOG_ERROR("SetLatencyReduction error: {} ({})", magic_enum::enum_name(result), (UINT) result);
                return false;
            }
        }
#else
        InputXeLL::xell_input_handle_t localXellContext;
        if (InputXeLL::D3D12CreateContext(device, &localXellContext) == XELL_RESULT_SUCCESS)
        {
            localXellContext->inputContext.localContext = true; // We created this context

            xell_sleep_params_t sleepParams = {};
            sleepParams.bLowLatencyMode = true;
            sleepParams.bLowLatencyBoost = false;
            sleepParams.minimumIntervalUs = 0;

            auto xellResult = InputXeLL::SetSleepMode(localXellContext, &sleepParams);
            if (xellResult != XELL_RESULT_SUCCESS)
            {
                LOG_ERROR("SetSleepMode error: {} ({})", magic_enum::enum_name(xellResult), (UINT) xellResult);
                return false;
            }

            result = XeFGProxy::SetLatencyReduction()(_swapChainContext, (xell_context_handle_t) localXellContext);

            if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
            {
                LOG_ERROR("SetLatencyReduction error: {} ({})", magic_enum::enum_name(result), (UINT) result);
                return false;
            }
        }
#endif
        else
        {
            LOG_ERROR("Couldn't create XeLL");
            return false;
        }

        createResult = true;

    } while (false);

    return createResult;
}

const char* XeFG_Dx12::Name()
{
    static std::string nameBuffer;

    if (_framesToInterpolate <= 1)
    {
        nameBuffer = "XeFG";
    }
    else
    {
        auto count = _framesToInterpolate + 1;
        nameBuffer = "XeFG " + std::to_string(count) + "x";
    }

    return nameBuffer.c_str();
}

feature_version XeFG_Dx12::Version()
{
    if (XeFGProxy::InitXeFG())
    {
        auto ver = XeFGProxy::Version();
        return feature_version(ver.major, ver.minor, ver.patch);
    }

    return { 0, 0, 0 };
}

HWND XeFG_Dx12::Hwnd() { return _hwnd; }

bool XeFG_Dx12::DestroySwapchainContext()
{
    LOG_DEBUG("");

    XeMfgLoader::ResetPacingContext();
    _uiPolicy.Reset();
    _uiComposition = false;
    _dynamicCount.Reset();

    if (_swapChainContext != nullptr && !State::Instance().isShuttingDown)
    {
        auto context = _swapChainContext;
        _swapChainContext = nullptr;

        auto result = XeFGProxy::Destroy()(context);

        LOG_INFO("Destroy result: {} ({})", magic_enum::enum_name(result), (UINT) result);

        // Set it back because context is not destroyed
        if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            _swapChainContext = context;
        }
        else
        {
            State::Instance().currentFGSwapchain = nullptr;
        }
    }

    return true;
}

xefg_swapchain_d3d12_resource_data_t XeFG_Dx12::GetResourceData(FG_ResourceType type, int index)
{
    if (index < 0)
    {
        index = GetIndex();
        LOG_WARN("GetResourceData called with -1 index, using current index: {}", index);
    }

    xefg_swapchain_d3d12_resource_data_t resourceParam = {};

    if (!_frameResources[index].contains(type))
    {
        LOG_WARN("Resource type not found: {} for index: {}", magic_enum::enum_name(type), index);
        return resourceParam;
    }

    auto fResource = &_frameResources[index].at(type);

    resourceParam.validity = (fResource->validity == FG_ResourceValidity::ValidNow)
                                 ? XEFG_SWAPCHAIN_RV_ONLY_NOW
                                 : XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;

    resourceParam.resourceBase = { fResource->left, fResource->top };
    resourceParam.resourceSize = { static_cast<uint32_t>(fResource->width), fResource->height };
    resourceParam.pResource = fResource->GetResource();
    resourceParam.incomingState = fResource->state;

    const uint32_t targetWidth = _width > 0 ? _width : _constants.displayWidth;
    const uint32_t targetHeight = _height > 0 ? _height : _constants.displayHeight;
    if ((type == FG_ResourceType::HudlessColor || type == FG_ResourceType::UIColor) &&
        targetWidth > 0 && targetHeight > 0 &&
        (resourceParam.resourceSize.x != targetWidth || resourceParam.resourceSize.y != targetHeight))
    {
        static bool warnedSizeMismatch = false;
        if (!warnedSizeMismatch)
        {
            warnedSizeMismatch = true;
            LOG_WARN("XeFG: skipping optional plane {} due to subrect mismatch ({}x{} vs {}x{})",
                     (int) type, resourceParam.resourceSize.x, resourceParam.resourceSize.y, targetWidth, targetHeight);
        }
        return xefg_swapchain_d3d12_resource_data_t {};
    }

    switch (type)
    {
    case FG_ResourceType::Depth:
        resourceParam.type = XEFG_SWAPCHAIN_RES_DEPTH;
        break;

    case FG_ResourceType::HudlessColor:
        resourceParam.type = XEFG_SWAPCHAIN_RES_HUDLESS_COLOR;
        break;

    case FG_ResourceType::UIColor:
        resourceParam.type = XEFG_SWAPCHAIN_RES_UI;
        break;

    case FG_ResourceType::Velocity:
        resourceParam.type = XEFG_SWAPCHAIN_RES_MOTION_VECTOR;
        break;
    default:
        LOG_WARN("Unsupported resource type: {}", magic_enum::enum_name(type));
        return xefg_swapchain_d3d12_resource_data_t {};
    }

    return resourceParam;
}

bool XeFG_Dx12::CreateSwapchain(IDXGIFactory* factory, ID3D12CommandQueue* cmdQueue, DXGI_SWAP_CHAIN_DESC* desc,
                                IDXGISwapChain** swapChain, bool readyToRelease)
{
    if (!IsGameDrivenMfg() && XeMfgLoader::EnabledForSession())
        State::Instance().gameDlssgReplacedByOwnFg.store(true, std::memory_order_release);

    if (State::Instance().currentFGSwapchain != nullptr && _hwnd == desc->OutputWindow)
    {
        if (Config::Instance()->FGPreserveSwapChain.value_or_default())
        {
            LOG_WARN("FG swapchain already created for the same output window!");
            auto result = State::Instance().currentFGSwapchain->ResizeBuffers(
                              desc->BufferCount, desc->BufferDesc.Width, desc->BufferDesc.Height,
                              desc->BufferDesc.Format, desc->Flags) == S_OK;

            *swapChain = State::Instance().currentFGSwapchain;
            if (result)
            {
                _width = desc->BufferDesc.Width;
                _height = desc->BufferDesc.Height;
                _lastResetFrame = 0;
            }
            State::Instance().xefgHdrFormatUnsupported =
                (desc->BufferDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                 desc->BufferDesc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS);
            return result;
            return result;
        }
        // Game is creating new swapchain without releasing old one,
        // we need to release it to avoid errors
        else if (readyToRelease)
        {
            LOG_INFO("Releasing old swapchain");
            ReleaseSwapchain(_hwnd);

            // Not sure why but XeFG sometimes doesn't release the swapchain properly
            // so we force release it here to be able to recreate swapchain for same hwnd
            if (State::Instance().currentRealSwapchain != nullptr)
            {
                UINT release = 0;
                do
                {
                    release = State::Instance().currentRealSwapchain->Release();
                    LOG_DEBUG("Releasing swapchain, ref count: {}", release);
                } while (release > 0);
            }
        }
        else
        {
            LOG_WARN("FG swapchain already exists for the same output window and is not ready to release!");
            return false;
        }
    }

    if (_swapChainContext == nullptr)
    {
        LOG_DEBUG("Creating swapchain context for the first time");

        if (State::Instance().currentD3D12Device == nullptr)
            return false;

        CreateSwapchainContext(State::Instance().currentD3D12Device);

        if (_swapChainContext == nullptr)
            return false;

        _width = desc->BufferDesc.Width;
        _height = desc->BufferDesc.Height;

        xefg_swapchain_properties_t props {};
        auto result = XeFGProxy::GetProperties()(_swapChainContext, &props);
        if (result == XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            _maxInterpolationCount = static_cast<int>(XeMfgLoader::EffectiveMax(props.maxSupportedInterpolations));
            if (XeMfgLoader::AnyEnabledForSession())
                _maxInterpolationCount = std::max(_maxInterpolationCount, 5);
            LOG_INFO("Max supported interpolations: {}", _maxInterpolationCount);
        }
        else
        {
            LOG_ERROR("Can't get swapchain properties: {} ({})", magic_enum::enum_name(result), (UINT) result);
        }
    }

    IDXGIFactory* realFactory = nullptr;
    ID3D12CommandQueue* realQueue = nullptr;

    if (!CheckForRealObject(__FUNCTION__, factory, (IUnknown**) &realFactory))
        realFactory = factory;

    if (!CheckForRealObject(__FUNCTION__, cmdQueue, (IUnknown**) &realQueue))
        realQueue = cmdQueue;

    IDXGIFactory2* factory12 = nullptr;
    if (realFactory->QueryInterface(IID_PPV_ARGS(&factory12)) != S_OK)
        return false;

    factory12->Release();

    HWND hwnd = desc->OutputWindow;
    DXGI_SWAP_CHAIN_DESC1 scDesc {};

    scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE; // No info
    scDesc.BufferCount = desc->BufferCount;
    scDesc.BufferUsage = desc->BufferUsage;
    scDesc.Flags = desc->Flags;
    scDesc.Format = desc->BufferDesc.Format;
    scDesc.Height = desc->BufferDesc.Height;
    scDesc.SampleDesc = desc->SampleDesc;

    switch (desc->BufferDesc.Scaling)
    {
    case DXGI_MODE_SCALING_CENTERED:
        scDesc.Scaling = DXGI_SCALING_ASPECT_RATIO_STRETCH;
        break;

    case DXGI_MODE_SCALING_STRETCHED:
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        break;

    case DXGI_MODE_SCALING_UNSPECIFIED:
        scDesc.Scaling = DXGI_SCALING_NONE;
        break;
    }

    scDesc.Stereo = false; // No info
    scDesc.SwapEffect = desc->SwapEffect;
    scDesc.Width = desc->BufferDesc.Width;

    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fsDesc {};
    fsDesc.RefreshRate = desc->BufferDesc.RefreshRate;
    fsDesc.Scaling = desc->BufferDesc.Scaling;
    fsDesc.ScanlineOrdering = desc->BufferDesc.ScanlineOrdering;
    fsDesc.Windowed = desc->Windowed;

    xefg_swapchain_d3d12_init_params_t params {};

    int effectiveMax = static_cast<int>(XeMfgLoader::EffectiveMax(_maxInterpolationCount));
    if (XeMfgLoader::AnyEnabledForSession())
        effectiveMax = std::max(effectiveMax, 5);
    _maxInterpolationCount = effectiveMax;

    int intTarget = effectiveMax;

    // For old libxess_fg versions we use max to control interpolation count
    if (XeFGProxy::SetNumInterpolatedFrames() == nullptr)
        intTarget = Config::Instance()->FGXeFGInterpolationCount.value_or_default();

    if (intTarget < 1 || intTarget > effectiveMax)
    {
        LOG_WARN("Invalid XeFG interpolation count: {}, max count: {}", intTarget, effectiveMax);

        intTarget = 1;
    }

    if (_framesToInterpolate > intTarget)
        Config::Instance()->FGXeFGInterpolationCount.set_volatile_value(intTarget);

    if (Config::Instance()->ForceXeLL.value_or_default())
        params.maxInterpolatedFrames = 1;
    else
        params.maxInterpolatedFrames = intTarget;

    params.initFlags = XEFG_SWAPCHAIN_INIT_FLAG_NONE;

    if (Config::Instance()->FGXeFGDepthInverted.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;

    if (Config::Instance()->FGXeFGJitteredMV.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_JITTERED_MV;

    if (Config::Instance()->FGXeFGHighResMV.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_HIGH_RES_MV;

    if (!Config::Instance()->FGUIPremultipliedAlpha.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_UITEXTURE_NOT_PREMUL_ALPHA;

    LOG_DEBUG("Inverted Depth: {}", Config::Instance()->FGXeFGDepthInverted.value_or_default());
    LOG_DEBUG("Jittered Velocity: {}", Config::Instance()->FGXeFGJitteredMV.value_or_default());
    LOG_DEBUG("High Res MV: {}", Config::Instance()->FGXeFGHighResMV.value_or_default());

    if (Config::Instance()->FGXeFGDepthInverted.value_or_default())
        _constants.flags |= FG_Flags::InvertedDepth;

    if (Config::Instance()->FGXeFGJitteredMV.value_or_default())
        _constants.flags |= FG_Flags::JitteredMVs;

    if (Config::Instance()->FGXeFGHighResMV.value_or_default())
        _constants.flags |= FG_Flags::DisplayResolutionMVs;

#ifndef DONT_USE_XMX
    ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif // !DONT_USE_XMX

    xefg_swapchain_result_t result;
    result = XeFGProxy::D3D12InitFromSwapChainDesc()(_swapChainContext, hwnd, &scDesc, &fsDesc, realQueue, factory12,
                                                     &params);

    if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
    {
        LOG_ERROR("D3D12InitFromSwapChainDesc error: {} ({:X})", magic_enum::enum_name(result), (UINT) result);
        return false;
    }

    LOG_INFO("XeFG swapchain created");
    result = XeFGProxy::D3D12GetSwapChainPtr()(_swapChainContext, IID_PPV_ARGS(swapChain));
    if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
    {
        LOG_ERROR("D3D12GetSwapChainPtr error: {} ({})", magic_enum::enum_name(result), (UINT) result);
        return false;
    }

    // When forcing XeLL, always tell XeFG that FG is active, even tho we don't send anything
    if (State::Instance().activeFgInput == FGInput::ForceXeLL)
    {
        XeFGProxy::SetEnabled()(_swapChainContext, true);
    }

    _gameCommandQueue = realQueue;
    _swapChain = *swapChain;
    _hwnd = hwnd;
    _appliedSceneChangeThreshold = -1.0f;
    SyncSceneChangeThreshold();

    return true;
}

bool XeFG_Dx12::CreateSwapchain1(IDXGIFactory* factory, ID3D12CommandQueue* cmdQueue, HWND hwnd,
                                 DXGI_SWAP_CHAIN_DESC1* desc, DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
                                 IDXGISwapChain1** swapChain, bool readyToRelease)
{
    if (!IsGameDrivenMfg() && XeMfgLoader::EnabledForSession())
        State::Instance().gameDlssgReplacedByOwnFg.store(true, std::memory_order_release);

    if (State::Instance().currentFGSwapchain != nullptr && _hwnd == hwnd)
    {
        if (Config::Instance()->FGPreserveSwapChain.value_or_default())
        {
            LOG_WARN("FG swapchain already created for the same output window!");
            auto result = State::Instance().currentFGSwapchain->ResizeBuffers(
                              desc->BufferCount, desc->Width, desc->Height, desc->Format, desc->Flags) == S_OK;

            *swapChain = (IDXGISwapChain1*) State::Instance().currentFGSwapchain;
            if (result)
            {
                _width = desc->Width;
                _height = desc->Height;
                _lastResetFrame = 0;
            }
            State::Instance().xefgHdrFormatUnsupported =
                (desc->Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                 desc->Format == DXGI_FORMAT_R16G16B16A16_TYPELESS);
            return result;
            return result;
        }
        // Game is creating new swapchain without releasing old one,
        // we need to release it to avoid errors
        else if (readyToRelease)
        {
            LOG_INFO("Releasing old swapchain");
            ReleaseSwapchain(_hwnd);

            // Not sure why but XeFG sometimes doesn't release the swapchain properly
            // so we force release it here to be able to recreate swapchain for same hwnd
            if (State::Instance().currentRealSwapchain != nullptr)
            {
                UINT release = 0;
                do
                {
                    release = State::Instance().currentRealSwapchain->Release();
                    LOG_DEBUG("Releasing swapchain, ref count: {}", release);
                } while (release > 0);
            }
        }
        else
        {
            LOG_WARN("FG swapchain already exists for the same output window and is not ready to release!");
            return false;
        }
    }

    if (_swapChainContext == nullptr)
    {
        if (State::Instance().currentD3D12Device == nullptr)
            return false;

        CreateSwapchainContext(State::Instance().currentD3D12Device);

        if (_swapChainContext == nullptr)
            return false;

        _width = desc->Width;
        _height = desc->Height;

        xefg_swapchain_properties_t props {};
        auto result = XeFGProxy::GetProperties()(_swapChainContext, &props);
        if (result == XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            _maxInterpolationCount = static_cast<int>(XeMfgLoader::EffectiveMax(props.maxSupportedInterpolations));
            if (XeMfgLoader::AnyEnabledForSession())
                _maxInterpolationCount = std::max(_maxInterpolationCount, 5);
            LOG_INFO("Max supported interpolations: {}", _maxInterpolationCount);
        }
        else
        {
            LOG_ERROR("Can't get swapchain properties: {} ({})", magic_enum::enum_name(result), (UINT) result);
        }
    }

    IDXGIFactory* realFactory = nullptr;
    ID3D12CommandQueue* realQueue = nullptr;

    if (!CheckForRealObject(__FUNCTION__, factory, (IUnknown**) &realFactory))
        realFactory = factory;

    if (!CheckForRealObject(__FUNCTION__, cmdQueue, (IUnknown**) &realQueue))
        realQueue = cmdQueue;

    IDXGIFactory2* factory12 = nullptr;
    if (realFactory->QueryInterface(IID_PPV_ARGS(&factory12)) != S_OK)
        return false;

    factory12->Release();

    xefg_swapchain_d3d12_init_params_t params {};

    int effectiveMax = static_cast<int>(XeMfgLoader::EffectiveMax(_maxInterpolationCount));
    if (XeMfgLoader::AnyEnabledForSession())
        effectiveMax = std::max(effectiveMax, 5);
    _maxInterpolationCount = effectiveMax;

    int intTarget = effectiveMax;

    // For old libxess_fg versions we use max to control interpolation count
    if (XeFGProxy::SetNumInterpolatedFrames() == nullptr)
        intTarget = Config::Instance()->FGXeFGInterpolationCount.value_or_default();

    if (intTarget < 1 || intTarget > effectiveMax)
    {
        LOG_WARN("Invalid XeFG interpolation count: {}, max count: {}", intTarget, effectiveMax);

        intTarget = 1;
    }

    if (_framesToInterpolate > intTarget)
        Config::Instance()->FGXeFGInterpolationCount.set_volatile_value(intTarget);

    if (Config::Instance()->ForceXeLL.value_or_default())
        params.maxInterpolatedFrames = 1;
    else
        params.maxInterpolatedFrames = intTarget;

    params.initFlags = XEFG_SWAPCHAIN_INIT_FLAG_NONE;

    if (Config::Instance()->FGXeFGDepthInverted.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;

    if (Config::Instance()->FGXeFGJitteredMV.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_JITTERED_MV;

    if (Config::Instance()->FGXeFGHighResMV.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_HIGH_RES_MV;

    if (!Config::Instance()->FGUIPremultipliedAlpha.value_or_default())
        params.initFlags |= XEFG_SWAPCHAIN_INIT_FLAG_UITEXTURE_NOT_PREMUL_ALPHA;

    LOG_DEBUG("Inverted Depth: {}", Config::Instance()->FGXeFGDepthInverted.value_or_default());
    LOG_DEBUG("Jittered Velocity: {}", Config::Instance()->FGXeFGJitteredMV.value_or_default());
    LOG_DEBUG("High Res MV: {}", Config::Instance()->FGXeFGHighResMV.value_or_default());

    if (Config::Instance()->FGXeFGDepthInverted.value_or_default())
        _constants.flags |= FG_Flags::InvertedDepth;

    if (Config::Instance()->FGXeFGJitteredMV.value_or_default())
        _constants.flags |= FG_Flags::JitteredMVs;

    if (Config::Instance()->FGXeFGHighResMV.value_or_default())
        _constants.flags |= FG_Flags::DisplayResolutionMVs;

    xefg_swapchain_result_t result;

    {
#ifndef DONT_USE_XMX
        ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif // !DONT_USE_XMX
        result = XeFGProxy::D3D12InitFromSwapChainDesc()(_swapChainContext, hwnd, desc, pFullscreenDesc, realQueue,
                                                         factory12, &params);
    }

    if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
    {
        LOG_ERROR("D3D12InitFromSwapChainDesc error: {} ({})", magic_enum::enum_name(result), (UINT) result);
        return false;
    }

    LOG_INFO("XeFG swapchain created");
    result = XeFGProxy::D3D12GetSwapChainPtr()(_swapChainContext, IID_PPV_ARGS(swapChain));
    if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
    {
        LOG_ERROR("D3D12GetSwapChainPtr error: {} ({})", magic_enum::enum_name(result), (UINT) result);
        return false;
    }

    // When forcing XeLL, always tell XeFG that FG is active, even tho we don't send anything
    if (State::Instance().activeFgInput == FGInput::ForceXeLL)
    {
        XeFGProxy::SetEnabled()(_swapChainContext, true);
    }

    _gameCommandQueue = realQueue;
    _swapChain = *swapChain;
    _hwnd = hwnd;
    _appliedSceneChangeThreshold = -1.0f;
    SyncSceneChangeThreshold();

    return true;
}

void XeFG_Dx12::CreateContext(ID3D12Device* device, FG_Constants& fgConstants)
{
    LOG_DEBUG("");

    _device = device;
    CreateObjects(device);

    if (_fgContext == nullptr && _swapChainContext != nullptr)
    {
        _fgContext = _swapChainContext;
        _lastDispatchedFrame = 0;
    }

    if (_isActive)
    {
        LOG_INFO("FG context recreated while active, pausing");
        State::Instance().fgChanged = true;
        UpdateTarget();
        Deactivate();
    }
}

bool XeFG_Dx12::UiCompositionWanted() const
{
    const auto* cfg = Config::Instance();
    return (cfg != nullptr && cfg->FGXeFGUIComposition.value_or_default()) ||
           _forceUiRecompApplied.load(std::memory_order_relaxed);
}

void XeFG_Dx12::SetUiComposition(bool enable)
{
    _uiComposition = enable;
    if (_swapChainContext == nullptr || XeFGProxy::SetUiCompositionState() == nullptr)
        return;

    const auto uiState =
        enable ? XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED : XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED;

#ifndef DONT_USE_XMX
    ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif // !DONT_USE_XMX

    const auto uiResult = XeFGProxy::SetUiCompositionState()(_swapChainContext, uiState);
    if (uiResult != XEFG_SWAPCHAIN_RESULT_SUCCESS)
        LOG_ERROR("SetUiCompositionState error: {} ({})", magic_enum::enum_name(uiResult), (UINT) uiResult);
}

void XeFG_Dx12::Activate()
{
    LOG_DEBUG("");

    auto currentFeature = State::Instance().currentFeature;
    bool nativeAA = false;
    if (State::Instance().activeFgInput == FGInput::Upscaler && currentFeature != nullptr)
        nativeAA = currentFeature->RenderWidth() == currentFeature->DisplayWidth();

    if (_swapChainContext != nullptr && _fgContext != nullptr && !_isActive &&
        (IsLowResMV() || nativeAA || (State::Instance().gameQuirks & GameQuirk::ForceFGRenderSizeMVs) ||
         Config::Instance()->FGXeFGIgnoreInitChecks.value_or_default()))
    {
        // Returning from a pause: free opportunity to switch UI composition off without costing a second pause
        if (XeFGProxy::SetUiCompositionState() != nullptr &&
            _uiPolicy.Resume(UiCompositionWanted()) == xefg::UiCompositionPolicy::Action::Disable)
        {
            LOG_INFO("UI composition off: setting off, with the pause already running");
            SetUiComposition(false);
        }

        auto result = XeFGProxy::SetEnabled()(_swapChainContext, true);

        if (result == XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            _isActive = true;
            _lastDispatchedFrame = 0;
            _lastResetFrame = 0;
        }

        LOG_INFO("SetEnabled: true, result: {} ({})", magic_enum::enum_name(result), (UINT) result);
    }
}

void XeFG_Dx12::Deactivate()
{
    LOG_DEBUG("");

    if (_isActive)
    {
        auto fIndex = GetIndex();
        if (_uiCommandListResetted[fIndex])
        {
            LOG_DEBUG("Executing _uiCommandList[fIndex][{}]: {:X}", fIndex, (size_t) _uiCommandList[fIndex]);
            auto closeResult = _uiCommandList[fIndex]->Close();

            if (closeResult == S_OK)
                _gameCommandQueue->ExecuteCommandLists(1, (ID3D12CommandList**) &_uiCommandList[fIndex]);
            else
                LOG_ERROR("_uiCommandList[{}]->Close() error: {:X}", fIndex, (UINT) closeResult);

            _gameCommandQueue->Signal(_uiFence, _uiAllocatorFenceValues[fIndex]);

            _uiCommandListResetted[fIndex] = false;
        }

        xefg_swapchain_result_t result = XEFG_SWAPCHAIN_RESULT_SUCCESS;

        if (_swapChainContext != nullptr)
        {
            result = XeFGProxy::SetEnabled()(_swapChainContext, false);
            if (result == XEFG_SWAPCHAIN_RESULT_SUCCESS)
                _isActive = false;
        }
        else
        {
            _isActive = false;
        }

        //_lastDispatchedFrame = 0;
        _waitingNewFrameData = false;

        LOG_INFO("SetEnabled: false, result: {} ({})", magic_enum::enum_name(result), (UINT) result);
    }
}

void XeFG_Dx12::DestroyFGContext()
{
    Deactivate();

    if (_fgContext != nullptr)
        _fgContext = nullptr;

    ReleaseObjects();
}

bool XeFG_Dx12::Shutdown()
{
    MenuOverlayDx::CleanupRenderTarget(true, NULL);

    if (_fgContext != nullptr)
        DestroyFGContext();

    ReleaseObjects();

    if (_swapChainContext != nullptr)
        DestroySwapchainContext();

    return true;
}

bool XeFG_Dx12::Dispatch()
{
    LOG_FUNC();

    UINT64 willDispatchFrame = 0;
    auto fIndex = GetDispatchIndex(willDispatchFrame);
    if (fIndex < 0)
        return false;

    if (!IsActive() || IsPaused())
        return false;

    LOG_DEBUG("_frameCount: {}, willDispatchFrame: {}, fIndex: {}", _frameCount, willDispatchFrame, fIndex);

    if (!_resourceReady[fIndex].contains(FG_ResourceType::Depth) ||
        !_resourceReady[fIndex].at(FG_ResourceType::Depth) ||
        !_resourceReady[fIndex].contains(FG_ResourceType::Velocity) ||
        !_resourceReady[fIndex].at(FG_ResourceType::Velocity))
    {
        LOG_WARN("Depth or Velocity is not ready, skipping");
        return false;
    }

    auto& state = State::Instance();

    SyncSceneChangeThreshold();

    if (XeFGProxy::SetUiCompositionState() != nullptr)
    {
        const auto action = _uiPolicy.Frame(UiCompositionWanted(), IsUsingHudless(fIndex));
        if (action != xefg::UiCompositionPolicy::Action::None)
        {
            const bool enable = (action == xefg::UiCompositionPolicy::Action::Enable);
            LOG_INFO("UI composition {}: {}, skipping rendering for 10 frames", enable ? "on" : "off",
                     enable ? "HUD-less tagged" : "setting off");
            state.WAR_xefgRequestFGToggle = true;
            SetUiComposition(enable);
        }
    }

    if (XeFGProxy::SetNumInterpolatedFrames() != nullptr)
    {
        int effectiveMax = static_cast<int>(XeMfgLoader::EffectiveMax(_maxInterpolationCount));
        if (XeMfgLoader::AnyEnabledForSession())
            effectiveMax = (std::max)(effectiveMax, 5);
        _maxInterpolationCount = effectiveMax;

        if (Config::Instance()->FGXeFGInterpolationCount.value_or_default() > effectiveMax)
        {
            Config::Instance()->FGXeFGInterpolationCount = effectiveMax;
            LOG_WARN("Requested interpolation count is higher than max supported, setting to max: {}", effectiveMax);
        }

        if (_framesToInterpolate != Config::Instance()->FGXeFGInterpolationCount.value_or_default())
        {
            const uint32_t targetCount = Config::Instance()->FGXeFGInterpolationCount.value_or_default();
            LOG_INFO("Interpolation count changed {} -> {}", _framesToInterpolate, targetCount);

            if (!XeMfgLoader::AnyEnabledForSession())
                state.WAR_xefgRequestFGToggle = true;
            else
            {
                const uint32_t ceiling = _dynMfgEnabled.load(std::memory_order_relaxed)
                                             ? (std::max)(targetCount,
                                                          static_cast<uint32_t>((std::max)(1, _effectiveCeilingFrames.load())))
                                             : targetCount;
                XeMfgLoader::SetMaxGeneratedFrames(ceiling);
            }

#ifndef DONT_USE_XMX
            ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif // !DONT_USE_XMX

            auto intResult = XeFGProxy::SetNumInterpolatedFrames()(_swapChainContext, targetCount);

            _framesToInterpolate = targetCount;
            FpsLimitSync::NotifyConfigChanged();

            if (intResult != XEFG_SWAPCHAIN_RESULT_SUCCESS)
            {
                LOG_ERROR("SetNumInterpolatedFrames error: {} ({})", magic_enum::enum_name(intResult),
                          (UINT) intResult);
            }
        }
    }

    // Workaround for wrong frame limit
    if (state.WAR_xefgRequestFGToggle)
    {
        state.WAR_xefgRequestFGToggle = false;

        state.fgChanged = true;
        UpdateTarget();
        Deactivate();
    }

    if (!_haveHudless.has_value())
    {
        _haveHudless = IsUsingHudless(fIndex);
    }
    else
    {
        auto usingHudless = IsUsingHudless(fIndex);
        static auto version = Version();

        // SDK version 2.1.1 fixed this
        // https://github.com/intel/xess/issues/48
        if (version < feature_version { 1, 2, 2 } && _haveHudless.value() != usingHudless)
        {
            LOG_INFO("Hudless state changed {} -> {}, skipping rendering for 10 frames", _haveHudless.value(),
                     usingHudless);

            _haveHudless = usingHudless;
            state.fgChanged = true;
            UpdateTarget();
            Deactivate();

            return false;
        }
    }

    if (!_noHudless[fIndex])
    {
        auto res = &_frameResources[fIndex][FG_ResourceType::HudlessColor];
        if (res->validity != FG_ResourceValidity::ValidNow)
        {
            res->validity = FG_ResourceValidity::UntilPresentFromDispatch;
            res->frameIndex = fIndex;
            SetResource(res);
        }
    }

    if (!_noDistortionField[fIndex])
    {
        auto res = &_frameResources[fIndex][FG_ResourceType::Distortion];
        if (res->validity != FG_ResourceValidity::ValidNow)
        {
            res->validity = FG_ResourceValidity::UntilPresentFromDispatch;
            res->frameIndex = fIndex;
            SetResource(res);
        }
    }

    if (XeFGProxy::EnableDebugFeature() != nullptr && _swapChainContext != nullptr)
    {
        XeFGProxy::EnableDebugFeature()(_swapChainContext, XEFG_SWAPCHAIN_DEBUG_FEATURE_TAG_INTERPOLATED_FRAMES,
                                        Config::Instance()->FGXeFGDebugView.value_or_default(), nullptr);
        XeFGProxy::EnableDebugFeature()(_swapChainContext, XEFG_SWAPCHAIN_DEBUG_FEATURE_SHOW_ONLY_INTERPOLATION,
                                        state.fgOnlyGenerated, nullptr);
    }

    xefg_swapchain_frame_constant_data_t constData = {};

    if (_cameraPosition[fIndex][0] != 0.0f || _cameraPosition[fIndex][1] != 0.0f || _cameraPosition[fIndex][2] != 0.0f)
    {
        XMVECTOR right = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(_cameraRight[fIndex]));
        XMVECTOR up = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(_cameraUp[fIndex]));
        XMVECTOR forward = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(_cameraForward[fIndex]));
        XMVECTOR pos = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(_cameraPosition[fIndex]));

        float x = -XMVectorGetX(XMVector3Dot(pos, right));
        float y = -XMVectorGetX(XMVector3Dot(pos, up));
        float z = -XMVectorGetX(XMVector3Dot(pos, forward));

        XMMATRIX view = { XMVectorSet(XMVectorGetX(right), XMVectorGetX(up), XMVectorGetX(forward), 0.0f),
                          XMVectorSet(XMVectorGetY(right), XMVectorGetY(up), XMVectorGetY(forward), 0.0f),
                          XMVectorSet(XMVectorGetZ(right), XMVectorGetZ(up), XMVectorGetZ(forward), 0.0f),
                          XMVectorSet(x, y, z, 1.0f) };

        memcpy(constData.viewMatrix, view.r, sizeof(view));
    }

    if (Config::Instance()->FGXeFGDepthInverted.value_or_default())
        std::swap(_cameraNear[fIndex], _cameraFar[fIndex]);

    if (_infiniteDepth && _cameraFar[fIndex] > _cameraNear[fIndex])
        _cameraFar[fIndex] = std::numeric_limits<float>::infinity();
    else if (_infiniteDepth && _cameraNear[fIndex] > _cameraFar[fIndex])
        _cameraNear[fIndex] = std::numeric_limits<float>::infinity();

    // Cyberpunk seems to be sending LH so do the same
    // it also sends some extra data in usually empty spots but no idea what that is
    if (_cameraNear[fIndex] > 0.f && _cameraFar[fIndex] > 0.f &&
        !XMScalarNearEqual(_cameraVFov[fIndex], 0.0f, 0.00001f) &&
        !XMScalarNearEqual(_cameraAspectRatio[fIndex], 0.0f, 0.00001f))
    {
        if (XMScalarNearEqual(_cameraNear[fIndex], _cameraFar[fIndex], 0.00001f))
            _cameraFar[fIndex]++;

        auto projectionMatrix = XMMatrixPerspectiveFovLH(_cameraVFov[fIndex], _cameraAspectRatio[fIndex],
                                                         _cameraNear[fIndex], _cameraFar[fIndex]);
        memcpy(constData.projectionMatrix, projectionMatrix.r, sizeof(projectionMatrix));
    }
    else
    {
        LOG_WARN("Can't calculate projectionMatrix");
    }

    constData.jitterOffsetX = _jitterX[fIndex];
    constData.jitterOffsetY = _jitterY[fIndex];
    constData.motionVectorScaleX = _mvScaleX[fIndex];
    constData.motionVectorScaleY = _mvScaleY[fIndex];

    if (!Config::Instance()->FGSkipReset.value_or_default())
        constData.resetHistory = _reset[fIndex];
        if (constData.resetHistory)
        {
            if (_lastResetFrame > 0 && (_frameCount - _lastResetFrame) < 3)
                constData.resetHistory = false;
            else
                _lastResetFrame = _frameCount;
        }
    else
        constData.resetHistory = false;

    double frameRenderTime = XeFGPacingPolicy::ResolveRenderTimeMs(
        XeFGPacing::RenderTimeMs(), _ftDelta[fIndex], _framesToInterpolate + 1);
    if (!(frameRenderTime > 0.0))
        frameRenderTime = _ftDelta[fIndex];
    if (!(frameRenderTime > 0.0))
        frameRenderTime = state.lastFGFrameTime;
    if (frameRenderTime > 0.0)
        frameRenderTime = std::clamp(frameRenderTime, 4.0, 50.0);
    else if (state.lastFGFrameTime >= 1.0)
        frameRenderTime = std::clamp(state.lastFGFrameTime, 4.0, 50.0);

    switch (Config::Instance()->FTInput.value_or_default())
    {
    case FrameTimeSource::Input:
        constData.frameRenderTime = static_cast<float>(frameRenderTime);
        break;

    case FrameTimeSource::Opti:
        constData.frameRenderTime = static_cast<float>(state.lastFGFrameTime);
        break;

    case FrameTimeSource::Zero:
        constData.frameRenderTime = 0.0f;
        break;
    }

    XeFGPacing::NoteFedFrameTime(constData.frameRenderTime);

    LOG_DEBUG("Reset: {}, Opti FT: {}, Source FT: {}, Set FT: {}, Opti Id: {}, Reflex Id: {}", _reset[fIndex],
              constData.frameRenderTime, _ftDelta[fIndex], constData.frameRenderTime, _frameCount,
              State::Instance().reflexFrameId);

    auto frameId = static_cast<uint32_t>(willDispatchFrame);

    auto result = XeFGProxy::TagFrameConstants()(_swapChainContext, frameId, &constData);
    if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
    {
        LOG_ERROR("TagFrameConstants error: {} ({})", magic_enum::enum_name(result), (UINT) result);

        state.fgChanged = true;
        UpdateTarget();
        Deactivate();

        return false;
    }

    result = XeFGProxy::SetPresentId()(_swapChainContext, frameId);
    if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
    {
        LOG_ERROR("SetPresentId error: {} ({})", magic_enum::enum_name(result), (UINT) result);

        state.fgChanged = true;
        UpdateTarget();
        Deactivate();

        return false;
    }

    // When using Hudfix, we always copy hudless as swapchain size
    if (state.activeFgInput != FGInput::Upscaler)
    {
        uint32_t left = 0;
        uint32_t top = 0;

        if (_interpolationWidth[fIndex] == 0 && _interpolationHeight[fIndex] == 0)
        {
            LOG_WARN("Interpolation size is 0, using swapchain size");
            _interpolationWidth[fIndex] = state.currentSwapchainDesc.BufferDesc.Width;
            _interpolationHeight[fIndex] = state.currentSwapchainDesc.BufferDesc.Height;
        }
        else
        {
            auto calculatedLeft =
                ((int) state.currentSwapchainDesc.BufferDesc.Width - (int) _interpolationWidth[fIndex]) / 2;
            if (calculatedLeft > 0)
                left = Config::Instance()->FGRectLeft.value_or(_interpolationLeft[fIndex].value_or(calculatedLeft));

            auto calculatedTop =
                ((int) state.currentSwapchainDesc.BufferDesc.Height - (int) _interpolationHeight[fIndex]) / 2;
            if (calculatedTop > 0)
                top = Config::Instance()->FGRectTop.value_or(_interpolationTop[fIndex].value_or(calculatedTop));
        }

        LOG_DEBUG("SwapChain Res: {}x{}, Interpolation Res: {}x{}", state.currentSwapchainDesc.BufferDesc.Width,
                  state.currentSwapchainDesc.BufferDesc.Height, _interpolationWidth[fIndex],
                  _interpolationHeight[fIndex]);

        xefg_swapchain_d3d12_resource_data_t backbuffer = {};
        backbuffer.type = XEFG_SWAPCHAIN_RES_BACKBUFFER;
        backbuffer.validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;
        backbuffer.resourceBase = { (UINT) Config::Instance()->FGRectLeft.value_or(left),
                                    (UINT) Config::Instance()->FGRectTop.value_or(top) };
        backbuffer.resourceSize = { static_cast<uint32_t>(
                                        Config::Instance()->FGRectWidth.value_or(_interpolationWidth[fIndex])),
                                    (UINT) Config::Instance()->FGRectHeight.value_or(_interpolationHeight[fIndex]) };

        result = XeFGProxy::D3D12TagFrameResource()(_swapChainContext, (ID3D12CommandList*) 1, frameId, &backbuffer);

        if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            LOG_ERROR("D3D12TagFrameResource Backbuffer error: {} ({})", magic_enum::enum_name(result), (UINT) result);

            state.fgChanged = true;
            UpdateTarget();
            Deactivate();
        }
    }

    LOG_DEBUG("Result: Ok");

    return true;
}

void* XeFG_Dx12::FrameGenerationContext() { return _fgContext; }

void* XeFG_Dx12::SwapchainContext() { return _swapChainContext; }

XeFG_Dx12::~XeFG_Dx12() { Shutdown(); }

// The overlay menu is drawn inside the real swapchain's Present, which Intel's runtime issues from its own
// Present, while FGPresent holds Mutex. Calling into XeFG from there re-enters Intel's Present and taking
// Mutex blocks on the menu's own call chain; both freeze the game. Queue it for the next frame instead.
void XeFG_Dx12::RequestInterpolatedFrameCount(UINT interpolatedFrameCount)
{
    LOG_INFO("XeFG interpolation count {} requested; applying on the next present", interpolatedFrameCount);
    _userConfiguredMaxFrames.store(static_cast<int>(interpolatedFrameCount), std::memory_order_release);
    _pendingInterpolationCount.store(static_cast<int>(interpolatedFrameCount), std::memory_order_release);
}

bool XeFG_Dx12::SetInterpolatedFrameCount(UINT interpolatedFrameCount)
{
    // Keep game's DLSS-G out when XeMFG Source=OptiScaler generates the frames: per-frame "DLSS-G off" calls from the
    // game must not put XeFG into 0-frame passthrough (-14).
    if (!_applyingUserCount && !IsGameDrivenMfg() && XeMfgLoader::EnabledForSession() && interpolatedFrameCount == 0)
    {
        static std::atomic<bool> s_loggedIgnoredZero { false };
        if (!s_loggedIgnoredZero.exchange(true, std::memory_order_relaxed))
            LOG_INFO("XeMFG Source=OptiScaler: ignoring game's 0-frame passthrough request");
        return true;
    }

    LOG_INFO("XeFG SetInterpolatedFrameCount called with count: {}", interpolatedFrameCount);

    int effectiveMax = static_cast<int>(XeMfgLoader::EffectiveMax(_maxInterpolationCount));
    if (XeMfgLoader::AnyEnabledForSession())
        effectiveMax = (std::max)(effectiveMax, 5);

    // PR #72: With XeMFG Source=Game, cap offered/applied frames to MaxInterpolatedFrames (default 3 = 4X; 1..5 = 2X..6X)
    const int offeredCap = GetOfferedMaxFrames(effectiveMax);
    State::Instance().xeMfgOfferedMaxFrames.store(offeredCap, std::memory_order_relaxed);
    if (IsGameDrivenMfg() && interpolatedFrameCount > static_cast<UINT>(offeredCap))
    {
        if (!_loggedGameCapOnce.exchange(true, std::memory_order_relaxed))
        {
            LOG_INFO("XeMFG Source=Game: game requested {}X ({} interpolated frames), capping to offered max {}X ({})",
                     interpolatedFrameCount + 1, interpolatedFrameCount, offeredCap + 1, offeredCap);
        }
        interpolatedFrameCount = static_cast<UINT>(offeredCap);
    }

    if (effectiveMax > 0 && interpolatedFrameCount > static_cast<UINT>(effectiveMax))
        interpolatedFrameCount = static_cast<UINT>(effectiveMax);

    _maxInterpolationCount = (std::max)(_maxInterpolationCount, static_cast<int>(interpolatedFrameCount));
    Config::Instance()->FGXeFGInterpolationCount.set_volatile_value(interpolatedFrameCount);

    if (XeMfgLoader::IsEnabled() && interpolatedFrameCount > 0 && !IsGameDrivenMfg())
    {
        const unsigned int ceiling = _dynMfgEnabled.load(std::memory_order_relaxed)
                                         ? (std::max)(interpolatedFrameCount,
                                                      static_cast<UINT>((std::max)(1, _effectiveCeilingFrames.load())))
                                         : interpolatedFrameCount;
        XeMfgLoader::SetMaxGeneratedFrames(ceiling);
    }

    if (_framesToInterpolate != static_cast<int>(interpolatedFrameCount))
    {
        _framesToInterpolate = static_cast<int>(interpolatedFrameCount);
        if (_swapChainContext != nullptr && XeFGProxy::SetNumInterpolatedFrames() != nullptr)
        {
#ifndef DONT_USE_XMX
            ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif
            auto intResult = XeFGProxy::SetNumInterpolatedFrames()(_swapChainContext, interpolatedFrameCount);
            if (intResult != XEFG_SWAPCHAIN_RESULT_SUCCESS)
            {
                LOG_ERROR("XeFG SetNumInterpolatedFrames error: {} ({})", magic_enum::enum_name(intResult),
                          (UINT) intResult);
            }
        }
        FpsLimitSync::NotifyConfigChanged();
    }

    return true;
}

void XeFG_Dx12::EvaluateState(ID3D12Device* device, FG_Constants& fgConstants)
{
    LOG_FUNC();

    OwnedLockGuard lock(Mutex, 555);

    auto& state = State::Instance();

    // If needed hooks are missing or XeFG proxy is not inited or FG swapchain is not created
    if (!XeFGProxy::InitXeFG() || state.currentFGSwapchain == nullptr)
        return;

    if (state.isShuttingDown)
    {
        DestroyFGContext();
        return;
    }

    SyncForceUiRecomposition();
    _statusFgActive.store(IsActive() && !IsPaused() && Config::Instance()->FGEnabled.value_or_default(),
                          std::memory_order_relaxed);

    _infiniteDepth = static_cast<bool>(fgConstants.flags & FG_Flags::InfiniteDepth);

    // If FG Enabled from menu
    if (Config::Instance()->FGEnabled.value_or_default())
    {
        // If FG context is nullptr
        if (_fgContext == nullptr)
        {
            // Create it again
            CreateContext(device, fgConstants);

            // Pause for 10 frames
            UpdateTarget();
        }
        // If there is a change deactivate it
        else if (state.fgChanged)
        {
            LOG_DEBUG("FGChanged");
            Deactivate();

            // Pause for 10 frames
            UpdateTarget();

            // Destroy if Swapchain has a change destroy FG Context too
            if (state.scChanged)
                DestroyFGContext();
        }

        if (_fgContext != nullptr && State::Instance().activeFgInput == FGInput::Upscaler && !IsPaused() && !IsActive())
            Activate();
    }
    else
    {
        LOG_DEBUG("!FGEnabled");
        Deactivate();

        state.clearCapturedHudlesses = true;
        Hudfix_Dx12::ResetCounters();
    }

    if (state.fgChanged)
    {
        LOG_DEBUG("FGchanged");

        state.fgChanged = false;

        Hudfix_Dx12::ResetCounters();

        // Pause for 10 frames
        UpdateTarget();

        // Release FG mutex
        if (Mutex.getOwner() == 2)
            Mutex.unlockThis(2);
    }

    state.scChanged = false;
}

void XeFG_Dx12::ReleaseObjects()
{
    for (size_t i = 0; i < BUFFER_COUNT; i++)
    {
        SAFE_RELEASE(_uiCommandAllocator[i]);
        SAFE_RELEASE(_uiCommandList[i]);
        SAFE_RELEASE(_scCommandAllocator[i]);
        SAFE_RELEASE(_scCommandList[i]);

        // Reset command list state
        _scCommandListResetted[i] = false;
        _scAllocatorFenceValues[i] = 0;

        _uiCommandListResetted[i] = false;
        _uiAllocatorFenceValues[i] = 0;
    }

    _renderUI.reset();
    _hudlessCompare.reset();
    _mvFlip.reset();
    _depthFlip.reset();
    _depthInvert.reset();
}

void XeFG_Dx12::CreateObjects(ID3D12Device* InDevice)
{
    _device = InDevice;

    if (_uiCommandAllocator[0] != nullptr)
        return;

    LOG_DEBUG("");

    do
    {
        HRESULT result;
        ID3D12CommandAllocator* allocator = nullptr;
        ID3D12GraphicsCommandList* cmdList = nullptr;
        ID3D12CommandQueue* cmdQueue = nullptr;

        // FG
        for (size_t i = 0; i < BUFFER_COUNT; i++)
        {
            // Reset command list state
            _scCommandListResetted[i] = false;
            _scAllocatorFenceValues[i] = 0;

            _uiCommandListResetted[i] = false;
            _uiAllocatorFenceValues[i] = 0;

            result =
                InDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&_uiCommandAllocator[i]));
            if (result != S_OK)
            {
                LOG_ERROR("CreateCommandAllocators _uiCommandAllocator[{}]: {:X}", i, (unsigned long) result);
                break;
            }

            _uiCommandAllocator[i]->SetName(std::format(L"_uiCommandAllocator[{}]", i).c_str());
            if (CheckForRealObject(__FUNCTION__, _uiCommandAllocator[i], (IUnknown**) &allocator))
                _uiCommandAllocator[i] = allocator;

            result = InDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _uiCommandAllocator[i], NULL,
                                                 IID_PPV_ARGS(&_uiCommandList[i]));
            if (result != S_OK)
            {
                LOG_ERROR("CreateCommandList _hudlessCommandList[{}]: {:X}", i, (unsigned long) result);
                break;
            }
            _uiCommandList[i]->SetName(std::format(L"_uiCommandList[{}]", i).c_str());
            if (CheckForRealObject(__FUNCTION__, _uiCommandList[i], (IUnknown**) &cmdList))
                _uiCommandList[i] = cmdList;

            result = _uiCommandList[i]->Close();
            if (result != S_OK)
            {
                LOG_ERROR("_uiCommandList[{}]->Close: {:X}", i, (unsigned long) result);
                break;
            }

            if (_uiFence == nullptr)
            {
                result = InDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_uiFence));
                if (FAILED(result))
                {
                    LOG_ERROR("Create UI fence failed: {:X}", (UINT) result);
                    break;
                }
            }

            if (_uiFenceEvent == nullptr)
            {
                _uiFenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
                if (_uiFenceEvent == nullptr)
                {
                    LOG_ERROR("CreateEvent for UI fence failed");
                    break;
                }
            }

            result =
                InDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&_scCommandAllocator[i]));
            if (result != S_OK)
            {
                LOG_ERROR("CreateCommandAllocators _scCommandAllocator[{}]: {:X}", i, (unsigned long) result);
                break;
            }

            _scCommandAllocator[i]->SetName(std::format(L"_scCommandAllocator[{}]", i).c_str());
            if (CheckForRealObject(__FUNCTION__, _scCommandAllocator[i], (IUnknown**) &allocator))
                _scCommandAllocator[i] = allocator;

            result = InDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _scCommandAllocator[i], NULL,
                                                 IID_PPV_ARGS(&_scCommandList[i]));
            if (result != S_OK)
            {
                LOG_ERROR("CreateCommandList _hudlessCommandList[{}]: {:X}", i, (unsigned long) result);
                break;
            }
            _scCommandList[i]->SetName(std::format(L"_scCommandList[{}]", i).c_str());
            if (CheckForRealObject(__FUNCTION__, _scCommandList[i], (IUnknown**) &cmdList))
                _scCommandList[i] = cmdList;

            result = _scCommandList[i]->Close();
            if (result != S_OK)
            {
                LOG_ERROR("_scCommandList[{}]->Close: {:X}", i, (unsigned long) result);
                break;
            }

            if (_scFence == nullptr)
            {
                result = InDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_scFence));
                if (FAILED(result))
                {
                    LOG_ERROR("Create SC fence failed: {:X}", (UINT) result);
                    break;
                }
            }

            if (_scFenceEvent == nullptr)
            {
                _scFenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
                if (_scFenceEvent == nullptr)
                {
                    LOG_ERROR("CreateEvent for SC fence failed");
                    break;
                }
            }
        }

    } while (false);
}

bool XeFG_Dx12::Present()
{
    // Game's present thread, before the frame reaches Intel: the place to apply a menu request.
    const int pendingCount = _pendingInterpolationCount.exchange(-1, std::memory_order_acq_rel);
    if (pendingCount >= 0)
    {
        _applyingUserCount = true;
        SetInterpolatedFrameCount(static_cast<UINT>(pendingCount));
        _applyingUserCount = false;
    }

    SyncForceUiRecomposition();
    SyncSceneChangeThreshold();
    UpdateDynamicMfg();

    // PR #482: XeLL pre-input sleep when Neural Rendering + XeFG are active and game marks frames without sleeping
    if (IsActive() && !IsPaused() && LowLatencyUtil::EvaluateNrFgPreInputSleep(_fgFramePresentId, GetCurrentThreadId()))
    {
#ifndef LOW_LATENCY_INPUTS
        if (auto* xellCtx = static_cast<xell_context_handle_t>(fakenvapi::getCurrentContext());
            xellCtx != nullptr && XeLLProxy::Sleep() != nullptr)
        {
            XeLLProxy::Sleep()(xellCtx, static_cast<uint32_t>(_fgFramePresentId));
        }
#endif
    }

    auto fIndex = GetIndexWillBeDispatched();
    LOG_DEBUG("fIndex: {}", fIndex);

    if (Config::Instance()->FGDrawUIOverFG.value_or_default())
    {
        auto ui = GetResource(FG_ResourceType::UIColor, fIndex);
        if (ui && (ui->validity == FG_ResourceValidity::UntilPresent ||
                   ui->validity == FG_ResourceValidity::JustTrackCmdlist ||
                   ui->validity == FG_ResourceValidity::UntilPresentFromDispatch))
        {
            LOG_DEBUG("UI[{}] resource: {:X}, copy: {}", fIndex, (size_t) ui->resource, (size_t) ui->copy);
            if (_renderUI.get() == nullptr)
            {
                _renderUI = std::make_unique<RUI_Dx12>("RenderUI", _device,
                                                       Config::Instance()->FGUIPremultipliedAlpha.value_or_default());
            }
            else
            {
                if (Config::Instance()->FGUIPremultipliedAlpha.value_or_default() != _renderUI->IsPreMultipliedAlpha())
                {
                    LOG_INFO("UI premultiplied alpha changed, recreating RenderUI");
                    _renderUI = std::make_unique<RUI_Dx12>(
                        "RenderUI", _device, Config::Instance()->FGUIPremultipliedAlpha.value_or_default());
                }
                else if (_renderUI->IsInit())
                {
                    auto commandList = GetSCCommandList(fIndex);
                    _renderUI->Dispatch((IDXGISwapChain3*) _swapChain, commandList, ui->GetResource(), ui->state);
                }
            }
        }
        else if (!ui)
        {
            LOG_WARN("UI resource is nullptr");
        }
    }

    if (IsActive() && !IsPaused())
    {
        if (State::Instance().fgHudlessCompare)
        {
            auto hudless = GetResource(FG_ResourceType::HudlessColor, fIndex);
            if (hudless && (hudless->validity == FG_ResourceValidity::UntilPresent ||
                            hudless->validity == FG_ResourceValidity::JustTrackCmdlist ||
                            hudless->validity == FG_ResourceValidity::UntilPresentFromDispatch))
            {
                LOG_DEBUG("Hudless[{}] resource: {:X}, copy: {}", fIndex, (size_t) hudless->resource,
                          (size_t) hudless->copy);
                if (_hudlessCompare.get() == nullptr)
                {
                    _hudlessCompare = std::make_unique<HC_Dx12>("HudlessCompare", _device);
                }
                else
                {
                    if (_hudlessCompare->IsInit())
                    {
                        auto commandList = GetSCCommandList(fIndex);
                        _hudlessCompare->Dispatch((IDXGISwapChain3*) _swapChain, commandList, hudless->GetResource(),
                                                  hudless->state);
                    }
                }
            }
            else if (!hudless)
            {
                LOG_WARN("Hudless resource is nullptr");
            }
        }
    }

    bool result = false;

    // if (IsActive() && !IsPaused())
    {
        if (_uiCommandListResetted[fIndex])
        {
            LOG_DEBUG("Executing _uiCommandList[{}]: {:X}", fIndex, (size_t) _uiCommandList[fIndex]);
            auto closeResult = _uiCommandList[fIndex]->Close();

            if (closeResult == S_OK)
                _gameCommandQueue->ExecuteCommandLists(1, (ID3D12CommandList**) &_uiCommandList[fIndex]);
            else
                LOG_ERROR("_uiCommandList[{}]->Close() error: {:X}", fIndex, (UINT) closeResult);

            _gameCommandQueue->Signal(_uiFence, _uiAllocatorFenceValues[fIndex]);

            _uiCommandListResetted[fIndex] = false;
        }

        if (_scCommandListResetted[fIndex])
        {
            LOG_DEBUG("Executing _scCommandList[{}]: {:X}", fIndex, (size_t) _scCommandList[fIndex]);
            auto closeResult = _scCommandList[fIndex]->Close();

            if (closeResult == S_OK)
                _gameCommandQueue->ExecuteCommandLists(1, (ID3D12CommandList**) &_scCommandList[fIndex]);
            else
                LOG_ERROR("_scCommandList[{}]->Close() error: {:X}", fIndex, (UINT) closeResult);

            _scCommandListResetted[fIndex] = false;
        }
    }

    if ((_fgFramePresentId - _lastFGFramePresentId) > 3 && IsActive() && !_waitingNewFrameData)
    {
        LOG_DEBUG("Pausing FG");
        Deactivate();
        _waitingNewFrameData = true;
        return false;
    }

    if (_swapChainContext != nullptr && XeFGProxy::GetLastPresentStatus() != nullptr)
    {
        xefg_swapchain_present_status_t presentStatus {};
        if (XeFGProxy::GetLastPresentStatus()(_swapChainContext, &presentStatus) == XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            XeMfgLoader::RecordPresentStatus(presentStatus.framesPresented,
                                             static_cast<int>(presentStatus.frameGenResult),
                                             presentStatus.isFrameGenEnabled != 0);
        }
    }

    _fgFramePresentId++;

    return Dispatch();
}

bool XeFG_Dx12::SetResource(Dx12Resource* inputResource)
{
    if (inputResource == nullptr || inputResource->resource == nullptr ||
        (inputResource->type != FG_ResourceType::UIColor && (!IsActive() || IsPaused())))
    {
        return false;
    }

    // For late sent SL resources
    // we use provided frame index
    auto fIndex = inputResource->frameIndex;
    if (fIndex < 0)
        fIndex = GetIndex();

    auto& type = inputResource->type;

    std::unique_lock<std::shared_mutex> lock(_resourceMutex[fIndex]);

    // This is mostly useful for cases where the user has manually set validity as ValidNow
    if (!inputResource->cmdList && inputResource->validity != FG_ResourceValidity::UntilPresent &&
        inputResource->validity != FG_ResourceValidity::UntilPresentFromDispatch)
    {
        LOG_WARN("XeFG needs cmdList for ValidNow resources, YOLOing");
        inputResource->validity = FG_ResourceValidity::UntilPresent;
    }

    if (type == FG_ResourceType::HudlessColor)
    {
        if (Config::Instance()->FGDisableHudless.value_or_default())
            return false;

        // Making a copy if it's just valid now to be able to use it later
        if (State::Instance().fgHudlessCompare && inputResource->validity == FG_ResourceValidity::ValidNow)
            inputResource->validity = FG_ResourceValidity::ValidButMakeCopy;

        if (!_noHudless[fIndex] && (_frameResources[fIndex][type].validity == FG_ResourceValidity::ValidNow))
        {
            return false;
        }

        if (!_noHudless[fIndex] && Config::Instance()->FGOnlyAcceptFirstHudless.value_or_default() &&
            inputResource->validity != FG_ResourceValidity::UntilPresentFromDispatch)
        {
            return false;
        }
    }

    if (type == FG_ResourceType::UIColor)
    {
        if (Config::Instance()->FGDisableUI.value_or_default())
            return false;

        // Making a copy if it's just valid now
        if (Config::Instance()->FGDrawUIOverFG.value_or_default() &&
            inputResource->validity == FG_ResourceValidity::ValidNow)
        {
            inputResource->validity = FG_ResourceValidity::ValidButMakeCopy;
        }

        if (!_noUi[fIndex] && (_frameResources[fIndex][type].validity == FG_ResourceValidity::ValidNow))
        {
            return false;
        }
    }

    if (type == FG_ResourceType::Distortion)
    {
        if (!_noDistortionField[fIndex] && (_frameResources[fIndex][type].validity == FG_ResourceValidity::ValidNow))
        {
            return false;
        }
    }

    if ((type == FG_ResourceType::Depth || type == FG_ResourceType::Velocity) && _frameResources[fIndex].contains(type))
    {
        return false;
    }

    if (inputResource->cmdList == nullptr && inputResource->validity == FG_ResourceValidity::ValidNow)
    {
        LOG_ERROR("{}, validity == ValidNow but cmdList is nullptr!", magic_enum::enum_name(type));
        return false;
    }

    if (type == FG_ResourceType::Distortion)
    {
        LOG_TRACE("Distortion field is not supported by XeFG");
        return false;
    }

    auto fResource = &_frameResources[fIndex][type];
    fResource->type = type;
    fResource->state = inputResource->state;
    fResource->validity = inputResource->validity;
    fResource->resource = inputResource->resource;
    fResource->top = inputResource->top;
    fResource->left = inputResource->left;
    fResource->width = inputResource->width;
    fResource->height = inputResource->height;
    fResource->cmdList = inputResource->cmdList;

    auto willFlip = State::Instance().activeFgInput == FGInput::Upscaler &&
                    Config::Instance()->FGResourceFlip.value_or_default() &&
                    (type == FG_ResourceType::Velocity || type == FG_ResourceType::Depth);

    // Resource flipping
    if (willFlip && _device != nullptr)
        FlipResource(fResource);

    // Depth Invert
    // https://github.com/intel/xess/issues/50
    static auto version = Version();

    // SDK version 2.1.1 fixed this
    if (version < feature_version { 1, 2, 2 } && _device != nullptr && type == FG_ResourceType::Depth &&
        !Config::Instance()->FGXeFGDepthInverted.value_or_default())
    {
        if (_depthInvert.get() == nullptr)
        {
            _depthInvert = std::make_unique<DI_Dx12>("DepthInvert", _device);
        }
        else if (_depthInvert->IsInit())
        {
            if (_depthInvert->CreateBufferResource(_device, fResource->GetResource(), fResource->width,
                                                   fResource->height, fResource->state) &&
                _depthInvert->Buffer() != nullptr)
            {
                auto cmdList = (fResource->cmdList != nullptr) ? fResource->cmdList : GetUICommandList(fIndex);

                _depthInvert->SetBufferState(cmdList, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

                if (_depthInvert->Dispatch(cmdList, fResource->GetResource(), _depthInvert->Buffer()))
                {
                    fResource->copy = _depthInvert->Buffer();
                }

                _depthInvert->SetBufferState(cmdList, fResource->state);
            }
        }
    }

    // We usually don't copy any resources for XeFG, the ones with this tag are the exception
    if (inputResource->cmdList != nullptr && fResource->validity == FG_ResourceValidity::ValidButMakeCopy)
    {
        LOG_DEBUG("Making a resource copy of: {}", magic_enum::enum_name(type));

        ID3D12Resource* copyOutput = nullptr;

        if (_resourceCopy[fIndex].contains(type))
            copyOutput = _resourceCopy[fIndex][type];

        if (!CopyResource(inputResource->cmdList, inputResource->resource, &copyOutput, inputResource->state))
        {
            LOG_ERROR("{}, CopyResource error!", magic_enum::enum_name(type));
            return false;
        }

        _resourceCopy[fIndex][type] = copyOutput;
        _resourceCopy[fIndex][type]->SetName(std::format(L"_resourceCopy[{}][{}]", fIndex, (UINT) type).c_str());
        fResource->copy = copyOutput;
        fResource->state = D3D12_RESOURCE_STATE_COPY_DEST;

        fResource->validity = FG_ResourceValidity::UntilPresent;
    }

    if (type == FG_ResourceType::UIColor)
        _noUi[fIndex] = false;
    else if (type == FG_ResourceType::Distortion)
        _noDistortionField[fIndex] = false;
    else if (type == FG_ResourceType::HudlessColor)
        _noHudless[fIndex] = false;

    if ((type == FG_ResourceType::Depth || type == FG_ResourceType::Velocity) ||
        (fResource->validity != FG_ResourceValidity::UntilPresent &&
         fResource->validity != FG_ResourceValidity::JustTrackCmdlist))
    {
        fResource->validity = (fResource->validity != FG_ResourceValidity::ValidNow || willFlip)
                                  ? FG_ResourceValidity::UntilPresent
                                  : FG_ResourceValidity::ValidNow;

        if (type == FG_ResourceType::HudlessColor)
        {
            static DXGI_FORMAT lastFormat[BUFFER_COUNT] = {};
            auto desc = fResource->GetResource()->GetDesc();

            if (lastFormat[fIndex] != DXGI_FORMAT_UNKNOWN && lastFormat[fIndex] != desc.Format)
            {
                State::Instance().fgChanged = true;
                return false;
            }

            lastFormat[fIndex] = desc.Format;
        }

        xefg_swapchain_d3d12_resource_data_t resourceParam = GetResourceData(type, fIndex);

        // SDK version 2.1.1 fixes those issues
        if (version < feature_version { 1, 2, 2 })
        {
            // HACK: XeFG docs lie and cmd list is technically required as it checks for it
            // But it doesn't seem to use it when the validity is UNTIL_NEXT_PRESENT
            // https://github.com/intel/xess/issues/45
            if (fResource->cmdList == nullptr && resourceParam.validity == XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT)
                fResource->cmdList = (ID3D12GraphicsCommandList*) 1;

            // HACK: XeFG seems to crash if the resource is in COPY_SOURCE state
            // even though the docs say it's the preferred state
            // https://github.com/intel/xess/issues/47
            if (inputResource->state == D3D12_RESOURCE_STATE_COPY_SOURCE)
            {
                ResourceBarrier(inputResource->cmdList, inputResource->resource, inputResource->state,
                                D3D12_RESOURCE_STATE_COPY_DEST);

                resourceParam.incomingState = D3D12_RESOURCE_STATE_COPY_DEST;
            }
        }

        int indexDiff = GetIndex() - fIndex;
        if (indexDiff < 0)
            indexDiff += BUFFER_COUNT;

        // We will us UI color later with Render UI
        if (type != FG_ResourceType::UIColor ||
            (XeFGProxy::SetUiCompositionState() != nullptr || Config::Instance()->FGDrawUIOverFG.value_or_default()))
        {
            auto frameId = static_cast<uint32_t>(_frameCount - indexDiff);
            auto result =
                XeFGProxy::D3D12TagFrameResource()(_swapChainContext, fResource->cmdList, frameId, &resourceParam);
            LOG_DEBUG("D3D12TagFrameResource, frameId: {}, type: {} result: {} ({})", frameId,
                      magic_enum::enum_name(type), magic_enum::enum_name(result), (int32_t) result);

            if (result != XEFG_SWAPCHAIN_RESULT_SUCCESS)
            {
                State::Instance().fgChanged = true;
                UpdateTarget();
                Deactivate();

                return false;
            }
        }

        // Potentially we don't need to restore but do it just to be safe
        if (inputResource->state == D3D12_RESOURCE_STATE_COPY_SOURCE)
        {
            ResourceBarrier(inputResource->cmdList, inputResource->resource, D3D12_RESOURCE_STATE_COPY_DEST,
                            inputResource->state);
        }

        SetResourceReady(type, fIndex);
    }

    LOG_TRACE("_frameResources[{}][{}]: {:X}", fIndex, magic_enum::enum_name(type), (size_t) fResource->GetResource());

    return true;
}

void XeFG_Dx12::SetCommandQueue(FG_ResourceType type, ID3D12CommandQueue* queue) { _gameCommandQueue = queue; }

bool XeFG_Dx12::ReleaseSwapchain(HWND hwnd)
{
    if (hwnd != _hwnd || _hwnd == NULL)
        return false;

    LOG_DEBUG("");

    if (Config::Instance()->FGUseMutexForSwapchain.value_or_default())
    {
        if (Mutex.getOwner() == 1)
        {
            LOG_WARN("Skipping Mutex we are already in ReleaseSwapchain");
            return true;
        }

        LOG_TRACE("Waiting Mutex 1, current: {}", Mutex.getOwner());
        Mutex.lock(1);
        LOG_TRACE("Accuired Mutex: {}", Mutex.getOwner());
    }

    MenuOverlayDx::CleanupRenderTarget(true, NULL);

    if (_fgContext != nullptr)
        DestroyFGContext();

    if (!State::Instance().isShuttingDown)
    {
        if (_swapChainContext != nullptr)
            DestroySwapchainContext();

        _swapChainContext = nullptr;
        State::Instance().currentFGSwapchain = nullptr;
    }

    _appliedSceneChangeThreshold = -1.0f;
    LowLatencyUtil::ResetNrFgPreInputSleep();

    ReleaseObjects();

    if (Config::Instance()->FGUseMutexForSwapchain.value_or_default())
    {
        LOG_TRACE("Releasing Mutex: {}", Mutex.getOwner());
        Mutex.unlockThis(1);
    }

    return true;
}

void XeFG_Dx12::SetDynamicMfgConfig(bool enabled, int targetFps, bool forceUiRecomp)
{
    _dynMfgEnabled.store(enabled, std::memory_order_release);
    _dynMfgTargetFps.store((std::max)(0, targetFps), std::memory_order_release);
    _forceUiRecompRequested.store(forceUiRecomp, std::memory_order_release);
}

bool XeFG_Dx12::IsGameDrivenMfg() const
{
    const auto fgInput = State::Instance().activeFgInput;
    return !XeMfgLoader::IsSourceOptiScaler() || fgInput == FGInput::DLSSG || fgInput == FGInput::XeFG;
}

int XeFG_Dx12::GetOfferedMaxFrames(int providerMax) const
{
    const int hwMax = std::clamp(providerMax, 1, 5);
    const int configured = State::Instance().xeMfgOfferedMaxFrames.load(std::memory_order_acquire);
    const int safeConfigured = (configured >= 1 && configured <= 5) ? configured : 3;
    return (std::min)(hwMax, safeConfigured);
}

void XeFG_Dx12::SetGameOfferedMaxFrames(int maxFrames)
{
    const int clamped = std::clamp(maxFrames, 1, 5);
    State::Instance().xeMfgOfferedMaxFrames.store(clamped, std::memory_order_release);

    // PR #72: If user lowers the slider live below the active multiplier, dynamically step down on next Present
    // without forcing a higher multiplier or lowering the provider ceiling patch.
    if (_framesToInterpolate > clamped)
        RequestInterpolatedFrameCount(static_cast<UINT>(clamped));
}

void XeFG_Dx12::SyncSceneChangeThreshold()
{
    if (_swapChainContext == nullptr || XeFGProxy::SetSceneChangeThreshold() == nullptr)
        return;

    auto* cfg = Config::Instance();
    if (cfg == nullptr)
        return;

    const float threshold = std::clamp(cfg->XeFGSceneChangeThreshold.value_or_default(), 0.05f, 1.00f);
    if (_appliedSceneChangeThreshold >= 0.0f && std::abs(threshold - _appliedSceneChangeThreshold) < 0.0005f)
        return;

#ifndef DONT_USE_XMX
    ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif
    const auto res = XeFGProxy::SetSceneChangeThreshold()(_swapChainContext, threshold);
    if (res == XEFG_SWAPCHAIN_RESULT_SUCCESS)
    {
        _appliedSceneChangeThreshold = threshold;
        LOG_INFO("XeFG SceneChangeThreshold applied: {:.2f}", threshold);
    }
    else
    {
        LOG_WARN("XeFG SetSceneChangeThreshold({:.2f}) failed: {} ({})", threshold, magic_enum::enum_name(res),
                 static_cast<int>(res));
    }
}

XeFG_Dx12::DynamicMfgStatus XeFG_Dx12::GetDynamicMfgStatus() const
{
    DynamicMfgStatus st;
    st.dynamicEnabled = _dynMfgEnabled.load(std::memory_order_acquire);
    st.active = _statusFgActive.load(std::memory_order_relaxed);
    const int interp = (std::max)(0, _framesToInterpolate);
    const int ceilInterp = (std::max)(1, _effectiveCeilingFrames.load(std::memory_order_relaxed));
    st.interpolatedFrames = st.active ? interp : 0;
    st.maxInterpolatedFrames = ceilInterp;
    st.activeMultiplier = st.active ? (1 + (std::max)(1, interp)) : 1;
    st.maxMultiplier = 1 + ceilInterp;
    st.configuredTargetFps = _dynMfgTargetFps.load(std::memory_order_relaxed);
    st.effectiveTargetFps = _effectiveTargetFps.load(std::memory_order_relaxed);
    st.smoothedBaseFrameMs = _smoothedBaseFrameMs.load(std::memory_order_relaxed);
    st.estimatedOutputFps = (st.smoothedBaseFrameMs > 0.1f && st.active)
                                ? (1000.0f / st.smoothedBaseFrameMs) * static_cast<float>(st.activeMultiplier)
                                : 0.0f;
    st.targetFromDisplayHz = _targetFromDisplayHz.load(std::memory_order_relaxed);
    st.targetFromFpsCap = _targetFromFpsCap.load(std::memory_order_relaxed);
    st.forceUiRecompEnabled = _forceUiRecompRequested.load(std::memory_order_relaxed);
    st.forceUiRecompApplied = _forceUiRecompApplied.load(std::memory_order_relaxed);
    st.forceUiRecompBlockedDx11 = _uiRecompBlockedDx11.load(std::memory_order_relaxed);
    st.forceUiRecompBlockedHudfixOff = _uiRecompBlockedHudfix.load(std::memory_order_relaxed);
    st.hudlessCaptured = _statusHudlessCaptured.load(std::memory_order_relaxed);
    st.offeredMaxFrames = std::clamp(State::Instance().xeMfgOfferedMaxFrames.load(std::memory_order_relaxed), 1, 5);
    st.sceneChangeThreshold = Config::Instance()
                                  ? std::clamp(Config::Instance()->XeFGSceneChangeThreshold.value_or_default(), 0.05f, 1.00f)
                                  : 0.35f;
    st.sourceIsGame = IsGameDrivenMfg();
    return st;
}

float XeFG_Dx12::QueryDisplayRefreshHz()
{
    const uint64_t now = GetTickCount64();
    if (_refreshQueryMs != 0 && now - _refreshQueryMs < 5000ULL)
        return _cachedRefreshHz;

    _refreshQueryMs = now;
    const HWND targetHwnd = (_hwnd != NULL) ? _hwnd : Util::GetProcessWindow();
    const int hz = Util::GetActiveRefreshRate(targetHwnd);
    if (hz > 1)
        _cachedRefreshHz = static_cast<float>(hz);
    return _cachedRefreshHz;
}

void XeFG_Dx12::SyncForceUiRecomposition()
{
    auto* config = Config::Instance();
    if (config == nullptr)
        return;

    auto& state = State::Instance();
    const bool isDx11 = (state.api == API::DX11) || (state.swapchainApi == API::DX11) ||
                        (state.swapchainInteropApi != SwapchainInteropApi::None) || state.nvngxDx11Inited;
    const bool hudfixDisabled = config->FGDisableHUDFix.value_or_default();

    _uiRecompBlockedDx11.store(isDx11, std::memory_order_relaxed);
    _uiRecompBlockedHudfix.store(hudfixDisabled, std::memory_order_relaxed);
    _statusHudlessCaptured.store(IsUsingHudlessAny(), std::memory_order_relaxed);

    const bool wantForce = _forceUiRecompRequested.load(std::memory_order_acquire) && !isDx11 && !hudfixDisabled;
    const bool wasApplied = _forceUiRecompApplied.load(std::memory_order_relaxed);

    if (wantForce)
    {
        config->FGHUDFix.set_volatile_value(true);
        config->FGHUDFixExtended.set_volatile_value(false);
        config->FGXeFGUIComposition.set_volatile_value(true);
        if (!wasApplied)
        {
            _forceUiRecompApplied.store(true, std::memory_order_release);
            state.clearCapturedHudlesses = true;
            state.fgChanged = true;
            LOG_INFO("XeMFG ForceUIRecomposition active (HUDFix on, Extended off)");
        }
    }
    else if (wasApplied)
    {
        config->FGHUDFix.set_volatile_value(config->FGHUDFix.value_for_config().value_or(false));
        config->FGXeFGUIComposition.set_volatile_value(config->FGXeFGUIComposition.value_for_config().value_or(false));
        config->FGHUDFixExtended.set_volatile_value(config->FGHUDFixExtended.value_for_config().value_or(false));
        _forceUiRecompApplied.store(false, std::memory_order_release);
        state.clearCapturedHudlesses = true;
        state.fgChanged = true;
        LOG_INFO("XeMFG ForceUIRecomposition restored (dx11={}, hudfixDisabled={})", isDx11, hudfixDisabled);
    }
}

void XeFG_Dx12::ApplyDynamicFrameCount(int nextFrames, int ceilingFrames)
{
    const int safeCeiling = (std::max)(1, ceilingFrames);
    const int clamped = std::clamp(nextFrames, 1, safeCeiling);

    if (XeMfgLoader::IsEnabled())
        XeMfgLoader::SetMaxGeneratedFrames(static_cast<unsigned int>((std::max)(safeCeiling, clamped)));

    Config::Instance()->FGXeFGInterpolationCount.set_volatile_value(clamped);

    if (_framesToInterpolate != clamped)
    {
        _framesToInterpolate = clamped;
        if (_swapChainContext != nullptr && XeFGProxy::SetNumInterpolatedFrames() != nullptr)
        {
#ifndef DONT_USE_XMX
            ScopedSkipSpoofingGlobal skipSpoofingGlobal {};
#endif
            auto intResult = XeFGProxy::SetNumInterpolatedFrames()(_swapChainContext, static_cast<uint32_t>(clamped));
            if (intResult != XEFG_SWAPCHAIN_RESULT_SUCCESS)
            {
                LOG_ERROR("XeFG DynamicMFG SetNumInterpolatedFrames error: {} ({})", magic_enum::enum_name(intResult),
                          (UINT) intResult);
            }
        }
        FpsLimitSync::NotifyConfigChanged();
    }
}

void XeFG_Dx12::UpdateDynamicMfg()
{
    auto* config = Config::Instance();
    if (config == nullptr)
        return;

    const bool fgRunning = IsActive() && !IsPaused() && config->FGEnabled.value_or_default();
    _statusFgActive.store(fgRunning, std::memory_order_relaxed);
    _statusHudlessCaptured.store(IsUsingHudlessAny(), std::memory_order_relaxed);

    LARGE_INTEGER nowQpc {}, freqQpc {};
    QueryPerformanceCounter(&nowQpc);
    QueryPerformanceFrequency(&freqQpc);
    double sampleMs = XeFGPacing::RenderTimeMs();
    if (sampleMs <= 0.5 && _lastPresentQpc > 0 && freqQpc.QuadPart > 0)
    {
        const double qpcMs = static_cast<double>(nowQpc.QuadPart - _lastPresentQpc) * 1000.0 /
                             static_cast<double>(freqQpc.QuadPart);
        if (qpcMs >= 1.0 && qpcMs <= 250.0)
            sampleMs = qpcMs;
    }
    _lastPresentQpc = nowQpc.QuadPart;

    if (sampleMs >= 0.5 && sampleMs <= 250.0)
    {
        const float prev = _smoothedBaseFrameMs.load(std::memory_order_relaxed);
        const float ema = (prev <= 0.1f) ? static_cast<float>(sampleMs)
                                         : (prev * 0.85f + static_cast<float>(sampleMs) * 0.15f);
        _smoothedBaseFrameMs.store(ema, std::memory_order_relaxed);
    }

    int hwMax = static_cast<int>(XeMfgLoader::EffectiveMax(_maxInterpolationCount));
    if (XeMfgLoader::AnyEnabledForSession())
        hwMax = (std::max)(hwMax, 5);
    hwMax = std::clamp(hwMax, 1, 5);

    const int offeredCap = GetOfferedMaxFrames(hwMax);
    State::Instance().xeMfgOfferedMaxFrames.store(offeredCap, std::memory_order_relaxed);

    // Dynamically lower active multiplier if user lowered offered max live under Source=Game
    if (IsGameDrivenMfg() && fgRunning && _framesToInterpolate > offeredCap)
        SetInterpolatedFrameCount(static_cast<UINT>(offeredCap));

    int ceiling = _userConfiguredMaxFrames.load(std::memory_order_acquire);
    if (ceiling <= 0)
    {
        ceiling = config->FGXeFGInterpolationCount.value_for_config().value_or(
            config->FGXeFGInterpolationCount.value_or_default());
    }
    ceiling = std::clamp(ceiling, 1, IsGameDrivenMfg() ? offeredCap : hwMax);
    _effectiveCeilingFrames.store(ceiling, std::memory_order_relaxed);

    const int cfgTarget = _dynMfgTargetFps.load(std::memory_order_acquire);
    const float rawLimit = FpsLimitSync::ConfiguredFpsLimit();
    const float capFps = (rawLimit > 0.0f && FpsLimitSync::UseFgMultiplier()) ? rawLimit : 0.0f;
    const float hz = QueryDisplayRefreshHz();

    float target = 0.0f;
    bool fromHz = false, fromCap = false;
    if (cfgTarget > 0)
    {
        target = static_cast<float>(cfgTarget);
        if (capFps > 0.0f && capFps < target) { target = capFps; fromCap = true; }
    }
    else if (capFps > 0.0f && (hz <= 1.0f || capFps < hz))
    {
        target = capFps;
        fromCap = true;
    }
    else
    {
        target = (hz > 1.0f) ? hz : 60.0f;
        fromHz = true;
    }
    _effectiveTargetFps.store(target, std::memory_order_relaxed);
    _targetFromDisplayHz.store(fromHz, std::memory_order_relaxed);
    _targetFromFpsCap.store(fromCap, std::memory_order_relaxed);

    if (!_dynMfgEnabled.load(std::memory_order_acquire))
    {
        if (_dynWasEnabled)
        {
            _dynWasEnabled = false;
            _dynLastStepMs = 0;
            _dynamicCount.Reset();
            config->FGXeFGInterpolationCount = ceiling;
            ApplyDynamicFrameCount(ceiling, ceiling);
        }
        return;
    }

    _dynWasEnabled = true;
    if (!fgRunning || _framesToInterpolate < 1)
    {
        _dynLastStepMs = 0;
        _dynamicCount.Reset();
        return;
    }

    if (_framesToInterpolate > ceiling)
    {
        _dynLastStepMs = GetTickCount64();
        _dynamicCount.Reset();
        ApplyDynamicFrameCount(ceiling, ceiling);
        return;
    }

    const uint64_t nowMs = GetTickCount64();
    const float baseMs = _smoothedBaseFrameMs.load(std::memory_order_relaxed);
    if (baseMs <= 0.1f || target <= 1.0f)
        return;

    const int cur = _framesToInterpolate;
    const float curOutFps = (1000.0f / baseMs) * static_cast<float>(cur + 1);
    const int next = _dynamicCount.Update({ nowMs, baseMs, target, hz, capFps, cur, ceiling });

    if (next != cur)
    {
        _dynLastStepMs = nowMs;
        LOG_INFO("XeMFG DynamicMFG: {}x -> {}x (base {:.2f} ms, est {:.1f} -> target {:.1f} FPS, hz {:.0f})", cur + 1,
                 next + 1, baseMs, curOutFps, target, hz);
        ApplyDynamicFrameCount(next, ceiling);
    }
}
