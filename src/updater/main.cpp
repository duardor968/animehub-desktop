// Zero-Qt, zero-network Win32 updater helper for AnimeHub Desktop.
// Applies a verified staging plan, monitors post-update startup health via a Win32 Named Event,
// and rolls back both binaries and SQLite library backup automatically on crash or timeout.
// Also opens AnimeHub once an update ends, for whoever opened it meanwhile, and is AnimeHub.exe
// while the files of the program change: cut short, that one ends the update.

#include <windows.h>

#include <bcrypt.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr DWORD kDefaultParentWaitMs = 15'000;
constexpr DWORD kDefaultHealthWaitMs = 60'000;      // it may start with the computer, a slow one
constexpr wchar_t kStandIn[] = L".stand-in";        // in the folder of the backup
constexpr wchar_t kUpdaterLock[] = L"updater.lock"; // in `.update`, as the next one
constexpr wchar_t kStandInLock[] = L"stand-in.lock";
constexpr int kFileOpRetries = 30;
constexpr DWORD kFileOpRetryDelayMs = 100;
constexpr wchar_t kInnoUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                                        L"{D47C98AF-073F-4E55-A850-C8AACADF48F6}_is1";

// --- UTF-8 <-> UTF-16 helpers ---

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed =
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(),
                        needed);
    return wide;
}

std::string wideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed,
                        nullptr, nullptr);
    return utf8;
}

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

bool startsWithCaseInsensitive(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto a = static_cast<unsigned char>(text[i]);
        const auto b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

bool equalsCaseInsensitive(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// --- Strict path validation (defense in depth) ---

bool isSafeRelativePath(std::string_view path) {
    if (path.empty() || path.size() > 512 || path.front() == '/' || path.back() == '/') {
        return false;
    }
    for (unsigned char c : path) {
        if (c < 0x20 || c == 0x7F || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|') {
            return false;
        }
    }
    std::size_t start = 0;
    bool first = true;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::string_view seg = slash == std::string_view::npos
                                         ? path.substr(start)
                                         : path.substr(start, slash - start);
        if (seg.empty() || seg == "." || seg == ".." || seg.back() == ' ' || seg.back() == '.') {
            return false;
        }
        if (first && startsWithCaseInsensitive(seg, ".update") && seg.size() == 7) {
            return false;
        }
        first = false;
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

// --- Minimal strict JSON parser for plan.json ---

struct JsonValue {
    using Object = std::map<std::string, JsonValue>;
    using Array = std::vector<JsonValue>;
    std::variant<std::nullptr_t, bool, std::int64_t, std::string, Array, Object> data;

    [[nodiscard]] const Object* asObject() const {
        return std::get_if<Object>(&data);
    }
    [[nodiscard]] const Array* asArray() const {
        return std::get_if<Array>(&data);
    }
    [[nodiscard]] std::string asString(const std::string& fallback = {}) const {
        if (const auto* s = std::get_if<std::string>(&data)) {
            return *s;
        }
        return fallback;
    }
    [[nodiscard]] bool asBool(bool fallback = false) const {
        if (const auto* b = std::get_if<bool>(&data)) {
            return *b;
        }
        return fallback;
    }
    [[nodiscard]] std::int64_t asInt(std::int64_t fallback = 0) const {
        if (const auto* n = std::get_if<std::int64_t>(&data)) {
            return *n;
        }
        return fallback;
    }
    [[nodiscard]] const JsonValue* field(const std::string& key) const {
        const auto* obj = asObject();
        if (obj == nullptr) {
            return nullptr;
        }
        const auto it = obj->find(key);
        return it == obj->end() ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    std::optional<JsonValue> parse() {
        skipWs();
        auto v = parseValue();
        if (!v) {
            return std::nullopt;
        }
        skipWs();
        return pos_ == src_.size() ? v : std::nullopt;
    }

private:
    void skipWs() {
        while (pos_ < src_.size() && (src_[pos_] == ' ' || src_[pos_] == '\t' ||
                                      src_[pos_] == '\r' || src_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool consume(char ch) {
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == ch) {
            ++pos_;
            return true;
        }
        return false;
    }

    std::optional<JsonValue> parseValue() {
        skipWs();
        if (pos_ >= src_.size()) {
            return std::nullopt;
        }
        const char c = src_[pos_];
        if (c == '{') {
            return parseObject();
        }
        if (c == '[') {
            return parseArray();
        }
        if (c == '"') {
            auto s = parseString();
            if (!s) {
                return std::nullopt;
            }
            return JsonValue{.data = std::move(*s)};
        }
        if (c == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            return JsonValue{.data = true};
        }
        if (c == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            return JsonValue{.data = false};
        }
        if (c == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            return JsonValue{.data = nullptr};
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parseNumber();
        }
        return std::nullopt;
    }

    std::optional<JsonValue> parseObject() {
        ++pos_; // '{'
        JsonValue::Object obj;
        if (consume('}')) {
            return JsonValue{.data = std::move(obj)};
        }
        while (true) {
            skipWs();
            if (pos_ >= src_.size() || src_[pos_] != '"') {
                return std::nullopt;
            }
            auto key = parseString();
            if (!key || !consume(':')) {
                return std::nullopt;
            }
            auto val = parseValue();
            if (!val) {
                return std::nullopt;
            }
            obj.emplace(std::move(*key), std::move(*val));
            if (consume('}')) {
                return JsonValue{.data = std::move(obj)};
            }
            if (!consume(',')) {
                return std::nullopt;
            }
        }
    }

    std::optional<JsonValue> parseArray() {
        ++pos_; // '['
        JsonValue::Array arr;
        if (consume(']')) {
            return JsonValue{.data = std::move(arr)};
        }
        while (true) {
            auto val = parseValue();
            if (!val) {
                return std::nullopt;
            }
            arr.push_back(std::move(*val));
            if (consume(']')) {
                return JsonValue{.data = std::move(arr)};
            }
            if (!consume(',')) {
                return std::nullopt;
            }
        }
    }

    static void appendUtf8Codepoint(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7FU) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFU) {
            out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0xFFFFU) {
            out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }

    std::optional<std::uint16_t> parseHex4() {
        if (pos_ + 4 > src_.size()) {
            return std::nullopt;
        }
        std::uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = src_[pos_++];
            v <<= 4U;
            if (c >= '0' && c <= '9') {
                v |= static_cast<std::uint16_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<std::uint16_t>(10 + c - 'a');
            } else if (c >= 'A' && c <= 'F') {
                v |= static_cast<std::uint16_t>(10 + c - 'A');
            } else {
                return std::nullopt;
            }
        }
        return v;
    }

    std::optional<std::string> parseString() {
        ++pos_; // '"'
        std::string out;
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') {
                return out;
            }
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    return std::nullopt;
                }
                const char esc = src_[pos_++];
                switch (esc) {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '/':
                    out.push_back('/');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'u': {
                    auto u1 = parseHex4();
                    if (!u1) {
                        return std::nullopt;
                    }
                    std::uint32_t cp = *u1;
                    if (cp >= 0xD800U && cp <= 0xDBFFU && pos_ + 2 <= src_.size() &&
                        src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        auto u2 = parseHex4();
                        if (!u2 || *u2 < 0xDC00U || *u2 > 0xDFFFU) {
                            return std::nullopt;
                        }
                        cp = 0x10000U + (((cp - 0xD800U) << 10U) | (*u2 - 0xDC00U));
                    }
                    appendUtf8Codepoint(out, cp);
                    break;
                }
                default:
                    return std::nullopt;
                }
            } else {
                out.push_back(c);
            }
        }
        return std::nullopt;
    }

    std::optional<JsonValue> parseNumber() {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') {
            ++pos_;
        }
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
            ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E')) {
            while (pos_ < src_.size() &&
                   (std::isalnum(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.' ||
                    src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
        }
        try {
            const std::int64_t val = std::stoll(std::string(src_.substr(start, pos_ - start)));
            return JsonValue{.data = val};
        } catch (...) {
            return std::nullopt;
        }
    }

    std::string_view src_;
    std::size_t pos_ = 0;
};

std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c >= 0x20) {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

// --- Windows CNG SHA-256 verification ---

std::optional<std::string> sha256FileHex(const fs::path& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    struct FileGuard {
        HANDLE h;
        ~FileGuard() {
            CloseHandle(h);
        }
    } fguard{file};

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return std::nullopt;
    }
    struct AlgGuard {
        BCRYPT_ALG_HANDLE h;
        ~AlgGuard() {
            BCryptCloseAlgorithmProvider(h, 0);
        }
    } aguard{alg};

    DWORD obj_len = 0;
    DWORD cb_data = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
                          sizeof(obj_len), &cb_data, 0) < 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> hash_obj(obj_len);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(alg, &hash, hash_obj.data(), obj_len, nullptr, 0, 0) < 0) {
        return std::nullopt;
    }
    struct HashGuard {
        BCRYPT_HASH_HANDLE h;
        ~HashGuard() {
            BCryptDestroyHash(h);
        }
    } hguard{hash};

    std::array<std::uint8_t, 64 * 1024> buf{};
    DWORD read = 0;
    while (ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) != FALSE) {
        if (read == 0) {
            break;
        }
        if (BCryptHashData(hash, buf.data(), read, 0) < 0) {
            return std::nullopt;
        }
    }
    std::array<std::uint8_t, 32> digest{};
    if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
        return std::nullopt;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (std::uint8_t b : digest) {
        hex.push_back(kHex[(b >> 4U) & 0xFU]);
        hex.push_back(kHex[b & 0xFU]);
    }
    return hex;
}

// --- Process & File helpers ---

std::vector<DWORD> processesAtPath(const fs::path& target_exe) {
    std::vector<DWORD> found;
    std::error_code ec;
    const fs::path canon = fs::weakly_canonical(target_exe, ec);
    const std::wstring target_w = ec ? target_exe.wstring() : canon.wstring();
    const std::wstring target_name = target_exe.filename().wstring();
    if (target_name.empty()) {
        return found;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return found;
    }
    struct SnapGuard {
        HANDLE h;
        ~SnapGuard() {
            CloseHandle(h);
        }
    } guard{snap};

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (!Process32FirstW(snap, &pe)) {
        return found;
    }
    do {
        if (!equalsCaseInsensitive(pe.szExeFile, target_name)) {
            continue;
        }
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (proc == nullptr) {
            continue;
        }
        std::array<wchar_t, 32768> path_buf{};
        auto len = static_cast<DWORD>(path_buf.size());
        const bool ok = QueryFullProcessImageNameW(proc, 0, path_buf.data(), &len) != FALSE;
        CloseHandle(proc);
        if (!ok) {
            continue;
        }
        std::error_code ec2;
        const fs::path running_canon = fs::weakly_canonical(fs::path(path_buf.data()), ec2);
        const std::wstring running_w =
            ec2 ? std::wstring(path_buf.data()) : running_canon.wstring();
        if (equalsCaseInsensitive(running_w, target_w)) {
            found.push_back(pe.th32ProcessID);
        }
    } while (Process32NextW(snap, &pe));
    return found;
}

bool isExecutableRunningAtPath(const fs::path& target_exe) {
    return !processesAtPath(target_exe).empty();
}

fs::path thisProgram() {
    std::array<wchar_t, 32768> self{};
    GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
    return self.data();
}

// Whether the file with the name this program was opened by is still this program, or is not read.
// By where it runs it is not known: what has more names may lose one while it runs, and the program
// keeps it.
bool isStillInPlace() {
    const auto* self = reinterpret_cast<const char*>(GetModuleHandleW(nullptr));
    const auto at = reinterpret_cast<const IMAGE_DOS_HEADER*>(self)->e_lfanew;
    // What follows changes as it is loaded.
    std::array<char, offsetof(IMAGE_NT_HEADERS, OptionalHeader.ImageBase)> there{};
    std::ifstream file(thisProgram(), std::ios::binary);
    file.seekg(at).read(there.data(), there.size());
    return !file || std::equal(there.begin(), there.end(), self + at);
}

// A file that a single program has at a time, whoever started it and from whichever account. It has
// it until this goes, or until it is ended.
class FileLock {
public:
    explicit FileLock(const fs::path& path) {
        for (int attempt = 0; attempt < kFileOpRetries; ++attempt) {
            file_ = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
            error_ = file_ == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
            if (error_ == ERROR_SUCCESS || error_ == ERROR_PATH_NOT_FOUND) {
                return;
            }
            Sleep(kFileOpRetryDelayMs);
        }
    }
    ~FileLock() {
        if (isTaken()) {
            CloseHandle(file_);
        }
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    [[nodiscard]] bool isTaken() const {
        return file_ != INVALID_HANDLE_VALUE;
    }
    // Another one has had it all this time.
    [[nodiscard]] bool isOfAnother() const {
        return error_ == ERROR_SHARING_VIOLATION;
    }
    // Whether a program has it now. To ask does not take it.
    static bool isHeld(const fs::path& path) {
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return GetLastError() == ERROR_SHARING_VIOLATION;
        }
        CloseHandle(file);
        return false;
    }

private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
    DWORD error_ = ERROR_SUCCESS;
};

// `denied`: whether to insist also when it is refused, as it is while a program runs from `dst`.
bool moveFileWithRetry(const fs::path& src, const fs::path& dst, bool denied = true) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    for (int attempt = 0; attempt < kFileOpRetries; ++attempt) {
        if (MoveFileExW(src.c_str(), dst.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != FALSE) {
            return true;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION &&
            (err != ERROR_ACCESS_DENIED || !denied)) {
            break;
        }
        Sleep(kFileOpRetryDelayMs);
    }
    return false;
}

// Has the disk keep what was written to `path`.
bool flushToDisk(const fs::path& path) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool flushed = FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    return flushed;
}

// The copy is on the disk, whole, once this returns true.
bool copyFileWithRetry(const fs::path& src, const fs::path& dst) {
    for (int attempt = 0; attempt < kFileOpRetries; ++attempt) {
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE) != FALSE) {
            if (flushToDisk(dst)) {
                return true;
            }
        } else if (const DWORD error = GetLastError(); error == ERROR_DISK_FULL ||
                                                       error == ERROR_FILE_NOT_FOUND ||
                                                       error == ERROR_PATH_NOT_FOUND) {
            break; // to insist gives neither room nor the file
        }
        Sleep(kFileOpRetryDelayMs);
    }
    DeleteFileW(dst.c_str());
    return false;
}

// Whether it is not there any more.
bool deleteFileWithRetry(const fs::path& p) {
    for (int attempt = 0; attempt < kFileOpRetries; ++attempt) {
        if (DeleteFileW(p.c_str()) != FALSE || GetLastError() == ERROR_FILE_NOT_FOUND) {
            return true;
        }
        Sleep(kFileOpRetryDelayMs);
    }
    return false;
}

// That name, or one beside it with the same filename when somebody still has the file that has it:
// by the filename a program that runs from there is known.
fs::path freeName(const fs::path& path) {
    fs::path name = path;
    for (int other = 1; DeleteFileW(name.c_str()) == FALSE && other < kFileOpRetries; ++other) {
        if (const DWORD error = GetLastError();
            error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            break;
        }
        name = path.parent_path() / (L"." + std::to_wstring(other)) / path.filename();
    }
    std::error_code ec;
    fs::create_directories(name.parent_path(), ec);
    return name;
}

void writeTextFile(const fs::path& p, std::string_view text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (out) {
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
}

void updateInnoDisplayVersion(const std::string& version) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kInnoUninstallKey, 0, KEY_SET_VALUE, &key) !=
        ERROR_SUCCESS) {
        return;
    }
    const std::wstring ver_w = utf8ToWide(version);
    RegSetValueExW(key, L"DisplayVersion", 0, REG_SZ, reinterpret_cast<const BYTE*>(ver_w.c_str()),
                   static_cast<DWORD>((ver_w.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
}

std::wstring quoteWinArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

// Unless somebody waits to see how it goes, Windows says what it lacks to start: this program keeps
// its own errors to itself, and what it starts would too.
bool launchProcess(const fs::path& exe, const std::vector<std::wstring>& args,
                   PROCESS_INFORMATION& pi_out, DWORD flags = CREATE_DEFAULT_ERROR_MODE) {
    std::wstring cmdline = quoteWinArg(exe.wstring());
    for (const auto& arg : args) {
        cmdline.push_back(L' ');
        cmdline += quoteWinArg(arg);
    }
    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    pi_out = {};
    return CreateProcessW(exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE, flags, nullptr,
                          exe.parent_path().c_str(), &si, &pi_out) != FALSE;
}

struct PlanFile {
    std::string relativePath;
    fs::path stagedPath;
    std::string sha256;
    std::int64_t size = 0;
};

struct Plan {
    fs::path installDir;
    fs::path dataDir;
    fs::path stagingDir;
    fs::path backupDir;
    fs::path pendingEnginesDir;
    std::string oldVersion;
    std::string newVersion;
    bool installedMode = false;
    DWORD parentPid = 0;
    std::string verifyToken;
    std::vector<std::string> relaunchArgs;
    fs::path dbPath;
    fs::path dbBackupPath;
    fs::path settingsPath;
    fs::path settingsBackupPath;
    fs::path statePath;
    fs::path stateBackupPath;
    fs::path newInstalledManifestPath;
    std::vector<PlanFile> filesToInstall;
    std::vector<std::string> filesToDelete;
};

std::optional<Plan> loadPlan(const fs::path& plan_path) {
    std::ifstream in(plan_path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    const std::string content((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    JsonParser parser(content);
    const auto parsed = parser.parse();
    if (!parsed || parsed->asObject() == nullptr) {
        return std::nullopt;
    }

    auto str_field = [&](const std::string& key) -> std::string {
        const auto* v = parsed->field(key);
        return v != nullptr ? v->asString() : std::string{};
    };

    Plan plan;
    plan.installDir = fs::path(utf8ToWide(str_field("installDir")));
    plan.dataDir = fs::path(utf8ToWide(str_field("dataDir")));
    plan.stagingDir = fs::path(utf8ToWide(str_field("stagingDir")));
    plan.backupDir = fs::path(utf8ToWide(str_field("backupDir")));
    plan.pendingEnginesDir = fs::path(utf8ToWide(str_field("pendingEnginesDir")));
    plan.oldVersion = str_field("oldVersion");
    plan.newVersion = str_field("newVersion");
    if (const auto* im = parsed->field("installedMode")) {
        plan.installedMode = im->asBool(false);
    }
    if (const auto* pid = parsed->field("parentPid")) {
        const auto raw = pid->asInt(0);
        if (raw > 0) {
            plan.parentPid = static_cast<DWORD>(raw);
        }
    }
    plan.verifyToken = str_field("verifyToken");
    plan.dbPath = fs::path(utf8ToWide(str_field("dbPath")));
    plan.dbBackupPath = fs::path(utf8ToWide(str_field("dbBackupPath")));
    plan.settingsPath = fs::path(utf8ToWide(str_field("settingsPath")));
    plan.settingsBackupPath = fs::path(utf8ToWide(str_field("settingsBackupPath")));
    plan.statePath = fs::path(utf8ToWide(str_field("statePath")));
    plan.stateBackupPath = fs::path(utf8ToWide(str_field("stateBackupPath")));
    plan.newInstalledManifestPath = fs::path(utf8ToWide(str_field("newInstalledManifestPath")));

    if (plan.installDir.empty() || plan.backupDir.empty() || plan.newVersion.empty()) {
        return std::nullopt;
    }

    if (const auto* rargs = parsed->field("relaunchArgs"); rargs && rargs->asArray()) {
        for (const auto& item : *rargs->asArray()) {
            plan.relaunchArgs.push_back(item.asString());
        }
    }
    if (const auto* files = parsed->field("filesToInstall"); files && files->asArray()) {
        for (const auto& item : *files->asArray()) {
            const auto* rel = item.field("relativePath");
            const auto* staged = item.field("stagedPath");
            const auto* sha = item.field("sha256");
            const auto* sz = item.field("size");
            if (rel == nullptr || staged == nullptr || sha == nullptr) {
                return std::nullopt;
            }
            const std::string rel_s = rel->asString();
            if (!isSafeRelativePath(rel_s)) {
                return std::nullopt;
            }
            plan.filesToInstall.push_back(PlanFile{
                .relativePath = rel_s,
                .stagedPath = fs::path(utf8ToWide(staged->asString())),
                .sha256 = toLowerAscii(sha->asString()),
                .size = sz != nullptr ? sz->asInt(0) : 0,
            });
        }
    }
    if (const auto* dels = parsed->field("filesToDelete"); dels && dels->asArray()) {
        for (const auto& item : *dels->asArray()) {
            const std::string rel_s = item.asString();
            if (!isSafeRelativePath(rel_s)) {
                return std::nullopt;
            }
            plan.filesToDelete.push_back(rel_s);
        }
    }

    // It is of the folder it is in, and not of the one it was written in: a drive changes its
    // letter, and a folder its name or is copied, with the first one still there.
    const fs::path here = plan_path.parent_path().parent_path();
    const auto follow = [&here, from = plan.installDir](fs::path& path) {
        const fs::path inside = path.lexically_relative(from);
        if (!inside.empty() && *inside.begin() != L"..") {
            path = here / inside;
        }
    };
    for (fs::path* path :
         {&plan.stagingDir, &plan.backupDir, &plan.pendingEnginesDir, &plan.dbPath,
          &plan.dbBackupPath, &plan.settingsPath, &plan.settingsBackupPath, &plan.statePath,
          &plan.stateBackupPath, &plan.newInstalledManifestPath}) {
        follow(*path);
    }
    for (auto& file : plan.filesToInstall) {
        follow(file.stagedPath);
    }
    // What Windows has as installed is the first one.
    std::error_code ec;
    plan.installedMode = plan.installedMode && fs::equivalent(plan.installDir, here, ec);
    plan.installDir = here;
    return plan;
}

void pruneEmptyParents(fs::path dir, const fs::path& stop_root) {
    std::error_code ec;
    const fs::path root_canon = fs::weakly_canonical(stop_root, ec);
    while (!dir.empty()) {
        const fs::path dir_canon = fs::weakly_canonical(dir, ec);
        if (ec || dir_canon == root_canon) {
            break;
        }
        if (!fs::is_empty(dir, ec) || ec) {
            break;
        }
        fs::remove(dir, ec);
        dir = dir.parent_path();
    }
}

// What is to take the place of `target`: a copy of `backup` beside it, or `backup` itself when
// there is no room for another.
fs::path readyBeside(const fs::path& backup, const fs::path& target) {
    const fs::path ready(target.wstring() + L".restoring");
    return copyFileWithRetry(backup, ready) ? ready : backup;
}

// In one step: cut at any moment, `target` is whole, the file that was there or the one put back.
bool takePlace(const fs::path& ready, const fs::path& target) {
    if (moveFileWithRetry(ready, target)) {
        return true;
    }
    DeleteFileW((target.wstring() + L".restoring").c_str());
    return false;
}

// Whether somebody has the file open and does not let it go in 3 s. A program that runs from it
// does not count: it can be moved aside.
bool isInUse(const fs::path& path) {
    for (int attempt = 0; attempt < kFileOpRetries; ++attempt) {
        const HANDLE file = CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            return false;
        }
        if (const DWORD error = GetLastError();
            error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return false;
        }
        Sleep(kFileOpRetryDelayMs);
    }
    return true;
}

// The library of the version before in the place of the one that the new version left, which is
// kept as `library.sqlite3.failed-<version>`. There is always one with its name: without it,
// AnimeHub would start with an empty one.
bool restoreDatabase(const Plan& plan) {
    if (isInUse(plan.dbPath)) { // written under the AnimeHub that has it, it would be damaged
        return false;
    }
    const auto beside = [&plan](const std::wstring& suffix) {
        return fs::path(plan.dbPath.wstring() + suffix);
    };
    const fs::path ready = readyBeside(plan.dbBackupPath, plan.dbPath);
    const std::wstring failed = L".failed-" + utf8ToWide(plan.newVersion);
    DeleteFileW(beside(failed).c_str());
    // Another name of the same file; the disks that know nothing of that, a copy if it fits.
    if (CreateHardLinkW(beside(failed).c_str(), plan.dbPath.c_str(), nullptr) == FALSE) {
        CopyFileW(plan.dbPath.c_str(), beside(failed).c_str(), FALSE);
    }
    // What the new version had still to put in its library goes with it: SQLite would put it in the
    // one before.
    std::error_code ec;
    const fs::path wal = beside(L"-wal");
    const fs::path failed_wal = beside(failed + L"-wal");
    const bool has_wal = fs::exists(wal, ec);
    if (has_wal && !moveFileWithRetry(wal, failed_wal)) {
        DeleteFileW(beside(L".restoring").c_str());
        return false;
    }
    if (!takePlace(ready, plan.dbPath)) {
        if (has_wal) {
            moveFileWithRetry(failed_wal, wal);
        }
        return false;
    }
    deleteFileWithRetry(beside(L"-shm"));
    return true;
}

// The person's data as it was before the new version; false when something stays as that one left
// it.
bool restoreData(const Plan& plan) {
    std::error_code ec;
    if (!plan.dbBackupPath.empty() && !plan.dbPath.empty() && fs::exists(plan.dbBackupPath, ec) &&
        !restoreDatabase(plan)) {
        return false;
    }
    bool restored = true;
    for (const auto& [backup, target] : {std::pair(plan.settingsBackupPath, plan.settingsPath),
                                         std::pair(plan.stateBackupPath, plan.statePath)}) {
        if (!backup.empty() && !target.empty() && fs::exists(backup, ec)) {
            restored = takePlace(readyBeside(backup, target), target) && restored;
        }
    }
    return restored;
}

auto installedManifest(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    const std::string content((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    return JsonParser(content).parse();
}

std::string installedVersion(const fs::path& install) {
    const auto manifest = installedManifest(install / L"installed-manifest.json");
    const auto* version = manifest ? manifest->field("version") : nullptr;
    return version != nullptr ? version->asString() : std::string{};
}

// What an update that was cut short was doing: the updater writes it before it touches the program,
// and the next one reads it to end it. Without it, or with that of another update, nothing of this
// one was touched. The versions before 1.0 write the same one, never with `kGoingBack`.
constexpr std::string_view kApplying = "applying";
constexpr std::string_view kGoingBack = "going-back"; // the person's data is as it has to be
constexpr std::string_view kEnded = "ended";          // only its plan is left, that was held

std::string readJournal(const fs::path& path, const Plan& plan) {
    std::ifstream in(path, std::ios::binary);
    const std::string content((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    const auto journal = JsonParser(content).parse();
    const auto field = [&journal](const char* key) {
        const auto* value = journal ? journal->field(key) : nullptr;
        return value != nullptr ? value->asString() : std::string{};
    };
    return field("oldVersion") == plan.oldVersion && field("newVersion") == plan.newVersion
               ? field("state")
               : std::string{};
}

// What was at `path` stays until all of it is on the disk.
bool writeWhole(const fs::path& path, std::string_view text) {
    const fs::path whole(path.wstring() + L".tmp");
    writeTextFile(whole, text);
    return flushToDisk(whole) && moveFileWithRetry(whole, path);
}

bool writeJournal(const fs::path& path, const Plan& plan, std::string_view state) {
    return writeWhole(path, "{\"state\":\"" + std::string(state) + "\",\"oldVersion\":\"" +
                                jsonEscape(plan.oldVersion) + "\",\"newVersion\":\"" +
                                jsonEscape(plan.newVersion) + "\"}\n");
}

// Puts `ready` in the place of `target`, that stays as `aside`: in one step, on the disks where
// that one is already another name of it. What cannot be replaced, because somebody has it loaded,
// is moved to `running` first; `open`, an AnimeHub that runs from it, always: by that it is known.
// If then the new one cannot be put, it comes back.
bool replaceProgramFile(const fs::path& ready, const fs::path& target, const fs::path& aside,
                        const fs::path& running, bool open = false) {
    std::error_code ec;
    fs::path moved;
    if (fs::exists(target, ec)) {
        const bool kept = fs::exists(aside, ec);
        if (kept && !open && moveFileWithRetry(ready, target, false)) {
            return true;
        }
        moved = kept ? freeName(running) : aside;
        if (!moveFileWithRetry(target, moved)) {
            return false;
        }
    }
    if (moveFileWithRetry(ready, target)) {
        return true;
    }
    if (!moved.empty()) {
        moveFileWithRetry(moved, target);
    }
    return false;
}

struct ApplyOptions {
    bool noRelaunch = false;
    bool noRollbackRelaunch = false;
    bool resumes = false; // an update that was cut short: whoever asked for it is gone
    bool tray = false;    // opens AnimeHub without its window
    DWORD healthTimeoutMs = kDefaultHealthWaitMs;
};

int runApply(const fs::path& plan_path, const ApplyOptions& options) {
    // One updater for each folder: two would undo what the other does. The one that comes late
    // leaves it all to the first, the plan too.
    const FileLock turn(plan_path.parent_path() / kUpdaterLock);
    if (!turn.isTaken()) {
        return 13;
    }
    const auto plan_opt = loadPlan(plan_path);
    if (!plan_opt) {
        // The next start would come back to it. Of one cut among its files it is all there is to
        // end it with, and it may be read then.
        std::error_code failed;
        if (!fs::exists(plan_path.parent_path() / L"journal.json", failed)) {
            DeleteFileW(plan_path.c_str());
        }
        return 2;
    }
    Plan plan = *plan_opt;
    // How AnimeHub opens is for the start that has this ended, and not for the one that began it.
    if (options.resumes) {
        plan.relaunchArgs.assign(options.tray ? 1 : 0, "--tray");
    }
    const fs::path work_dir = plan.installDir / L".update";
    const fs::path rollback_path = work_dir / L"rollback.json";
    const fs::path journal_path = work_dir / L"journal.json";
    const fs::path manifest_dst = plan.installDir / L"installed-manifest.json";
    const fs::path manifest_bak = plan.backupDir / L"installed-manifest.json";
    const fs::path was_there = plan.backupDir / L".before.json"; // when no manifest says it
    const auto inPlace = [&plan](const std::string& rel) {
        return plan.installDir / fs::path(utf8ToWide(rel));
    };
    const auto aside = [&plan](const std::string& rel) {
        return plan.backupDir / fs::path(utf8ToWide(rel));
    };

    // This program is `AnimeHub.exe` from before the first file changes until after the last one:
    // cut at any moment, what the person opens is whole, AnimeHub or the one that ends the update.
    const std::string program = "AnimeHub.exe";
    const auto isProgram = [&program](const PlanFile& file) {
        return equalsCaseInsensitive(utf8ToWide(file.relativePath), utf8ToWide(program));
    };
    // Another name of `file`, or a copy, to be put in the place of something: `file` stays.
    const auto another = [&plan](const fs::path& file) {
        const fs::path again = freeName(plan.backupDir / L".again");
        return CreateHardLinkW(again.c_str(), file.c_str(), nullptr) != FALSE ||
                       copyFileWithRetry(file, again)
                   ? again
                   : file;
    };
    // A copy of `file` that has that name only once it is whole.
    const auto copyTo = [&plan](const fs::path& file, const fs::path& copy) {
        const fs::path half = freeName(plan.backupDir / L".again");
        return copyFileWithRetry(file, half) && moveFileWithRetry(half, copy);
    };
    const auto standIn = [&](const fs::path& running) {
        const fs::path whole = plan.backupDir / kStandIn;
        const fs::path place = inPlace(program);
        std::error_code failed;
        const bool ready = fs::exists(whole, failed);
        // There already, by a cut. Without room for another, it is the only one.
        if (const auto mine = sha256FileHex(ready ? whole : thisProgram());
            mine && sha256FileHex(place) == mine) {
            return true;
        }
        return (ready || copyTo(thisProgram(), whole)) &&
               replaceProgramFile(another(whole), place, aside(program),
                                  running / fs::path(utf8ToWide(program)),
                                  isExecutableRunningAtPath(place));
    };
    // AnimeHub.exe again, in one step too. Whoever runs from the place this program had there, as
    // one that says something and waits to be read, only hinders where there are no other names:
    // it is moved aside if it does not end in 3 s.
    const auto standOut = [&](const fs::path& ready, const fs::path& running) {
        return moveFileWithRetry(ready, inPlace(program)) ||
               (!isInUse(ready) &&
                replaceProgramFile(ready, inPlace(program), aside(program),
                                   running / fs::path(utf8ToWide(program)), true));
    };

    // 1. Wait for parent AnimeHub.exe to exit.
    if (!options.resumes && plan.parentPid != 0 && plan.parentPid != GetCurrentProcessId()) {
        HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, plan.parentPid);
        if (parent != nullptr) {
            WaitForSingleObject(parent, kDefaultParentWaitMs);
            CloseHandle(parent);
        }
    }

    // 2. Detect running mpv.exe: NEVER kill it; defer only engines/mpv/* to pending-engines.
    const fs::path mpv_exe = plan.installDir / L"engines" / L"mpv" / L"mpv.exe";
    const bool mpv_running = isExecutableRunningAtPath(mpv_exe);

    std::vector<PlanFile> to_swap;
    to_swap.reserve(plan.filesToInstall.size());
    for (const auto& f : plan.filesToInstall) {
        if (!mpv_running || !startsWithCaseInsensitive(f.relativePath, "engines/mpv/")) {
            to_swap.push_back(f);
        }
    }
    std::vector<std::string> to_delete;
    for (const auto& rel : plan.filesToDelete) {
        if (!mpv_running || !startsWithCaseInsensitive(rel, "engines/mpv/")) {
            to_delete.push_back(rel);
        }
    }

    std::error_code ec;
    // The plan first: from then on this update is over, for whoever opens AnimeHub.
    const auto close_plan = [&] {
        if (deleteFileWithRetry(plan_path)) {
            fs::remove(journal_path, ec);
        } else {
            writeJournal(journal_path, plan, kEnded);
        }
        fs::remove(plan.dbPath.wstring() + L".restoring", ec); // of one that was cut short
        fs::remove_all(plan.backupDir, ec);
        fs::remove_all(plan.stagingDir, ec);
    };

    const std::string found = readJournal(journal_path, plan);
    bool touched = !found.empty();
    bool new_version_ran = false;
    auto perform_rollback = [&](std::string reason, bool relaunch_old) {
        // Until the new version starts, nobody has changed them. Before the program: cut halfway,
        // the new version opens the library of the one before, and not the other way round.
        if (new_version_ran && !restoreData(plan)) {
            reason += ";data_not_restored";
        }
        // What waits there for mpv.exe to close is of the new version.
        fs::remove_all(plan.pendingEnginesDir, ec);
        bool whole = true;
        if (touched) {
            // The manifest of before has its other name, or is still in its place.
            const auto before = installedManifest(fs::exists(was_there, ec)      ? was_there
                                                  : fs::exists(manifest_bak, ec) ? manifest_bak
                                                                                 : manifest_dst);
            const auto* had = before ? before->field("files") : nullptr;
            writeJournal(journal_path, plan, kGoingBack);
            // Not what had still to change, which is the same file.
            const auto changed = [&ec](const fs::path& backup, const fs::path& target) {
                return fs::exists(backup, ec) && !fs::equivalent(backup, target, ec);
            };
            const fs::path newer = plan.backupDir / L".new";
            const bool covers = changed(aside(program), inPlace(program));
            whole = !covers || standIn(newer); // without it, better all of the new version
            // The backup stays as it is until the end, for whoever ends this if it is cut.
            const auto put_back = [&](const fs::path& backup, const fs::path& target) {
                if (changed(backup, target)) {
                    whole =
                        replaceProgramFile(another(backup), target, backup,
                                           newer / target.lexically_relative(plan.installDir)) &&
                        whole;
                }
                return fs::exists(backup, ec);
            };
            if (whole) {
                for (const auto& rel : to_delete) {
                    put_back(aside(rel), inPlace(rel));
                }
                for (const auto& f : to_swap) {
                    const fs::path target = inPlace(f.relativePath);
                    if (!isProgram(f) && !put_back(aside(f.relativePath), target) &&
                        had != nullptr && had->field(f.relativePath) == nullptr &&
                        !fs::exists(f.stagedPath, ec) && sha256FileHex(target) == f.sha256) {
                        whole = deleteFileWithRetry(target) && whole; // new, and put
                        pruneEmptyParents(target.parent_path(), plan.installDir);
                    }
                }
                if (!put_back(manifest_bak, manifest_dst) &&
                    installedVersion(plan.installDir) == plan.newVersion) {
                    whole = deleteFileWithRetry(manifest_dst) && whole;
                }
            }
            // With a file still to go back, whoever opens it goes on with this.
            if (covers && whole) {
                whole = standOut(another(aside(program)), newer);
            }
        }
        if (plan.installedMode && !plan.oldVersion.empty()) {
            updateInnoDisplayVersion(plan.oldVersion);
        }

        writeWhole(rollback_path, "{\"failedVersion\":\"" + jsonEscape(plan.newVersion) +
                                      "\",\"restoredVersion\":\"" + jsonEscape(plan.oldVersion) +
                                      "\",\"reason\":\"" + jsonEscape(reason) + "\"}\n");
        if (whole) { // or the next start goes on with what is left
            close_plan();
        }

        // Of one that is resumed, whoever asked for it waits to open AnimeHub.
        if (relaunch_old && !options.noRollbackRelaunch && !options.resumes) {
            const fs::path app_exe = plan.installDir / L"AnimeHub.exe";
            if (fs::exists(app_exe, ec)) {
                std::vector<std::wstring> args;
                for (const auto& a : plan.relaunchArgs) {
                    args.push_back(utf8ToWide(a));
                }
                PROCESS_INFORMATION pi{};
                if (launchProcess(app_exe, args, pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                }
            }
        }
    };
    const auto give_up = [&](const std::string& reason, int code) {
        perform_rollback(reason, !options.noRelaunch);
        return code;
    };
    if (found == kEnded) {
        close_plan();
        return 0;
    }
    if (found == kGoingBack) {
        return give_up("cut_short", 10);
    }

    if (!touched) {
        fs::remove_all(plan.pendingEnginesDir, ec); // of an update before
    }

    // 3. Whatever is slow or may fail, before the first file of the program changes. Re-verify
    // SHA-256 of every staged file, and have it on the disk.
    for (const auto& f : plan.filesToInstall) {
        const fs::path deferred = plan.pendingEnginesDir / fs::path(utf8ToWide(f.relativePath));
        if (!fs::exists(f.stagedPath, ec)) {
            if (touched && (sha256FileHex(inPlace(f.relativePath)) == f.sha256 ||
                            sha256FileHex(deferred) == f.sha256)) {
                continue; // done before the cut
            }
            return give_up("staged_missing:" + f.relativePath, 3);
        }
        if (sha256FileHex(f.stagedPath) != f.sha256 || !flushToDisk(f.stagedPath)) {
            return give_up("staged_damaged:" + f.relativePath, 4);
        }
        if (mpv_running && startsWithCaseInsensitive(f.relativePath, "engines/mpv/")) {
            moveFileWithRetry(f.stagedPath, deferred);
        }
    }
    for (const auto& f : to_swap) {
        if (isInUse(inPlace(f.relativePath))) {
            return give_up("backup_move_failed:" + f.relativePath, 5);
        }
    }
    for (const auto& rel : to_delete) {
        if (isInUse(inPlace(rel))) {
            return give_up("delete_move_failed:" + rel, 7);
        }
    }
    // In a folder without its manifest, what the way back has to know: which files are new.
    const auto noteWhatWasThere = [&] {
        if (installedVersion(plan.installDir) == plan.oldVersion) {
            return true;
        }
        std::string files;
        for (const auto& f : plan.filesToInstall) {
            if (fs::exists(inPlace(f.relativePath), ec)) {
                files += (files.empty() ? "\"" : ",\"") + jsonEscape(f.relativePath) + "\":0";
            }
        }
        return writeWhole(was_there, "{\"files\":{" + files + "}}\n");
    };
    if (!touched) {
        for (int attempt = 0; attempt < kFileOpRetries && fs::exists(plan.backupDir, ec);
             ++attempt) {
            fs::remove_all(plan.backupDir, ec);
            Sleep(attempt == 0 ? 0 : kFileOpRetryDelayMs);
        }
        // An AnimeHub of an update before may run from there.
        if (fs::exists(plan.backupDir, ec) || !noteWhatWasThere() ||
            !writeJournal(journal_path, plan, kApplying)) {
            return give_up("backup_not_ready", 5);
        }
        touched = true;
    }
    // Another name of each file that is to be replaced, on the disks that know of that.
    const auto keep = [&ec](const fs::path& target, const fs::path& backup) {
        fs::create_directories(backup.parent_path(), ec);
        return CreateHardLinkW(backup.c_str(), target.c_str(), nullptr) != FALSE ||
               fs::exists(backup, ec);
    };
    for (const auto& f : to_swap) {
        if (fs::exists(f.stagedPath, ec) && !keep(inPlace(f.relativePath), aside(f.relativePath)) &&
            isProgram(f)) {
            // On the others a copy, of this one: it is never missing, not for a moment.
            copyTo(inPlace(f.relativePath), aside(f.relativePath));
        }
    }
    const bool has_manifest = fs::exists(plan.newInstalledManifestPath, ec);
    if (has_manifest) {
        keep(manifest_dst, manifest_bak);
    }

    // 4. Put each new file in the place of the one before; AnimeHub.exe, the last of all.
    const fs::path running = plan.backupDir / L"running";
    const auto last = std::ranges::find_if(to_swap, isProgram);
    const bool covers = last != to_swap.end() && fs::exists(last->stagedPath, ec);
    if (covers && !standIn(running)) {
        return give_up("stage_move_failed:" + program, 6);
    }
    for (const auto& f : to_swap) {
        if (!isProgram(f) && fs::exists(f.stagedPath, ec) &&
            !replaceProgramFile(f.stagedPath, inPlace(f.relativePath), aside(f.relativePath),
                                running / fs::path(utf8ToWide(f.relativePath)))) {
            return give_up("stage_move_failed:" + f.relativePath, 6);
        }
    }

    // 5. Delete obsolete files (backing them up first for rollback).
    for (const auto& rel : to_delete) {
        const fs::path target = inPlace(rel);
        if (fs::exists(target, ec)) {
            if (!moveFileWithRetry(target, aside(rel))) {
                return give_up("delete_move_failed:" + rel, 7);
            }
            pruneEmptyParents(target.parent_path(), plan.installDir);
        }
    }

    // 6. Swap installed-manifest.json.
    if (has_manifest && !replaceProgramFile(plan.newInstalledManifestPath, manifest_dst,
                                            manifest_bak, running / L"installed-manifest.json")) {
        return give_up("stage_move_failed:installed-manifest.json", 6);
    }
    if (covers && !standOut(last->stagedPath, running)) {
        return give_up("stage_move_failed:" + program, 6);
    }

    // 7. Sync HKCU Uninstall DisplayVersion (ONLY when installed via Inno Setup).
    if (plan.installedMode) {
        updateInnoDisplayVersion(plan.newVersion);
    }

    if (options.noRelaunch) {
        close_plan();
        return 0;
    }

    // 8. Relaunch AnimeHub.exe with `--post-update-verify <token>` and wait for Named Event.
    const std::wstring event_name = L"Local\\AnimeHubUpdateHealthy_" + utf8ToWide(plan.verifyToken);
    HANDLE healthy_event = CreateEventW(nullptr, TRUE, FALSE, event_name.c_str());
    if (healthy_event == nullptr) {
        perform_rollback("create_event_failed", true);
        return 8;
    }
    struct EventGuard {
        HANDLE h;
        ~EventGuard() {
            CloseHandle(h);
        }
    } eguard{healthy_event};

    const fs::path app_exe = plan.installDir / L"AnimeHub.exe";
    std::vector<std::wstring> launch_args;
    launch_args.emplace_back(L"--post-update-verify");
    launch_args.push_back(utf8ToWide(plan.verifyToken));
    for (const auto& a : plan.relaunchArgs) {
        launch_args.push_back(utf8ToWide(a));
    }

    PROCESS_INFORMATION pi{};
    if (!launchProcess(app_exe, launch_args, pi, 0)) {
        perform_rollback("relaunch_failed", true);
        return 9;
    }
    new_version_ran = true;

    const std::array<HANDLE, 2> wait_handles = {healthy_event, pi.hProcess};
    const DWORD wait_res =
        WaitForMultipleObjects(static_cast<DWORD>(wait_handles.size()), wait_handles.data(), FALSE,
                               options.healthTimeoutMs);
    if (wait_res == WAIT_OBJECT_0) {
        // New version signaled healthy! Clean up staging & backups.
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        close_plan();
        return 0;
    }

    std::string fail_reason = "startup_timeout";
    if (wait_res == WAIT_OBJECT_0 + 1) {
        DWORD exit_code = 1;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        fail_reason = "startup_crash_exit_" + std::to_string(exit_code);
    } else {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 3'000);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    perform_rollback(fail_reason, true);
    return 10;
}

// --- Opening AnimeHub once an update ends ---

// An AnimeHub opened while its folder is updated ends at once, and a copy of this program in
// `.update` opens it later: as long as it ran, the updater could not put back the files it has
// loaded. The version that asks for it may be the one before or after this one: what it is called
// with stays as it is.
struct Opening {
    std::string newVersion;
    bool quiet = false; // nobody is waiting for it at the screen
    ULONGLONG tellAfterMs = 10'000;
    ULONGLONG giveUpAfterMs = 600'000;
    std::vector<std::wstring> args;
};

void tell(const wchar_t* text) {
    MessageBoxW(nullptr, text, L"AnimeHub", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

constexpr wchar_t kCannotOpen[] =
    L"No se pudo abrir AnimeHub: faltan archivos del programa o están dañados.\n\nVuelve a "
    L"instalar AnimeHub: tu biblioteca y tus descargas se conservan.";

// What the opener is to find there, for an update whose plan has gone: the version there is, or,
// if that is the one of before again, the one that did not stay, as the plan said.
std::string versionToCome(const fs::path& install) {
    const std::string there = installedVersion(install); // one put back may have no manifest
    const auto back = installedManifest(install / L".update" / L"rollback.json");
    const auto* failed = back ? back->field("failedVersion") : nullptr;
    const auto* restored = back ? back->field("restoredVersion") : nullptr;
    // An update that goes on may find the one of another there, until AnimeHub reads it.
    return failed != nullptr && restored != nullptr &&
                   (there.empty() || restored->asString() == there)
               ? failed->asString()
               : there;
}

bool isUpdating(const fs::path& install) {
    // One of another account is known only by its lock, and one of before 1.0 has none.
    return isExecutableRunningAtPath(install / L".update" / L"AnimeHubUpdater-run.exe") ||
           isExecutableRunningAtPath(install / L"AnimeHubUpdater.exe") ||
           FileLock::isHeld(install / L".update" / kUpdaterLock);
}

bool launch(const fs::path& exe, const std::vector<std::wstring>& args) {
    PROCESS_INFORMATION process{};
    if (!launchProcess(exe, args, process)) {
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

int runOpenOnceUpdated(const Opening& opening) {
    const fs::path install = thisProgram().parent_path().parent_path();
    const auto since = GetTickCount64();
    bool told = opening.quiet;
    static std::atomic_bool on_screen = false; // the box goes with this process
    while (isUpdating(install)) {
        const auto waited = GetTickCount64() - since;
        if (!told && waited >= opening.tellAfterMs) {
            told = on_screen = true;
            std::thread([] {
                tell(L"AnimeHub se está actualizando.\n\nSe abrirá en cuanto termine. Si no "
                     L"termina, reinicia el equipo: tu biblioteca y tus descargas se conservan.");
                on_screen = false;
            }).detach();
        }
        // Read, or with nobody to read it. Asked last: a computer that slept may be past both
        // limits.
        if (waited >= opening.giveUpAfterMs && !on_screen) {
            return 11;
        }
        Sleep(kFileOpRetryDelayMs);
    }

    // Gone back, the updater may have opened the version before: that one, opened twice at once,
    // would not know of the other. The one that asked for this may still be ending.
    const fs::path app = install / L"AnimeHub.exe";
    const bool updated =
        !opening.newVersion.empty() && installedVersion(install) == opening.newVersion;
    for (int attempt = 0; !updated && isExecutableRunningAtPath(app); ++attempt) {
        if (attempt == kFileOpRetries) {
            if (opening.quiet) {
                return 0;
            }
            break; // it is told to show itself: it may have been opened without its window
        }
        Sleep(kFileOpRetryDelayMs);
    }
    // The version before may not know the rest.
    const std::vector<std::wstring> hidden(opening.quiet ? 1 : 0, L"--tray");
    for (int attempt = 0; attempt < kFileOpRetries; ++attempt) {
        if (launch(app, updated ? opening.args : hidden)) {
            return 0;
        }
        Sleep(kFileOpRetryDelayMs);
    }
    if (!opening.quiet) {
        tell(kCannotOpen);
    }
    return 12;
}

// --- In the place of AnimeHub.exe, while the files of the program change ---

// Set for what is opened after trying to end an update, by AnimeHub too.
constexpr wchar_t kResumed[] = L"ANIMEHUB_UPDATE_RESUMED";

// Has the update that was cut short go on, unless it is not or this was opened after trying, and
// AnimeHub opened when it ends. False when it cannot.
bool openThroughTheUpdate(const std::vector<std::wstring>& args, bool quiet) {
    const fs::path self = thisProgram();
    const fs::path install = self.parent_path();
    const fs::path work = install / L".update";
    const fs::path plan_path = work / L"plan.json";
    const fs::path updater = work / L"AnimeHubUpdater-run.exe";
    // Pressed several times, one after the other: each finds what the one before has begun.
    const FileLock turn(work / kStandInLock);
    if (!turn.isTaken()) {
        return turn.isOfAnother();
    }
    const auto plan = loadPlan(plan_path);
    if (!isUpdating(install)) {
        if (!plan && !isStillInPlace()) {
            return true; // the update has ended since: whoever began it opens AnimeHub
        }
        // As AnimeHub does: it is tried once, or it would go on for ever.
        const fs::path half = work / L"AnimeHubUpdater-run.exe.tmp";
        std::vector<std::wstring> order{L"--apply", plan_path.wstring(), L"--resume"};
        if (quiet) {
            order.emplace_back(L"--tray");
        }
        std::error_code ec;
        if (!plan || GetEnvironmentVariableW(kResumed, nullptr, 0) != 0 ||
            SetEnvironmentVariableW(kResumed, L"1") == FALSE ||
            // Without room for another, the one that began it.
            (!(copyFileWithRetry(plan->backupDir / kStandIn, half) &&
               moveFileWithRetry(half, updater)) &&
             !fs::exists(updater, ec)) ||
            !launch(updater, order)) {
            return false;
        }
    }

    const fs::path opener = work / L"AnimeHubOpener.exe";
    // One that waits already gives way: this one tells from the start again when it takes long.
    for (const DWORD process : processesAtPath(opener)) {
        if (const HANDLE waiting = OpenProcess(PROCESS_TERMINATE, FALSE, process)) {
            TerminateProcess(waiting, 0);
            CloseHandle(waiting);
        }
    }
    std::vector<std::wstring> order{L"--open-once-updated",
                                    utf8ToWide(plan ? plan->newVersion : versionToCome(install))};
    if (quiet) {
        order.emplace_back(L"--quiet");
    }
    order.emplace_back(L"--");
    order.insert(order.end(), args.begin(), args.end());
    // Not a copy of the file of this name, which may be AnimeHub by now: then, or without room,
    // that one is opened, and if it is still this program it comes back here until the update ends.
    return (copyFileWithRetry(updater, opener) && launch(opener, order)) ||
           (SetEnvironmentVariableW(kResumed, L"1") != FALSE && launch(self, args));
}

// It ends itself at once, as an AnimeHub would: the updater needs its place.
int runInPlaceOfAnimeHub(std::vector<std::wstring> args) {
    const auto take = [&args](std::wstring_view option) {
        return std::erase_if(args, [option](const std::wstring& arg) {
                   return equalsCaseInsensitive(arg, option);
               }) > 0;
    };
    if (take(L"--quit")) {
        return 0;
    }
    // What a notice started has nothing to answer to any more.
    take(L"--notification");
    take(L"-Embedding");
    const bool quiet = take(L"--tray"); // nobody is waiting for it at the screen
    if (quiet) {
        args.emplace_back(L"--tray");
    }
    if (openThroughTheUpdate(args, quiet)) {
        return 0;
    }
    if (!quiet) {
        tell(kCannotOpen);
    }
    return 12;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // Prevent Windows error dialogs during headless/automated rollback tests.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        return 1;
    }

    if (equalsCaseInsensitive(thisProgram().filename().wstring(), L"AnimeHub.exe")) {
        std::vector<std::wstring> args(argv + 1, argv + argc);
        LocalFree(argv);
        return runInPlaceOfAnimeHub(std::move(args));
    }

    fs::path plan_path;
    ApplyOptions options;
    std::optional<Opening> opening;

    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--open-once-updated" && i + 1 < argc) {
            opening = Opening{.newVersion = wideToUtf8(argv[++i])};
        } else if (opening && arg == L"--quiet") {
            opening->quiet = true;
        } else if (opening && arg == L"--tell-after-ms" && i + 1 < argc) {
            opening->tellAfterMs = std::wcstoull(argv[++i], nullptr, 10);
        } else if (opening && arg == L"--give-up-after-ms" && i + 1 < argc) {
            opening->giveUpAfterMs = std::wcstoull(argv[++i], nullptr, 10);
        } else if (opening && arg == L"--") {
            opening->args.assign(argv + i + 1, argv + argc);
            break;
        } else if (arg == L"--apply" && i + 1 < argc) {
            plan_path = fs::path(argv[++i]);
        } else if (arg == L"--no-relaunch") {
            options.noRelaunch = true;
        } else if (arg == L"--no-rollback-relaunch") {
            options.noRollbackRelaunch = true;
        } else if (arg == L"--resume") {
            options.resumes = true;
        } else if (arg == L"--tray") {
            options.tray = true;
        } else if (arg == L"--health-timeout-ms" && i + 1 < argc) {
            try {
                const long parsed = std::stol(std::wstring(argv[++i]));
                options.healthTimeoutMs =
                    static_cast<DWORD>(std::clamp<long>(parsed, 200L, 60'000L));
            } catch (...) {
                options.healthTimeoutMs = kDefaultHealthWaitMs;
            }
        }
    }
    LocalFree(argv);

    if (opening) {
        return runOpenOnceUpdated(*opening);
    }
    if (plan_path.empty()) {
        return 1;
    }
    return runApply(plan_path, options);
}
