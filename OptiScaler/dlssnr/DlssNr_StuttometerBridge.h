#pragma once
// Zero-crash, noexcept hybrid bridge between HispaOptiScaler OSD and Stuttometer ETW runner.
// Non-blocking on the render thread: 0.00 ms cost when OSD section is closed.
#include <Config.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace DlssNr
{
struct StuttometerHitch { float stallMs = 0.0f; float confidence = 0.0f; char cause[48] {}; char driver[48] {}; };

class StuttometerBridge
{
  public:
    static StuttometerBridge& Instance() noexcept { static StuttometerBridge s; return s; }
    bool IsActive() const noexcept { return _active.load(std::memory_order_relaxed); }

    bool IsExecutablePresent() noexcept {
        try {
            const uint64_t now = GetTickCount64();
            std::lock_guard<std::mutex> lk(_mtx);
            if (_lastCheckTick != 0 && (now - _lastCheckTick) < 2000ULL) return _exePresent;
            _lastCheckTick = now; _resolvedExe = ResolveExePathLocked(); _exePresent = FileExistsW(_resolvedExe);
            return _exePresent;
        } catch (...) { return false; }
    }

    void MaybeAutoStart(const ::Config* cfg) noexcept {
        if (!cfg || !cfg->StuttometerAutoStart.value_or_default()) return;
        bool exp = false;
        if (_autoStartTried.compare_exchange_strong(exp, true, std::memory_order_relaxed)) StartAsync(cfg);
    }

    bool StartAsync(const ::Config* cfg) noexcept {
        try {
            if (!IsExecutablePresent()) { SetStatus("Stuttometer no detectado", true); _active.store(false, std::memory_order_relaxed); return false; }
            const std::wstring dir = ResolveBridgeDir();
            if (dir.empty()) { SetStatus("LOCALAPPDATA no disponible", true); return false; }
            if (const size_t s = dir.rfind(L'\\'); s != std::wstring::npos) CreateDirectoryW(dir.substr(0, s).c_str(), nullptr);
            CreateDirectoryW(dir.c_str(), nullptr);

            const DWORD pid = GetCurrentProcessId();
            const std::wstring base = dir + L"\\", pidW = std::to_wstring(pid);
            const std::wstring reqPath = base + L"active_request_" + pidW + L".json", hbPath = base + L"heartbeat_" + pidW + L".json", sessPath = base + L"stutto_session_" + pidW + L".jsonl";
            DeleteFileW((base + L"stop_" + pidW + L".flag").c_str()); DeleteFileW(hbPath.c_str());

            static constexpr const char* kPresets[4] = { "balanced", "competitive", "conservative", "forensic" };
            const int pIdx = cfg ? std::clamp(cfg->StuttometerPreset.value_or_default(), 0, 3) : 0;
            const float sMult = cfg ? std::clamp(cfg->StuttometerSpikeMultiplier.value_or_default(), 1.2f, 6.0f) : 2.0f;
            const float mDelta = cfg ? std::clamp(cfg->StuttometerMinSpikeDeltaMs.value_or_default(), 1.0f, 30.0f) : 4.0f;
            const bool tSal = cfg ? cfg->StuttometerTransitionSalience.value_or_default() : true;
            const bool aTrg = cfg ? cfg->StuttometerAudioTrigger.value_or_default() : true;

            std::wstring exeCopy;
            { std::lock_guard<std::mutex> lk(_mtx); exeCopy = _resolvedExe; _sessionPath = sessPath; _tailOffset = 0; _hitchCount = 0; _hitchHead = 0; }
            char aBuf[16] {}, bBuf[16] {}; FmtDot(aBuf, sizeof(aBuf), sMult); FmtDot(bBuf, sizeof(bBuf), mDelta);
            const std::string json = "{\"targetPid\":" + std::to_string(pid) + ",\"preset\":\"" + kPresets[pIdx] +
                "\",\"spikeMultiplier\":" + aBuf + ",\"spikeMult\":" + aBuf + ",\"minSpikeDeltaMs\":" + bBuf + ",\"minDeltaMs\":" + bBuf +
                ",\"transitionSalience\":" + (tSal ? "true" : "false") + ",\"audioTrigger\":" + (aTrg ? "true" : "false") +
                ",\"sessionFile\":\"" + WideToUtf8Esc(sessPath) + "\",\"stuttometerExe\":\"" + WideToUtf8Esc(exeCopy) + "\"}";
            if (!WriteFileBytes(reqPath, json.data(), static_cast<DWORD>(json.size()))) { SetStatus("No se pudo escribir active_request", true); return false; }

            const uint32_t gen = _gen.fetch_add(1, std::memory_order_relaxed) + 1;
            _active.store(true, std::memory_order_relaxed); SetStatus("Iniciando puente Stuttometer...", false);
            std::thread([this, gen, hbPath]() noexcept { LaunchWorker(gen, hbPath); }).detach();
            return true;
        } catch (...) { _active.store(false, std::memory_order_relaxed); SetStatus("Error interno al iniciar Stuttometer", true); return false; }
    }

    void StopAsync() noexcept {
        try {
            _gen.fetch_add(1, std::memory_order_relaxed); _active.store(false, std::memory_order_relaxed);
            if (const std::wstring dir = ResolveBridgeDir(); !dir.empty()) WriteFileBytes(dir + L"\\stop_" + std::to_wstring(GetCurrentProcessId()) + L".flag", "stop", 4);
            SetStatus("Detenido", false);
        } catch (...) {}
    }

    void PollLiveReports() noexcept {
        try {
            const uint64_t now = GetTickCount64(); std::wstring sessPath; int64_t off = 0;
            { std::lock_guard<std::mutex> lk(_mtx); if ((_lastPollTick != 0 && (now - _lastPollTick) < 500ULL) || _sessionPath.empty()) return; _lastPollTick = now; sessPath = _sessionPath; off = _tailOffset; }
            HANDLE h = CreateFileW(sessPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) return;
            LARGE_INTEGER sz {}, seek {};
            if (!GetFileSizeEx(h, &sz) || sz.QuadPart == 0) { CloseHandle(h); return; }
            if (sz.QuadPart < off) off = 0;
            if (sz.QuadPart == off) { CloseHandle(h); return; }
            seek.QuadPart = off;
            if (!SetFilePointerEx(h, seek, nullptr, FILE_BEGIN)) { CloseHandle(h); return; }
            const DWORD want = static_cast<DWORD>(std::min<int64_t>(sz.QuadPart - off, 65536LL));
            std::string chunk(want, '\0'); DWORD got = 0;
            const BOOL ok = ReadFile(h, chunk.data(), want, &got, nullptr); CloseHandle(h);
            if (!ok || got == 0) return;
            chunk.resize(got);
            const size_t lastNl = chunk.rfind('\n');
            if (lastNl == std::string::npos) return;
            for (size_t pos = 0, nl = 0; pos <= lastNl && (nl = chunk.find('\n', pos)) != std::string::npos && nl <= lastNl; pos = nl + 1)
                if (nl > pos) ParseJsonLine(chunk.substr(pos, nl - pos));
            std::lock_guard<std::mutex> lk(_mtx); _tailOffset = off + static_cast<int64_t>(lastNl + 1);
        } catch (...) {}
    }

    void GetSnapshot(bool& act, bool& warn, std::string& st, std::array<StuttometerHitch, 5>& out, size_t& cnt) noexcept {
        try {
            act = _active.load(std::memory_order_relaxed); std::lock_guard<std::mutex> lk(_mtx);
            warn = _warn; st = _status; cnt = _hitchCount;
            for (size_t i = 0; i < _hitchCount; ++i) out[i] = _hitches[(_hitchHead + 5 - 1 - i) % 5];
        } catch (...) { cnt = 0; }
    }

  private:
    void LaunchWorker(uint32_t gen, const std::wstring& hbPath) noexcept {
        try {
            wchar_t cmd[] = L"schtasks.exe /Run /TN \"HispaGameControl_Stuttometer_Runner\"";
            STARTUPINFOW si {}; si.cb = sizeof(si); PROCESS_INFORMATION pi {}; DWORD exitCode = 1;
            BOOL ok = CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
            if (ok) { if (WaitForSingleObject(pi.hProcess, 1500) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &exitCode); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
            if (!ok || exitCode != 0) { FailTask(gen); return; }
            for (int i = 0; i < 20; ++i) {
                if (_gen.load(std::memory_order_relaxed) != gen || !_active.load(std::memory_order_relaxed)) return;
                if (FileExistsW(hbPath)) { SetStatus("Captura ETW activa (sin UAC)", false); return; }
                Sleep(150);
            }
            FailTask(gen);
        } catch (...) { FailTask(gen); }
    }

    void FailTask(uint32_t gen) noexcept { if (_gen.load(std::memory_order_relaxed) == gen) { _active.store(false, std::memory_order_relaxed); SetStatus("Tarea elevada no configurada: pulsa 'Activar Puente OSD' en HispaGameControl", true); } }

    void ParseJsonLine(const std::string& s) noexcept {
        StuttometerHitch h {};
        const bool ms = JNum(s, "stall_ms", h.stallMs) || JNum(s, "delta_ms", h.stallMs) || JNum(s, "spike_ms", h.stallMs) || JNum(s, "frametime_ms", h.stallMs);
        JStr(s, "root_cause", h.cause, sizeof(h.cause)) || JStr(s, "primary_cause", h.cause, sizeof(h.cause)) || JStr(s, "cause", h.cause, sizeof(h.cause)) || JStr(s, "category", h.cause, sizeof(h.cause));
        JStr(s, "driver", h.driver, sizeof(h.driver)) || JStr(s, "module", h.driver, sizeof(h.driver)) || JStr(s, "culprit", h.driver, sizeof(h.driver));
        if (JNum(s, "confidence", h.confidence)) h.confidence = std::clamp(h.confidence > 1.0f ? (h.confidence * 0.01f) : h.confidence, 0.0f, 1.0f);
        if (!ms && !h.cause[0] && !h.driver[0]) return;
        if (!h.cause[0]) std::snprintf(h.cause, sizeof(h.cause), "Stutter");
        if (!h.driver[0]) std::snprintf(h.driver, sizeof(h.driver), "-");
        std::lock_guard<std::mutex> lk(_mtx); _hitches[_hitchHead] = h; _hitchHead = (_hitchHead + 1) % 5; if (_hitchCount < 5) ++_hitchCount;
    }

    std::wstring ResolveExePathLocked() const noexcept {
        const std::wstring fb = L"C:\\Soft\\Juegos\\HispaGameControl\\Binarios\\Stuttometer\\stuttometer.exe", dir = ResolveBridgeDir();
        if (dir.empty()) return fb;
        HANDLE h = CreateFileW((dir + L"\\bridge_manifest.json").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return fb;
        char buf[4096] {}, exeUtf8[512] {}; DWORD got = 0; const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr); CloseHandle(h);
        if (ok && got > 0 && JStr(std::string(buf, got), "stuttometerExe", exeUtf8, sizeof(exeUtf8))) {
            if (const int n = MultiByteToWideChar(CP_UTF8, 0, exeUtf8, -1, nullptr, 0); n > 1) {
                std::wstring w(static_cast<size_t>(n - 1), L'\0'); MultiByteToWideChar(CP_UTF8, 0, exeUtf8, -1, w.data(), n); if (FileExistsW(w)) return w;
            }
        }
        return fb;
    }

    static std::wstring ResolveBridgeDir() noexcept { wchar_t b[MAX_PATH] {}; const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH); return (n > 0 && n < MAX_PATH) ? (std::wstring(b, n) + L"\\HispaGameControl\\Stuttometer") : std::wstring {}; }
    static bool FileExistsW(const std::wstring& p) noexcept { const DWORD a = p.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0; }
    static bool WriteFileBytes(const std::wstring& p, const char* d, DWORD len) noexcept { HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr); if (h == INVALID_HANDLE_VALUE) return false; DWORD w = 0; const BOOL ok = WriteFile(h, d, len, &w, nullptr); CloseHandle(h); return ok && w == len; }
    static void FmtDot(char* dst, size_t sz, float v) noexcept { std::snprintf(dst, sz, "%.2f", v); for (size_t i = 0; dst[i]; ++i) if (dst[i] == ',') dst[i] = '.'; }
    static std::string WideToUtf8Esc(const std::wstring& w) noexcept { const int n = w.empty() ? 0 : WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr); if (n <= 0) return {}; std::string raw(static_cast<size_t>(n), '\0'), out; WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), raw.data(), n, nullptr, nullptr); for (char c : raw) { if (c == '\\' || c == '"') out.push_back('\\'); out.push_back(c); } return out; }
    static size_t FindVal(const std::string& s, const char* k) noexcept { const std::string pat = std::string("\"") + k + "\""; size_t p = s.find(pat); if (p == std::string::npos) return std::string::npos; p = s.find(':', p + pat.size()); if (p == std::string::npos) return std::string::npos; while (++p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) {} return p; }
    static bool JStr(const std::string& s, const char* k, char* out, size_t sz) noexcept { const size_t p0 = FindVal(s, k); if (!out || sz < 2 || p0 >= s.size() || s[p0] != '"') return false; size_t o = 0; for (size_t p = p0 + 1; p < s.size() && s[p] != '"' && o + 1 < sz; ++p) { if (s[p] == '\\' && p + 1 < s.size()) ++p; out[o++] = s[p]; } out[o] = '\0'; return o > 0; }
    static bool JNum(const std::string& s, const char* k, float& v) noexcept { const size_t p = FindVal(s, k); if (p >= s.size()) return false; char* end = nullptr; const float f = std::strtof(s.c_str() + p, &end); if (end == s.c_str() + p) return false; v = f; return true; }
    void SetStatus(const char* msg, bool warn) noexcept { std::lock_guard<std::mutex> lk(_mtx); _status = msg ? msg : ""; _warn = warn; }

    std::mutex _mtx; std::atomic<bool> _active { false }, _autoStartTried { false }; std::atomic<uint32_t> _gen { 0 };
    uint64_t _lastCheckTick = 0, _lastPollTick = 0; bool _exePresent = false, _warn = false;
    std::wstring _resolvedExe, _sessionPath; int64_t _tailOffset = 0; std::string _status { "Inactivo" };
    std::array<StuttometerHitch, 5> _hitches {}; size_t _hitchHead = 0, _hitchCount = 0;
};
} // namespace DlssNr
