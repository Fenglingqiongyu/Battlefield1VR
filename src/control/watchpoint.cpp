#include "control/watchpoint.h"

#include <Windows.h>
#include <TlHelp32.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <vector>

namespace bf1vr {

namespace {

constexpr uint32_t kMaxRingHits = 256;

struct WatchHit {
    uint64_t rip;
    uint64_t rsp;
    uint64_t val;
    DWORD tid;
};

struct WatchState {
    std::atomic<bool> active{false};
    uint64_t targetAddr = 0;
    uint32_t targetLen = 8;
    std::atomic<uint32_t> writeIdx{0};
    std::atomic<uint32_t> totalHits{0};
    WatchHit ring[kMaxRingHits]{};
};

WatchState g_watch;
std::mutex g_watchMutex;

// Strictly lock-free, allocation-free, log-free VEH handler.
LONG CALLBACK WatchVehHandler(PEXCEPTION_POINTERS ep) {
    if (!g_watch.active.load(std::memory_order_acquire) || !ep || !ep->ExceptionRecord || !ep->ContextRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    CONTEXT* ctx = ep->ContextRecord;
    if ((ctx->Dr6 & 1ULL) == 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // Clear Dr6 B0 and set RF (Resume Flag, bit 16) so execution continues cleanly
    ctx->Dr6 &= ~1ULL;
    ctx->EFlags |= (1UL << 16);

    uint32_t idx = g_watch.writeIdx.fetch_add(1, std::memory_order_relaxed) % kMaxRingHits;
    g_watch.ring[idx].rip = ctx->Rip;
    g_watch.ring[idx].rsp = ctx->Rsp;
    g_watch.ring[idx].tid = GetCurrentThreadId();

    uint64_t val = 0;
    const auto* ptr = reinterpret_cast<const volatile uint8_t*>(g_watch.targetAddr);
    if (g_watch.targetLen == 1) {
        val = *reinterpret_cast<const volatile uint8_t*>(ptr);
    } else if (g_watch.targetLen == 2) {
        val = *reinterpret_cast<const volatile uint16_t*>(ptr);
    } else if (g_watch.targetLen == 4) {
        val = *reinterpret_cast<const volatile uint32_t*>(ptr);
    } else {
        val = *reinterpret_cast<const volatile uint64_t*>(ptr);
    }
    g_watch.ring[idx].val = val;
    g_watch.totalHits.fetch_add(1, std::memory_order_relaxed);

    return EXCEPTION_CONTINUE_EXECUTION;
}

DWORD EncodeDr7Len(uint32_t len) {
    switch (len) {
    case 1: return 0; // 00b
    case 2: return 1; // 01b
    case 4: return 3; // 11b
    case 8: return 2; // 10b
    default: return 2;
    }
}

std::vector<DWORD> SnapshotOtherThreads() {
    std::vector<DWORD> tids;
    DWORD selfPid = GetCurrentProcessId();
    DWORD selfTid = GetCurrentThreadId();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return tids;
    }

    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.dwSize >= FIELD_OFFSET(THREADENTRY32, th32OwnerProcessID) + sizeof(DWORD)) {
                if (te.th32OwnerProcessID == selfPid && te.th32ThreadID != selfTid) {
                    tids.push_back(te.th32ThreadID);
                }
            }
            te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return tids;
}

void ApplyDr0ToThreads(const std::vector<DWORD>& tids, uint64_t addr, uint32_t len, bool enable) {
    const DWORD64 lenBits = static_cast<DWORD64>(EncodeDr7Len(len));
    // Pre-open handles before suspending any thread to avoid heap/CRT locks while suspended
    std::vector<HANDLE> handles;
    handles.reserve(tids.size());
    for (DWORD tid : tids) {
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
        if (h) {
            handles.push_back(h);
        }
    }

    for (HANDLE h : handles) {
        if (SuspendThread(h) != static_cast<DWORD>(-1)) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(h, &ctx)) {
                if (enable) {
                    ctx.Dr0 = addr;
                    ctx.Dr6 &= ~1ULL;
                    // Clear L0 (bit 0), RW0 (bits 16-17), LEN0 (bits 18-19)
                    ctx.Dr7 &= ~(1ULL | (0xFULL << 16));
                    // Set L0=1, RW0=01b (write), LEN0
                    ctx.Dr7 |= 1ULL | (1ULL << 16) | (lenBits << 18);
                } else {
                    ctx.Dr0 = 0;
                    ctx.Dr6 &= ~1ULL;
                    ctx.Dr7 &= ~(1ULL | (0xFULL << 16));
                }
                SetThreadContext(h, &ctx);
            }
            ResumeThread(h);
        }
    }

    for (HANDLE h : handles) {
        CloseHandle(h);
    }
}

} // namespace

std::string RunHardwareWriteWatch(uint64_t addr, uint32_t len, uint32_t durationMs) {
    if (addr == 0) {
        return "ERR invalid address";
    }
    if (len != 1 && len != 2 && len != 4 && len != 8) {
        return "ERR watch len must be 1, 2, 4, or 8";
    }
    if ((addr & (len - 1)) != 0) {
        return "ERR watch address must be aligned to len";
    }

    durationMs = std::min<uint32_t>(5000, std::max<uint32_t>(50, durationMs));

    std::lock_guard<std::mutex> lock(g_watchMutex);

    g_watch.targetAddr = addr;
    g_watch.targetLen = len;
    g_watch.writeIdx.store(0, std::memory_order_relaxed);
    g_watch.totalHits.store(0, std::memory_order_relaxed);
    g_watch.active.store(true, std::memory_order_release);

    PVOID veh = AddVectoredExceptionHandler(1, WatchVehHandler);
    if (!veh) {
        g_watch.active.store(false, std::memory_order_release);
        return "ERR AddVectoredExceptionHandler failed";
    }

    std::vector<DWORD> tids = SnapshotOtherThreads();
    ApplyDr0ToThreads(tids, addr, len, true);

    Sleep(durationMs);

    // Clear DR0/DR7 on all snapshotted threads + any newly spawned threads before removing VEH
    g_watch.active.store(false, std::memory_order_release);
    std::vector<DWORD> cleanupTids = SnapshotOtherThreads();
    ApplyDr0ToThreads(cleanupTids, 0, len, false);
    RemoveVectoredExceptionHandler(veh);

    uint32_t total = g_watch.totalHits.load(std::memory_order_acquire);
    uint32_t recorded = std::min<uint32_t>(total, kMaxRingHits);

    struct RipSummary {
        uint32_t count = 0;
        uint64_t lastVal = 0;
        DWORD lastTid = 0;
    };
    std::map<uint64_t, RipSummary> byRip;
    for (uint32_t i = 0; i < recorded; ++i) {
        const auto& h = g_watch.ring[i];
        auto& s = byRip[h.rip];
        ++s.count;
        s.lastVal = h.val;
        s.lastTid = h.tid;
    }

    char hdr[160];
    std::snprintf(hdr, sizeof(hdr), "OK hits=%u recorded=%u unique_rips=%zu", total, recorded, byRip.size());
    std::string out(hdr);

    for (const auto& kv : byRip) {
        char item[128];
        std::snprintf(item, sizeof(item), " rip=0x%llX(n=%u,tid=%lu,val=0x%llX)",
                      static_cast<unsigned long long>(kv.first),
                      kv.second.count,
                      kv.second.lastTid,
                      static_cast<unsigned long long>(kv.second.lastVal));
        out += item;
    }
    return out;
}

} // namespace bf1vr
