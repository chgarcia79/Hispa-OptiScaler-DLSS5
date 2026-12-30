#include "pch.h"
#include "Reflex2Bridge.h"

#include <Config.h>
#include <proxies/NVNGX_Proxy.h>
#include <reflex2/Reflex2NgxHelper.h>
#include <reflex2/Reflex2StreamlineAdapter.h>
#include <reflex2/framewarp_engine.h>

#include <dxgi1_4.h>
#include <atomic>
#include <mutex>
#include <new>

namespace Reflex2Bridge
{
namespace
{
std::mutex g_mutex;
reflex2::FrameWarpEngine* g_engine = nullptr; // Lazy: null while Enabled=false (0 D3D12 resources, 0 Raw Input threads)
Reflex2NgxHelper::NgxSharedBindings g_ngxBindings {};
std::atomic<int> g_runtimeAvail { -1 }; // -1 = unchecked, 0 = missing, 1 = present
std::atomic<int> g_enabledHint { -1 };
std::atomic<bool> g_engineReady { false };
std::atomic<bool> g_waitingNgx { false };
std::atomic<bool> g_ngxShuttingDown { false };
std::atomic<bool> g_hostFgActive { false };
std::atomic<bool> g_slV2D3D12Seen { false };
std::atomic<bool> g_slHooksAttached { false };
bool g_initAttempted = false;
std::wstring g_latewarpDir;
const char* g_banner = "Reflex 2 desactivado";

bool IsEnabledFast() noexcept
{
    if (const int v = g_enabledHint.load(std::memory_order_acquire); v >= 0)
        return v == 1;
    const bool en = Config::Instance()->Reflex2Enabled.value_or_default();
    g_enabledHint.store(en ? 1 : 0, std::memory_order_release);
    return en;
}
} // namespace

bool IsRuntimeAvailable() noexcept
{
    if (const int cached = g_runtimeAvail.load(std::memory_order_acquire); cached >= 0)
        return cached == 1;
    std::scoped_lock lock(g_mutex);
    if (const int re = g_runtimeAvail.load(std::memory_order_relaxed); re >= 0)
        return re == 1;
    const bool ok = Reflex2NgxHelper::ProbeLatewarpDll(g_latewarpDir);
    g_banner = ok ? "Listo (nvngx_latewarp.dll detectado)" : "Falta nvngx_latewarp.dll";
    g_runtimeAvail.store(ok ? 1 : 0, std::memory_order_release);
    return ok;
}

void RefreshRuntimeAvailability() noexcept
{
    {
        std::scoped_lock lock(g_mutex);
        g_runtimeAvail.store(-1, std::memory_order_release);
        g_latewarpDir.clear();
        if (g_initAttempted && !g_engineReady.load(std::memory_order_relaxed)) g_initAttempted = false;
    }
    (void) IsRuntimeAvailable();
}

bool IsEnabledAndAvailable() noexcept { return IsEnabledFast() && IsRuntimeAvailable(); }
bool IsD3D12Ready() noexcept { return g_engineReady.load(std::memory_order_acquire); }
bool IsWaitingForNgx() noexcept { return g_waitingNgx.load(std::memory_order_acquire); }
const char* GetStatusBanner() noexcept { return !IsRuntimeAvailable() ? "Falta nvngx_latewarp.dll" : g_banner; }
void SetStreamlineContext(bool seen, bool attached) noexcept
{
    g_slV2D3D12Seen.store(seen, std::memory_order_release);
    g_slHooksAttached.store(attached, std::memory_order_release);
}
void SetEnabledHint(bool enabled) noexcept { g_enabledHint.store(enabled ? 1 : 0, std::memory_order_release); }
void SetHostFrameGenActive(bool active) noexcept
{
    g_hostFgActive.store(active, std::memory_order_release);
    if (IsD3D12Ready() && g_engine) g_engine->setHostFrameGenActive(active);
}
void OnStreamlineConstants(const sl::Constants& values, uint32_t frameId) noexcept
{
    if (IsEnabledAndAvailable() && IsD3D12Ready() && g_engine)
        Reflex2StreamlineAdapter::ForwardConstants(*g_engine, values, frameId);
}
void OnStreamlineTags(const sl::ResourceTag* tags, uint32_t numTags, uint32_t frameId, ID3D12GraphicsCommandList* cl) noexcept
{
    if (tags && numTags > 0 && !g_ngxShuttingDown.load(std::memory_order_acquire) && IsEnabledAndAvailable() && IsD3D12Ready() && g_engine)
        Reflex2StreamlineAdapter::ForwardTags(*g_engine, tags, numTags, frameId, cl);
}
void OnStreamlineEvaluate(uint32_t featureId, uint32_t frameId, ID3D12GraphicsCommandList* cl) noexcept
{
    if (!g_ngxShuttingDown.load(std::memory_order_acquire) && IsEnabledAndAvailable() && IsD3D12Ready() && g_engine && cl && (featureId == 0u || featureId == 1001u))
        g_engine->onStreamlineEvaluate(frameId, cl);
}

void OnStreamlineMarker(uint32_t marker, uint32_t frameId) noexcept
{
    if (!IsEnabledAndAvailable() || !IsD3D12Ready() || !g_engine)
        return;
    if (marker == 0u) g_engine->onSimulationStart(frameId);
    else if (marker == 1u) g_engine->onSimulationEnd(frameId);
    else if (marker == 4u) g_engine->onPresentStart(frameId);
}

void OnUpscalerInputs(const reflex2::UpscalerFrameInputs& inputs, ID3D12GraphicsCommandList* cmdList) noexcept
{
    if (!g_ngxShuttingDown.load(std::memory_order_acquire) && IsEnabledAndAvailable() && IsD3D12Ready() && g_engine && cmdList)
        g_engine->onUpscalerInputs(inputs, cmdList);
}

void OnBeforePresent(IDXGISwapChain* pSwapChain, ID3D12CommandQueue* cq, uint32_t frameId) noexcept
{
    if (!pSwapChain || !cq || g_ngxShuttingDown.load(std::memory_order_acquire))
        return;
    const bool enabled = Config::Instance()->Reflex2Enabled.value_or_default();
    g_enabledHint.store(enabled ? 1 : 0, std::memory_order_release);
    if (!enabled)
    {
        if (IsD3D12Ready() && g_engine)
        {
            Reflex2StreamlineAdapter::SyncConfigToEngine(*g_engine);
            g_engine->onBeforePresent(cq, nullptr, frameId);
            g_engine->rawInput().stop();
        }
        return;
    }
    if (!IsRuntimeAvailable())
    {
        g_banner = "Falta nvngx_latewarp.dll";
        Config::Instance()->Reflex2Enabled = false;
        g_enabledHint.store(0, std::memory_order_release);
        return;
    }
    {
        std::scoped_lock lock(g_mutex);
        if (g_ngxShuttingDown.load(std::memory_order_acquire))
            return;
        if (!g_engine)
            g_engine = new (std::nothrow) reflex2::FrameWarpEngine();
        if (!g_engine)
            return;
        if (!g_initAttempted)
        {
            if (!NVNGXProxy::IsDx12Inited())
            {
                g_waitingNgx.store(true, std::memory_order_release);
                g_banner = "Esperando sesion NGX D3D12...";
                return;
            }
            g_waitingNgx.store(false, std::memory_order_release);
            g_initAttempted = true;
            ID3D12Device* dev = nullptr;
            if (SUCCEEDED(cq->GetDevice(IID_PPV_ARGS(&dev))) && dev)
            {
                const bool ok = g_ngxBindings.ResolveFromHost() &&
                                g_engine->initialize(dev, g_ngxBindings.MakeCallbacks(), g_latewarpDir, L"", true);
                g_engineReady.store(ok, std::memory_order_release);
                if (ok) g_engine->setHostFrameGenActive(g_hostFgActive.load(std::memory_order_acquire));
                g_banner = ok ? "Reflex 2 Frame Warp activo" : "Fallo al inicializar NGX Latewarp (Feature 15)";
                dev->Release();
            }
        }
        if (IsD3D12Ready() && !g_engine->rawInput().isRunning())
            (void) g_engine->rawInput().start();
        Reflex2StreamlineAdapter::SyncConfigToEngine(*g_engine);
    }
    if (IsD3D12Ready())
        Reflex2StreamlineAdapter::DispatchSwapChainBeforePresent(*g_engine, pSwapChain, cq, frameId);
}

reflex2::WarpStatus GetStatus() noexcept { return (IsD3D12Ready() && g_engine) ? g_engine->status() : reflex2::WarpStatus {}; }
void RetryInit() noexcept { if (!g_ngxShuttingDown.load(std::memory_order_acquire)) Shutdown(); }
void BeginNgxShutdown() noexcept { g_ngxShuttingDown.store(true, std::memory_order_release); Shutdown(); }
void EndNgxShutdown() noexcept { g_ngxShuttingDown.store(false, std::memory_order_release); }
void Shutdown() noexcept
{
    std::scoped_lock lock(g_mutex);
    g_engineReady.store(false, std::memory_order_release);
    if (g_engine) g_engine->shutdown();
    g_ngxBindings.Reset();
    g_initAttempted = false;
    g_waitingNgx.store(false, std::memory_order_release);
}
} // namespace Reflex2Bridge
