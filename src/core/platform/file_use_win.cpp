#include "file_use.h"

#include "native_path_win.h"

#include <QFileInfo>

#include <RestartManager.h>

#include <array>
#include <vector>

namespace animehub::platform {
namespace {

// The executable of a process this user can end; empty for any other.
QString executableOf(DWORD process) {
    const HANDLE handle =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, process);
    if (handle == nullptr) {
        return {};
    }
    std::array<wchar_t, 32768> path{};
    auto size = static_cast<DWORD>(path.size());
    const bool known = QueryFullProcessImageNameW(handle, 0, path.data(), &size) != FALSE;
    CloseHandle(handle);
    return known ? QString::fromWCharArray(path.data(), static_cast<qsizetype>(size)) : QString();
}

} // namespace

bool isFileInUse(const QString& path) {
    // Asked for alone: Windows refuses while anybody else has it open, whatever they share.
    const HANDLE file =
        CreateFileW(reinterpret_cast<LPCWSTR>(nativePath(path).utf16()), GENERIC_READ, 0, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
    }
    CloseHandle(file);
    return false;
}

QList<qint64> processesUsing(const QString& path, const QString& program) {
    DWORD session = 0;
    std::array<wchar_t, CCH_RM_SESSION_KEY + 1> key{};
    if (RmStartSession(&session, 0, key.data()) != ERROR_SUCCESS) {
        return {};
    }
    const auto native = QDir::toNativeSeparators(QDir::cleanPath(path));
    std::array<LPCWSTR, 1> files{reinterpret_cast<LPCWSTR>(native.utf16())};
    std::vector<RM_PROCESS_INFO> found;
    if (RmRegisterResources(session, 1, files.data(), 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
        // The first call says how many there are; more may come before the next one.
        DWORD result = ERROR_MORE_DATA;
        for (int attempt = 0; attempt < 5 && result == ERROR_MORE_DATA; ++attempt) {
            UINT needed = 0;
            auto count = static_cast<UINT>(found.size());
            DWORD reasons = RmRebootReasonNone;
            result = RmGetList(session, &needed, &count, found.data(), &reasons);
            found.resize(result == ERROR_MORE_DATA ? needed : result == ERROR_SUCCESS ? count : 0);
        }
        if (result != ERROR_SUCCESS) {
            found.clear();
        }
    }
    RmEndSession(session);
    QList<qint64> processes;
    for (const auto& user : found) {
        const auto process = user.Process.dwProcessId;
        if (process != GetCurrentProcessId() &&
            QFileInfo(executableOf(process)).fileName().compare(program, Qt::CaseInsensitive) ==
                0) {
            processes.append(process);
        }
    }
    return processes;
}

void endProcess(qint64 process) {
    const HANDLE handle = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(process));
    if (handle != nullptr) {
        TerminateProcess(handle, 1);
        CloseHandle(handle);
    }
}

} // namespace animehub::platform
