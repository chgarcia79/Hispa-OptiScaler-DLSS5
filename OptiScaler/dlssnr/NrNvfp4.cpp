// See NrNvfp4.h. Self-contained (no precompiled header). The settings are the ones the Display Filter application
// gives the same three layers (standalone/NrCapture/Processor.cpp: ApplyNvfp4, ApplyNvfp4Swin, ApplyNvfp4Net,
// Processor::Evaluate).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "NrNvfp4.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>

#include "nvfp4/NrFfnV2.h"
#include "nvfp4/NrFp8.h"
#include "nvfp4/NrHost.h"
#include "nvfp4/NrPassRuntime.h"
#include "nvfp4/NrNet4.h"
#include "nvfp4/NrSwin4.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <exception>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>

namespace DlssNr::Nvfp4
{
namespace
{
void (*gLog)(const char*) = nullptr;
std::mutex gMutex;
bool gOn = false;
std::filesystem::path gAssets;
bool gAskedDestroy = false;
std::string gEnableProblem;      // a layer that could not be switched on (Model A: all three 4-bit layers)
std::string gCoreFourBitProblem; // feed-forward + split/vit only (Model B does not bind NrSwin4)
std::string gRefused;            // a path that cannot run these models at all
bool gOurs = false;         // the evaluation in progress asked for a 4-bit model
std::string gSetMissing;     // the model asked for lacks a weight file: nothing else is run in its place
NrPassRuntime::Work gBefore;
std::string gWhy;     // why the last of them did not
bool gRunning = false, gToldFailed = false;
// The FP8 pass-in-one models (NrFp8): loaded beside the 4-bit layers, independent of them (they run on RTX 40 too).
std::string gFp8Problem;    // the FP8 sets could not be loaded
bool gFp8 = false;          // the evaluation in progress asked for an FP8 model
unsigned long long gFp8Faults = 0, gFp8Completed = 0;
// The INT8 and hosted FP8 models (NrHost): the whole pass is ours, on the own pass host.
bool gHostOnly = false;     // the evaluation in progress runs wholly on the own pass host (INT8 or FP8)
bool gHostRan = false;      // ... and the host recorded it
bool gLastHostOnly = false; // the last evaluation judged (OursRan) ran wholly on the own pass host
bool gLastNvfp4PresetB = false;
unsigned gHostProblemPreset = 0, gEvaluatingPreset = 0;
std::string gHostProblem; // why the host could not be made or could not run
std::atomic<unsigned> gComparisonShown { 0 };
std::string gComparisonNote;
// Cached positive SetComplete results for the currently configured asset folder (gAssets).
// Failures are not cached so retries pick up a repaired install; Configure() clears both on reload.
std::vector<unsigned> gFourBitCompleteSets;
std::vector<unsigned> gFp8CompleteSets;

bool gFp8Enabled = true;
bool gInt8Enabled = true;
std::string gPresetBWeightsSet;
bool gPresetBWeightsSetExplicit = false;

bool HasCachedSet(const std::vector<unsigned>& sets, unsigned set)
{
    return std::find(sets.begin(), sets.end(), set) != sets.end();
}

void Say(const std::string& line)
{
    if (gLog)
        gLog(line.c_str());
}


} // namespace

void SetFp8Enabled(bool enabled)
{
    std::lock_guard guard(gMutex);
    gFp8Enabled = enabled;
}

void SetInt8Enabled(bool enabled)
{
    std::lock_guard guard(gMutex);
    gInt8Enabled = enabled;
}

void SetLog(void (*log)(const char* line))
{
    gLog = log;
    NrFfnV2::SetLog(log);
    NrSwin4::SetLog(log);
    NrNet4::SetLog(log);
    NrFp8::SetLog(log);
    NrHost::SetLog(log);
}

void SetDriverQuery(void* query) { NrHost::SetDriverQuery(query); }

namespace
{
bool RecordsHaveBlendWeight(const std::filesystem::path& txt)
{
    std::ifstream in(txt);
    std::string line;
    while (std::getline(in, line))
    {
        std::istringstream words(line);
        std::string key;
        if ((words >> key) && key == "blendweight")
            return true;
    }
    return false;
}

bool ResolveInt8ModelBInDir(const std::filesystem::path& dir, const std::filesystem::path& fallbackPlan,
                            std::filesystem::path& outFolder, std::filesystem::path& outPlan, unsigned& outSet)
{
    std::error_code ec;
    const auto localPlan = dir / L"modelB_i8.plan";
    const auto plan = std::filesystem::is_regular_file(localPlan, ec) ? localPlan : fallbackPlan;
    if (plan.empty() || !std::filesystem::is_regular_file(plan, ec))
        return false;
    for (unsigned s = 1; s <= 7; ++s)
    {
        const auto stem = L"int8_set" + std::to_wstring(s);
        const auto txt = dir / (stem + L".txt");
        const auto bin = dir / (stem + L".bin");
        if (std::filesystem::is_regular_file(txt, ec) && std::filesystem::is_regular_file(bin, ec) &&
            RecordsHaveBlendWeight(txt))
        {
            outFolder = dir;
            outPlan = plan;
            outSet = s;
            return true;
        }
    }
    return false;
}

bool HasFp8Sm120FusedKernels(const std::filesystem::path& fp8Dir)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(fp8Dir, ec))
        return false;
    bool hasCubin = false, hasTxt = false;
    for (const auto& entry : std::filesystem::directory_iterator(fp8Dir, ec))
    {
        if (ec || !entry.is_regular_file(ec))
            continue;
        const auto name = entry.path().filename().string();
        if (name.size() > 12 && name.substr(name.size() - 12) == ".sm120.cubin")
            hasCubin = true;
        else if (name.size() > 4 && name.substr(name.size() - 4) == ".txt")
            hasTxt = true;
        if (hasCubin && hasTxt)
            return true;
    }
    return false;
}

bool ResolveNvfp4ModelBInDir(const std::filesystem::path& dir, const std::filesystem::path& fallbackPlan,
                             std::filesystem::path& outFolder, std::filesystem::path& outPlan, unsigned& outSet)
{
    std::error_code ec;
    const auto localPlan = dir / L"modelB_fp4.plan";
    const auto plan = std::filesystem::is_regular_file(localPlan, ec) ? localPlan : fallbackPlan;
    if (plan.empty() || !std::filesystem::is_regular_file(plan, ec))
        return false;
    for (unsigned s = 1; s <= 7; ++s)
    {
        const auto num = std::to_wstring(s);
        const auto fp8Txt = dir / (L"fp8b_set" + num + L".txt");
        const auto fp8Bin = dir / (L"fp8b_set" + num + L".bin");
        const auto splitBin = dir / (L"split4b_set" + num + L".bin");
        const auto vitBin = dir / (L"vit4b_set" + num + L".bin");
        const auto ffnBin = dir / (L"ffn4b_set" + num + L".bin");
        const auto ffnTxt = dir / (L"ffn4b_set" + num + L".txt");
        if (std::filesystem::is_regular_file(fp8Txt, ec) && std::filesystem::is_regular_file(fp8Bin, ec) &&
            std::filesystem::is_regular_file(splitBin, ec) && std::filesystem::is_regular_file(vitBin, ec) &&
            std::filesystem::is_regular_file(ffnBin, ec) && std::filesystem::is_regular_file(ffnTxt, ec) &&
            RecordsHaveBlendWeight(fp8Txt))
        {
            outFolder = dir;
            outPlan = plan;
            outSet = s;
            return true;
        }
    }
    return false;
}

bool IsSafeSetFolderName(const std::string& name)
{
    return !name.empty() && name != "." && name != ".." && name.find('/') == std::string::npos &&
           name.find('\\') == std::string::npos && name.find(':') == std::string::npos &&
           name.find("..") == std::string::npos;
}

bool CacheFolderMatchesSet(const std::filesystem::path& cacheDir, const std::string& setName)
{
    std::ifstream in(cacheDir / L"made_for.txt");
    std::string line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line == setName || line == ("set=" + setName) || line.find(setName) != std::string::npos)
            return true;
    }
    return false;
}

std::vector<std::filesystem::path> PresetBOverrideCandidates(const std::filesystem::path& assets,
                                                             const std::string& setName)
{
    std::vector<std::filesystem::path> dirs;
    if (!IsSafeSetFolderName(setName))
        return dirs;
    const std::wstring wname(setName.begin(), setName.end());
    const auto optiRoot = assets.parent_path();
    dirs.push_back(optiRoot / L"nr_weights" / wname);
    std::error_code ec;
    const auto cacheRoot = optiRoot / L"nr_kernels" / L"cache";
    if (std::filesystem::is_directory(cacheRoot, ec))
    {
        for (const auto& entry : std::filesystem::directory_iterator(cacheRoot, ec))
        {
            if (ec || !entry.is_directory(ec))
                continue;
            if (entry.path().filename().wstring().rfind(L"modelB_", 0) == 0 &&
                CacheFolderMatchesSet(entry.path(), setName))
                dirs.push_back(entry.path());
        }
    }
    return dirs;
}

bool FolderHasDiffPrefix(const std::filesystem::path& dir, std::string_view prefix)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec))
        return false;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
    {
        if (ec || !entry.is_regular_file(ec))
            continue;
        std::string name = entry.path().filename().string();
        if (name.size() < prefix.size() + 6)
            continue;
        const bool matchPrefix = std::equal(prefix.begin(), prefix.end(), name.begin(), [](char a, char b)
                                            { return std::tolower((unsigned char) a) == std::tolower((unsigned char) b); });
        const std::string ext = name.substr(name.size() - 5);
        const bool matchDiff = std::equal(ext.begin(), ext.end(), ".diff", [](char a, char b)
                                          { return std::tolower((unsigned char) a) == std::tolower((unsigned char) b); });
        if (matchPrefix && matchDiff)
            return true;
    }
    return false;
}

bool ResolveInt8ModelB(const std::filesystem::path& assets, const std::string& weightsSetB,
                       std::filesystem::path& outFolder, std::filesystem::path& outPlan, unsigned& outSet,
                       bool* outUsedOverride = nullptr)
{
    if (outUsedOverride)
        *outUsedOverride = false;
    const auto optiRoot = assets.parent_path();
    std::filesystem::path stockFolder, stockPlan;
    unsigned stockSet = 0;
    for (const auto& candidate : { assets / L"int8" / L"modelB", assets / L"modelB",
                                   optiRoot / L"nr_kernels" / L"int8" / L"modelB",
                                   optiRoot / L"nr_kernels" / L"INT8 (RTX 30+)" / L"modelB" })
    {
        if (ResolveInt8ModelBInDir(candidate, {}, stockFolder, stockPlan, stockSet))
            break;
    }
    for (const auto& overrideDir : PresetBOverrideCandidates(assets, weightsSetB))
    {
        if (ResolveInt8ModelBInDir(overrideDir, stockPlan, outFolder, outPlan, outSet))
        {
            if (outUsedOverride)
                *outUsedOverride = true;
            return true;
        }
    }
    if (!stockFolder.empty())
    {
        outFolder = std::move(stockFolder);
        outPlan = std::move(stockPlan);
        outSet = stockSet;
        return true;
    }
    return false;
}

bool ResolveNvfp4ModelB(const std::filesystem::path& assets, const std::string& weightsSetB,
                        std::filesystem::path& outFolder, std::filesystem::path& outPlan, unsigned& outSet,
                        std::string* outWhy = nullptr, bool* outUsedOverride = nullptr)
{
    if (outUsedOverride)
        *outUsedOverride = false;
    if (!HasFp8Sm120FusedKernels(assets / L"fp8"))
    {
        if (outWhy)
            *outWhy = "NVFP4 Preset B requires FP8 sm120 fused Swin kernels in OptiScaler/nvfp4/fp8/";
        return false;
    }
    const auto optiRoot = assets.parent_path();
    std::filesystem::path stockFolder, stockPlan;
    unsigned stockSet = 0;
    for (const auto& candidate : { assets / L"modelB", assets / L"host4" / L"modelB",
                                   optiRoot / L"nr_kernels" / L"nvfp4" / L"modelB",
                                   optiRoot / L"nr_kernels" / L"NVFP4 (RTX 50)" / L"modelB" })
    {
        if (ResolveNvfp4ModelBInDir(candidate, {}, stockFolder, stockPlan, stockSet))
            break;
    }
    for (const auto& overrideDir : PresetBOverrideCandidates(assets, weightsSetB))
    {
        if (ResolveNvfp4ModelBInDir(overrideDir, stockPlan, outFolder, outPlan, outSet))
        {
            if (outUsedOverride)
                *outUsedOverride = true;
            return true;
        }
    }
    if (!stockFolder.empty())
    {
        outFolder = std::move(stockFolder);
        outPlan = std::move(stockPlan);
        outSet = stockSet;
        return true;
    }
    if (outWhy)
        *outWhy = "NVFP4 Preset B files are missing (expected OptiScaler/nvfp4/modelB/modelB_fp4.plan, "
                  "fp8b_set<n>.bin/.txt with blendweight, split4b_set<n>.bin, vit4b_set<n>.bin and ffn4b_set<n>.bin/.txt)";
    return false;
}

std::string NormalizeSetBValue(std::string s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.pop_back();
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.empty() || lower == "auto" || lower == "default")
        return {};
    return s;
}

void TryReadInitialSetBFromIni(const std::filesystem::path& assets)
{
    if (gPresetBWeightsSetExplicit)
        return;
    std::error_code ec;
    const auto iniPath = assets.parent_path().parent_path() / L"OptiScaler.ini";
    if (!std::filesystem::is_regular_file(iniPath, ec))
        return;
    std::ifstream in(iniPath);
    bool inSection = false;
    std::string presetBVal, weightsSetBVal, line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == ';' || line[first] == '#')
            continue;
        if (line[first] == '[')
        {
            const auto close = line.find(']', first + 1);
            std::string sec = close != std::string::npos ? line.substr(first + 1, close - first - 1) : std::string();
            std::transform(sec.begin(), sec.end(), sec.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            inSection = (sec == "dlssnr");
            continue;
        }
        if (!inSection)
            continue;
        const auto eq = line.find('=', first);
        if (eq == std::string::npos)
            continue;
        std::string key = line.substr(first, eq - first);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.pop_back();
        if (key == "PresetBWeightsSet")
            presetBVal = NormalizeSetBValue(line.substr(eq + 1));
        else if (key == "WeightsSetB")
            weightsSetBVal = NormalizeSetBValue(line.substr(eq + 1));
    }
    gPresetBWeightsSet = !presetBVal.empty() ? presetBVal : weightsSetBVal;
}

NrPassRuntime::Model SelectModel(unsigned preset)
{
    if (IsNvfp4PresetB(preset))
        return { NrPassRuntime::Backend::Nvfp4, 0 };
    return NrPassRuntime::Select(preset);
}
} // namespace

bool HasInt8PresetB(const std::filesystem::path& assets, unsigned* outSet)
{
    std::string setB;
    {
        std::lock_guard guard(gMutex);
        setB = gPresetBWeightsSet;
    }
    std::filesystem::path folder, plan;
    unsigned set = 0;
    if (!ResolveInt8ModelB(assets, setB, folder, plan, set))
        return false;
    if (outSet != nullptr)
        *outSet = set;
    return true;
}

bool HasNvfp4PresetB(const std::filesystem::path& assets, unsigned* outSet)
{
    std::string setB;
    {
        std::lock_guard guard(gMutex);
        setB = gPresetBWeightsSet;
    }
    std::filesystem::path folder, plan;
    unsigned set = 0;
    if (!ResolveNvfp4ModelB(assets, setB, folder, plan, set))
        return false;
    if (outSet != nullptr)
        *outSet = set;
    return true;
}

void SetPresetBWeightsSet(const std::string& setName)
{
    std::lock_guard guard(gMutex);
    gPresetBWeightsSet = NormalizeSetBValue(setName);
    gPresetBWeightsSetExplicit = true;
}

std::string PresetBWeightsSet()
{
    std::lock_guard guard(gMutex);
    return gPresetBWeightsSet;
}

std::string PresetBWeightsStatus(unsigned preset, const std::filesystem::path& assets)
{
    std::string setB;
    {
        std::lock_guard guard(gMutex);
        setB = gPresetBWeightsSet;
    }
    if (IsNvfp4PresetB(preset))
    {
        std::filesystem::path folder, plan;
        unsigned set = 0;
        std::string why;
        bool usedOverride = false;
        if (!ResolveNvfp4ModelB(assets, setB, folder, plan, set, &why, &usedOverride))
            return why;
        if (setB.empty())
            return "Pack NVFP4 Model B weights active (set " + std::to_string(set) + ")";
        if (usedOverride)
            return "Custom NVFP4 Preset B weights active: " + setB + " (set " + std::to_string(set) + ")";
        const auto wdir = assets.parent_path() / L"nr_weights" / std::wstring(setB.begin(), setB.end());
        if (FolderHasDiffPrefix(wdir, "WEIGHTS_CC_SMALL_NVFP4."))
            return "Not used with NVFP4: " + setB + " diff is not unpacked in nr_kernels/cache; pack weights run";
        return "Not used with NVFP4: " + setB + " has no NVFP4 file; pack weights run";
    }
    if (IsInt8PresetB(preset))
    {
        std::filesystem::path folder, plan;
        unsigned set = 0;
        bool usedOverride = false;
        if (!ResolveInt8ModelB(assets, setB, folder, plan, set, &usedOverride))
            return "INT8 Preset B files missing in OptiScaler/nvfp4/int8/modelB/";
        if (setB.empty())
            return "Pack INT8 Model B weights active (set " + std::to_string(set) + ")";
        if (usedOverride)
            return "Custom INT8 Preset B weights active: " + setB + " (set " + std::to_string(set) + ")";
        const auto wdir = assets.parent_path() / L"nr_weights" / std::wstring(setB.begin(), setB.end());
        if (FolderHasDiffPrefix(wdir, "WEIGHTS_CC_SMALL_INT8."))
            return "Not used with INT8: " + setB + " diff is not unpacked in nr_kernels/cache; pack weights run";
        return "Not used with INT8: " + setB + " has no INT8 file; pack weights run";
    }
    return {};
}

std::shared_ptr<void> CreateHost(ID3D12Device* device, unsigned preset, unsigned width, unsigned height,
                                 const std::filesystem::path& assets)
{
    try
    {
        std::string setB;
        {
            std::lock_guard guard(gMutex);
            setB = gPresetBWeightsSet;
        }
        if (IsInt8PresetB(preset))
        {
            std::filesystem::path modelBFolder, modelBPlan;
            unsigned modelBSet = 0;
            if (!ResolveInt8ModelB(assets, setB, modelBFolder, modelBPlan, modelBSet))
                throw std::runtime_error(
                    "INT8 Preset B files are missing (expected OptiScaler/nvfp4/int8/modelB/modelB_i8.plan and "
                    "int8_set<n>.bin/.txt with blendweight)");
            auto options = NrHost::Int8ModelBOptions(assets / L"int8", modelBFolder);
            options.plan = modelBPlan;
            return NrPassRuntime::CreateTrackedHost(
                device, NrPassRuntime::Model { NrPassRuntime::Backend::Host, modelBSet }, std::move(options), width,
                height);
        }
        if (IsNvfp4PresetB(preset))
        {
            std::filesystem::path modelBFolder, modelBPlan;
            unsigned modelBSet = 0;
            std::string why;
            if (!ResolveNvfp4ModelB(assets, setB, modelBFolder, modelBPlan, modelBSet, &why))
                throw std::runtime_error(why);
            auto options = NrHost::FourBitModelBOptions(assets, modelBFolder, modelBSet);
            options.plan = modelBPlan;
            return NrPassRuntime::CreateTrackedHost(
                device, NrPassRuntime::Model { NrPassRuntime::Backend::Nvfp4, modelBSet }, std::move(options), width,
                height);
        }
        auto options = IsInt8(preset) ? NrHost::Int8Options(assets / L"int8")
                     : IsFp8(preset)  ? NrHost::Fp8Options(assets / L"fp8")
                                      : NrHost::FourBitOptions(assets, false);
        return NrPassRuntime::CreateTrackedHost(device, SelectModel(preset), std::move(options), width, height);
    }
    catch (const std::exception& e)
    {
        std::lock_guard guard(gMutex);
        gHostProblemPreset = preset;
        gHostProblem = std::string(IsInt8(preset) ? "INT8 model: " : IsFp8(preset) ? "FP8 model: " : "NVFP4 model: ") + e.what();
        Say("Could not create native NR model: " + std::string(e.what()));
        return {};
    }
}

bool RunHost(const std::shared_ptr<void>& host, ID3D12GraphicsCommandList* list, const HostPass& pass)
{
    if (!host)
        return false;
    {
        std::lock_guard guard(gMutex);
        const auto& activeEnableErr = IsNvfp4PresetB(gEvaluatingPreset) ? gCoreFourBitProblem : gEnableProblem;
        if (gOurs && !gHostOnly && (!gOn || !activeEnableErr.empty() || !gSetMissing.empty()))
            return false;
    }
    try
    {
        NrHost::Settings settings;
        settings.style = pass.style;
        settings.intensity = pass.intensity;
        settings.structure = pass.structure;
        settings.tone = pass.tone;
        settings.skin = pass.skin;
        settings.autoMask = pass.autoMask;
        settings.mvScaleX = pass.mvScaleX;
        settings.mvScaleY = pass.mvScaleY;
        static_cast<NrHost::Host*>(host.get())->Evaluate(list, pass.colour, pass.motion, pass.output, settings,
                                                         pass.reset || !pass.motion);
        std::lock_guard guard(gMutex);
        gHostRan = true;
        gHostProblem.clear();
        return true;
    }
    catch (const std::exception& e)
    {
        std::lock_guard guard(gMutex);
        gHostProblemPreset = gEvaluatingPreset;
        gHostProblem = std::string(IsInt8(gEvaluatingPreset) ? "INT8 model: " : IsFp8(gEvaluatingPreset) ? "FP8 model: " : "NVFP4 model: ") + e.what();
        return false;
    }
}

void SetComparison(unsigned shownModel, const char* note)
{
    gComparisonShown = shownModel;
    std::lock_guard guard(gMutex);
    gComparisonNote = note ? note : "";
}
unsigned ComparisonShown() { return gComparisonShown; }
std::string ComparisonNote()
{
    std::lock_guard guard(gMutex);
    return gComparisonNote;
}

void* WrapNvapi(unsigned id, void* original)
{
    if (!original)
        return original;
    // The rest-of-the-network layer outermost (it recognises Model A by the runtime's own sequence of launches), then
    // the fused blocks: each of their launches replaces one of the runtime's, so the feed-forward layer below still
    // counts the launches of an evaluation as the runtime made them.
    // The FP8 models outside them all: they count the runtime's own launches of an evaluation (the 4-bit layers are
    // paused in their passes).
    return NrFp8::WrapNvapi(id, NrNet4::WrapNvapi(id, NrSwin4::WrapNvapi(id, NrFfnV2::WrapNvapi(id, original))));
}

void Configure(bool wanted, const std::filesystem::path& assets)
{
    std::lock_guard guard(gMutex);
    if (!wanted || (gOn && assets == gAssets))
        return;
    gOn = true;
    gAssets = assets;
    gFourBitCompleteSets.clear();
    gFp8CompleteSets.clear();
    gEnableProblem.clear();
    gCoreFourBitProblem.clear();
    TryReadInitialSetBFromIni(assets);
    if (!gAskedDestroy)
    {
        // The runtime asks NvAPI for an entry point when it first needs it. Ask for the two destroy calls now, through
        // the hook, so the layers can destroy their own kernels even before the runtime has destroyed anything.
        gAskedDestroy = true;
        if (const HMODULE nvapi = GetModuleHandleW(L"nvapi64.dll"))
            if (const auto query = reinterpret_cast<void* (*) (unsigned)>(GetProcAddress(nvapi, "nvapi_QueryInterface")))
                for (const unsigned id : { 0x41c65285u, 0xdf295ea6u }) // DestroyCuModule, DestroyCuFunction
                    query(id);
    }
    const auto failed = [](const char* what, const std::exception& e, bool coreLayer)
    {
        const std::string entry = std::string(what) + ": " + e.what();
        gEnableProblem += (gEnableProblem.empty() ? "" : "; ") + entry;
        if (coreLayer)
            gCoreFourBitProblem += (gCoreFourBitProblem.empty() ? "" : "; ") + entry;
    };
    try
    {
        NrFfnV2::Options options;
        options.modelFolders = true;
        options.trained = true;
        options.assets = assets;
        options.minTokens = 0; // every size: the 4-bit model is the 4-bit feed-forward too, whatever the picture size
        NrFfnV2::Enable(options);
    }
    catch (const std::exception& e)
    {
        failed("feed-forward", e, true);
    }
    try
    {
        NrSwin4::Options options;
        options.assets = assets / L"swin4";
        options.widths = 12; // 256 and 128: the fastest mix at 4K
        options.set = 1;     // the trained codes; a pass-in-one model's own set is chosen per evaluation
        NrSwin4::Enable(options);
    }
    catch (const std::exception& e)
    {
        NrSwin4::Disable();
        failed("fused blocks", e, false);
    }
    try
    {
        NrNet4::Options options;
        options.assets = assets;
        options.family[NrNet4::Split].groups = 63;
        options.family[NrNet4::Vit].groups = 7;
        options.family[NrNet4::Split].trained = true;
        options.family[NrNet4::Vit].trained = true;
        NrNet4::Enable(options);
    }
    catch (const std::exception& e)
    {
        NrNet4::Disable();
        failed("split blocks and transformer", e, true);
    }
    gFp8Problem.clear();
    try
    {
        NrFp8::Options options;
        options.assets = assets / L"fp8";
        NrFp8::Enable(options);
    }
    catch (const std::exception& e)
    {
        gFp8Problem = std::string("FP8 models: ") + e.what();
        Say("FAILED to load the FP8 models, so a pass that asks for one is not applied: " + std::string(e.what()));
    }
    // Idle until an evaluation asks: other users of the same NvAPI calls (DLSS itself) pass straight through.
    NrPassRuntime::EnableFourBit(false);
    gWhy.clear();
    gRunning = gToldFailed = false;
    if (gEnableProblem.empty())
        Say("loaded, assets " + assets.string());
    else
        Say("FAILED to load, so a pass that asks for a 4-bit model is not applied: " + gEnableProblem);
}

namespace {
std::string Fp8AssetProblem(unsigned set)
{
    if (!gOn) return "the FP8 models were not loaded";
    if (!gFp8Problem.empty()) return gFp8Problem;
    if (HasCachedSet(gFp8CompleteSets, set)) return {};
    std::string missing;
    if (!NrFp8::SetComplete(set, &missing)) return "FP8 model unavailable: " + missing;
    gFp8CompleteSets.push_back(set);
    return {};
}
}

std::string Fp8SetupProblem(unsigned preset)
{
    std::lock_guard guard(gMutex);
    return Fp8AssetProblem(Fp8Set(preset));
}

bool BeginEvaluation(unsigned requestedPreset, ID3D12GraphicsCommandList* commands)
{
    std::lock_guard guard(gMutex);
    gEvaluatingPreset = requestedPreset;
    const auto model = SelectModel(requestedPreset);
    gOurs = model.backend != NrPassRuntime::Backend::Nvidia;
    gFp8 = model.backend == NrPassRuntime::Backend::Fp8;
    gHostOnly = model.backend == NrPassRuntime::Backend::Host;
    gHostRan = false;
    if (gHostOnly)
    {
        if (IsInt8(requestedPreset) && !gInt8Enabled)
        {
            gSetMissing = "INT8 NR models are disabled in HispaGUI (DlssNr.Int8Enabled=false)";
            return false;
        }
        if (IsFp8(requestedPreset) && !gFp8Enabled)
        {
            gSetMissing = "FP8 NR models are disabled in HispaGUI (DlssNr.Fp8Enabled=false)";
            return false;
        }
        // The whole pass runs on the own pass host: none of the layers has anything to do.
        try
        {
            NrPassRuntime::Activate(model, commands);
        }
        catch (const std::exception& e)
        {
            gSetMissing = e.what();
            return false;
        }
        gSetMissing.clear();
        return true;
    }
    if (gFp8)
    {
        if (!gFp8Enabled)
        {
            gSetMissing = "FP8 NR models are disabled in HispaGUI (DlssNr.Fp8Enabled=false)";
            return false;
        }
        // NVIDIA's kernels with our records: no 4-bit kernel runs.
        gSetMissing = Fp8AssetProblem(model.weights);
        if (!gSetMissing.empty()) return false;
        try
        {
            NrPassRuntime::Activate(model, commands);
        }
        catch (const std::exception& e)
        {
            gSetMissing = e.what();
            return false;
        }
        gFp8Faults = NrFp8::Faults();
        gFp8Completed = NrFp8::Completed();
        return true;
    }
    const bool nvfp4B = IsNvfp4PresetB(requestedPreset);
    const auto& activeEnableErr = nvfp4B ? gCoreFourBitProblem : gEnableProblem;
    const auto taken = nvfp4B ? NrFfnV2::kDefaultSet : NrPassRuntime::BindFourBitWeights(model);
    if (nvfp4B)
    {
        NrNet4::UseSet(NrNet4::kDefaultSet);
        NrFfnV2::UseSet(NrFfnV2::kDefaultSet);
    }
    gSetMissing.clear();
    if (gOurs && !IsKnown(requestedPreset))
        gSetMissing = "model " + std::to_string(requestedPreset) + " was removed from this build; choose another NR model";
    else if (gOurs && gOn && activeEnableErr.empty())
    {
        if (nvfp4B)
        {
            std::filesystem::path bFolder, bPlan;
            unsigned bSet = 0;
            std::string bWhy;
            if (!ResolveNvfp4ModelB(gAssets, gPresetBWeightsSet, bFolder, bPlan, bSet, &bWhy))
                gSetMissing = std::move(bWhy);
        }
        else if (!HasCachedSet(gFourBitCompleteSets, taken))
        {
            // Every part of the model: a layer whose file of this set is absent would run another set's weights instead.
            std::string file;
            if (!NrSwin4::SetComplete(taken, &file) || !NrNet4::SetComplete(taken, &file) ||
                !NrFfnV2::SetComplete(taken, &file))
                gSetMissing = "a weight file of this model is missing or incomplete (OptiScaler/nvfp4/" + file + ")";
            else
                gFourBitCompleteSets.push_back(taken);
        }
    }
    if (gOurs && (!gOn || !gSetMissing.empty() || !activeEnableErr.empty())) return false;
    NrPassRuntime::Activate(model, commands);
    if (gOurs) gBefore = NrPassRuntime::ReadWork();
    return true;
}

void EndEvaluation(ID3D12GraphicsCommandList* list) { NrPassRuntime::End(list); }

bool OursRan(bool whole)
{
    std::lock_guard guard(gMutex);
    if (!gOurs)
        return true;
    gRefused.clear();
    gLastHostOnly = gHostOnly;
    const bool nvfp4B = IsNvfp4PresetB(gEvaluatingPreset);
    gLastNvfp4PresetB = nvfp4B;
    const auto& activeEnableErr = nvfp4B ? gCoreFourBitProblem : gEnableProblem;
    std::string why;
    if (gHostOnly)
    {
        if (!gHostRan)
            why = gHostProblem.empty()
                      ? (IsFp8(gEvaluatingPreset) ? "the FP8 model's pass was not run" : "the INT8 model's pass was not run")
                      : gHostProblem;
    }
    else if (gFp8)
    {
        if (!gOn)
            why = "the FP8 models were not loaded";
        else if (!gFp8Problem.empty())
            why = gFp8Problem;
        else if (!gSetMissing.empty())
            why = gSetMissing;
        else if (NrFp8::Faults() != gFp8Faults)
            why = NrFp8::Problem();
        else if (NrFp8::Completed() == gFp8Completed)
            why = "the FP8 model did not see this pass's evaluation (" + NrFp8::Status(false) + ")";
    }
    else if (!gOn)
        why = "the 4-bit kernels were not loaded";
    else if (!activeEnableErr.empty())
        why = activeEnableErr;
    else if (!gHostRan && gHostProblemPreset == gEvaluatingPreset && !gHostProblem.empty())
        why = gHostProblem;
    else if (!gSetMissing.empty())
        why = gSetMissing;
    else if (!gHostRan)
        why = "the NVFP4 host did not record this pass";
    else
    {
        const auto now = NrPassRuntime::ReadWork();
        if (!nvfp4B && (!now.swinActive || now.swin <= gBefore.swin))
            why = "fused blocks: " + NrSwin4::Status(false);
        else if (whole && now.net <= gBefore.net)
            why = "split blocks and transformer: " + NrNet4::Status(false);
        else if (whole && now.ffn <= gBefore.ffn)
            why = "feed-forward: " + NrFfnV2::Status(false);
        // Our kernels ran, but not all of the pass: a launch that was left to the runtime's kernel and weights, or run
        // with another weight set, makes the picture a mix of two models.
        else if (!nvfp4B && now.swinFaults > gBefore.swinFaults)
            why = "part of this pass ran with the runtime's own weights (fused blocks: " + NrSwin4::Status(false) + ")";
        else if (now.netFaults > gBefore.netFaults)
            why = "part of this pass ran without our kernels or weights (split blocks and transformer: " +
                  NrNet4::Status(false) + ")";
        else if (now.ffnFaults > gBefore.ffnFaults)
            why = "part of this pass ran without our kernels or weights (feed-forward: " + NrFfnV2::Status(false) + ")";
    }
    if (why.empty())
    {
        if (!gRunning)
            Say(gHostOnly ? std::string(IsFp8(gEvaluatingPreset)
                                            ? "running: this pass is an FP8 model of ours on the own pass host"
                                            : "running: this pass is an INT8 model of ours on the own pass host")
                : gFp8    ? "running: this pass is an FP8 model of ours (NVIDIA's kernels with our weights) | " + NrFp8::Status(false)
                : nvfp4B  ? "running: this pass is Preset B (Model B) on our 4-bit + FP8 sm120 kernels | " +
                                NrNet4::Status(false) + " | " + NrFfnV2::Status(false)
                          : "running: this pass is our 4-bit kernels | " + NrSwin4::Status(false) + " | " + NrNet4::Status(false));
        gRunning = true;
        gToldFailed = false;
        gWhy.clear();
        return true;
    }
    gRunning = false;
    gWhy = std::move(why);
    if (!gToldFailed)
    {
        gToldFailed = true;
        Say(std::string("FAILED: the pass asked for ") +
            (gHostOnly ? (IsFp8(gEvaluatingPreset) ? "an FP8" : "an INT8") : gFp8 ? "an FP8" : "a 4-bit") +
            " model and it did not run, so the pass is not applied (no fallback to the original model): " + gWhy);
    }
    return false;
}

void Refuse(const char* reason)
{
    std::lock_guard guard(gMutex);
    const std::string text = reason ? reason : "";
    if (gRefused != text)
        Say("FAILED: " + text + "; the pass is not applied (no fallback to the original model)");
    gRefused = text;
    gRunning = false;
}

std::string Problem()
{
    std::lock_guard guard(gMutex);
    if (!gRefused.empty())
        return gRefused;
    // (An INT8 or hosted FP8 pass uses none of the 4-bit layers; NVFP4 Preset B uses split/vit + ffn_v2 only.)
    const auto& activeEnableErr = gLastNvfp4PresetB ? gCoreFourBitProblem : gEnableProblem;
    if (!activeEnableErr.empty() && !gLastHostOnly)
        return activeEnableErr;
    return gWhy;
}

bool Running()
{
    std::lock_guard guard(gMutex);
    return gRunning;
}

unsigned long long RetireIdle(ID3D12Device* device, unsigned evaluations)
{
    // Three sizes stay ready (a game that steps its render resolution moves between a few), and every size a pass of
    // this frame used, so that a frame with more than three pass sizes does not allocate them again each frame.
    return NrFfnV2::RetireIdleSizes(device, 3, evaluations);
}

void FreeRetired(ID3D12Device* device, unsigned long long ticket) { NrFfnV2::FreeRetired(device, ticket); }

void ReleaseUnusedWeights(ID3D12Device* device, unsigned keepFp8Set)
{
    NrHost::ReleaseUnusedRecords(device);
    NrFp8::ReleaseUnusedWeights(device, keepFp8Set);
}

void Release(ID3D12Device* device)
{
    NrHost::ReleaseDevice(device);
    {
        std::lock_guard guard(gMutex);
        if (!gOn)
            return;
        gRunning = false;
    }
    NrFfnV2::ReleaseDevice(device);
    NrSwin4::ReleaseDevice(device);
    NrNet4::ReleaseDevice(device);
    NrFp8::ReleaseDevice(device);
    Say("released the 4-bit kernels, the FP8 records, weights and buffers of a device");
}

std::string Status()
{
    return "feed-forward: " + NrFfnV2::Status(true) + " | fused blocks: " + NrSwin4::Status(true) + " | network: " +
           NrNet4::Status(true) + " | FP8 models: " + NrFp8::Status(true);
}
} // namespace DlssNr::Nvfp4
