#pragma once
// Neural Rendering model weights, one set per model: [DlssNr] WeightsSetA (Preset A, Model A, WEIGHTS_HT.* or
// WEIGHTS_PL.*) and WeightsSetB (Preset B or Default, Model B, WEIGHTS_CC_SMALL_FP8.*). Plain rules, no config and no
// ImGui, so tests/nr_weights_per_model_smoke.cpp runs them.

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace DlssNr::WeightsRules
{
inline constexpr std::string_view kResourceA = "WEIGHTS_HT";
inline constexpr std::string_view kResourceAAlt = "WEIGHTS_PL"; // some modified DLSS-NR DLLs name Model A this way
inline constexpr std::string_view kResourceB = "WEIGHTS_CC_SMALL_FP8";
// Model B for an INT8 or NVFP4 kernel set: <RESOURCE>.<CRC32 of stock Model B records>.diff and .txt (#505/#506)
inline constexpr std::string_view kResourceBInt8 = "WEIGHTS_CC_SMALL_INT8";
inline constexpr std::string_view kResourceBNvfp4 = "WEIGHTS_CC_SMALL_NVFP4";
inline constexpr std::string_view kPresetBSetRealPhoto = "RealPhoto-R7-EMA500";
inline constexpr std::string_view kPresetBSetStrongB = "StrongB-FF7R-1250";

struct PresetBCatalogItem { const char* id; const char* label; const char* description; };
inline constexpr PresetBCatalogItem kPresetBCatalog[] = {
    { "", "Default NVIDIA", "Model B weights embedded in nvngx_dlssnr.dll (310.9.16+) or engine pack." },
    { "RealPhoto-R7-EMA500", "RealPhoto-R7-EMA500", "Optional Preset B weights tuned for natural dark shadows." },
    { "StrongB-FF7R-1250", "StrongB-FF7R-1250", "Optional Preset B weights with stronger fine structure (FF7R-1250)." },
};

struct PresetBOptionState
{
    std::string id, label, description;
    bool installed = true, hasFullBin = true, hasInt8 = false;
    std::string disabledReason;
    bool hasNvfp4 = false;
};

// Which model's weights a set folder holds (<RESOURCE>.<CRC>.bin/.diff, plus INT8/NVFP4 Model B files)
struct Models
{
    bool a = false, b = false, aBin = false, bBin = false;
    bool bInt8 = false, bNvfp4 = false;
    bool b8 = false, b4 = false;
};

inline bool StartsWithNoCase(std::string_view text, std::string_view prefix)
{
    return text.size() >= prefix.size() &&
           std::equal(prefix.begin(), prefix.end(), text.begin(), [](char l, char r)
                      { return std::tolower((unsigned char) l) == std::tolower((unsigned char) r); });
}

// A set folder's files are <RESOURCE>.<CRC32>.bin, where RESOURCE is the model DLL's resource name exactly:
// WEIGHTS_HT or WEIGHTS_PL (some modified DLSS-NR DLLs) = Model A, WEIGHTS_CC_SMALL_FP8 = Model B. The forwarder
// matches the resource name exactly too.
inline void NoteFile(Models& m, std::string_view file)
{
    const bool bin = file.size() >= 4 && StartsWithNoCase(file.substr(file.size() - 4), ".bin");
    const bool diff = file.size() >= 5 && StartsWithNoCase(file.substr(file.size() - 5), ".diff");
    if ((bin || diff) && (StartsWithNoCase(file, "WEIGHTS_HT.") || StartsWithNoCase(file, "WEIGHTS_PL.")))
    {
        m.a = true;
        m.aBin = m.aBin || bin;
    }
    else if ((bin || diff) && StartsWithNoCase(file, "WEIGHTS_CC_SMALL_FP8."))
    {
        m.b = true;
        m.bBin = m.bBin || bin;
    }
    else if (StartsWithNoCase(file, "WEIGHTS_CC_SMALL_INT8.") && diff)
    {
        m.b = true;
        m.bInt8 = true;
        m.b8 = true;
    }
    else if (StartsWithNoCase(file, "WEIGHTS_CC_SMALL_NVFP4.") && diff)
    {
        m.b = true;
        m.bNvfp4 = true;
        m.b4 = true;
    }
    else if ((StartsWithNoCase(file, "modelB_i8.plan") && file.size() == 14) ||
             (bin && StartsWithNoCase(file, "int8_set")))
    {
        m.b = true;
        m.bInt8 = true;
    }
    else if ((StartsWithNoCase(file, "modelB_fp4.plan") && file.size() == 15) ||
             (bin && (StartsWithNoCase(file, "fp8b_set") || StartsWithNoCase(file, "split4b_set") ||
                      StartsWithNoCase(file, "vit4b_set") || StartsWithNoCase(file, "ffn4b_set"))))
    {
        m.b = true;
        m.bNvfp4 = true;
    }
}

struct Set
{
    std::string name;
    Models models;
};

// The folders a model's list shows: only those with that model's file (DLL, INT8 or NVFP4 Model B)
inline std::vector<std::string> ListFor(const std::vector<Set>& sets, bool modelA)
{
    std::vector<std::string> names;
    for (const auto& s : sets)
        if (modelA ? s.models.a : (s.models.b || s.models.b8 || s.models.b4 || s.models.bInt8 || s.models.bNvfp4))
            names.push_back(s.name);
    return names;
}

inline bool HasEnginePresetBFile(const Models& m, bool isNvfp4) { return isNvfp4 ? (m.b4 || m.bNvfp4) : (m.b8 || m.bInt8); }
inline const char* EnginePresetBSuffix(const Models& m, bool isNvfp4, bool isInt8)
{
    if (isNvfp4) return HasEnginePresetBFile(m, true) ? "" : " (no NVFP4 file)";
    if (isInt8) return HasEnginePresetBFile(m, false) ? "" : " (no INT8 file)";
    return m.b ? "" : " (no file for this model)";
}

struct Pair
{
    std::string a, b;
    bool operator==(const Pair&) const = default;
};

inline bool IsAuto(std::string_view value) { return StartsWithNoCase(value, "auto") && value.size() == 4; }

// The old [DlssNr] WeightsSet, taken for both models when neither new key is in the file.
// Empty or "auto" = unset: nothing to migrate.
inline bool Migrate(const std::string& oldSet, bool newKeysPresent, Pair& out)
{
    out = {};
    if (oldSet.empty() || IsAuto(oldSet) || newKeysPresent)
        return false;
    out.a = oldSet;
    out.b = oldSet;
    return true;
}

// A forwarder without dlssnr_weights_select2 has one folder for both models: serves when both take the same set or
// when only one model has a set and that folder holds only that model's file.
inline bool OldForwarderCanServe(const std::string& a, const std::string& b, Models folderOfTheOnlySet,
                                 std::string& set)
{
    set.clear();
    if (a == b) { set = a; return true; }
    if (!a.empty() && !b.empty()) return false;
    const bool onlyA = !a.empty();
    if (onlyA ? (folderOfTheOnlySet.a && !folderOfTheOnlySet.b) : (folderOfTheOnlySet.b && !folderOfTheOnlySet.a))
    {
        set = onlyA ? a : b;
        return true;
    }
    return false;
}

// The amber "Not used now" line: a set is chosen for a model and no pass runs that model. Passes 1-3 count,
// passes 4 and up use Pass 1's, the driver proxy runs one pass; Default and B run Model B.
inline bool NotUsedNow(bool setChosen, bool modelA, bool anyPassRunsA, bool anyPassRunsB)
{
    return setChosen && !(modelA ? anyPassRunsA : anyPassRunsB);
}

// The key the renderers compare to know when to rebuild
inline std::string BuiltKey(const std::string& a, const std::string& b, bool readSkinFromModel = false)
{
    return a + "|" + b + (readSkinFromModel ? "|skin1" : "");
}

inline std::string NormalizePresetBSelection(std::string_view value)
{
    if (value.empty() || IsAuto(value) || (StartsWithNoCase(value, "default") && value.size() == 7))
        return {};
    return std::string(value);
}

inline bool IsKnownOptionalPresetB(std::string_view name)
{
    return (name.size() == kPresetBSetRealPhoto.size() && StartsWithNoCase(name, kPresetBSetRealPhoto)) ||
           (name.size() == kPresetBSetStrongB.size() && StartsWithNoCase(name, kPresetBSetStrongB));
}

// Janblade #450 rule: whether a previously tried weight copy may be freed once no active build reads it
inline bool MayFreePreviousCopy(bool testedDll, bool otherApi, bool current, double secondsSinceRead)
{
    return testedDll && !otherApi && !current && secondsSinceRead > 10.0;
}

// Progress [0..1] and status label for ImGui::ProgressBar in the Preset B weights OSD card
inline float PresetBLoadProgress(bool selectedStock, bool installed, int outcomeKind, std::string& statusText)
{
    if (selectedStock) { statusText = "Default NVIDIA (Stock active)"; return 1.0f; }
    if (!installed) { statusText = "Missing in OptiScaler/nr_weights/ (using Default NVIDIA)"; return 0.0f; }
    if (outcomeKind == 1) { statusText = "Custom Preset B weights active"; return 1.0f; }
    if (outcomeKind == 0) { statusText = "Ready (applies on next NR feature build)"; return 0.5f; }
    statusText = "Fallback to Default NVIDIA (incompatible DLL or damaged file)";
    return 0.0f;
}
} // namespace DlssNr::WeightsRules
