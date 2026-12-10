#pragma once
// [DlssNr] WeightsSetA / WeightsSetB: weight set folders for the two Neural Rendering models (Preset A, Preset B).
// The forwarder (nvngx.dll_dlssnr.dll) serves the files; this only says where they are.
#include <Util.h>
#include <dlssnr/DlssNr_WeightsRules.h>
#include <dlssnr/NrNvfp4.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace DlssNr::Weights
{
inline bool IsValidWeightsName(const std::string& name)
{
    if (name.empty() || name == "." || name == "..") return false;
    return name.find('/') == std::string::npos && name.find('\\') == std::string::npos &&
           name.find(':') == std::string::npos && name.find("..") == std::string::npos;
}

inline std::filesystem::path Root() { return Util::DllPath().parent_path() / L"OptiScaler" / L"nr_weights"; }
inline std::filesystem::path Folder(const std::string& name)
{
    return IsValidWeightsName(name) ? (Root() / string_to_wstring(name)) : std::filesystem::path {};
}

inline std::vector<std::string> ListAvailableSets()
{
    std::vector<std::string> sets;
    std::error_code ec;
    const auto root = Root();
    if (!std::filesystem::is_directory(root, ec)) return sets;
    for (const auto& entry : std::filesystem::directory_iterator(root, ec))
    {
        if (ec) break;
        if (!entry.is_directory(ec)) continue;
        std::string name = wstring_to_string(entry.path().filename().wstring());
        if (IsValidWeightsName(name)) sets.push_back(std::move(name));
    }
    std::sort(sets.begin(), sets.end());
    return sets;
}

using SelectFn = void (*)(const wchar_t*);
using Select2Fn = void (*)(const wchar_t*, const wchar_t*);
using TakeLogFn = int (*)(char*, int);
using OutcomeFn = int (*)(int);
using FreeOldFn = void (*)();
enum class OutcomeKind : int { None = 0, Served, NoFile, OtherDll, Damaged, NewerFormat, CannotUnpack, OutOfMemory, Unreadable, NoModel };
struct Exports { Select2Fn select2 = nullptr; SelectFn select = nullptr; bool Available() const { return select2 != nullptr || select != nullptr; } };
inline std::atomic<OutcomeFn> g_outcomeFn { nullptr };
inline std::atomic<FreeOldFn> g_freeOldFn { nullptr };
inline std::atomic<bool> g_forwarderLoaded { false }, g_selectAvailable { false }, g_isPort { false }, g_needsNewForwarder { false };
inline std::mutex g_handedMutex;
inline std::string g_handedA, g_handedB;

inline void Load(Exports& exports, HMODULE forwarder)
{
    exports.select2 = (Select2Fn) GetProcAddress(forwarder, "dlssnr_weights_select2");
    exports.select = (SelectFn) GetProcAddress(forwarder, "dlssnr_weights_select");
    g_outcomeFn = (OutcomeFn) GetProcAddress(forwarder, "dlssnr_weights_outcome");
    g_freeOldFn = (FreeOldFn) GetProcAddress(forwarder, "dlssnr_weights_free_old");
    g_forwarderLoaded = forwarder != nullptr;
    g_selectAvailable = exports.Available();
    g_isPort = forwarder != nullptr && GetProcAddress(forwarder, "dlssnr_backend_id") != nullptr;
    if (!exports.Available()) g_needsNewForwarder = true;
}

inline WeightsRules::Models ScanSet(const std::string& name)
{
    WeightsRules::Models m;
    const auto dir = Folder(name);
    if (dir.empty()) return m;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        if (!ec && entry.is_regular_file(ec))
            WeightsRules::NoteFile(m, wstring_to_string(entry.path().filename().wstring()));
    return m;
}

// Preset B OSD catalog: RealPhoto-R7-EMA500 & StrongB-FF7R-1250 stay greyed out with reason when not installed.
inline std::vector<WeightsRules::PresetBOptionState> InspectPresetBCatalog()
{
    std::vector<WeightsRules::PresetBOptionState> out;
    for (const auto& item : WeightsRules::kPresetBCatalog)
    {
        WeightsRules::PresetBOptionState st { item.id, item.label, item.description, true, true, false, {} };
        if (!st.id.empty())
        {
            const auto models = ScanSet(st.id);
            st.installed = models.b;
            st.hasFullBin = models.bBin;
            st.hasInt8 = models.bInt8;
            if (!st.installed)
                st.disabledReason = "Not installed in OptiScaler/nr_weights/" + st.id + " (Optional-Model-Weights)";
        }
        out.push_back(std::move(st));
    }
    for (const auto& custom : ListAvailableSets())
    {
        if (WeightsRules::IsKnownOptionalPresetB(custom)) continue;
        const auto models = ScanSet(custom);
        if (models.b)
            out.push_back({ custom, custom, "Custom Preset B weights folder.", true, models.bBin, models.bInt8, {} });
    }
    return out;
}

inline OutcomeKind Outcome(bool modelA, const std::string& currentSet)
{
    const std::string normalized = modelA ? currentSet : WeightsRules::NormalizePresetBSelection(currentSet);
    {
        std::lock_guard<std::mutex> lock(g_handedMutex);
        if (normalized.empty() || normalized != (modelA ? g_handedA : g_handedB)) return OutcomeKind::None;
    }
    const OutcomeFn fn = g_outcomeFn.load();
    return fn != nullptr ? (OutcomeKind) fn(modelA ? 0 : 1) : OutcomeKind::None;
}

inline bool NeedsNewerForwarderFor(bool setHasFullFile, bool setHasAnyFile)
{
    return g_forwarderLoaded.load() && g_selectAvailable.load() && !g_isPort.load() && g_outcomeFn.load() == nullptr &&
           setHasAnyFile && !setHasFullFile;
}

// Frees previously tried weight copies in the forwarder and native NVFP4/INT8/FP8 VRAM caches (#450).
inline void ReleasePreviousCopies(ID3D12Device* dx12Device = nullptr, unsigned keepFp8Set = 0)
{
    if (const FreeOldFn fn = g_freeOldFn.load()) fn();
    if (dx12Device != nullptr) DlssNr::Nvfp4::ReleaseUnusedWeights(dx12Device, keepFp8Set);
}

inline std::wstring Dir(const std::string& set, const char* api)
{
    const auto dir = Folder(set).wstring();
    if (!set.empty() && dir.empty())
        LOG_WARN("DLSS-NR{}: Model weights '{}' is not a folder name; the DLL's own weights are used", api, set);
    return dir;
}

inline void Select(const Exports& exports, const std::string& setA, const std::string& rawSetB, const char* api)
{
    const std::string setB = WeightsRules::NormalizePresetBSelection(rawSetB);
    bool changed = false;
    { std::lock_guard<std::mutex> lock(g_handedMutex); changed = (g_handedA != setA || g_handedB != setB); g_handedA = setA; g_handedB = setB; }
    if (changed) ReleasePreviousCopies();
    g_needsNewForwarder = !exports.Available();
    if (exports.select2 != nullptr) { const auto dA = Dir(setA, api), dB = Dir(setB, api); exports.select2(dA.c_str(), dB.c_str()); return; }
    if (exports.select == nullptr)
    {
        if (!setA.empty() || !setB.empty())
            LOG_WARN("DLSS-NR{}: Model weights need the forwarder from this release (nvngx.dll_dlssnr.dll); "
                     "the DLL's own weights are used", api);
        return;
    }
    WeightsRules::Models onlySet = (setA.empty() != setB.empty()) ? ScanSet(setA.empty() ? setB : setA) : WeightsRules::Models {};
    std::string set;
    if (!WeightsRules::OldForwarderCanServe(setA, setB, onlySet, set))
    {
        g_needsNewForwarder = true;
        LOG_WARN("DLSS-NR{}: This forwarder (nvngx.dll_dlssnr.dll) is too old for these Model A and Model B weights "
                 "('{}', '{}'); both models run the DLL's own weights.", api, setA, setB);
        exports.select(L"");
        return;
    }
    const auto dir = Dir(set, api);
    exports.select(dir.c_str());
}

inline void LogReads(TakeLogFn takeLog, const char* api)
{
    if (takeLog == nullptr) return;
    char text[4096] {};
    if (takeLog(text, (int) sizeof(text)) <= 0) return;
    std::string_view rest(text);
    while (!rest.empty())
    {
        const auto end = rest.find('\n');
        const auto line = rest.substr(0, end);
        if (!line.empty()) LOG_INFO("DLSS-NR{} weights: {}", api, line);
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
}
} // namespace DlssNr::Weights
