#pragma once

#include <cstdint>
#include <string>

#ifdef _WIN32
#include <d3d12.h>
#else
struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
#endif

namespace reflex2
{

// NGX Feature ID for NVIDIA Reflex 2 Frame Warp (nvngx_latewarp.dll).
constexpr uint32_t kNgxFeatureLatewarp = 15u; // NVSDK_NGX_Feature_Reserved15

struct LatewarpParams;
struct LatewarpHandle;

// Host-injected NGX D3D12 callbacks so OptiScaler can plug into its own NGX
// context and parameter interfaces without duplicating proprietary NGX SDK headers
// or fighting the game's Streamline NGX lifetime.
struct NgxD3D12Callbacks
{
    void* userContext = nullptr;

    uint32_t (*init)(void* ctx, ID3D12Device* device, const wchar_t* featureDir, const wchar_t* logDir) = nullptr;
    uint32_t (*allocateParams)(void* ctx, LatewarpParams** outParams) = nullptr;
    uint32_t (*destroyParams)(void* ctx, LatewarpParams* params) = nullptr;
    uint32_t (*createFeature)(void* ctx, ID3D12GraphicsCommandList* cmdList, uint32_t featureId, LatewarpParams* params,
                              LatewarpHandle** outHandle) = nullptr;
    uint32_t (*evaluateFeature)(void* ctx, ID3D12GraphicsCommandList* cmdList, LatewarpHandle* handle,
                                LatewarpParams* params) = nullptr;
    uint32_t (*releaseFeature)(void* ctx, LatewarpHandle* handle) = nullptr;

    void (*setUInt)(void* ctx, LatewarpParams* params, const char* key, uint32_t value) = nullptr;
    void (*setVoidPtr)(void* ctx, LatewarpParams* params, const char* key, void* value) = nullptr;
    void (*setResource)(void* ctx, LatewarpParams* params, const char* key, ID3D12Resource* resource) = nullptr;

    bool isComplete() const
    {
        return allocateParams != nullptr && createFeature != nullptr && evaluateFeature != nullptr &&
               releaseFeature != nullptr && setUInt != nullptr && setVoidPtr != nullptr && setResource != nullptr;
    }
};

struct LatewarpInputs
{
    // Source colour (HUD-less if backbuffer + uiColorAlpha are supplied, else full scene)
    // and depth must be in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE.
    // Output must be in D3D12_RESOURCE_STATE_UNORDERED_ACCESS.
    ID3D12Resource* colour = nullptr;
    ID3D12Resource* depth = nullptr;
    ID3D12Resource* output = nullptr;

    // Optional HUD preservation pair (only used when both are non-null).
    ID3D12Resource* backbuffer = nullptr;
    ID3D12Resource* uiColorAlpha = nullptr;
    ID3D12Resource* noWarpMask = nullptr;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t dxgiFormat = 0;
    uint32_t depthWidth = 0;
    uint32_t depthHeight = 0;
    uint32_t maskWidth = 0;
    uint32_t maskHeight = 0;
    bool depthInverted = true;

    const float* renderedWorldToView = nullptr;
    const float* renderedViewToClip = nullptr;
    const float* targetWorldToView = nullptr;
    const float* targetViewToClip = nullptr;

    // Optional 128-byte mapped upload buffer (Latewarp.MatrixBuffer).
    ID3D12Resource* matrixBuffer = nullptr;
};

class LatewarpSession
{
  public:
    ~LatewarpSession();

    bool init(ID3D12Device* device, const NgxD3D12Callbacks& callbacks, const std::wstring& featureDir,
              const std::wstring& logDir);
    bool evaluate(ID3D12GraphicsCommandList* cmdList, const LatewarpInputs& in);
    void releaseFeature();
    void shutdown();

    bool isReady() const { return supported_; }
    bool hasFeature() const { return feature_ != nullptr; }
    uint32_t lastResult() const { return lastResult_; }
    uint32_t outputWidth() const { return width_; }
    uint32_t outputHeight() const { return height_; }
    uint32_t outputFormat() const { return format_; }
    const std::string& status() const { return status_; }

  private:
    bool checkResult(uint32_t result, const char* what);
    void setSubrect(const char* key, uint32_t w, uint32_t h);
    void clearParamPointers();

    NgxD3D12Callbacks callbacks_ {};
    ID3D12Device* device_ = nullptr;
    LatewarpParams* params_ = nullptr;
    LatewarpHandle* feature_ = nullptr;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t format_ = 0;
    uint32_t frameId_ = 0;
    uint32_t lastResult_ = 0;
    uint32_t consecutiveCreateFailures_ = 0;
    uint32_t consecutiveEvalFailures_ = 0;
    uint32_t createRetryDelayFrames_ = 0;
    uint32_t lastFailedWidth_ = 0;
    uint32_t lastFailedHeight_ = 0;
    uint32_t lastFailedFormat_ = 0;
    bool everCreated_ = false;
    bool tried_ = false;
    bool supported_ = false;

    float mats_[4][16] {};
    std::string status_ = "not initialised";
};

} // namespace reflex2
