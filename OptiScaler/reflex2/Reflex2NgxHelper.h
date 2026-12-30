#pragma once

#include <Util.h>
#include <low_latency/Reflex2ExternalPolicy.h>
#include <proxies/KernelBase_Proxy.h>
#include <proxies/NVNGX_Proxy.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_params.h>
#include <reflex2/latewarp_ngx.h>

#include <cstdint>
#include <string>

namespace Reflex2NgxHelper
{

inline bool ProbeLatewarpDll(std::wstring& outDir) noexcept
{
    try
    {
        for (const std::wstring dir :
             { Util::ExePath().parent_path().wstring(), Util::DllPath().parent_path().wstring() })
        {
            if (Reflex2ExternalPolicy::HasLatewarpDllInDir(dir))
            {
                outDir = dir;
                return true;
            }
        }
    }
    catch (...)
    {
    }
    outDir.clear();
    return false;
}

// Reuses host NGX D3D12 entry points; intentionally never calls NVSDK_NGX_D3D12_Shutdown*.
struct NgxSharedBindings
{
    PFN_D3D12_AllocateParameters allocParams = nullptr;
    PFN_D3D12_DestroyParameters destroyParams = nullptr;
    PFN_D3D12_CreateFeature createFeature = nullptr;
    PFN_D3D12_EvaluateFeature evaluateFeature = nullptr;
    PFN_D3D12_ReleaseFeature releaseFeature = nullptr;

    void Reset() noexcept { *this = {}; }

    bool ResolveFromHost() noexcept
    {
        if (!NVNGXProxy::IsDx12Inited())
            return false;
        allocParams = NVNGXProxy::D3D12_AllocateParameters();
        destroyParams = NVNGXProxy::D3D12_DestroyParameters();
        createFeature = NVNGXProxy::D3D12_CreateFeature();
        evaluateFeature = NVNGXProxy::D3D12_EvaluateFeature();
        releaseFeature = NVNGXProxy::D3D12_ReleaseFeature();

        if (HMODULE mod = NVNGXProxy::NVNGXModule(); mod != nullptr)
        {
            auto gp = KernelBaseProxy::GetProcAddress_();
            if (!allocParams)
                allocParams = reinterpret_cast<PFN_D3D12_AllocateParameters>(gp(mod, "NVSDK_NGX_D3D12_AllocateParameters"));
            if (!destroyParams)
                destroyParams = reinterpret_cast<PFN_D3D12_DestroyParameters>(gp(mod, "NVSDK_NGX_D3D12_DestroyParameters"));
            if (!createFeature)
                createFeature = reinterpret_cast<PFN_D3D12_CreateFeature>(gp(mod, "NVSDK_NGX_D3D12_CreateFeature"));
            if (!evaluateFeature)
                evaluateFeature = reinterpret_cast<PFN_D3D12_EvaluateFeature>(gp(mod, "NVSDK_NGX_D3D12_EvaluateFeature"));
            if (!releaseFeature)
                releaseFeature = reinterpret_cast<PFN_D3D12_ReleaseFeature>(gp(mod, "NVSDK_NGX_D3D12_ReleaseFeature"));
        }
        return allocParams && createFeature && evaluateFeature && releaseFeature;
    }

    static uint32_t InitCb(void*, ID3D12Device*, const wchar_t*, const wchar_t*)
    {
        return static_cast<uint32_t>(NVNGXProxy::IsDx12Inited() ? NVSDK_NGX_Result_Success : NVSDK_NGX_Result_Fail);
    }
    static uint32_t AllocCb(void* ctx, reflex2::LatewarpParams** outP)
    {
        auto* s = static_cast<NgxSharedBindings*>(ctx);
        NVSDK_NGX_Parameter* p = nullptr;
        const auto r = s->allocParams ? s->allocParams(&p) : NVSDK_NGX_Result_Fail;
        *outP = reinterpret_cast<reflex2::LatewarpParams*>(p);
        return static_cast<uint32_t>(r);
    }
    static uint32_t DestroyCb(void* ctx, reflex2::LatewarpParams* p)
    {
        auto* s = static_cast<NgxSharedBindings*>(ctx);
        return (!s->destroyParams || !p)
                   ? static_cast<uint32_t>(NVSDK_NGX_Result_Success)
                   : static_cast<uint32_t>(s->destroyParams(reinterpret_cast<NVSDK_NGX_Parameter*>(p)));
    }
    static uint32_t CreateCb(void* ctx, ID3D12GraphicsCommandList* cl, uint32_t fid, reflex2::LatewarpParams* p,
                             reflex2::LatewarpHandle** outH)
    {
        auto* s = static_cast<NgxSharedBindings*>(ctx);
        NVSDK_NGX_Handle* h = nullptr;
        const auto r = s->createFeature ? s->createFeature(cl, static_cast<NVSDK_NGX_Feature>(fid),
                                                           reinterpret_cast<NVSDK_NGX_Parameter*>(p), &h)
                                        : NVSDK_NGX_Result_Fail;
        *outH = reinterpret_cast<reflex2::LatewarpHandle*>(h);
        return static_cast<uint32_t>(r);
    }
    static uint32_t EvalCb(void* ctx, ID3D12GraphicsCommandList* cl, reflex2::LatewarpHandle* h,
                           reflex2::LatewarpParams* p)
    {
        auto* s = static_cast<NgxSharedBindings*>(ctx);
        return s->evaluateFeature
                   ? static_cast<uint32_t>(s->evaluateFeature(cl, reinterpret_cast<const NVSDK_NGX_Handle*>(h),
                                                              reinterpret_cast<const NVSDK_NGX_Parameter*>(p), nullptr))
                   : static_cast<uint32_t>(NVSDK_NGX_Result_Fail);
    }
    static uint32_t ReleaseCb(void* ctx, reflex2::LatewarpHandle* h)
    {
        auto* s = static_cast<NgxSharedBindings*>(ctx);
        return (!s->releaseFeature || !h)
                   ? static_cast<uint32_t>(NVSDK_NGX_Result_Success)
                   : static_cast<uint32_t>(s->releaseFeature(reinterpret_cast<NVSDK_NGX_Handle*>(h)));
    }
    static void SetUIntCb(void*, reflex2::LatewarpParams* p, const char* k, uint32_t v)
    {
        if (p) reinterpret_cast<NVSDK_NGX_Parameter*>(p)->Set(k, v);
    }
    static void SetVoidCb(void*, reflex2::LatewarpParams* p, const char* k, void* v)
    {
        if (p) reinterpret_cast<NVSDK_NGX_Parameter*>(p)->Set(k, v);
    }
    static void SetResCb(void*, reflex2::LatewarpParams* p, const char* k, ID3D12Resource* r)
    {
        if (p) reinterpret_cast<NVSDK_NGX_Parameter*>(p)->Set(k, r);
    }

    reflex2::NgxD3D12Callbacks MakeCallbacks() noexcept
    {
        return { this, InitCb, AllocCb, DestroyCb, CreateCb, EvalCb, ReleaseCb, SetUIntCb, SetVoidCb, SetResCb };
    }
};

} // namespace Reflex2NgxHelper
