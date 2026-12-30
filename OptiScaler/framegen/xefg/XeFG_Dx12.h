#pragma once

#include <atomic>
#include <cstdint>
#include <framegen/IFGFeature_Dx12.h>

#include <proxies/XeLL_Proxy.h>
#include <proxies/XeFG_Proxy.h>

#include "XeFG_UiComposition.h"
#include "XeFG_DynamicCount.h"
#include "shaders/depth_invert/DI_Dx12.h"

#include <xell.h>
#include <xell_d3d12.h>
#include <xefg_swapchain.h>
#include <xefg_swapchain_d3d12.h>
#include <xefg_swapchain_debug.h>

class XeFG_Dx12 : public virtual IFGFeature_Dx12
{
  public:
    struct DynamicMfgStatus
    {
        bool dynamicEnabled = false;
        bool active = false;
        int activeMultiplier = 1;      // Nx total output multiplier (1 + interpolatedFrames)
        int maxMultiplier = 2;         // Mx configured ceiling multiplier (1 + maxInterpolatedFrames)
        int interpolatedFrames = 0;    // Current generated frames (N - 1)
        int maxInterpolatedFrames = 1; // Ceiling generated frames (M - 1)
        int configuredTargetFps = 0;   // 0 = Auto (Display Hz / FPS limit)
        float effectiveTargetFps = 0.0f;
        float smoothedBaseFrameMs = 0.0f;
        float estimatedOutputFps = 0.0f;
        bool targetFromDisplayHz = false;
        bool targetFromFpsCap = false;
        bool forceUiRecompEnabled = false;
        bool forceUiRecompApplied = false;
        bool forceUiRecompBlockedDx11 = false;
        bool forceUiRecompBlockedHudfixOff = false;
        bool hudlessCaptured = false;
        int offeredMaxFrames = 3; // 1..5 (2X..6X) offered to game when Source=Game
        float sceneChangeThreshold = 0.35f;
        bool sourceIsGame = false;
    };

  private:
    xefg_swapchain_handle_t _swapChainContext = nullptr;
    xefg_swapchain_handle_t _fgContext = nullptr;

    uint32_t _width = 0;
    uint32_t _height = 0;
    bool _infiniteDepth = false;
    std::optional<bool> _haveHudless = std::nullopt;
    bool _uiComposition = false;
    xefg::UiCompositionPolicy _uiPolicy {};
    xefg::DynamicCountPolicy _dynamicCount {};
    bool _applyingUserCount = false;
    uint64_t _lastResetFrame = 0;

    // Menu request waiting for the game's present thread; -1 = none.
    std::atomic<int> _pendingInterpolationCount { -1 };

    // DynamicMFG & ForceUIRecomposition state (thread-safe across OSD and Present/Game threads)
    std::atomic<bool> _dynMfgEnabled { false };
    std::atomic<int> _dynMfgTargetFps { 0 };
    std::atomic<bool> _forceUiRecompRequested { false };
    std::atomic<bool> _forceUiRecompApplied { false };
    std::atomic<bool> _uiRecompBlockedDx11 { false };
    std::atomic<bool> _uiRecompBlockedHudfix { false };
    std::atomic<bool> _statusFgActive { false };
    std::atomic<bool> _statusHudlessCaptured { false };
    std::atomic<int> _userConfiguredMaxFrames { 0 };
    std::atomic<int> _effectiveCeilingFrames { 1 };
    std::atomic<float> _smoothedBaseFrameMs { 0.0f };
    std::atomic<float> _effectiveTargetFps { 0.0f };
    std::atomic<bool> _targetFromDisplayHz { false };
    std::atomic<bool> _targetFromFpsCap { false };
    int64_t _lastPresentQpc = 0;
    uint64_t _dynLastStepMs = 0;
    uint64_t _refreshQueryMs = 0;
    float _cachedRefreshHz = 60.0f;
    bool _dynWasEnabled = false;
    float _appliedSceneChangeThreshold = -1.0f;
    std::atomic<bool> _loggedGameCapOnce { false };

    std::unique_ptr<DI_Dx12> _depthInvert;

    static void xefgLogCallback(const char* message, xefg_swapchain_logging_level_t level, void* userData);

    bool CreateSwapchainContext(ID3D12Device* device);
    bool DestroySwapchainContext();
    xefg_swapchain_d3d12_resource_data_t GetResourceData(FG_ResourceType type, int index = -1);

    float QueryDisplayRefreshHz();
    bool UiCompositionWanted() const;
    void SetUiComposition(bool enable);
    void SyncForceUiRecomposition();
    void SyncSceneChangeThreshold();
    bool IsGameDrivenMfg() const;
    int GetOfferedMaxFrames(int providerMax) const;
    void UpdateDynamicMfg();
    void ApplyDynamicFrameCount(int nextFrames, int ceilingFrames);

    bool Dispatch();

  protected:
    void ReleaseObjects() override final;
    void CreateObjects(ID3D12Device* InDevice) override final;

  public:
    // IFGFeature
    const char* Name() override final;
    feature_version Version() override final;
    HWND Hwnd() override final;

    // IFGFeature_Dx12
    bool CreateSwapchain(IDXGIFactory* factory, ID3D12CommandQueue* cmdQueue, DXGI_SWAP_CHAIN_DESC* desc,
                         IDXGISwapChain** swapChain, bool readyToRelease) override final;
    bool CreateSwapchain1(IDXGIFactory* factory, ID3D12CommandQueue* cmdQueue, HWND hwnd, DXGI_SWAP_CHAIN_DESC1* desc,
                          DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, IDXGISwapChain1** swapChain,
                          bool readyToRelease) override final;

    bool ReleaseSwapchain(HWND hwnd) override final;

    void CreateContext(ID3D12Device* device, FG_Constants& fgConstants) override final;
    void Activate() override final;
    void Deactivate() override final;
    void DestroyFGContext() override final;
    bool Shutdown() override final;

    void EvaluateState(ID3D12Device* device, FG_Constants& fgConstants) override final;

    bool Present() override final;

    bool SetResource(Dx12Resource* inputResource) override final;
    void SetCommandQueue(FG_ResourceType type, ID3D12CommandQueue* queue) override final;

    void* FrameGenerationContext() override final;
    void* SwapchainContext() override final;

    XeFG_Dx12() : IFGFeature_Dx12(), IFGFeature()
    {
        if (XeFGProxy::Module() == nullptr)
            XeFGProxy::InitXeFG();
    }

    ~XeFG_Dx12();

    // Inherited via IFGFeature_Dx12
    bool SetInterpolatedFrameCount(UINT interpolatedFrameCount) override;
    void RequestInterpolatedFrameCount(UINT interpolatedFrameCount) override;

    // DynamicMFG & ForceUIRecomposition public API (fed by Phase 2 Config integration and OSD menu)
    void SetDynamicMfgConfig(bool enabled, int targetFps, bool forceUiRecomp);
    void SetGameOfferedMaxFrames(int maxFrames);
    DynamicMfgStatus GetDynamicMfgStatus() const;
};
