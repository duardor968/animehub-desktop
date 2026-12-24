// First, so that C++/WinRT also implements classic COM interfaces.
#include <unknwn.h>

#include <winrt/base.h>

#include "trash.h"
#include "util/file_names.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <shlobj.h>

namespace animehub::platform {
namespace {

std::wstring native(const QString& path) {
    return QDir::toNativeSeparators(QDir::cleanPath(path)).toStdWString();
}

// How much the bin of the disk `path` is on takes. Windows writes it, in MB, for every
// disk with a bin before it moves anything; none is known of a network one.
std::optional<qint64> binLimit(const std::wstring& path) {
    const HANDLE file =
        CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    std::array<wchar_t, 1024> name{};
    const auto length =
        GetFinalPathNameByHandleW(file, name.data(), static_cast<DWORD>(name.size()),
                                  FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
    CloseHandle(file);
    if (length == 0 || length >= name.size()) {
        return std::nullopt;
    }
    // \\?\Volume{...}\folder\file
    const std::wstring_view volume(name.data(), length);
    const auto from = volume.find(L'{');
    const auto to = volume.find(L'}');
    if (from == std::wstring_view::npos || to == std::wstring_view::npos || to < from) {
        return std::nullopt;
    }
    const auto key =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\" +
        std::wstring(volume.substr(from, to - from + 1));
    DWORD megabytes = 0;
    DWORD bytes = sizeof(megabytes);
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"MaxCapacity", RRF_RT_REG_DWORD, nullptr,
                     &megabytes, &bytes) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    return qint64{megabytes} * 1024 * 1024;
}

// What that bin has.
qint64 binUsed(const std::wstring& path) {
    std::array<wchar_t, MAX_PATH> root{};
    SHQUERYRBINFO bin{.cbSize = sizeof(SHQUERYRBINFO)};
    return GetVolumePathNameW(path.c_str(), root.data(), static_cast<DWORD>(root.size())) != 0 &&
                   SUCCEEDED(SHQueryRecycleBinW(root.data(), &bin))
               ? bin.i64Size
               : 0;
}

// Follows the shell's own removal of one file. A file larger than the bin is deleted for good with
// the very flags and codes of one that goes to it: only its size tells them apart beforehand, and
// only the item missing from the bin afterwards. One that fits, but not beside what is there,
// makes Windows delete the oldest of it.
struct Sink : winrt::implements<Sink, IFileOperationProgressSink> {
    Sink(std::wstring path, bool spare) : path_(std::move(path)), spare_(spare) {}

    std::optional<TrashProblem> problem;
    QString place;

    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem* /*item*/) noexcept override {
        if ((flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) == 0) {
            problem = TrashProblem::NoBin;
            return E_ABORT;
        }
        const auto limit = binLimit(path_);
        if (limit && QFileInfo(QString::fromStdWString(path_)).size() > *limit - binUsed(path_)) {
            problem = TrashProblem::TooBig;
            return E_ABORT;
        }
        if (!limit && !spare_) {
            problem = TrashProblem::NoBin; // nothing says it would be kept
            return E_ABORT;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD /*flags*/, IShellItem* /*item*/,
                                             HRESULT /*result*/,
                                             IShellItem* created) noexcept override {
        wchar_t* name = nullptr;
        if (created && SUCCEEDED(created->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
            place = QDir::fromNativeSeparators(QString::fromWCharArray(name));
            CoTaskMemFree(name);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE StartOperations() noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT /*result*/) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT,
                                             IShellItem*) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*,
                                          LPCWSTR) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT,
                                           IShellItem*) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*,
                                          LPCWSTR) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT,
                                           IShellItem*) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT,
                                          IShellItem*) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ResetTimer() noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PauseTimer() noexcept override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ResumeTimer() noexcept override {
        return S_OK;
    }

private:
    std::wstring path_;
    bool spare_;
};

struct Apartment {
    HRESULT entered = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Apartment() = default;
    Q_DISABLE_COPY_MOVE(Apartment)
    ~Apartment() {
        if (SUCCEEDED(entered)) {
            CoUninitialize();
        }
    }
};

std::expected<QString, TrashProblem> recycle(const std::wstring& path, bool spare) {
    const Apartment apartment;
    winrt::com_ptr<IFileOperation> operation;
    winrt::com_ptr<IShellItem> item;
    const auto sink = winrt::make_self<Sink>(path, spare);
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(operation.put()))) ||
        FAILED(operation->SetOperationFlags(FOF_NO_UI | FOFX_RECYCLEONDELETE)) ||
        FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(item.put()))) ||
        FAILED(operation->DeleteItem(item.get(), sink.get())) ||
        FAILED(operation->PerformOperations())) {
        return std::unexpected(sink->problem.value_or(TrashProblem::Refused));
    }
    if (sink->place.isEmpty()) {
        return std::unexpected(TrashProblem::Refused);
    }
    return sink->place;
}

} // namespace

std::expected<QString, TrashProblem> moveToTrash(const QString& path) {
    const auto name = native(path);
    // Whatever Windows does with the file, a second name for it (on the disks that can) keeps it
    // until it is seen in the bin.
    const auto spare = util::uniquePath(path + QStringLiteral(".animehub"));
    const bool kept =
        !spare.isEmpty() && CreateHardLinkW(native(spare).c_str(), name.c_str(), nullptr) != FALSE;
    auto moved = recycle(name, kept);
    if (moved && !QFileInfo::exists(*moved)) {
        moved = std::unexpected(TrashProblem::Refused);
    }
    if (!kept) {
        return moved;
    }
    if (!moved && !QFileInfo::exists(path)) {
        // Deleted, not moved: back it comes.
        if (!QFile::rename(spare, path)) {
            qWarning("bin: %s was deleted; it is kept as %s", qPrintable(path), qPrintable(spare));
        }
        return std::unexpected(TrashProblem::TooBig);
    }
    // Not QFile: it cannot remove the name of a read-only file.
    if (std::error_code error; !std::filesystem::remove(native(spare), error)) {
        qWarning("bin: could not remove %s", qPrintable(spare));
    }
    return moved;
}

bool restoreFromTrash(const QString& trash_path, const QString& path) {
    if (!QFile::rename(trash_path, path)) {
        return false;
    }
    // The bin keeps a file as $R… and its original name and date in a matching $I…, which
    // would otherwise stay listed with nothing behind it.
    const QFileInfo data(trash_path);
    if (data.fileName().startsWith(QLatin1String("$R"))) {
        QFile::remove(data.dir().filePath(QStringLiteral("$I") + data.fileName().mid(2)));
    }
    return true;
}

} // namespace animehub::platform
