#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

// Slad crasha w osobnym pliku. UE3 lapie wyjatki samo i zamyka gre bez wywolania filtra z
// SetUnhandledExceptionFilter, a zwykly log jest czyszczony przy kazdym starcie, wiec oba nie wystarczaja.
// Zapis nie uzywa Loggera: crash moglby nastapic w watku, ktory trzyma jego blokade.
namespace o2coop::crashlog {

inline char                     g_path[MAX_PATH]{};
inline std::atomic<const char*> g_phase{ "start" };
inline std::atomic<int>         g_written{ 0 };

// Tylko literaly: wskaznik jest czytany w chwili crasha.
inline void Phase(const char* literal) { g_phase.store(literal, std::memory_order_relaxed); }

inline int DescribeAddress(char* out, size_t size, const void* addr) {
    HMODULE mod = nullptr;
    char    path[MAX_PATH]{};
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCSTR>(addr), &mod) || !mod ||
        !GetModuleFileNameA(mod, path, MAX_PATH)) {
        return std::snprintf(out, size, "%p", addr);
    }
    const char* name = std::strrchr(path, '\\'); // sama nazwa pliku: sciezka moze zawierac nazwe uzytkownika
    return std::snprintf(out, size, "%s+0x%llX", name ? name + 1 : path,
                         static_cast<unsigned long long>(static_cast<const char*>(addr) - reinterpret_cast<const char*>(mod)));
}

inline LONG CALLBACK Handler(EXCEPTION_POINTERS* ep) {
    static thread_local bool busy = false;
    if (busy || !ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    const auto& rec = *ep->ExceptionRecord;
    if (rec.ExceptionCode != EXCEPTION_ACCESS_VIOLATION && rec.ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
        rec.ExceptionCode != EXCEPTION_PRIV_INSTRUCTION && rec.ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (g_written.fetch_add(1) >= 4) return EXCEPTION_CONTINUE_SEARCH;
    busy = true;

    static char text[4096]; // najwyzej 4 wpisy na proces; nie obciazamy stosu
    size_t used = 0;
    auto add = [&](int n) { if (n > 0) used = used + n < sizeof(text) ? used + n : sizeof(text) - 1; };
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char where[320]{};
    DescribeAddress(where, sizeof(where), rec.ExceptionAddress);
    add(std::snprintf(text, sizeof(text),
                      "\r\n[%04u-%02u-%02u %02u:%02u:%02u] PID=%lu watek=%lu etap=%s\r\nkod=0x%08lX w %s%s%llX\r\n",
                      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                      GetCurrentProcessId(), GetCurrentThreadId(), g_phase.load(std::memory_order_relaxed),
                      rec.ExceptionCode, where,
                      rec.NumberParameters >= 2 ? (rec.ExceptionInformation[0] ? ", zapis pod 0x" : ", odczyt spod 0x") : ", 0x",
                      static_cast<unsigned long long>(rec.NumberParameters >= 2 ? rec.ExceptionInformation[1] : 0)));

    CONTEXT ctx = *ep->ContextRecord;
    for (int i = 0; i < 24 && ctx.Rip; ++i) {
        DescribeAddress(where, sizeof(where), reinterpret_cast<const void*>(ctx.Rip));
        add(std::snprintf(text + used, sizeof(text) - used, "  %s\r\n", where));
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(ctx.Rsp), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) break;
        DWORD64 base = 0;
        if (auto* fn = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr)) {
            void*   data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &data, &frame, nullptr);
        } else {
            ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        }
    }

    HANDLE file = CreateFileA(g_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD done = 0;
        WriteFile(file, text, static_cast<DWORD>(used), &done, nullptr);
        CloseHandle(file);
    }
    busy = false;
    return EXCEPTION_CONTINUE_SEARCH;
}

inline void* Install(const char* path) {
    std::snprintf(g_path, sizeof(g_path), "%s", path);
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExA(g_path, GetFileExInfoStandard, &info) && (info.nFileSizeHigh || info.nFileSizeLow > 256 * 1024)) {
        DeleteFileA(g_path);
    }
    return AddVectoredExceptionHandler(0, &Handler);
}

} // namespace o2coop::crashlog
