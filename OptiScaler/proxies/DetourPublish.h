#pragma once

#include <atomic>
#include <detours/detours.h>

// Once DetourTransactionCommit completes, the hook is immediately active across all threads.
// Publish the trampoline into *original (and optional *proxySlot) with release ordering BEFORE
// committing so concurrent threads entering the detour never dereference a null or stale pointer.
template <typename PFN>
inline LONG AttachAndPublish(PFN& addr, PVOID method, PFN* original = nullptr, PFN* proxySlot = nullptr)
{
    if (addr == nullptr || method == nullptr)
    {
        if (original != nullptr)
            std::atomic_ref<PFN>(*original).store(nullptr, std::memory_order_release);
        return ERROR_INVALID_HANDLE;
    }

    const PFN previousProxy =
        proxySlot != nullptr ? std::atomic_ref<PFN>(*proxySlot).load(std::memory_order_acquire) : nullptr;

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());

    PDETOUR_TRAMPOLINE trampoline = nullptr;
    const LONG attachResult = DetourAttachEx(&(PVOID&) addr, method, &trampoline, nullptr, nullptr);

    if (attachResult == NO_ERROR)
    {
        const auto published = reinterpret_cast<PFN>(trampoline);
        if (proxySlot != nullptr)
            std::atomic_ref<PFN>(*proxySlot).store(published, std::memory_order_release);
        if (original != nullptr)
            std::atomic_ref<PFN>(*original).store(published, std::memory_order_release);
    }

    // If DetourAttachEx failed, DetourTransactionCommit returns the same error and rolls back.
    const LONG result = DetourTransactionCommit();

    if (result != NO_ERROR)
    {
        if (proxySlot != nullptr)
            std::atomic_ref<PFN>(*proxySlot).store(previousProxy, std::memory_order_release);
        if (original != nullptr)
            std::atomic_ref<PFN>(*original).store(nullptr, std::memory_order_release);
    }

    return result;
}
