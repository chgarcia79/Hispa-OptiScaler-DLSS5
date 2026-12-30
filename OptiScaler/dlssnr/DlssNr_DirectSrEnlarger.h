#pragma once

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// Direct DLSS SR Enlargement planner with Martin Roberts R2 quasi-random sub-pixel micro-jitter
// for DLSS 5 Neural Rendering working-grid upscaling.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <string>
#include <string_view>

namespace DlssNr::DirectSrEnlarger
{

inline constexpr float kMinDirectSrScale = 0.34f;
inline constexpr float kDefaultSharpness = 0.65f;
inline constexpr float kDefaultNativeDetail = 0.25f;
inline constexpr uint64_t kR2FrameWrap = 16777216ull;

// NGX DLSS SR render presets (NVSDK_NGX_DLSS_Hint_Render_Preset_*)
inline constexpr unsigned kNoPrivateDlss = 0u;
inline constexpr unsigned kPresetCnnD = 4u;
inline constexpr unsigned kPresetCnnE = 5u;
inline constexpr unsigned kPresetTransformerK = 11u;

// Packed DLSS SR version as returned by NVSDK_NGX_GetSnippetVersion(). 0 = unknown.
constexpr uint32_t DlssVersion(unsigned major, unsigned minor, unsigned patch) noexcept
{
    return (major << 16) | (minor << 8) | patch;
}

// Measured & cautious availability table (janblade PR #504):
// NGX accepts a preset hint the loaded nvngx_dlss.dll lacks and silently runs another model.
// - 310.4+: CNN D absent except on measured 310.5.2 and 310.9.0; CNN E present on 310.5.2 and >= 310.6.0.
// - 3.7 .. <310: CNN D and E present, Transformer K absent.
// - <3.7: CNN D present, CNN E and Transformer K absent.
// - 0 (unreadable) or 310.0..310.3 (unmeasured early 310): treated as supporting requested preset.
constexpr bool PresetAvailable(uint32_t version, unsigned preset) noexcept
{
    if (version == 0u || (version >= DlssVersion(310, 0, 0) && version < DlssVersion(310, 4, 0)))
        return true;

    const bool transformerEra = version >= DlssVersion(310, 0, 0);
    if (preset == kPresetCnnD)
        return !transformerEra || version == DlssVersion(310, 5, 2) || version == DlssVersion(310, 9, 0);
    if (preset == kPresetCnnE)
        return !transformerEra ? (version >= DlssVersion(3, 7, 0))
                               : (version >= DlssVersion(310, 6, 0) || version == DlssVersion(310, 5, 2));
    if (preset == kPresetTransformerK)
        return transformerEra;

    return true;
}

// Resolves the preset to actually request from the loaded nvngx_dlss.dll without leaving an unsupported CNN E resident.
constexpr unsigned RunnablePreset(uint32_t version, unsigned wanted, unsigned cnnPick = kPresetCnnD) noexcept
{
    if (wanted == kNoPrivateDlss || PresetAvailable(version, wanted))
        return wanted;

    const unsigned cnn = (wanted == kPresetTransformerK) ? cnnPick : wanted;
    if (PresetAvailable(version, cnn))
        return cnn;
    if (cnn == kPresetCnnD && PresetAvailable(version, kPresetCnnE))
        return kPresetCnnE;
    if (PresetAvailable(version, kPresetTransformerK))
        return kPresetTransformerK;

    return PresetAvailable(version, kPresetCnnD) ? kPresetCnnD : cnn;
}

// Preset expected to run when `asked` is hinted (0 = runtime's own default).
constexpr unsigned RunningPreset(uint32_t version, unsigned asked) noexcept
{
    return (asked != kNoPrivateDlss && PresetAvailable(version, asked)) ? asked : 0u;
}

// Direct DLSS SR never keeps a secondary resident CNN E feature, and even on CNN D runs E is disallowed if absent.
constexpr bool WantsResidentCnnE(uint32_t version, unsigned running, bool directSr = true) noexcept
{
    return !directSr && running == kPresetCnnD && PresetAvailable(version, kPresetCnnE);
}

inline std::string DlssVersionText(uint32_t version)
{
    if (version == 0u)
        return "unknown";
    return std::to_string(version >> 16) + "." + std::to_string((version >> 8) & 0xffu) + "." +
           std::to_string(version & 0xffu);
}

// Identifies loaded DLSS SR modules (nvngx_dlss.dll, configured NvngxDlssPath filename, or driver NGX dlss store),
// rejecting other nvngx_*.dll modules such as nvngx_dlssd.dll, nvngx_dlssg.dll, and nvngx_dlssnr.dll.
inline bool IsDlssSrModulePath(std::wstring_view path, std::wstring_view configuredName = {})
{
    const auto lower = [](std::wstring_view text)
    {
        std::wstring s(text);
        for (auto& c : s)
            c = (c == L'/') ? L'\\' : static_cast<wchar_t>(std::towlower(c));
        return s;
    };

    const std::wstring p = lower(path);
    const auto slash = p.find_last_of(L'\\');
    const std::wstring_view name = std::wstring_view(p).substr(slash == std::wstring::npos ? 0 : slash + 1);
    if (name == L"nvngx_dlss.dll" || (!configuredName.empty() && name == lower(configuredName)))
        return true;
    if (name.size() >= 10 && name.substr(0, 6) == L"nvngx_" && name.substr(name.size() - 4) == L".dll")
        return false;

    return p.find(L"\\dlss\\versions\\") != std::wstring::npos ||
           p.find(L"\\dlss_override\\versions\\") != std::wstring::npos;
}

inline const char* RunningPresetNote(unsigned chosen, unsigned running) noexcept
{
    const auto isCnn = [](unsigned p) { return p == kPresetCnnD || p == kPresetCnnE; };
    if (running == chosen || (isCnn(chosen) && isCnn(running)))
        return "";
    if (isCnn(chosen) && running == kPresetTransformerK)
        return "This DLSS version has no CNN model. The Transformer runs instead.";
    if (chosen == kPresetTransformerK && isCnn(running))
        return "This DLSS version has no Transformer model. The CNN runs instead.";
    return "This DLSS version does not have the selected model; it runs its own default model instead.";
}

enum class Mode : int
{
    DirectDlssSr = 0,
    BicubicBilateral = 1,
    Off = 2
};

enum class SrQualityPreset : int
{
    Dlaa = 0,
    Quality = 1,
    Balanced = 2,
    Performance = 3
};

struct Evaluation
{
    Mode mode = Mode::BicubicBilateral;
    bool needsEnlargement = false;
    bool active = false;
    bool useDirectDlssSr = false;
    int srQualityPreset = 1;     // 0=DLAA, 1=Quality, 2=Balanced, 3=Performance
    int ngxPerfQualityValue = 2; // NVSDK_NGX_PerfQuality_Value (5=DLAA, 2=MaxQuality, 1=Balanced, 0=MaxPerf)
    unsigned wantedRenderPreset = kPresetTransformerK;
    unsigned cnnFallbackPreset = kPresetCnnD;
    float sharpness = kDefaultSharpness;
    float nativeDetail = kDefaultNativeDetail;
    bool jitterEnabled = false;
    float jitterX = 0.0f;
    float jitterY = 0.0f;
};

inline float ClampUnit(float value, float fallback) noexcept
{
    return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
}

inline Mode SanitizeMode(int rawMode) noexcept
{
    if (rawMode == static_cast<int>(Mode::DirectDlssSr))
        return Mode::DirectDlssSr;
    if (rawMode == static_cast<int>(Mode::Off))
        return Mode::Off;
    return Mode::BicubicBilateral;
}

inline int ToNgxPerfQualityValue(int srQualityPreset) noexcept
{
    switch (std::clamp(srQualityPreset, 0, 3))
    {
    case 0:
        return 5; // NVSDK_NGX_PerfQuality_Value_DLAA
    case 1:
        return 2; // NVSDK_NGX_PerfQuality_Value_MaxQuality
    case 2:
        return 1; // NVSDK_NGX_PerfQuality_Value_Balanced
    default:
        return 0; // NVSDK_NGX_PerfQuality_Value_MaxPerf
    }
}

// Plastic-constant R2 low-discrepancy sub-pixel sequence (g = 1.32471795724f), mapped to [-0.5f, +0.5f].
inline void ComputeR2Jitter(uint64_t frameIndex, bool enabled, float& outJx, float& outJy) noexcept
{
    if (!enabled)
    {
        outJx = 0.0f;
        outJy = 0.0f;
        return;
    }

    constexpr float g = 1.32471795724f;
    constexpr float a1 = 1.0f / g;
    constexpr float a2 = 1.0f / (g * g);

    const double n = static_cast<double>((frameIndex % kR2FrameWrap) + 1ull);
    const double sx = 0.5 + n * static_cast<double>(a1);
    const double sy = 0.5 + n * static_cast<double>(a2);
    const double fx = sx - std::floor(sx);
    const double fy = sy - std::floor(sy);

    outJx = std::clamp(static_cast<float>(fx - 0.5), -0.5f, 0.5f);
    outJy = std::clamp(static_cast<float>(fy - 0.5), -0.5f, 0.5f);
}

template <class ConfigLike>
inline Evaluation Evaluate(const ConfigLike& cfg, uint32_t workW, uint32_t workH, uint32_t outW, uint32_t outH,
                           uint64_t frameIdx) noexcept
{
    Evaluation eval;
    eval.mode = SanitizeMode(static_cast<int>(cfg.DlssNrSuperiorMode.value_or_default()));
    eval.srQualityPreset = std::clamp(static_cast<int>(cfg.DlssNrSuperiorDirectSrPerf.value_or_default()), 0, 3);
    eval.ngxPerfQualityValue = ToNgxPerfQualityValue(eval.srQualityPreset);
    // Performance preset prefers cheaper CNN model when present; higher quality presets prefer Transformer K
    eval.cnnFallbackPreset = (eval.srQualityPreset >= 2) ? kPresetCnnE : kPresetCnnD;
    eval.wantedRenderPreset = (eval.srQualityPreset >= 3) ? kPresetCnnD : kPresetTransformerK;
    eval.sharpness = ClampUnit(cfg.DlssNrSuperiorDirectSrSharpness.value_or_default(), kDefaultSharpness);
    eval.nativeDetail = ClampUnit(cfg.DlssNrSuperiorNativeDetail.value_or_default(), kDefaultNativeDetail);

    const bool validExtents = (workW > 0u && workH > 0u && outW > 0u && outH > 0u);
    eval.needsEnlargement = validExtents && (workW < outW || workH < outH);
    eval.active = eval.needsEnlargement && (eval.mode != Mode::Off);

    if (eval.needsEnlargement && eval.mode == Mode::DirectDlssSr)
    {
        const float minAxisScale = (std::min)(static_cast<float>(workW) / static_cast<float>(outW),
                                              static_cast<float>(workH) / static_cast<float>(outH));
        eval.useDirectDlssSr = (minAxisScale >= kMinDirectSrScale);
    }

    eval.jitterEnabled = eval.useDirectDlssSr && cfg.DlssNrSuperiorJitter.value_or_default();
    ComputeR2Jitter(frameIdx, eval.jitterEnabled, eval.jitterX, eval.jitterY);

    return eval;
}

} // namespace DlssNr::DirectSrEnlarger
