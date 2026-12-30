#pragma once

#include <Windows.h>
#include <string>

namespace Reflex2ExternalPolicy
{

constexpr bool ShouldObserveExternalApi(bool isD3D12, bool runtimeAvailable, bool frameWarpEnabled) noexcept
{
    return isD3D12 && runtimeAvailable && frameWarpEnabled;
}

constexpr bool CanSuppressFgFor1xHudless(bool nativeFgPassthrough, bool nonDlssgFgOutput,
                                         bool optiScalerInterceptsDlssgInput) noexcept
{
    return !nativeFgPassthrough && !nonDlssgFgOutput && !optiScalerInterceptsDlssgInput;
}

inline bool FileExistsWin32(const wchar_t* fullPath) noexcept
{
    if (!fullPath || fullPath[0] == L'\0')
        return false;
    const DWORD attrs = ::GetFileAttributesW(fullPath);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline bool HasLatewarpDllInDir(const std::wstring& dir) noexcept
{
    if (dir.empty())
        return false;
    std::wstring full = dir;
    if (full.back() != L'\\' && full.back() != L'/')
        full.push_back(L'\\');
    full.append(L"nvngx_latewarp.dll");
    return FileExistsWin32(full.c_str());
}

} // namespace Reflex2ExternalPolicy
