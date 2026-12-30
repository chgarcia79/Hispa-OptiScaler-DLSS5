#pragma once

#include <Config.h>
#include <reflex2/framewarp_engine.h>
#include <reflex2/math.h>
#include <sl.h>

#include <dxgi1_4.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Reflex2StreamlineAdapter
{

inline void DispatchSwapChainBeforePresent(reflex2::FrameWarpEngine& eng, IDXGISwapChain* pSwapChain,
                                           ID3D12CommandQueue* cq, uint32_t frameId) noexcept
{
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(pSwapChain->QueryInterface(IID_PPV_ARGS(&sc3))) && sc3)
    {
        ID3D12Resource* bb = nullptr;
        if (SUCCEEDED(sc3->GetBuffer(sc3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&bb))) && bb)
        {
            eng.onBeforePresent(cq, bb, frameId);
            bb->Release();
        }
        sc3->Release();
    }
}

inline void SyncConfigToEngine(reflex2::FrameWarpEngine& eng) noexcept
{
    const auto* c = Config::Instance();
    reflex2::WarpConfig wc {};
    wc.enabled = c->Reflex2Enabled.value_or_default();
    const int camSrc = std::clamp(c->Reflex2CameraSource.value_or_default(), 0, 2);
    wc.cameraSource = camSrc == 1 ? reflex2::CameraSourceMode::Streamline
                    : camSrc == 2 ? reflex2::CameraSourceMode::Universal
                                  : reflex2::CameraSourceMode::Auto;
    wc.drawAhead = std::clamp(c->Reflex2DrawAhead.value_or_default(), 0.0f, 1.0f);
    wc.gunMaskDistanceMeters = std::clamp(c->Reflex2FirstPersonGunMaskMeters.value_or_default(), 0.0f, 2.0f);
    wc.thirdPersonCharMask = c->Reflex2ThirdPersonCharMask.value_or_default();
    wc.autoStaticHud = c->Reflex2AutoStaticHud.value_or_default();
    wc.mirrorEdgePadPx = static_cast<uint32_t>(std::clamp(c->Reflex2MirrorEdgePadPx.value_or_default(), 0, 128) & ~7);
    const int tm = std::clamp(c->Reflex2FgTimingMode.value_or_default(), 0, 2);
    wc.fgTimingMode = tm == 1 ? reflex2::FgTimingMode::Original
                    : tm == 2 ? reflex2::FgTimingMode::Spaced
                              : reflex2::FgTimingMode::Auto;
    wc.useHudless = c->Reflex2UseHudless.value_or_default();
    wc.latencyReduction = std::clamp(c->Reflex2LatencyReduction.value_or_default(), 0.0f, 1.0f);
    wc.inputDelayMs = std::clamp(c->Reflex2InputDelayMs.value_or_default(), 0.0f, 30.0f);
    wc.maxAngleDeg = std::clamp(c->Reflex2MaxAngleDeg.value_or_default(), 2.0f, 30.0f);
    wc.edgeBlur = c->Reflex2EdgeBlur.value_or_default();
    wc.edgeBlurStrength = std::clamp(c->Reflex2EdgeBlurStrength.value_or_default(), 0.1f, 1.5f);
    wc.overscanZoomIn = std::clamp(c->Reflex2OverscanZoomIn.value_or_default(), 0.0f, 0.15f);
    wc.autoSensitivity = c->Reflex2AutoSensitivity.value_or_default();
    wc.skipWhenCameraStill = c->Reflex2SkipWhenCameraStill.value_or_default();
    eng.setConfig(wc);
}

inline void ForwardConstants(reflex2::FrameWarpEngine& eng, const sl::Constants& v, uint32_t frameId) noexcept
{
    auto finite3 = [](const sl::float3& f) { return std::isfinite(f.x) && std::isfinite(f.y) && std::isfinite(f.z); };
    if (!finite3(v.cameraRight) || !finite3(v.cameraUp) || !finite3(v.cameraFwd) || !finite3(v.cameraPos))
        return;

    reflex2::CameraConstants cam {};
    cam.right = { v.cameraRight.x, v.cameraRight.y, v.cameraRight.z };
    cam.up = { v.cameraUp.x, v.cameraUp.y, v.cameraUp.z };
    cam.fwd = { v.cameraFwd.x, v.cameraFwd.y, v.cameraFwd.z };
    cam.pos = { v.cameraPos.x, v.cameraPos.y, v.cameraPos.z };
    if (reflex2::math::vec3Length(cam.fwd) < 0.1f || reflex2::math::vec3Length(cam.right) < 0.1f ||
        reflex2::math::vec3Length(cam.up) < 0.1f)
        return;

    std::memcpy(cam.viewToClip.m, &v.cameraViewToClip[0].x, sizeof(float) * 16);
    std::memcpy(cam.clipToView.m, &v.clipToCameraView[0].x, sizeof(float) * 16);
    if (!std::isfinite(cam.viewToClip.m[0]) || !std::isfinite(cam.viewToClip.m[5]) ||
        std::fabs(cam.viewToClip.m[0]) < 1e-5f || std::fabs(cam.viewToClip.m[5]) < 1e-5f)
        return;

    cam.worldToView = reflex2::math::buildWorldToView(cam.pos, cam.right, cam.up, cam.fwd);
    cam.nearPlane = v.cameraNear;
    cam.farPlane = v.cameraFar;
    cam.fovYRad = v.cameraFOV;
    cam.aspectRatio = v.cameraAspectRatio;
    cam.depthInverted = (v.depthInverted == sl::Boolean::eInvalid) ? true : (v.depthInverted == sl::Boolean::eTrue);
    cam.frameId = frameId;
    cam.valid = true;
    eng.onStreamlineConstants(cam);
}

inline void ForwardTags(reflex2::FrameWarpEngine& eng, const sl::ResourceTag* tags, uint32_t numTags, uint32_t frameId,
                        ID3D12GraphicsCommandList* cmdList) noexcept
{
    ID3D12Resource *depth = nullptr, *hudless = nullptr;
    uint32_t dw = 0, dh = 0, ds = 0, dl = 0, hw = 0, hh = 0, hs = 0, hl = 0;
    for (uint32_t i = 0; i < numTags; ++i)
    {
        if (!tags[i].resource || !tags[i].resource->native)
            continue;
        auto* res = reinterpret_cast<ID3D12Resource*>(tags[i].resource->native);
        const auto desc = res->GetDesc();
        const uint32_t st = (tags[i].resource->state != UINT_MAX) ? tags[i].resource->state : 0u;
        if (tags[i].type == sl::kBufferTypeDepth)
        {
            depth = res;
            dw = tags[i].extent.width ? tags[i].extent.width : static_cast<uint32_t>(desc.Width);
            dh = tags[i].extent.height ? tags[i].extent.height : desc.Height;
            ds = st;
            dl = static_cast<uint32_t>(tags[i].lifecycle);
        }
        else if (tags[i].type == sl::kBufferTypeHUDLessColor)
        {
            hudless = res;
            hw = tags[i].extent.width ? tags[i].extent.width : static_cast<uint32_t>(desc.Width);
            hh = tags[i].extent.height ? tags[i].extent.height : desc.Height;
            hs = st;
            hl = static_cast<uint32_t>(tags[i].lifecycle);
        }
    }
    if (depth || hudless)
        eng.onStreamlineResources(depth, dw, dh, hudless, hw, hh, ds, hs, frameId, cmdList, dl, hl);
}

} // namespace Reflex2StreamlineAdapter
