#include "pch.h"
#include "menu_overlay_base.h"
#include "menu_overlay_dx.h"
#include "MenuWindowOwnerPolicy.h"

#include <Util.h>
#include <Logger.h>
#include <Config.h>

#include <imgui/imgui_impl_dx11.h>
#include <imgui/imgui_impl_dx12.h>
#include <imgui/imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <mutex>

// menu
// Serializes ImGui/overlay rendering and render-target cleanup across async Present threads (#71 / PR #485)
static std::recursive_mutex g_menuDxMutex;
static std::atomic<bool> g_dx12CleanupInProgress { false };
static std::atomic<uint32_t> g_dx12PresentInFlight { 0 };
static thread_local bool t_inMenuDxPresent = false;
static int const NUM_BACK_BUFFERS = DXGI_MAX_SWAP_CHAIN_BUFFERS;
static int const SRV_HEAP_SIZE = 64;
static bool _dx11Device = false;
static bool _dx12Device = false;

// for dx11
static ID3D11Device* g_pd3dDevice = nullptr;
static ID3D11Device* g_pd3dBackendDevice = nullptr;
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static ID3D11RenderTargetView* g_pd3dRenderTarget = nullptr;

// for dx12
static ID3D12Device* g_pd3dDeviceParam = nullptr;
static ID3D12DescriptorHeap* g_pd3dRtvDescHeap = nullptr;
static ID3D12DescriptorHeap* g_pd3dSrvDescHeap = nullptr;
static DescriptorHeapAllocator g_pd3dSrvDescHeapAlloc;
static ID3D12CommandQueue* g_pd3dCommandQueue = nullptr;
static ID3D12GraphicsCommandList* g_pd3dCommandList = nullptr;
static ID3D12CommandAllocator* g_commandAllocators[NUM_BACK_BUFFERS] = {};
static ID3D12Resource* g_mainRenderTargetResource[NUM_BACK_BUFFERS] = {};
static D3D12_CPU_DESCRIPTOR_HANDLE g_mainRenderTargetDescriptor[NUM_BACK_BUFFERS] = {};

// Tracks GPU completion of menu command lists so an allocator is never reset while still executing
static ID3D12Fence* g_menuFence = nullptr;
static HANDLE g_menuFenceEvent = nullptr;
static UINT64 g_menuFenceValue = 0;
static UINT64 g_allocatorFenceValues[NUM_BACK_BUFFERS] = {};
static UINT g_menuSlot = 0;

// current command queue for dx12 swapchain
static IUnknown* currentSCCommandQueue = nullptr;

// status
static bool _isInited = false;
static bool _d3d12Captured = false;

// for showing
static bool _showRenderImGuiDebugOnce = true;

static IID streamlineRiid {};
static bool CheckForRealObject(std::string functionName, IUnknown* pObject, IUnknown** ppRealObject)
{
    if (streamlineRiid.Data1 == 0)
    {
        auto iidResult = IIDFromString(L"{ADEC44E2-61F0-45C3-AD9F-1B37379284FF}", &streamlineRiid);

        if (iidResult != S_OK)
            return false;
    }

    auto qResult = pObject->QueryInterface(streamlineRiid, (void**) ppRealObject);

    if (qResult == S_OK && *ppRealObject != nullptr)
    {
        LOG_INFO("{} Streamline proxy found!", functionName);
        (*ppRealObject)->Release();
        return true;
    }

    return false;
}

static int GetCorrectDXGIFormat(int eCurrentFormat)
{
    switch (eCurrentFormat)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    }

    return eCurrentFormat;
}

template <typename T> static void SafeDeferredRelease(T*& ptr)
{
    if (ptr != nullptr)
    {
        T* raw = ptr;
        ptr = nullptr;
        Util::RetireDelayedDestroy([raw]() { raw->Release(); });
    }
}

static void WaitForMenuFence(UINT64 value)
{
    if (g_menuFence == nullptr || g_menuFenceEvent == nullptr || value == 0)
        return;

    if (g_menuFence->GetCompletedValue() >= value)
        return;

    if (g_menuFence->SetEventOnCompletion(value, g_menuFenceEvent) != S_OK)
        return;

    // Bounded 2s wait so long frames (e.g. DLSS-NR) finish before DX12 teardown without hanging on device loss
    const ULONGLONG deadline = GetTickCount64() + 2000ULL;
    while (g_menuFence->GetCompletedValue() < value)
    {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline)
            break;

        const DWORD remaining = static_cast<DWORD>(deadline - now);
        if (WaitForSingleObject(g_menuFenceEvent, remaining) == WAIT_TIMEOUT)
            break;
    }
}

static bool IsRendererBackend(const char* name)
{
    auto backend = ImGui::GetCurrentContext() != nullptr ? ImGui::GetIO().BackendRendererName : nullptr;
    return backend != nullptr && std::strcmp(backend, name) == 0;
}

static void CreateRenderTargetDx12(ID3D12Device* device, IDXGISwapChain* pSwapChain)
{
    LOG_FUNC();

    DXGI_SWAP_CHAIN_DESC sd;
    HRESULT hr = pSwapChain->GetDesc(&sd);

    if (hr != S_OK)
    {
        LOG_ERROR("pSwapChain->GetDesc: {0:X}", (unsigned long) hr);
        return;
    }

    if (sd.BufferCount == 0 || sd.BufferCount > NUM_BACK_BUFFERS)
    {
        LOG_ERROR("Unsupported menu back buffer count: {}", sd.BufferCount);
        return;
    }

    for (UINT i = 0; i < sd.BufferCount; ++i)
    {
        ID3D12Resource* pBackBuffer = nullptr;
        auto result = pSwapChain->GetBuffer(i, IID_PPV_ARGS(&pBackBuffer));

        if (pBackBuffer != nullptr)
            pBackBuffer->Release();

        if (result != S_OK)
        {
            LOG_ERROR("pSwapChain->GetBuffer: {:X}", (unsigned long) result);
            return;
        }

        if (pBackBuffer != nullptr)
        {
            D3D12_RENDER_TARGET_VIEW_DESC desc = {};
            desc.Format = static_cast<DXGI_FORMAT>(GetCorrectDXGIFormat(sd.BufferDesc.Format));
            desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

            device->CreateRenderTargetView(pBackBuffer, &desc, g_mainRenderTargetDescriptor[i]);
            g_mainRenderTargetResource[i] = pBackBuffer;
        }
    }

    LOG_INFO("done!");
}

static void CleanupRenderTargetDx12(bool clearQueue)
{
    if (!_isInited || !_dx12Device || State::Instance().isShuttingDown)
        return;

    // Menu's last command lists can still be running
    WaitForMenuFence(*std::max_element(std::begin(g_allocatorFenceValues), std::end(g_allocatorFenceValues)));

    LOG_TRACE("clearQueue: {}", clearQueue);

    for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
    {
        if (g_mainRenderTargetResource[i])
            g_mainRenderTargetResource[i] = nullptr;
    }

    if (clearQueue)
    {
        if (MenuOverlayBase::IsInited() && g_pd3dDeviceParam != nullptr && g_pd3dSrvDescHeap != nullptr &&
            IsRendererBackend("imgui_impl_dx12"))
        {
            ImGui_ImplDX12_Shutdown(false);
        }

        SafeDeferredRelease(g_pd3dRtvDescHeap);
        SafeDeferredRelease(g_pd3dSrvDescHeap);

        for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
        {
            SafeDeferredRelease(g_commandAllocators[i]);
        }

        SafeDeferredRelease(g_pd3dCommandList);
        SAFE_RELEASE(g_menuFence);

        if (g_menuFenceEvent != nullptr)
        {
            HANDLE event = g_menuFenceEvent;
            g_menuFenceEvent = nullptr;
            Util::RetireDelayedDestroy([event]() { CloseHandle(event); });
        }

        g_menuFenceValue = 0;
        std::memset(g_allocatorFenceValues, 0, sizeof(g_allocatorFenceValues));
        g_menuSlot = 0;

        if (g_pd3dCommandQueue != nullptr)
            g_pd3dCommandQueue = nullptr;

        g_pd3dSrvDescHeapAlloc.Destroy();

        _dx12Device = false;
        _isInited = false;
    }
}

static void CreateRenderTargetDx11(IDXGISwapChain* pSwapChain)
{
    ID3D11Texture2D* pBackBuffer = NULL;
    pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));

    if (pBackBuffer)
    {
        DXGI_SWAP_CHAIN_DESC sd;
        pSwapChain->GetDesc(&sd);

        D3D11_RENDER_TARGET_VIEW_DESC desc = {};
        desc.Format = static_cast<DXGI_FORMAT>(GetCorrectDXGIFormat(sd.BufferDesc.Format));
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, &desc, &g_pd3dRenderTarget);
        pBackBuffer->Release();
    }
}

static void CleanupRenderTargetDx11(bool shutDown)
{
    if (!_isInited || !_dx11Device || State::Instance().isShuttingDown)
        return;

    if (!shutDown)
        LOG_FUNC();

    SAFE_RELEASE(g_pd3dRenderTarget);

    if (g_pd3dDevice != nullptr)
        g_pd3dDevice = nullptr;

    _dx11Device = false;
    _isInited = false;
}

static void RenderImGui_DX11(IDXGISwapChain* pSwapChain)
{
    bool drawMenu = false;

    do
    {
        if (!MenuOverlayBase::IsInited())
            break;

        // Draw only when menu activated
        // if (!MenuOverlayBase::IsVisible())
        //    break;

        if (!_dx11Device || g_pd3dDevice == nullptr)
            break;

        drawMenu = true;

    } while (false);

    if (!drawMenu)
    {
        MenuOverlayBase::HideMenu();
        return;
    }

    LOG_FUNC();

    ImGuiIO& io = ImGui::GetIO();
    (void) io;

    // The game can recreate its device on the same window
    if (IsRendererBackend("imgui_impl_dx11") && g_pd3dBackendDevice != g_pd3dDevice)
        ImGui_ImplDX11_Shutdown(false);

    if (io.BackendRendererUserData == nullptr)
    {
        if (pSwapChain->GetDevice(IID_PPV_ARGS(&g_pd3dDevice)) == S_OK)
        {
            g_pd3dDevice->Release();
            g_pd3dDevice->GetImmediateContext(&g_pd3dDeviceContext);
            g_pd3dDeviceContext->Release();
            if (ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext))
                g_pd3dBackendDevice = g_pd3dDevice;
        }
    }

    if (_isInited)
    {
        if (!g_pd3dRenderTarget)
            CreateRenderTargetDx11(pSwapChain);

        if (ImGui::GetCurrentContext() && g_pd3dRenderTarget)
        {
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();

            if (MenuOverlayBase::RenderMenu())
            {
                ImGui::Render();

                ID3D11RenderTargetView* gameRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
                ID3D11DepthStencilView* gameDsv = nullptr;
                g_pd3dDeviceContext->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, gameRtvs, &gameDsv);

                g_pd3dDeviceContext->OMSetRenderTargets(1, &g_pd3dRenderTarget, NULL);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

                UINT gameRtvCount = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
                while (gameRtvCount > 1 && gameRtvs[gameRtvCount - 1] == nullptr)
                    gameRtvCount--;

                g_pd3dDeviceContext->OMSetRenderTargets(gameRtvCount, gameRtvs, gameDsv);

                for (auto rtv : gameRtvs)
                {
                    if (rtv != nullptr)
                        rtv->Release();
                }

                if (gameDsv != nullptr)
                    gameDsv->Release();
            }
        }
    }
}

static void RenderImGui_DX12(IDXGISwapChain* pSwapChainPlain)
{
    bool drawMenu = false;
    IDXGISwapChain3* pSwapChain = nullptr;

    do
    {
        if (pSwapChainPlain->QueryInterface(IID_PPV_ARGS(&pSwapChain)) != S_OK || pSwapChain == nullptr)
            return;

        if (!MenuOverlayBase::IsInited())
            break;

        // Draw only when menu activated
        // if (!MenuOverlayBase::IsVisible())
        //    break;

        if (!_dx12Device || currentSCCommandQueue == nullptr || g_pd3dDeviceParam == nullptr)
            break;

        drawMenu = true;

    } while (false);

    if (!drawMenu)
    {
        MenuOverlayBase::HideMenu();
        auto releaseResult = pSwapChain->Release();
        return;
    }

    LOG_FUNC();

    // Get device from swapchain
    ID3D12Device* device = g_pd3dDeviceParam;

    ImGuiIO& io = ImGui::GetIO();
    (void) io;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    // Generate ImGui resources
    if (!io.BackendRendererUserData && currentSCCommandQueue != nullptr)
    {
        LOG_DEBUG("ImGui::GetIO().BackendRendererUserData == nullptr");

        HRESULT result;

        {
            D3D12_DESCRIPTOR_HEAP_DESC desc = {};
            desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            desc.NumDescriptors = NUM_BACK_BUFFERS;
            desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
            desc.NodeMask = 1;

            {
                ScopedSkipHeapCapture skipHeapCapture {};
                result = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_pd3dRtvDescHeap));
            }

            if (result != S_OK)
            {
                LOG_ERROR("CreateDescriptorHeap(g_pd3dRtvDescHeap): {0:X}", (unsigned long) result);
                MenuOverlayBase::HideMenu();
                CleanupRenderTargetDx12(true);
                pSwapChain->Release();
                return;
            }

            SIZE_T rtvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = g_pd3dRtvDescHeap->GetCPUDescriptorHandleForHeapStart();

            for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
            {
                g_mainRenderTargetDescriptor[i] = rtvHandle;
                rtvHandle.ptr += rtvDescriptorSize;
            }
        }

        {
            D3D12_DESCRIPTOR_HEAP_DESC desc = {};
            desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            desc.NumDescriptors = SRV_HEAP_SIZE;
            desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;

            {
                ScopedSkipHeapCapture skipHeapCapture {};
                result = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_pd3dSrvDescHeap));
            }

            if (result != S_OK)
            {
                LOG_ERROR("CreateDescriptorHeap(g_pd3dSrvDescHeap): {0:X}", (unsigned long) result);
                MenuOverlayBase::HideMenu();
                CleanupRenderTargetDx12(true);
                pSwapChain->Release();
                return;
            }

            g_pd3dSrvDescHeapAlloc.Create(device, g_pd3dSrvDescHeap);
        }

        for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
        {
            result =
                device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_commandAllocators[i]));

            if (result != S_OK)
            {
                LOG_ERROR("CreateCommandAllocator[{0}]: {1:X}", i, (unsigned long) result);
                MenuOverlayBase::HideMenu();
                CleanupRenderTargetDx12(true);
                pSwapChain->Release();
                return;
            }
        }

        result = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_commandAllocators[0], NULL,
                                           IID_PPV_ARGS(&g_pd3dCommandList));
        if (result != S_OK)
        {
            LOG_ERROR("CreateCommandList: {0:X}", (unsigned long) result);
            MenuOverlayBase::HideMenu();
            CleanupRenderTargetDx12(true);
            pSwapChain->Release();
            return;
        }

        result = g_pd3dCommandList->Close();
        if (result != S_OK)
        {
            LOG_ERROR("g_pd3dCommandList->Close: {0:X}", (unsigned long) result);
            MenuOverlayBase::HideMenu();
            CleanupRenderTargetDx12(false);
            pSwapChain->Release();
            return;
        }

        result = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_menuFence));
        g_menuFenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (result != S_OK || g_menuFenceEvent == nullptr)
        {
            LOG_ERROR("CreateFence: {0:X}, event: {1:X}", (unsigned long) result, (size_t) g_menuFenceEvent);
            MenuOverlayBase::HideMenu();
            CleanupRenderTargetDx12(true);
            pSwapChain->Release();
            return;
        }

        g_menuFence->SetName(L"MenuFence");
        g_menuFenceValue = 0;
        std::memset(g_allocatorFenceValues, 0, sizeof(g_allocatorFenceValues));
        g_menuSlot = 0;

        DXGI_SWAP_CHAIN_DESC scDesc;
        pSwapChain->GetDesc(&scDesc);

        ImGui_ImplDX12_InitInfo initInfo {};
        initInfo.Device = device;
        initInfo.CommandQueue = (ID3D12CommandQueue*) currentSCCommandQueue;
        initInfo.NumFramesInFlight = NUM_BACK_BUFFERS;
        initInfo.RTVFormat = static_cast<DXGI_FORMAT>(GetCorrectDXGIFormat(scDesc.BufferDesc.Format));
        initInfo.DSVFormat = DXGI_FORMAT_UNKNOWN;
        initInfo.SrvDescriptorHeap = g_pd3dSrvDescHeap;
        initInfo.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu_handle,
                                           D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu_handle)
        { return g_pd3dSrvDescHeapAlloc.Alloc(out_cpu_handle, out_gpu_handle); };
        initInfo.SrvDescriptorFreeFn =
            [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle, D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle)
        { return g_pd3dSrvDescHeapAlloc.Free(cpu_handle, gpu_handle); };

        ImGui_ImplDX12_Init(&initInfo);

        pSwapChain->Release();
        return;
    }

    if (_isInited && currentSCCommandQueue != nullptr)
    {
        // Generate render targets
        if (!g_mainRenderTargetResource[0])
        {
            CreateRenderTargetDx12(device, pSwapChain);
            pSwapChain->Release();
            return;
        }

        // If everything is ready render the frame
        if (ImGui::GetCurrentContext() && g_mainRenderTargetResource[0])
        {
            _showRenderImGuiDebugOnce = true;

            UINT backBufferIdx = pSwapChain->GetCurrentBackBufferIndex();
            if (backBufferIdx >= NUM_BACK_BUFFERS || g_mainRenderTargetResource[backBufferIdx] == nullptr)
            {
                pSwapChain->Release();
                return;
            }

            ImGui_ImplDX12_NewFrame();

            if (MenuOverlayBase::RenderMenu())
            {
                ImGui::Render();

                if (g_commandAllocators[g_menuSlot] == nullptr)
                {
                    pSwapChain->Release();
                    return;
                }
                ID3D12CommandAllocator* commandAllocator = g_commandAllocators[g_menuSlot];

                // Previous command list recorded with this allocator might still be executing
                const UINT64 waitValue = g_allocatorFenceValues[g_menuSlot];
                if (g_menuFence != nullptr && g_menuFence->GetCompletedValue() < waitValue)
                {
                    DWORD waitResult = WAIT_FAILED;

                    if (g_menuFenceEvent != nullptr && g_menuFence->SetEventOnCompletion(waitValue, g_menuFenceEvent) == S_OK)
                        waitResult = WaitForSingleObject(g_menuFenceEvent, 2000);

                    if (waitResult != WAIT_OBJECT_0)
                    {
                        LOG_ERROR("Menu fence wait failed: {:X}", waitResult);
                        pSwapChain->Release();
                        return;
                    }
                }

                auto result = commandAllocator->Reset();
                if (result != S_OK)
                {
                    LOG_ERROR("commandAllocator->Reset: {0:X}", (unsigned long) result);
                    CleanupRenderTargetDx12(false);
                    pSwapChain->Release();
                    return;
                }

                D3D12_RESOURCE_BARRIER barrier = {};
                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
                barrier.Transition.pResource = g_mainRenderTargetResource[backBufferIdx];
                barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
                barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;

                result = g_pd3dCommandList->Reset(commandAllocator, nullptr);
                if (result != S_OK)
                {
                    LOG_ERROR("g_pd3dCommandList->Reset: {0:X}", (unsigned long) result);
                    pSwapChain->Release();
                    return;
                }

                g_pd3dCommandList->ResourceBarrier(1, &barrier);
                g_pd3dCommandList->OMSetRenderTargets(1, &g_mainRenderTargetDescriptor[backBufferIdx], FALSE, NULL);
                g_pd3dCommandList->SetDescriptorHeaps(1, &g_pd3dSrvDescHeap);

                ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_pd3dCommandList);

                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
                g_pd3dCommandList->ResourceBarrier(1, &barrier);

                result = g_pd3dCommandList->Close();
                if (result != S_OK)
                {
                    LOG_ERROR("g_pd3dCommandList->Close: {0:X}", (unsigned long) result);
                    CleanupRenderTargetDx12(true);
                    pSwapChain->Release();
                    return;
                }

                if (g_dx12CleanupInProgress.load(std::memory_order_acquire) || g_pd3dCommandList == nullptr ||
                    currentSCCommandQueue == nullptr)
                {
                    pSwapChain->Release();
                    return;
                }

                ID3D12CommandList* ppCommandLists[] = { g_pd3dCommandList };
                ((ID3D12CommandQueue*) currentSCCommandQueue)->ExecuteCommandLists(1, ppCommandLists);

                if (g_menuFence != nullptr)
                {
                    result = ((ID3D12CommandQueue*) currentSCCommandQueue)->Signal(g_menuFence, ++g_menuFenceValue);

                    if (result == S_OK)
                        g_allocatorFenceValues[g_menuSlot] = g_menuFenceValue;
                    else
                        LOG_ERROR("Menu fence Signal: {:X}", (unsigned long) result);
                }

                // The submitted list still uses this allocator, never reset it on the next draw
                g_menuSlot = (g_menuSlot + 1) % NUM_BACK_BUFFERS;
            }
        }
        else
        {
            if (_showRenderImGuiDebugOnce)
                LOG_INFO("!(ImGui::GetCurrentContext() && currentSCCommandQueue && g_mainRenderTargetResource[0])");

            MenuOverlayBase::HideMenu();
            _showRenderImGuiDebugOnce = false;
        }
    }

    pSwapChain->Release();
}

ID3D12GraphicsCommandList* MenuOverlayDx::MenuCommandList() { return g_pd3dCommandList; }

void MenuOverlayDx::CleanupRenderTarget(bool clearQueue, HWND hWnd)
{
    LOG_FUNC();

    // Signal async Present threads immediately to skip DX12 overlay submission while cleanup acquires the lock (PR #485)
    struct CleanupScope
    {
        bool prev = false;
        CleanupScope() { prev = g_dx12CleanupInProgress.exchange(true, std::memory_order_acq_rel); }
        ~CleanupScope() { g_dx12CleanupInProgress.store(prev, std::memory_order_release); }
    } cleanupScope;

    auto fg = State::Instance().currentFG;
    if (fg != nullptr && fg->FrameGenerationContext() != nullptr && fg->IsActive())
    {
        State::Instance().fgChanged = true;
        fg->UpdateTarget();
        fg->Deactivate();
    }

    std::lock_guard<std::recursive_mutex> lock(g_menuDxMutex);

    if (_dx11Device)
        CleanupRenderTargetDx11(false);
    else
        CleanupRenderTargetDx12(clearQueue);
}

void MenuOverlayDx::Present(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags,
                            const DXGI_PRESENT_PARAMETERS* pPresentParameters, IUnknown* pDevice, HWND hWnd, bool isUWP)
{
    State::Instance().presentCount.fetch_add(1, std::memory_order_relaxed);

    // ImGui and the DX11/DX12 overlay state are not reentrant or thread-safe (#71 / PR #485). Skip menu rendering on
    // nested/concurrent Presents or while async DX12 cleanup is in progress so the real Present never blocks or UAFs.
    if (t_inMenuDxPresent || g_dx12CleanupInProgress.load(std::memory_order_acquire))
        return;

    // Ignore hidden 1x1 dummy swapchains so they never steal menu owner focus (PR #486)
    if (pSwapChain != nullptr)
    {
        DXGI_SWAP_CHAIN_DESC scDesc {};
        if (SUCCEEDED(pSwapChain->GetDesc(&scDesc)) &&
            (scDesc.BufferDesc.Width <= 1 || scDesc.BufferDesc.Height <= 1))
            return;
    }

    std::unique_lock<std::recursive_mutex> menuLock(g_menuDxMutex, std::try_to_lock);
    if (!menuLock.owns_lock() || g_dx12CleanupInProgress.load(std::memory_order_acquire))
        return;

    t_inMenuDxPresent = true;
    g_dx12PresentInFlight.fetch_add(1, std::memory_order_acq_rel);
    struct PresentScope
    {
        ~PresentScope()
        {
            g_dx12PresentInFlight.fetch_sub(1, std::memory_order_release);
            t_inMenuDxPresent = false;
        }
    } presentScope;

    if (Config::Instance()->OverlayLockPrimaryWindow.value_or_default())
    {
        static HWND s_ownerHwnd = nullptr;
        static double s_lastOwnerPresentMs = 0.0;
        const double nowMs = Util::MillisecondsNow();
        const bool ownerAlive = s_ownerHwnd != nullptr && IsWindow(s_ownerHwnd);
        const auto decision =
            MenuWindowOwnerPolicy::Decide(s_ownerHwnd, hWnd, ownerAlive, nowMs - s_lastOwnerPresentMs);
        if (decision == MenuWindowOwnerPolicy::Decision::Skip)
            return;
        s_ownerHwnd = hWnd;
        s_lastOwnerPresentMs = nowMs;
    }

    if (!Config::Instance()->OverlayMenu.value_or_default())
    {
        MenuOverlayBase::Present();
        return;
    }

    LOG_DEBUG("");

    ID3D12CommandQueue* cq = nullptr;
    ID3D11Device* device = nullptr;
    ID3D12Device* device12 = nullptr;

    // try to obtain directx objects and find the path
    if (pDevice->QueryInterface(IID_PPV_ARGS(&device)) == S_OK)
    {
        if (!_dx11Device)
            LOG_DEBUG("D3D11Device captured");

        _dx11Device = true;
    }
    else if (pDevice->QueryInterface(IID_PPV_ARGS(&cq)) == S_OK)
    {
        if (!_dx12Device)
            LOG_DEBUG("D3D12CommandQueue captured");

        // pDevice isn't always the queue interface (seen on Optimus), only the queried pointer is
        if (!CheckForRealObject(__FUNCTION__, cq, &currentSCCommandQueue))
            currentSCCommandQueue = cq;

        if (((ID3D12CommandQueue*) currentSCCommandQueue)->GetDevice(IID_PPV_ARGS(&device12)) == S_OK)
        {
            if (!_dx12Device)
                LOG_DEBUG("D3D12Device captured");

            _dx12Device = true;
        }
    }

    // Process window handle changed, update base
    if (MenuOverlayBase::Handle() != hWnd)
    {
        LOG_DEBUG("Handle changed {:X} -> {:X}", (size_t) MenuOverlayBase::Handle(), (size_t) hWnd);

        if (MenuOverlayBase::IsInited())
        {
            if (IsRendererBackend("imgui_impl_dx11"))
                ImGui_ImplDX11_Shutdown(false);

            auto wasInited = _isInited;
            CleanupRenderTargetDx12(true);
            _isInited = wasInited;
            CleanupRenderTargetDx11(false);

            MenuOverlayBase::Shutdown();
        }

        MenuOverlayBase::Init(hWnd, isUWP);

        _isInited = false;
    }

    // Init
    if (!_isInited)
    {
        if (_dx11Device)
        {
            CleanupRenderTargetDx11(false);

            g_pd3dDevice = device;

            CreateRenderTargetDx11(pSwapChain);
            MenuOverlayBase::Dx11Ready();
            _isInited = true;
        }
        else if (_dx12Device && (g_pd3dDeviceParam != nullptr || device12 != nullptr))
        {
            if (g_pd3dDeviceParam != nullptr && device12 == nullptr)
            {
                device12 = g_pd3dDeviceParam;
                device12->AddRef();
            }

            CleanupRenderTargetDx12(true);

            g_pd3dCommandQueue = cq;
            g_pd3dDeviceParam = device12;

            MenuOverlayBase::Dx12Ready();
            _isInited = true;
        }
    }

    {
        ScopedSkipHeapCapture skipHeapCapture {};

        // Render menu
        if (_dx11Device)
            RenderImGui_DX11(pSwapChain);
        else if (_dx12Device)
            RenderImGui_DX12(pSwapChain);
    }

    // release used objects
    if (cq != nullptr)
        cq->Release();

    if (device != nullptr)
        device->Release();

    if (device12 != nullptr)
        device12->Release();
}
