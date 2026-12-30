#include "pch.h"
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "reflex2/latewarp_ngx.h"

#include <cstdio>
#include <cstring>
#include <filesystem>

namespace reflex2
{

namespace
{

constexpr uint32_t kNgxSuccess = 0x1u;
constexpr uint32_t kMaxConsecutiveEvalFailures = 3u;

bool ngxSucceeded(uint32_t r) { return (r & 0xF0000000u) != 0xB0000000u && r >= kNgxSuccess; }

bool isPermanentCapabilityError(uint32_t r)
{
    // NVSDK_NGX_Result_FAIL_FeatureNotSupported / FeatureNotFound / OutOfDate / Denied / NotImplemented
    return r == 0xBAD00001u || r == 0xBAD00004u || r == 0xBAD0000Cu || r == 0xBAD00011u || r == 0xBAD00012u;
}

} // namespace

LatewarpSession::~LatewarpSession() { shutdown(); }

bool LatewarpSession::checkResult(uint32_t result, const char* what)
{
    lastResult_ = result;
    if (ngxSucceeded(result))
        return true;

    char buf[160] {};
    std::snprintf(buf, sizeof(buf), "%s failed (0x%08X)", what, result);
    status_ = buf;
    return false;
}

void LatewarpSession::setSubrect(const char* key, uint32_t w, uint32_t h)
{
    char name[128] {};
    std::snprintf(name, sizeof(name), "%s.Subrect.Base.X", key);
    callbacks_.setUInt(callbacks_.userContext, params_, name, 0u);
    std::snprintf(name, sizeof(name), "%s.Subrect.Base.Y", key);
    callbacks_.setUInt(callbacks_.userContext, params_, name, 0u);
    std::snprintf(name, sizeof(name), "%s.Subrect.Width", key);
    callbacks_.setUInt(callbacks_.userContext, params_, name, w);
    std::snprintf(name, sizeof(name), "%s.Subrect.Height", key);
    callbacks_.setUInt(callbacks_.userContext, params_, name, h);
}

void LatewarpSession::clearParamPointers()
{
    if (!params_)
        return;
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.Backbuffer", nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.HudlessColor", nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.UIColorAlpha", nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Depth", nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "MotionVectors", nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.NoWarpMask", nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Output", nullptr);
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.MatrixBuffer", nullptr);
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.WorldToViewMatrix", nullptr);
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.ViewToClipMatrix", nullptr);
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.PrevRenderedWorldToViewMatrix", nullptr);
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.PrevRenderedViewToClipMatrix", nullptr);
}

bool LatewarpSession::init(ID3D12Device* device, const NgxD3D12Callbacks& callbacks, const std::wstring& featureDir,
                           const std::wstring& logDir)
{
    if (tried_)
        return supported_;

    tried_ = true;
    device_ = device;
    callbacks_ = callbacks;

    if (!device_ || !callbacks_.isComplete())
    {
        status_ = "invalid device or incomplete NGX callbacks";
        return false;
    }

    if (!featureDir.empty())
    {
        std::error_code ec;
        const auto dllPath = std::filesystem::path(featureDir) / L"nvngx_latewarp.dll";
        if (!std::filesystem::is_regular_file(dllPath, ec))
        {
            status_ = "nvngx_latewarp.dll not found";
            return false;
        }
    }

    if (!logDir.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(logDir, ec);
    }

    if (callbacks_.init)
    {
        const uint32_t r =
            callbacks_.init(callbacks_.userContext, device_, featureDir.empty() ? nullptr : featureDir.c_str(),
                            logDir.empty() ? nullptr : logDir.c_str());
        if (!checkResult(r, "NGX init"))
            return false;
    }

    if (!checkResult(callbacks_.allocateParams(callbacks_.userContext, &params_), "allocate parameters") || !params_)
    {
        params_ = nullptr;
        return false;
    }

    supported_ = true;
    status_ = "ready";
    return true;
}

void LatewarpSession::releaseFeature()
{
    if (feature_ && callbacks_.releaseFeature)
    {
        callbacks_.releaseFeature(callbacks_.userContext, feature_);
        feature_ = nullptr;
    }
    width_ = 0;
    height_ = 0;
    format_ = 0;
}

void LatewarpSession::shutdown()
{
    releaseFeature();
    if (params_ && callbacks_.destroyParams)
    {
        callbacks_.destroyParams(callbacks_.userContext, params_);
        params_ = nullptr;
    }
    // Intentionally never shuts down the host's NGX runtime so Streamline / DLSS features stay intact.
    device_ = nullptr;
    consecutiveCreateFailures_ = 0;
    consecutiveEvalFailures_ = 0;
    createRetryDelayFrames_ = 0;
    lastFailedWidth_ = 0;
    lastFailedHeight_ = 0;
    lastFailedFormat_ = 0;
    everCreated_ = false;
    supported_ = false;
    tried_ = false;
    status_ = "not initialised";
}

bool LatewarpSession::evaluate(ID3D12GraphicsCommandList* cmdList, const LatewarpInputs& in)
{
    if (!supported_ || !cmdList || !params_)
        return false;

    if (!in.colour || !in.depth || !in.output || in.width == 0 || in.height == 0 || !in.renderedWorldToView ||
        !in.renderedViewToClip || !in.targetWorldToView || !in.targetViewToClip)
    {
        status_ = "missing required Latewarp inputs";
        return false;
    }

    if (!feature_ || width_ != in.width || height_ != in.height || format_ != in.dxgiFormat)
    {
        if (!feature_ && createRetryDelayFrames_ > 0u && in.width == lastFailedWidth_ &&
            in.height == lastFailedHeight_ && in.dxgiFormat == lastFailedFormat_)
        {
            --createRetryDelayFrames_;
            return false;
        }

        releaseFeature();
        clearParamPointers();
        callbacks_.setUInt(callbacks_.userContext, params_, "Latewarp.Output.Width", in.width);
        callbacks_.setUInt(callbacks_.userContext, params_, "Latewarp.Output.Height", in.height);
        const uint32_t createRes =
            callbacks_.createFeature(callbacks_.userContext, cmdList, kNgxFeatureLatewarp, params_, &feature_);
        if (!checkResult(createRes, "create Latewarp feature") || !feature_)
        {
            if (ngxSucceeded(createRes) && !feature_)
                status_ = "create Latewarp feature returned null handle";
            feature_ = nullptr;
            if (!everCreated_ && isPermanentCapabilityError(createRes))
            {
                supported_ = false;
            }
            else
            {
                ++consecutiveCreateFailures_;
                const uint32_t shift = (consecutiveCreateFailures_ > 6u) ? 6u : (consecutiveCreateFailures_ - 1u);
                const uint32_t backoff = 1u << shift;
                createRetryDelayFrames_ = (backoff > 60u) ? 60u : backoff;
                lastFailedWidth_ = in.width;
                lastFailedHeight_ = in.height;
                lastFailedFormat_ = in.dxgiFormat;
            }
            return false;
        }
        width_ = in.width;
        height_ = in.height;
        format_ = in.dxgiFormat;
        everCreated_ = true;
        consecutiveEvalFailures_ = 0;
        createRetryDelayFrames_ = 0;
        lastFailedWidth_ = 0;
        lastFailedHeight_ = 0;
        lastFailedFormat_ = 0;
    }

    const bool hasHudPair = (in.backbuffer != nullptr && in.uiColorAlpha != nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.Backbuffer",
                           hasHudPair ? in.backbuffer : nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.HudlessColor", in.colour);
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.UIColorAlpha",
                           hasHudPair ? in.uiColorAlpha : nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Depth", in.depth);
    callbacks_.setResource(callbacks_.userContext, params_, "MotionVectors", nullptr);
    callbacks_.setResource(callbacks_.userContext, params_, "Latewarp.NoWarpMask", in.noWarpMask);
    callbacks_.setResource(callbacks_.userContext, params_, "Output", in.output);

    setSubrect("Latewarp.HudlessColor", in.width, in.height);
    setSubrect("Latewarp.Depth", in.depthWidth ? in.depthWidth : in.width, in.depthHeight ? in.depthHeight : in.height);
    setSubrect("Latewarp.Output", in.width, in.height);
    setSubrect("Latewarp.Backbuffer", hasHudPair ? in.width : 0u, hasHudPair ? in.height : 0u);
    setSubrect("Latewarp.UIColorAlpha", hasHudPair ? in.width : 0u, hasHudPair ? in.height : 0u);
    setSubrect("Latewarp.NoWarpMask", in.noWarpMask ? in.maskWidth : 0u, in.noWarpMask ? in.maskHeight : 0u);

    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.MatrixBuffer",
                          static_cast<void*>(in.matrixBuffer));

    std::memcpy(mats_[0], in.targetWorldToView, sizeof(float) * 16);
    std::memcpy(mats_[1], in.targetViewToClip, sizeof(float) * 16);
    std::memcpy(mats_[2], in.renderedWorldToView, sizeof(float) * 16);
    std::memcpy(mats_[3], in.renderedViewToClip, sizeof(float) * 16);

    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.WorldToViewMatrix", static_cast<void*>(mats_[0]));
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.ViewToClipMatrix", static_cast<void*>(mats_[1]));
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.PrevRenderedWorldToViewMatrix",
                          static_cast<void*>(mats_[2]));
    callbacks_.setVoidPtr(callbacks_.userContext, params_, "Latewarp.PrevRenderedViewToClipMatrix",
                          static_cast<void*>(mats_[3]));

    callbacks_.setUInt(callbacks_.userContext, params_, "Latewarp.DepthInverted", in.depthInverted ? 1u : 0u);
    callbacks_.setUInt(callbacks_.userContext, params_, "Latewarp.EvalFlags", 0u);
    callbacks_.setUInt(callbacks_.userContext, params_, "Latewarp.UsePremultiplyUIAlpha", 0u);
    callbacks_.setUInt(callbacks_.userContext, params_, "Latewarp.IsRenderedFrame", 0u);
    callbacks_.setUInt(callbacks_.userContext, params_, "Latewarp.FrameID", ++frameId_);

    const uint32_t evalRes = callbacks_.evaluateFeature(callbacks_.userContext, cmdList, feature_, params_);
    if (!checkResult(evalRes, "evaluate Latewarp feature"))
    {
        if (!isPermanentCapabilityError(evalRes))
        {
            ++consecutiveEvalFailures_;
            if (consecutiveEvalFailures_ >= kMaxConsecutiveEvalFailures)
            {
                const uint32_t failW = in.width;
                const uint32_t failH = in.height;
                const uint32_t failFmt = in.dxgiFormat;
                releaseFeature();
                consecutiveEvalFailures_ = 0;
                ++consecutiveCreateFailures_;
                const uint32_t shift = (consecutiveCreateFailures_ > 6u) ? 6u : (consecutiveCreateFailures_ - 1u);
                const uint32_t backoff = 1u << shift;
                createRetryDelayFrames_ = (backoff > 60u) ? 60u : backoff;
                lastFailedWidth_ = failW;
                lastFailedHeight_ = failH;
                lastFailedFormat_ = failFmt;
            }
        }
        else
        {
            consecutiveEvalFailures_ = 0;
        }
        return false;
    }

    consecutiveCreateFailures_ = 0;
    consecutiveEvalFailures_ = 0;
    status_ = "active";
    return true;
}

} // namespace reflex2
