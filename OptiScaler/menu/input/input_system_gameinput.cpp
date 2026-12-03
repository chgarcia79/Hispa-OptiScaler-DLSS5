#include "pch.h"
#include "input_system_internal.h"

namespace OptiInput
{
namespace
{
constexpr wchar_t GameInputModuleName[] = L"GameInput.dll";
constexpr wchar_t WindowsGamingInputModuleName[] = L"Windows.Gaming.Input.dll";
constexpr char GameInputCreateExportName[] = "GameInputCreate";

HMODULE GetAlreadyLoadedModule(const wchar_t* moduleName) { return GetModuleHandleW(moduleName); }

void RefreshGameInputModuleStateLocked()
{
    _state.GameInputModule = GetAlreadyLoadedModule(GameInputModuleName);
    _state.WindowsGamingInputModule = GetAlreadyLoadedModule(WindowsGamingInputModuleName);

    _state.GameInputModuleLoaded = _state.GameInputModule != nullptr;
    _state.WindowsGamingInputModuleLoaded = _state.WindowsGamingInputModule != nullptr;

    if (!_state.GameInputModuleLoaded)
    {
        _state.GameInputCreateExportFound = false;
        return;
    }

    _state.GameInputCreateExportFound = GetProcAddress(_state.GameInputModule, GameInputCreateExportName) != nullptr;
}
} // namespace

void UpdateGameInputIntegrationLocked()
{
    RefreshGameInputModuleStateLocked();

    // GameInputCreate is deliberately not patched (PR #419): patching on the present/XeFG thread while the game
    // loads GameInput.dll concurrently on another thread caused access violations at GameInput.dll+0x3880 (KCD2).
}

void RemoveGameInputHooksLocked()
{
    _state.GameInputCreateHookInstalled = false;
    o_GameInputCreate = nullptr;
}

HRESULT WINAPI hkGameInputCreate(void** gameInput)
{
    return o_GameInputCreate != nullptr ? o_GameInputCreate(gameInput) : E_NOTIMPL;
}

} // namespace OptiInput
