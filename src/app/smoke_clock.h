#pragma once

// Debug builds only: the wall clock of a smoke run, still at one instant, so that two captures
// of the same page say the same («hace 3 min», the day on the schedule). Timers and animations
// use the monotonic clock, which stays real.
#ifndef QT_NO_DEBUG

#include <QDateTime>

#include <atomic>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <string_view>
#else
#include <ctime>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace animehub::app::smoke {
inline std::atomic<qint64> fixed_ms{0}; // 0: the real clock

#ifdef Q_OS_WIN
namespace clock {
inline constexpr qint64 kUnixEpoch = 116'444'736'000'000'000; // in 100 ns since 1601

inline FILETIME fileTime() {
    const auto ticks = static_cast<quint64>(fixed_ms.load() * 10'000 + kUnixEpoch);
    return {.dwLowDateTime = static_cast<DWORD>(ticks),
            .dwHighDateTime = static_cast<DWORD>(ticks >> 32)};
}
inline void WINAPI asFileTime(FILETIME* time) {
    *time = fileTime();
}
inline void WINAPI asSystemTime(SYSTEMTIME* time) {
    const auto now = fileTime();
    FileTimeToSystemTime(&now, time);
}
// std::chrono::system_clock::now(), as the C++ runtime exports it.
inline long long __cdecl chronoTicks() {
    return fixed_ms.load() * 10'000;
}
} // namespace clock

// Points Qt's own imports at the still clock: nothing outside this process, nor any other
// module in it, is touched.
inline bool stopClock(const QDateTime& now) {
    fixed_ms = now.toMSecsSinceEpoch();
    auto* module = reinterpret_cast<std::byte*>(GetModuleHandleW(L"Qt6Cored.dll"));
    if (!module)
        return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(module + dos->e_lfanew);
    const auto& imports = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    bool chrono = false;
    for (auto* entry = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(module + imports.VirtualAddress);
         entry->Name != 0; ++entry) {
        auto* name = reinterpret_cast<IMAGE_THUNK_DATA*>(module + entry->OriginalFirstThunk);
        auto* slot = reinterpret_cast<IMAGE_THUNK_DATA*>(module + entry->FirstThunk);
        for (; name->u1.AddressOfData != 0; ++name, ++slot) {
            if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal))
                continue;
            const std::string_view symbol(
                reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(module + name->u1.AddressOfData)->Name);
            const void* replacement = nullptr;
            if (symbol == "_Xtime_get_ticks") {
                replacement = reinterpret_cast<const void*>(&clock::chronoTicks);
                chrono = true;
            } else if (symbol == "GetSystemTimeAsFileTime") {
                replacement = reinterpret_cast<const void*>(&clock::asFileTime);
            } else if (symbol == "GetSystemTime" || symbol == "GetLocalTime") {
                replacement = reinterpret_cast<const void*>(&clock::asSystemTime); // TZ=UTC
            }
            if (!replacement)
                continue;
            DWORD before = 0;
            if (!VirtualProtect(&slot->u1.Function, sizeof(void*), PAGE_READWRITE, &before))
                return false;
            slot->u1.Function = reinterpret_cast<ULONGLONG>(replacement);
            VirtualProtect(&slot->u1.Function, sizeof(void*), before, &before);
        }
    }
    return chrono && QDateTime::currentMSecsSinceEpoch() == fixed_ms.load();
}
#else
inline bool stopClock(const QDateTime& now) {
    fixed_ms = now.toMSecsSinceEpoch();
    return QDateTime::currentMSecsSinceEpoch() == fixed_ms.load();
}
#endif
} // namespace animehub::app::smoke

#ifndef Q_OS_WIN
// The executable's definition comes before the C library's for every module loaded with it. This
// header is included by main.cpp alone.
extern "C" int clock_gettime(clockid_t id, timespec* time) noexcept {
    const auto fixed = animehub::app::smoke::fixed_ms.load();
    if (id == CLOCK_REALTIME && fixed != 0) {
        time->tv_sec = fixed / 1000;
        time->tv_nsec = (fixed % 1000) * 1'000'000;
        return 0;
    }
    return static_cast<int>(syscall(SYS_clock_gettime, id, time));
}
#endif

#endif // QT_NO_DEBUG
