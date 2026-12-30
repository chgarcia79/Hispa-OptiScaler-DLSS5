// Records a complete Model A pass through NvAPI CUDA-on-D3D12 for INT8, NVFP4 and the hosted FP8 models.
// The selected plan defines kernel arguments and intermediate lifetimes. Each host owns its model buffers,
// GPU texture handles and temporal history for one resolution and weight set.
//
// Kernel sets (NR_HOST_ASSETS, folders separated by ';', each optionally '@<code>'): manifests in the NrAmpere format
// (nvfp4/NrAmpere.h), launch numbers -1..156 (-1 = the leading copy and 156 = the colour step of the Natural and
// Cinematic styles). Codes: sm86 / sm120 (.sm86.cubin / .sm120.cubin), sm86ptx (.sm86.ptx.fatbin, the RTX 30 code
// compiled by the driver; lab only), nvidia (NVIDIA's own cubins as a lab reference; lab only, never shipped).
//
// Environment: NR_HOST=1 on / 0 off (unset: on by default for RTX 30, 40 and 50); NR_HOST_ASSETS
// kernel folders (default <exe>/nvfp4/host, where the plan also is); NR_HOST_CODE default code (default: the GPU's
// own: sm86 on RTX 30 and 40, sm120 on RTX 50); NR_HOST_PLAN plan file; NR_FP8_ASSETS records (as NrFp8);
// NR_HOST_LAB=1 allows lab-only codes; NR_HOST_BARRIERS=all a UAV barrier before every launch; NR_HOST_LAYOUT=3108 the
// 310.8 input-block layout (NVIDIA's 310.8 cubins only); NR_HOST_TRACE=<file> our parameter blocks per evaluation;
// NR_HOST_TRACE_RUNTIME=<file> the runtime's (for comparison); NR_HOST_REPORT=<file> counters after each evaluation.
// Every problem throws; the message ends "Nothing was shown." and nothing falls back to NVIDIA's runtime.
#pragma once
#include <d3d12.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace NrHost {

struct Settings {
    unsigned style = 0;                 // 0 Standard, 1 Natural, 2 Cinematic
    float intensity = 1.f, structure = 1.f, tone = 0.f, skin = -1.f;
    bool autoMask = true;
    float mvScaleX = 1.f, mvScaleY = 1.f;
};

struct Options {
    bool enabled = false, fourBit = false, mixedOriginal = false;
    std::filesystem::path plan, records;
    std::string recordsName = "fp8_set";   // <records>/<recordsName><set>.txt and .bin
    std::vector<std::pair<std::filesystem::path, std::string>> kernels;   // folder, code ("" = the default code)
    std::string code;                   // default code; "" = by GPU architecture
    std::filesystem::path fixes;        // kernel files here are used instead of the ones with the same name in `kernels` ("" = none)
    bool lab = false, barriersAll = false;
    unsigned layout = 3109;
    std::filesystem::path trace, report;
    std::filesystem::path timing;       // NR_HOST_TIMING: GPU microseconds per launch (lab)
    // The four-bit host with a model that is not Model A (Model B): `records` then holds FP8 records of every launch and
    // these files hold the four-bit ones, in the layouts of split4.bin, vit4.bin, ffn_v2_trained.bin and ffn_v2.txt.
    // Launches no four-bit layer runs take the kernels of `kernels`, or of `fp8Kernels` (sm120) where those have none.
    // The fused four-bit Swin blocks stay off: they carry Model A's weights.
    struct ModelFiles { std::filesystem::path split, vit, ffn, ffnList; };
    std::optional<ModelFiles> model;
    std::filesystem::path fp8Kernels;
    bool callerTracksGpuLifetime = false; // Caller holds the host until its command lists can no longer execute.
};
// NR_HOST_* keys; throws on malformed values. `exeDir` gives the defaults (<exe>/nvfp4/host/...).
Options FromEnvironment(const std::filesystem::path& exeDir);
// NR_HOST=1 on, NR_HOST=0 off; unset: on by default (RTX 30, 40 and 50).
bool Requested(ID3D12Device* device = nullptr);
// NVFP4 on RTX 50. Standalone Original can select an FP8 equivalent for individual layers.
Options FourBitOptions(const std::filesystem::path& assets, bool allowMixedOriginal);
// NVFP4 Model B (Preset B small network, RTX 50 sm120, #506): 4-bit split/vit/ffn_v2 + FP8 sm120 fused Swin & pre/post.
Options FourBitModelBOptions(const std::filesystem::path& assets, const std::filesystem::path& modelBFolder, unsigned modelBSet);
// INT8 uses the GPU's architecture and the kernels, plan and quantized records in int8/.
Options Int8Options(const std::filesystem::path& folder);
// INT8 Model B (Preset B small network, #454): kernels from int8Folder, modelB_i8.plan and int8_set<n> records from modelBFolder.
Options Int8ModelBOptions(const std::filesystem::path& int8Folder, const std::filesystem::path& modelBFolder);
// FP8 uses the GPU's architecture and the kernels, plan and FP8 records in fp8/.
Options Fp8Options(const std::filesystem::path& folder);

class Host {
public:
    // Loads the plan, the kernel set(s) and the records of `set`; checks the GPU; allocates for width x height.
    static std::unique_ptr<Host> Create(ID3D12Device* device, const Options& options, unsigned width, unsigned height, unsigned set);
    ~Host();
    // Records one whole evaluation on `commands`. `motion` may be null only when `reset` is true.
    void Evaluate(ID3D12GraphicsCommandList* commands, ID3D12Resource* colour, ID3D12Resource* motion, ID3D12Resource* output,
                  const Settings& settings, bool reset);
    unsigned Width() const;
    unsigned Height() const;
    unsigned Set() const;
    unsigned long long Evaluations() const;
    std::string Status() const;
    struct Impl;
private:
    explicit Host(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl;
};

// After the GPU can no longer run lists that used this device's objects.
void ReleaseDevice(ID3D12Device* device);
// Releases cached weight record buffers on `device` that are no longer referenced by any live Host (#450).
void ReleaseUnusedRecords(ID3D12Device* device);
void SetLog(void (*log)(const char* line));
// The driver's own nvapi_QueryInterface where the process hooks it (NrPassBorrow::DriverQueryInterface); before the first Create.
void SetDriverQuery(void* query);
// Lab: an NvAPI layer that writes the runtime's own launches (names, shapes, parameter bytes) to NR_HOST_TRACE_RUNTIME.
void* WrapNvapi(unsigned id, void* original);

}  // namespace NrHost
