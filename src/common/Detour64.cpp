#include "Detour64.hpp"
#include "Logger.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

#include <cstring>
#include <vector>

#ifdef USE_MINHOOK
#include <MinHook.h>
#endif

namespace o2coop {

namespace {

struct DecodedInsn {
    size_t length         = 0;
    bool   isRipRelative  = false;
    size_t dispOffset     = 0; // Offset 4-bajtowego disp32 od poczatku instrukcji
    bool   isRelBranch    = false;
};

// Dekoder dlugosci popularnych instrukcji x64 wystepujacych w prologach MSVC (Win64)
DecodedInsn DecodeX64Insn(const uint8_t* p) {
    DecodedInsn res{};
    size_t i = 0;

    // Prefiksy legacy
    while (p[i] == 0x66 || p[i] == 0x67 || p[i] == 0xF2 || p[i] == 0xF3) {
        if (++i > 4) return {};
    }

    bool rexW = false;
    if ((p[i] & 0xF0) == 0x40) {
        rexW = (p[i] & 0x08) != 0;
        ++i;
    }

    uint8_t op = p[i++];

    // PUSH/POP reg (50..5F), NOP (90)
    if ((op >= 0x50 && op <= 0x5F) || op == 0x90) {
        res.length = i;
        return res;
    }
    if (op == 0x6A) { res.length = i + 1; return res; } // PUSH imm8
    if (op == 0x68) { res.length = i + 4; return res; } // PUSH imm32

    // CALL rel32 (E8) / JMP rel32 (E9)
    if (op == 0xE8 || op == 0xE9) {
        res.isRipRelative = true;
        res.isRelBranch   = true;
        res.dispOffset    = i;
        res.length        = i + 4;
        return res;
    }

    auto decodeModRM = [&](size_t& idx) {
        uint8_t modrm = p[idx++];
        uint8_t mod   = (modrm >> 6) & 3;
        uint8_t rm    = modrm & 7;
        if (mod == 0 && rm == 5) {
            res.isRipRelative = true;
            res.dispOffset    = idx;
            idx += 4;
            return;
        }
        if (mod != 3 && rm == 4) {
            uint8_t sib  = p[idx++];
            uint8_t base = sib & 7;
            if (mod == 0 && base == 5) {
                idx += 4;
            }
        }
        if (mod == 1) idx += 1;
        else if (mod == 2) idx += 4;
    };

    // MOV / LEA / XOR / CMP / TEST / ADD / SUB / OR / AND (ModR/M bez imm)
    if (op == 0x88 || op == 0x89 || op == 0x8A || op == 0x8B || op == 0x8D ||
        op == 0x31 || op == 0x33 || op == 0x39 || op == 0x3B || op == 0x85 ||
        op == 0x29 || op == 0x2B || op == 0x01 || op == 0x03 || op == 0x09 ||
        op == 0x0B || op == 0x21 || op == 0x23 || op == 0x63) {
        decodeModRM(i);
        res.length = i;
        return res;
    }

    // Group 1 imm8 (83 /r ib) np. sub rsp, 0x28
    if (op == 0x83 || op == 0xC0 || op == 0xC1) {
        decodeModRM(i);
        res.length = i + 1;
        return res;
    }

    // Group 1 imm32 (81 /r id) np. sub rsp, 0xB0 oraz MOV r/m, imm32 (C7 /0 id)
    if (op == 0x81 || op == 0xC7) {
        decodeModRM(i);
        res.length = i + 4;
        return res;
    }

    // MOV r/m8, imm8 (C6 /0 ib)
    if (op == 0xC6) {
        decodeModRM(i);
        res.length = i + 1;
        return res;
    }

    // MOV reg, imm32/imm64 (B8..BF)
    if (op >= 0xB8 && op <= 0xBF) {
        res.length = i + (rexW ? 8 : 4);
        return res;
    }

    // Dwubajtowe 0F ...
    if (op == 0x0F) {
        uint8_t op2 = p[i++];
        // SSE MOVAPS/MOVUPS/MOVDQA/MOVDQU/MOVSS/MOVSD, multi-byte NOP (0F 1F), MOVZX/MOVSX (B6/B7/BE/BF)
        if (op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 ||
            op2 == 0x6F || op2 == 0x7F || op2 == 0x1F || op2 == 0xB6 ||
            op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF || op2 == 0x2E || op2 == 0x2F) {
            decodeModRM(i);
            res.length = i;
            return res;
        }
        return {};
    }

    return {};
}

void WriteAbsJump14(uint8_t* dst, void* target) {
    // FF 25 00 00 00 00 <abs64>
    dst[0] = 0xFF;
    dst[1] = 0x25;
    dst[2] = 0x00;
    dst[3] = 0x00;
    dst[4] = 0x00;
    dst[5] = 0x00;
    uint64_t addr = reinterpret_cast<uint64_t>(target);
    std::memcpy(dst + 6, &addr, 8);
}

// Alokuje 64-bajtowa strone dla trampoliny mozliwie blisko funkcji docelowej (+/-1.5 GB),
// co pozwala bezpiecznie relokowac instrukcje RIP-relative (np. __security_cookie w prologu MSVC!)
void* AllocNearTarget(void* target, size_t size) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const uintptr_t gran  = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    const uintptr_t base  = reinterpret_cast<uintptr_t>(target) & ~(gran - 1);
    const uintptr_t maxDelta = 0x60000000ULL; // 1.5 GB (bezpiecznie ponizej +/-2 GB dla int32 disp)

    for (uintptr_t delta = gran; delta < maxDelta; delta += gran) {
        if (base > delta + 0x100000) {
            void* p = VirtualAlloc(reinterpret_cast<void*>(base - delta), size,
                                   MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (p) return p;
        }
        void* p = VirtualAlloc(reinterpret_cast<void*>(base + delta), size,
                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (p) return p;
    }
    return VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
}

struct ScopedThreadFreeze {
    std::vector<HANDLE> handles;

    ScopedThreadFreeze() {
        DWORD curPid = GetCurrentProcessId();
        DWORD curTid = GetCurrentThreadId();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return;

        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        if (Thread32First(snap, &te)) {
            do {
                if (te.th32OwnerProcessID == curPid && te.th32ThreadID != curTid) {
                    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                    if (th) {
                        if (SuspendThread(th) != static_cast<DWORD>(-1)) {
                            handles.push_back(th);
                        } else {
                            CloseHandle(th);
                        }
                    }
                }
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }

    ~ScopedThreadFreeze() {
        for (HANDLE th : handles) {
            ResumeThread(th);
            CloseHandle(th);
        }
    }
};

} // namespace

size_t Detour64::ComputeSafePatchLength(const uint8_t* code, size_t minBytes, bool allowRipRelative) {
    if (!code || minBytes > 32) return 0;
    size_t total = 0;
    while (total < minBytes) {
        DecodedInsn insn = DecodeX64Insn(code + total);
        if (insn.length == 0) return 0;
        if (insn.isRipRelative && !allowRipRelative) return 0;
        total += insn.length;
        if (total > 32) return 0;
    }
    return total;
}

Detour64::~Detour64() {
    Uninstall();
}

bool Detour64::Install(void* targetFunc, void* hookFunc, std::function<void(void*)> onBeforePatch) {
    if (m_installed || !targetFunc || !hookFunc) return false;

#ifdef USE_MINHOOK
    if (MH_CreateHook(targetFunc, hookFunc, &m_trampoline) != MH_OK) {
        O2_LOG_ERROR("Detour64(MinHook): MH_CreateHook failed for %p", targetFunc);
        return false;
    }
    if (onBeforePatch) onBeforePatch(m_trampoline);
    if (MH_EnableHook(targetFunc) != MH_OK) {
        O2_LOG_ERROR("Detour64(MinHook): MH_EnableHook failed for %p", targetFunc);
        MH_RemoveHook(targetFunc);
        m_trampoline = nullptr;
        return false;
    }
    m_target    = targetFunc;
    m_installed = true;
    return true;
#else
    const auto* code = reinterpret_cast<const uint8_t*>(targetFunc);
    size_t patchLen  = ComputeSafePatchLength(code, 14, true);
    if (patchLen < 14 || patchLen > sizeof(m_origBytes)) {
        O2_LOG_ERROR("Detour64: nie mozna bezpiecznie zdekodowac prologu pod %p (len=%zu)", targetFunc, patchLen);
        return false;
    }

    void* tramp = AllocNearTarget(targetFunc, 128);
    if (!tramp) {
        O2_LOG_ERROR("Detour64: VirtualAlloc dla trampoliny nie powiodl sie (%lu)", GetLastError());
        return false;
    }

    std::memcpy(m_origBytes, code, patchLen);
    auto* trampBytes = reinterpret_cast<uint8_t*>(tramp);
    std::memcpy(trampBytes, m_origBytes, patchLen);

    // Relokacja wszystkich instrukcji RIP-relative skopiowanych do trampoliny
    size_t offset = 0;
    while (offset < patchLen) {
        DecodedInsn insn = DecodeX64Insn(code + offset);
        if (insn.isRipRelative) {
            int32_t origDisp = 0;
            std::memcpy(&origDisp, code + offset + insn.dispOffset, 4);

            int64_t origNextRip = reinterpret_cast<int64_t>(code + offset + insn.length);
            int64_t origTarget  = origNextRip + static_cast<int64_t>(origDisp);

            int64_t newNextRip  = reinterpret_cast<int64_t>(trampBytes + offset + insn.length);
            int64_t newDisp64   = origTarget - newNextRip;

            if (newDisp64 < INT32_MIN || newDisp64 > INT32_MAX) {
                O2_LOG_ERROR("Detour64: trampolina za daleko dla relokacji RIP-relative (delta=%lld)",
                             static_cast<long long>(newDisp64));
                VirtualFree(tramp, 0, MEM_RELEASE);
                return false;
            }
            int32_t newDisp = static_cast<int32_t>(newDisp64);
            std::memcpy(trampBytes + offset + insn.dispOffset, &newDisp, 4);
        }
        offset += insn.length;
    }

    // Skok powrotny z trampoliny do reszty oryginalnej funkcji
    WriteAbsJump14(trampBytes + patchLen, reinterpret_cast<uint8_t*>(targetFunc) + patchLen);
    FlushInstructionCache(GetCurrentProcess(), tramp, patchLen + 14);

    // Publikujemy adres trampoliny PRZED spatchowaniem funkcji docelowej
    m_trampoline = tramp;
    if (onBeforePatch) {
        onBeforePatch(tramp);
    }

    bool patched = false;
    {
        ScopedThreadFreeze freeze;
        DWORD oldProt = 0;
        if (VirtualProtect(targetFunc, patchLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
            auto* dst = reinterpret_cast<uint8_t*>(targetFunc);
            WriteAbsJump14(dst, hookFunc);
            for (size_t i = 14; i < patchLen; ++i) {
                dst[i] = 0x90; // NOP padding
            }
            DWORD dummy = 0;
            VirtualProtect(targetFunc, patchLen, oldProt, &dummy);
            FlushInstructionCache(GetCurrentProcess(), targetFunc, patchLen);
            patched = true;
        } else {
            O2_LOG_ERROR("Detour64: VirtualProtect nie powiodl sie (%lu)", GetLastError());
        }
    }

    if (!patched) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        m_trampoline = nullptr;
        return false;
    }

    m_target    = targetFunc;
    m_patchLen  = patchLen;
    m_installed = true;
    O2_LOG_INFO("Detour64: zainstalowano hook %p -> %p (trampoline=%p, %zu bajtow)",
                targetFunc, hookFunc, tramp, patchLen);
    return true;
#endif
}

void Detour64::Uninstall() {
    if (!m_installed) return;

#ifdef USE_MINHOOK
    MH_DisableHook(m_target);
    MH_RemoveHook(m_target);
    m_trampoline = nullptr;
    m_target     = nullptr;
    m_installed  = false;
#else
    {
        ScopedThreadFreeze freeze;
        DWORD oldProt = 0;
        if (VirtualProtect(m_target, m_patchLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
            std::memcpy(m_target, m_origBytes, m_patchLen);
            DWORD dummy = 0;
            VirtualProtect(m_target, m_patchLen, oldProt, &dummy);
            FlushInstructionCache(GetCurrentProcess(), m_target, m_patchLen);
        }
    }

    if (m_trampoline) {
        VirtualFree(m_trampoline, 0, MEM_RELEASE);
        m_trampoline = nullptr;
    }
    m_target    = nullptr;
    m_patchLen  = 0;
    m_installed = false;
#endif
}

} // namespace o2coop
