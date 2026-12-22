#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <miniz.h>
#include <miniz_license.h>
#include <cstdio>
#include <map>

#include "manager_core.h"
#ifdef NIFE_MANAGER_DLL
#include "../../native/installer/nifeinstall.h"
#include <charconv>
#include <deque>
#include <memory>
#include <mutex>
#include <process.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <functional>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace nife_manager {
namespace {

// Limits chosen to bound hostile/broken server and archive input. All are far
// above real Nife releases (toolchain zip is tens of MiB).
constexpr std::size_t kMaxReleasesResponse = 16u * 1024u * 1024u; // bytes
constexpr std::size_t kMaxCatalogResponse = 4u * 1024u * 1024u;   // bytes
constexpr std::uint64_t kMaxAssetBytes = 256ull * 1024ull * 1024ull;
constexpr std::uint64_t kMaxEntryUncompressed = 256ull * 1024ull * 1024ull;
constexpr std::uint64_t kMaxTotalUncompressed = 512ull * 1024ull * 1024ull;
constexpr std::size_t kMaxZipEntries = 100000u;
constexpr int kMaxJsonDepth = 64;

// ---------------------------------------------------------------------------
// Small string helpers
// ---------------------------------------------------------------------------

std::wstring trim_ws(const std::wstring& value) {
    size_t first = 0;
    while (first < value.size() && (value[first] == L' ' || value[first] == L'\t' ||
                                    value[first] == L'\r' || value[first] == L'\n')) {
        ++first;
    }
    size_t last = value.size();
    while (last > first && (value[last - 1] == L' ' || value[last - 1] == L'\t' ||
                            value[last - 1] == L'\r' || value[last - 1] == L'\n')) {
        --last;
    }
    return value.substr(first, last - first);
}

std::wstring lower_ascii(std::wstring value) {
    for (wchar_t& ch : value) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return value;
}

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                           static_cast<int>(value.size()), nullptr, 0,
                                           nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                           static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        out.data(), needed);
    return out;
}

bool utf8_to_wide_strict(const std::string& value, std::wstring& out) {
    out.clear();
    if (value.empty()) return true;
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                           static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) return false;
    out.assign(static_cast<size_t>(needed), L'\0');
    const int got = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                        static_cast<int>(value.size()), out.data(), needed);
    if (got != needed) return false;
    return true;
}

std::wstring win_error(DWORD code) {
    if (code == 0) return L"Unknown error";
    wchar_t* buffer = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, code, 0,
                                     reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring message;
    if (len && buffer) {
        message.assign(buffer, len);
        LocalFree(buffer);
    } else {
        message = L"Windows error " + std::to_wstring(code);
    }
    return trim_ws(message);
}

std::wstring format_size(std::uint64_t bytes) {
    static const wchar_t* const units[] = {L"B", L"KB", L"MB", L"GB"};
    double value = static_cast<double>(bytes);
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < 4) {
        value /= 1024.0;
        ++unit;
    }
    if (unit == 0) return std::to_wstring(bytes) + L" B";
    std::wstringstream stream;
    if (value >= 100.0) {
        stream << std::fixed << std::setprecision(0) << value;
    } else {
        stream << std::fixed << std::setprecision(1) << value;
    }
    return stream.str() + L" " + units[unit];
}

std::wstring join_strings(const std::vector<std::wstring>& parts,
                          const std::wstring& sep) {
    std::wstring out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

void replace_line_breaks(std::wstring& text) {
    for (wchar_t& ch : text) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    }
}

bool equals_ci(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t x = a[i];
        wchar_t y = b[i];
        if (x >= L'A' && x <= L'Z') x = static_cast<wchar_t>(x - L'A' + L'a');
        if (y >= L'A' && y <= L'Z') y = static_cast<wchar_t>(y - L'A' + L'a');
        if (x != y) return false;
    }
    return true;
}

bool env_value(const wchar_t* name, std::wstring& out) {
    out.clear();
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return false;
    std::vector<wchar_t> buffer(static_cast<size_t>(needed) + 1, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buffer.data(),
                                              static_cast<DWORD>(buffer.size()));
    if (got == 0 || got >= buffer.size()) return false;
    out.assign(buffer.data(), got);
    return true;
}

std::wstring env_or(const wchar_t* name, const wchar_t* fallback) {
    std::wstring value;
    if (env_value(name, value) && !value.empty()) return value;
    return fallback;
}

std::wstring strip_trailing_slashes_any(std::wstring value) {
    while (!value.empty() && (value.back() == L'/' || value.back() == L'\\')) {
        value.pop_back();
    }
    return value;
}

// ---------------------------------------------------------------------------
// Paths and filesystem (file APIs use extended-length paths)
// ---------------------------------------------------------------------------

std::wstring parent_dir(const std::wstring& path) {
    const size_t end = path.size();
    if (end == 0) return {};
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    if (pos == 2 && path[1] == L':') return path.substr(0, 3);
    if (pos == 0) return path.substr(0, 1);
    if (pos == 3 && path.rfind(L"\\\\?\\", 0) == 0 && path.size() >= 6) {
        return path.substr(0, 6);
    }
    return path.substr(0, pos);
}

std::wstring join_path(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

std::wstring strip_trailing_slashes(std::wstring value) {
    while (value.size() > 3 && (value.back() == L'\\' || value.back() == L'/')) {
        value.pop_back();
    }
    if (value.size() == 2 && value[1] == L':') value.push_back(L'\\');
    return value;
}

std::wstring to_extended(const std::wstring& normal_abs) {
    if (normal_abs.rfind(L"\\\\?\\", 0) == 0) return normal_abs;
    if (normal_abs.size() >= 2 && normal_abs[0] == L'\\' && normal_abs[1] == L'\\') {
        return L"\\\\?\\UNC\\" + normal_abs.substr(2);
    }
    return L"\\\\?\\" + normal_abs;
}

std::wstring from_extended_path(const std::wstring& path) {
    if (path.rfind(L"\\\\?\\UNC\\", 0) == 0) return L"\\\\" + path.substr(8);
    if (path.rfind(L"\\\\?\\", 0) == 0) return path.substr(4);
    return path;
}

bool is_absolute_windows_path(const std::wstring& path) {
    if (path.size() >= 3 &&
        ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
        path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) {
        return true;
    }
    return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

// Mirrors packaging/windows/installer.cpp root handling: trim, auto-quote
// removal, forward slash normalization, GetFullPathName, extended prefix for
// long paths, and trailing slash removal.
bool normalize_root(const std::wstring& input, std::wstring& out, std::wstring& err) {
    std::wstring s = trim_ws(input);
    while (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') {
        s = trim_ws(s.substr(1, s.size() - 2));
    }
    if (s.empty()) {
        err = L"Install location is empty.";
        return false;
    }
    for (wchar_t& ch : s) {
        if (ch == L'/') ch = L'\\';
    }
    auto get_full = [](const std::wstring& name, std::wstring& resolved, DWORD& code) {
        std::vector<wchar_t> buffer(512);
        for (;;) {
            const DWORD n = GetFullPathNameW(name.c_str(), static_cast<DWORD>(buffer.size()),
                                             buffer.data(), nullptr);
            if (n == 0) {
                code = GetLastError();
                return false;
            }
            if (n < buffer.size()) {
                resolved.assign(buffer.data(), n);
                return true;
            }
            buffer.resize(static_cast<size_t>(n) + 1);
        }
    };
    auto make_extended = [&](std::wstring& extended) {
        std::wstring absolute = s;
        if (!is_absolute_windows_path(absolute)) {
            const DWORD need = GetCurrentDirectoryW(0, nullptr);
            if (need == 0) return false;
            std::wstring cwd(need, L'\0');
            const DWORD got = GetCurrentDirectoryW(need, cwd.data());
            if (got == 0 || got >= need) return false;
            cwd.resize(got);
            absolute = join_path(cwd, absolute);
        }
        extended = to_extended(absolute);
        return true;
    };
    const bool already_extended = s.rfind(L"\\\\?\\", 0) == 0 ||
                                  s.rfind(L"\\\\.\\", 0) == 0;
    std::wstring candidate = s;
    bool used_extended = already_extended;
    if (!already_extended && s.size() >= 240) {
        if (!make_extended(candidate)) {
            err = L"Cannot resolve install location '" + s + L"': " + win_error(GetLastError());
            return false;
        }
        used_extended = true;
    }
    std::wstring resolved;
    DWORD code = ERROR_SUCCESS;
    if (!get_full(candidate, resolved, code)) {
        if (!used_extended && code == ERROR_FILENAME_EXCED_RANGE) {
            if (!make_extended(candidate)) {
                err = L"Cannot resolve install location '" + s + L"': " + win_error(GetLastError());
                return false;
            }
            used_extended = true;
            if (!get_full(candidate, resolved, code)) {
                err = L"Cannot resolve install location '" + s + L"': " + win_error(code);
                return false;
            }
        } else {
            err = L"Cannot resolve install location '" + s + L"': " + win_error(code);
            return false;
        }
    }
    if (used_extended && resolved.rfind(L"\\\\?\\", 0) != 0) {
        resolved = to_extended(resolved);
    }
    out = strip_trailing_slashes(resolved);
    if (out.empty()) {
        err = L"Install location is empty.";
        return false;
    }
    return true;
}

bool path_is_file(const std::wstring& normal_path) {
    const DWORD attrs = GetFileAttributesW(to_extended(normal_path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

bool path_is_dir(const std::wstring& normal_path) {
    const DWORD attrs = GetFileAttributesW(to_extended(normal_path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool path_exists(const std::wstring& normal_path) {
    return GetFileAttributesW(to_extended(normal_path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool validate_root_target(const std::wstring& root, std::wstring& err) {
    if (root.empty()) {
        err = L"Install location is empty.";
        return false;
    }
    const DWORD attrs = GetFileAttributesW(to_extended(root).c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (!(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))) {
        err = L"Install location is not a folder: " + root;
        return false;
    }
    return true;
}

bool ensure_directory(const std::wstring& normal_dir, std::wstring& err) {
    if (normal_dir.empty()) {
        err = L"Cannot create an empty directory path.";
        return false;
    }
    const std::wstring ext = to_extended(normal_dir);
    DWORD attrs = GetFileAttributesW(ext.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        err = L"Path exists and is not a directory: " + normal_dir;
        return false;
    }
    const std::wstring parent = parent_dir(normal_dir);
    if (parent.empty() || parent == normal_dir) {
        err = L"Cannot create directory '" + normal_dir + L"': parent root is missing.";
        return false;
    }
    if (!ensure_directory(parent, err)) return false;
    if (!CreateDirectoryW(ext.c_str(), nullptr)) {
        const DWORD code = GetLastError();
        if (code == ERROR_ALREADY_EXISTS) {
            attrs = GetFileAttributesW(ext.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
                return true;
            }
        }
        err = L"Cannot create directory '" + normal_dir + L"': " + win_error(code);
        return false;
    }
    return true;
}

bool write_bytes_file(const std::wstring& normal_path, const void* data, size_t size,
                      std::wstring& err) {
    const std::wstring ext = to_extended(normal_path);
    HANDLE handle = CreateFileW(ext.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        err = L"Cannot write '" + normal_path + L"': " + win_error(GetLastError());
        return false;
    }
    const auto* cursor = static_cast<const std::uint8_t*>(data);
    size_t remaining = size;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(handle, cursor, chunk, &written, nullptr) || written == 0) {
            const DWORD code = GetLastError();
            CloseHandle(handle);
            err = L"Cannot write '" + normal_path + L"': " + win_error(code);
            return false;
        }
        cursor += written;
        remaining -= written;
    }
    if (!CloseHandle(handle)) {
        err = L"Cannot close '" + normal_path + L"': " + win_error(GetLastError());
        return false;
    }
    return true;
}

bool read_text_file(const std::wstring& normal_path, std::wstring& out) {
    out.clear();
    HANDLE handle = CreateFileW(to_extended(normal_path).c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    std::string bytes;
    char buffer[4096];
    DWORD got = 0;
    while (bytes.size() < 65536 && ReadFile(handle, buffer, sizeof(buffer), &got, nullptr) &&
           got > 0) {
        bytes.append(buffer, got);
    }
    CloseHandle(handle);
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        bytes.erase(0, 3);
    }
    out = utf8_to_wide(bytes);
    if (out.empty() && !bytes.empty()) {
        const int needed = MultiByteToWideChar(CP_ACP, 0, bytes.data(),
                                               static_cast<int>(bytes.size()), nullptr, 0);
        if (needed > 0) {
            out.resize(static_cast<size_t>(needed));
            MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()),
                                out.data(), needed);
        }
    }
    return true;
}

bool write_text_file(const std::wstring& normal_path, const std::wstring& text,
                     std::wstring& err) {
    const std::string bytes = wide_to_utf8(text);
    return write_bytes_file(normal_path, bytes.data(), bytes.size(), err);
}

bool write_text_file_atomic(const std::wstring& normal_path, const std::wstring& text,
                            std::wstring& err) {
    const std::wstring tmp = normal_path + L".tmp-" + std::to_wstring(GetCurrentProcessId()) +
                             L"-" + std::to_wstring(GetTickCount64());
    if (!write_text_file(tmp, text, err)) {
        DeleteFileW(to_extended(tmp).c_str());
        return false;
    }
    if (!MoveFileExW(to_extended(tmp).c_str(), to_extended(normal_path).c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(to_extended(tmp).c_str());
        err = L"Cannot replace '" + normal_path + L"': " + win_error(code);
        return false;
    }
    return true;
}

bool remove_tree(const std::wstring& normal_dir, std::wstring& err) {
    const std::wstring ext = to_extended(normal_dir);
    const DWORD attrs = GetFileAttributesW(ext.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return true;
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        if (!DeleteFileW(ext.c_str())) {
            const DWORD code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) {
                err = L"Cannot delete '" + normal_dir + L"': " + win_error(code);
                return false;
            }
        }
        return true;
    }
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        if (!RemoveDirectoryW(ext.c_str())) {
            err = L"Cannot remove directory '" + normal_dir + L"': " +
                  win_error(GetLastError());
            return false;
        }
        return true;
    }

    std::vector<std::wstring> children;
    WIN32_FIND_DATAW entry{};
    const std::wstring pattern = join_path(normal_dir, L"*");
    HANDLE find = FindFirstFileW(to_extended(pattern).c_str(), &entry);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (std::wcscmp(entry.cFileName, L".") == 0 ||
                std::wcscmp(entry.cFileName, L"..") == 0) {
                continue;
            }
            children.push_back(join_path(normal_dir, entry.cFileName));
        } while (FindNextFileW(find, &entry));
        const DWORD next_error = GetLastError();
        FindClose(find);
        if (next_error != ERROR_NO_MORE_FILES) {
            err = L"Cannot enumerate '" + normal_dir + L"': " + win_error(next_error);
            return false;
        }
    } else {
        const DWORD code = GetLastError();
        if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) {
            err = L"Cannot enumerate '" + normal_dir + L"': " + win_error(code);
            return false;
        }
    }
    for (const auto& child : children) {
        if (!remove_tree(child, err)) return false;
    }
    if (!RemoveDirectoryW(ext.c_str())) {
        const DWORD code = GetLastError();
        if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) {
            err = L"Cannot remove directory '" + normal_dir + L"': " + win_error(code);
            return false;
        }
    }
    return true;
}


// ---------------------------------------------------------------------------
// User PATH registration (HKCU\Environment\Path)
// ---------------------------------------------------------------------------

bool path_contains_dir(const std::wstring& path_value, const std::wstring& wanted) {
    std::wstring target = strip_trailing_slashes(trim_ws(wanted));
    size_t start = 0;
    while (start <= path_value.size()) {
        const size_t end = path_value.find(L';', start);
        std::wstring token = trim_ws(path_value.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (token.size() >= 2 && token.front() == L'"' && token.back() == L'"') {
            token = trim_ws(token.substr(1, token.size() - 2));
        }
        if (!token.empty()) {
            token = strip_trailing_slashes(token);
            if (_wcsicmp(token.c_str(), target.c_str()) == 0) return true;
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return false;
}

bool ensure_path_registry(const std::wstring& root, std::wstring& err) {
    const std::wstring bin = from_extended_path(join_path(root, L"bin"));
    HKEY key = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, nullptr, 0,
                              KEY_READ | KEY_SET_VALUE, nullptr, &key, nullptr);
    if (rc != ERROR_SUCCESS) {
        err = L"Cannot open HKCU\\Environment: " + win_error(static_cast<DWORD>(rc));
        return false;
    }

    bool existed = false;
    DWORD type = REG_EXPAND_SZ;
    DWORD size = 0;
    std::wstring existing;
    rc = RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size);
    if (rc == ERROR_SUCCESS) {
        existed = true;
        std::vector<BYTE> bytes(static_cast<size_t>(size) + sizeof(wchar_t) * 2, 0);
        DWORD got = size;
        rc = RegQueryValueExW(key, L"Path", nullptr, &type, bytes.data(), &got);
        if (rc != ERROR_SUCCESS) {
            RegCloseKey(key);
            err = L"Cannot read HKCU\\Environment Path: " + win_error(static_cast<DWORD>(rc));
            return false;
        }
        const wchar_t* data = reinterpret_cast<const wchar_t*>(bytes.data());
        size_t length = got / sizeof(wchar_t);
        while (length > 0 && data[length - 1] == L'\0') --length;
        existing.assign(data, length);
    } else if (rc != ERROR_FILE_NOT_FOUND) {
        RegCloseKey(key);
        err = L"Cannot query HKCU\\Environment Path: " + win_error(static_cast<DWORD>(rc));
        return false;
    }

    if (!path_contains_dir(existing, bin)) {
        std::wstring updated = existing;
        if (!updated.empty() && updated.back() != L';') updated.push_back(L';');
        updated += bin;
        const DWORD new_type = (existed && type == REG_SZ) ? REG_SZ : REG_EXPAND_SZ;
        const LONG wr = RegSetValueExW(
            key, L"Path", 0, new_type,
            reinterpret_cast<const BYTE*>(updated.c_str()),
            static_cast<DWORD>((updated.size() + 1) * sizeof(wchar_t)));
        if (wr != ERROR_SUCCESS) {
            RegCloseKey(key);
            err = L"Cannot update HKCU\\Environment Path: " +
                  win_error(static_cast<DWORD>(wr));
            return false;
        }
        RegCloseKey(key);
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            reinterpret_cast<LPARAM>(L"Environment"),
                            SMTO_ABORTIFHUNG, 1500, nullptr);
    } else {
        RegCloseKey(key);
    }
    return true;
}

bool remove_path_registry(const std::wstring& root, std::wstring& err) {
    const std::wstring bin = strip_trailing_slashes(
        from_extended_path(join_path(root, L"bin")));
    HKEY key = nullptr;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0,
                            KEY_READ | KEY_SET_VALUE, &key);
    if (rc == ERROR_FILE_NOT_FOUND) return true;
    if (rc != ERROR_SUCCESS) {
        err = L"Cannot open HKCU\\Environment: " + win_error(static_cast<DWORD>(rc));
        return false;
    }
    DWORD type = REG_EXPAND_SZ;
    DWORD size = 0;
    rc = RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size);
    if (rc == ERROR_FILE_NOT_FOUND) {
        RegCloseKey(key);
        return true;
    }
    if (rc != ERROR_SUCCESS) {
        RegCloseKey(key);
        err = L"Cannot query HKCU\\Environment Path: " + win_error(static_cast<DWORD>(rc));
        return false;
    }
    std::vector<BYTE> bytes(static_cast<size_t>(size) + sizeof(wchar_t) * 2, 0);
    DWORD got = size;
    rc = RegQueryValueExW(key, L"Path", nullptr, &type, bytes.data(), &got);
    if (rc != ERROR_SUCCESS) {
        RegCloseKey(key);
        err = L"Cannot read HKCU\\Environment Path: " + win_error(static_cast<DWORD>(rc));
        return false;
    }
    const wchar_t* data = reinterpret_cast<const wchar_t*>(bytes.data());
    size_t length = got / sizeof(wchar_t);
    while (length > 0 && data[length - 1] == L'\0') --length;
    const std::wstring existing(data, length);
    std::wstring updated;
    bool changed = false;
    bool first = true;
    size_t start = 0;
    while (start <= existing.size()) {
        const size_t end = existing.find(L';', start);
        const std::wstring token = existing.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start);
        std::wstring core = trim_ws(token);
        if (core.size() >= 2 && core.front() == L'"' && core.back() == L'"') {
            core = trim_ws(core.substr(1, core.size() - 2));
        }
        bool matches = false;
        if (!core.empty()) {
            core = strip_trailing_slashes(from_extended_path(core));
            matches = _wcsicmp(core.c_str(), bin.c_str()) == 0;
        }
        if (matches) {
            changed = true;
        } else {
            if (!first) updated.push_back(L';');
            updated += token;
            first = false;
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    if (changed) {
        const DWORD new_type = (type == REG_SZ) ? REG_SZ : REG_EXPAND_SZ;
        const LONG wr = RegSetValueExW(
            key, L"Path", 0, new_type,
            reinterpret_cast<const BYTE*>(updated.c_str()),
            static_cast<DWORD>((updated.size() + 1) * sizeof(wchar_t)));
        if (wr != ERROR_SUCCESS) {
            RegCloseKey(key);
            err = L"Cannot update HKCU\\Environment Path: " +
                  win_error(static_cast<DWORD>(wr));
            return false;
        }
        RegCloseKey(key);
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            reinterpret_cast<LPARAM>(L"Environment"),
                            SMTO_ABORTIFHUNG, 1500, nullptr);
        RemoveDirectoryW(to_extended(join_path(root, L"bin")).c_str());
    } else {
        RegCloseKey(key);
    }
    return true;
}

bool parse_sha256_digest(const std::wstring& digest, std::string& hex_out) {
    const std::wstring trimmed = trim_ws(digest);
    if (trimmed.size() != 7 + 64) return false;
    if (!equals_ci(trimmed.substr(0, 7), L"sha256:")) return false;
    hex_out.clear();
    hex_out.reserve(64);
    for (size_t i = 7; i < trimmed.size(); ++i) {
        wchar_t ch = trimmed[i];
        if (ch >= L'0' && ch <= L'9') {
            hex_out.push_back(static_cast<char>(ch));
        } else if (ch >= L'a' && ch <= L'f') {
            hex_out.push_back(static_cast<char>(ch));
        } else if (ch >= L'A' && ch <= L'F') {
            hex_out.push_back(static_cast<char>(ch - L'A' + L'a'));
        } else {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Minimal strict JSON parser (objects/arrays/strings/numbers/bool/null)
// ---------------------------------------------------------------------------

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    std::string number; // validated raw JSON number text
    std::wstring string;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::wstring, JsonValue>> object;

    const JsonValue* find(const std::wstring& key) const {
        for (const auto& entry : object) {
            if (entry.first == key) return &entry.second;
        }
        return nullptr;
    }
};

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class JsonParser {
public:
    explicit JsonParser(const std::string& data) : data_(data) {}

    bool parse(JsonValue& out, std::wstring& error) {
        if (data_.size() >= 3 && static_cast<unsigned char>(data_[0]) == 0xEF &&
            static_cast<unsigned char>(data_[1]) == 0xBB &&
            static_cast<unsigned char>(data_[2]) == 0xBF) {
            pos_ = 3;
        }
        skip_ws();
        if (!parse_value(out)) {
            error = error_;
            return false;
        }
        skip_ws();
        if (pos_ != data_.size()) {
            error = make_error(L"unexpected trailing data");
            return false;
        }
        return true;
    }

private:
    std::wstring make_error(const std::wstring& message) const {
        return L"JSON parse error at byte " + std::to_wstring(pos_) + L": " + message + L".";
    }

    bool fail(const wchar_t* message) {
        error_ = make_error(message);
        return false;
    }

    void skip_ws() {
        while (pos_ < data_.size()) {
            const char ch = data_[pos_];
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out) {
        if (pos_ >= data_.size()) return fail(L"unexpected end of input");
        const char ch = data_[pos_];
        if (ch == '{') return parse_object(out);
        if (ch == '[') return parse_array(out);
        if (ch == '"') {
            out.type = JsonValue::Type::String;
            return parse_string(out.string);
        }
        if (ch == 't') return parse_literal("true", out, true);
        if (ch == 'f') return parse_literal("false", out, false);
        if (ch == 'n') return parse_null(out);
        if (ch == '-' || (ch >= '0' && ch <= '9')) return parse_number(out);
        return fail(L"unexpected character");
    }

    bool parse_literal(const char* text, JsonValue& out, bool value) {
        const size_t len = std::strlen(text);
        if (data_.compare(pos_, len, text) != 0) return fail(L"invalid literal");
        pos_ += len;
        out.type = JsonValue::Type::Bool;
        out.boolean = value;
        return true;
    }

    bool parse_null(JsonValue& out) {
        if (data_.compare(pos_, 4, "null") != 0) return fail(L"invalid literal");
        pos_ += 4;
        out.type = JsonValue::Type::Null;
        return true;
    }

    bool parse_hex4(std::uint32_t& value) {
        if (pos_ + 4 > data_.size()) return fail(L"truncated unicode escape");
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = data_[pos_ + static_cast<size_t>(i)];
            std::uint32_t digit = 0;
            if (ch >= '0' && ch <= '9') {
                digit = static_cast<std::uint32_t>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                digit = static_cast<std::uint32_t>(ch - 'a' + 10);
            } else if (ch >= 'A' && ch <= 'F') {
                digit = static_cast<std::uint32_t>(ch - 'A' + 10);
            } else {
                return fail(L"invalid unicode escape digit");
            }
            value = (value << 4) | digit;
        }
        pos_ += 4;
        return true;
    }

    bool parse_string(std::wstring& out) {
        if (pos_ >= data_.size() || data_[pos_] != '"') return fail(L"expected string");
        ++pos_;
        std::string utf8;
        bool closed = false;
        while (pos_ < data_.size()) {
            const unsigned char ch = static_cast<unsigned char>(data_[pos_++]);
            if (ch == '"') {
                closed = true;
                break;
            }
            if (ch < 0x20u) return fail(L"unescaped control character in string");
            if (ch != '\\') {
                utf8.push_back(static_cast<char>(ch));
                continue;
            }
            if (pos_ >= data_.size()) return fail(L"truncated escape sequence");
            const char esc = data_[pos_++];
            switch (esc) {
                case '"': utf8.push_back('"'); break;
                case '\\': utf8.push_back('\\'); break;
                case '/': utf8.push_back('/'); break;
                case 'b': utf8.push_back('\b'); break;
                case 'f': utf8.push_back('\f'); break;
                case 'n': utf8.push_back('\n'); break;
                case 'r': utf8.push_back('\r'); break;
                case 't': utf8.push_back('\t'); break;
                case 'u': {
                    std::uint32_t cp = 0;
                    if (!parse_hex4(cp)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > data_.size() || data_[pos_] != '\\' ||
                            data_[pos_ + 1] != 'u') {
                            return fail(L"unpaired high surrogate");
                        }
                        pos_ += 2;
                        std::uint32_t low = 0;
                        if (!parse_hex4(low)) return false;
                        if (low < 0xDC00u || low > 0xDFFFu) {
                            return fail(L"invalid low surrogate");
                        }
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return fail(L"unpaired low surrogate");
                    }
                    if (cp == 0) return fail(L"NUL character is not supported");
                    append_utf8(utf8, cp);
                    break;
                }
                default:
                    return fail(L"invalid escape sequence");
            }
        }
        if (!closed) return fail(L"unterminated string");
        if (!utf8_to_wide_strict(utf8, out)) {
            return fail(L"invalid UTF-8 in string");
        }
        return true;
    }

    bool parse_number(JsonValue& out) {
        const size_t start = pos_;
        if (data_[pos_] == '-') {
            ++pos_;
            if (pos_ >= data_.size()) return fail(L"invalid number");
        }
        if (pos_ >= data_.size()) return fail(L"invalid number");
        if (data_[pos_] == '0') {
            ++pos_;
            if (pos_ < data_.size() && data_[pos_] >= '0' && data_[pos_] <= '9') {
                return fail(L"leading zero in number");
            }
        } else if (data_[pos_] >= '1' && data_[pos_] <= '9') {
            while (pos_ < data_.size() && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
        } else {
            return fail(L"invalid number");
        }
        if (pos_ < data_.size() && data_[pos_] == '.') {
            ++pos_;
            if (pos_ >= data_.size() || data_[pos_] < '0' || data_[pos_] > '9') {
                return fail(L"invalid number fraction");
            }
            while (pos_ < data_.size() && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
        }
        if (pos_ < data_.size() && (data_[pos_] == 'e' || data_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < data_.size() && (data_[pos_] == '+' || data_[pos_] == '-')) ++pos_;
            if (pos_ >= data_.size() || data_[pos_] < '0' || data_[pos_] > '9') {
                return fail(L"invalid number exponent");
            }
            while (pos_ < data_.size() && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
        }
        out.type = JsonValue::Type::Number;
        out.number = data_.substr(start, pos_ - start);
        return true;
    }

    bool parse_array(JsonValue& out) {
        if (depth_ >= kMaxJsonDepth) return fail(L"nesting too deep");
        ++depth_;
        ++pos_; // '['
        out.type = JsonValue::Type::Array;
        out.array.clear();
        skip_ws();
        if (pos_ < data_.size() && data_[pos_] == ']') {
            ++pos_;
            --depth_;
            return true;
        }
        for (;;) {
            skip_ws();
            JsonValue element;
            if (!parse_value(element)) return false;
            out.array.push_back(std::move(element));
            skip_ws();
            if (pos_ >= data_.size()) return fail(L"unterminated array");
            if (data_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (data_[pos_] == ']') {
                ++pos_;
                --depth_;
                return true;
            }
            return fail(L"expected ',' or ']' in array");
        }
    }

    bool parse_object(JsonValue& out) {
        if (depth_ >= kMaxJsonDepth) return fail(L"nesting too deep");
        ++depth_;
        ++pos_; // '{'
        out.type = JsonValue::Type::Object;
        out.object.clear();
        skip_ws();
        if (pos_ < data_.size() && data_[pos_] == '}') {
            ++pos_;
            --depth_;
            return true;
        }
        for (;;) {
            skip_ws();
            if (pos_ >= data_.size() || data_[pos_] != '"') {
                return fail(L"expected object key string");
            }
            std::wstring key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= data_.size() || data_[pos_] != ':') {
                return fail(L"expected ':' after object key");
            }
            ++pos_;
            skip_ws();
            JsonValue value;
            if (!parse_value(value)) return false;
            out.object.emplace_back(std::move(key), std::move(value));
            skip_ws();
            if (pos_ >= data_.size()) return fail(L"unterminated object");
            if (data_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (data_[pos_] == '}') {
                ++pos_;
                --depth_;
                return true;
            }
            return fail(L"expected ',' or '}' in object");
        }
    }

    const std::string& data_;
    size_t pos_ = 0;
    int depth_ = 0;
    std::wstring error_;
};

bool parse_json(const std::string& text, JsonValue& out, std::wstring& error) {
    JsonParser parser(text);
    return parser.parse(out, error);
}

std::wstring json_string(const JsonValue& object, const wchar_t* key,
                         const std::wstring& fallback = {}) {
    const JsonValue* value = object.find(key);
    if (value && value->type == JsonValue::Type::String) return value->string;
    return fallback;
}

bool json_bool(const JsonValue& object, const wchar_t* key, bool fallback = false) {
    const JsonValue* value = object.find(key);
    if (value && value->type == JsonValue::Type::Bool) return value->boolean;
    return fallback;
}

bool json_uint64(const JsonValue* value, std::uint64_t& out) {
    out = 0;
    if (!value || value->type != JsonValue::Type::Number) return false;
    if (value->number.empty()) return false;
    std::uint64_t result = 0;
    for (char ch : value->number) {
        if (ch < '0' || ch > '9') return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
        if (result > (std::numeric_limits<std::uint64_t>::max() - digit) / 10u) {
            return false;
        }
        result = result * 10u + digit;
    }
    out = result;
    return true;
}

// ---------------------------------------------------------------------------
// WinHTTP GET helper, body reader, streaming asset download
// ---------------------------------------------------------------------------

struct UrlParts {
    std::wstring scheme;
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
    bool secure = false;
};

bool parse_http_url(const std::wstring& input, UrlParts& out, std::wstring& err) {
    const std::wstring url = trim_ws(input);
    const size_t scheme_end = url.find(L"://");
    if (scheme_end == std::wstring::npos) {
        err = L"Invalid URL (missing scheme): " + url;
        return false;
    }
    const std::wstring scheme = lower_ascii(url.substr(0, scheme_end));
    if (scheme != L"http" && scheme != L"https") {
        err = L"Unsupported URL scheme in '" + url + L"' (only http and https are supported).";
        return false;
    }
    out.scheme = scheme;
    out.secure = scheme == L"https";
    const size_t authority_start = scheme_end + 3;
    size_t authority_end = url.size();
    for (size_t i = authority_start; i < url.size(); ++i) {
        const wchar_t ch = url[i];
        if (ch == L'/' || ch == L'?' || ch == L'#') {
            authority_end = i;
            break;
        }
    }
    std::wstring authority = url.substr(authority_start, authority_end - authority_start);
    if (authority.empty()) {
        err = L"Invalid URL (missing host): " + url;
        return false;
    }
    if (authority.find(L'@') != std::wstring::npos) {
        err = L"Invalid URL (credentials are not supported): " + url;
        return false;
    }
    std::wstring host;
    std::wstring port_text;
    if (authority.front() == L'[') {
        const size_t close = authority.find(L']');
        if (close == std::wstring::npos) {
            err = L"Invalid URL (unterminated IPv6 host): " + url;
            return false;
        }
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != L':') {
                err = L"Invalid URL host: " + url;
                return false;
            }
            port_text = authority.substr(close + 2);
        }
    } else {
        const size_t colon = authority.rfind(L':');
        if (colon != std::wstring::npos) {
            if (authority.find(L':', 0) != colon) {
                err = L"Invalid URL host: " + url;
                return false;
            }
            host = authority.substr(0, colon);
            port_text = authority.substr(colon + 1);
        } else {
            host = authority;
        }
    }
    if (host.empty()) {
        err = L"Invalid URL (missing host): " + url;
        return false;
    }
    for (wchar_t ch : host) {
        if (ch <= 0x20 || ch == 0x7F || ch == L'/' || ch == L'\\' || ch == L'?' || ch == L'#') {
            err = L"Invalid URL host in: " + url;
            return false;
        }
    }
    unsigned long port = out.secure ? 443ul : 80ul;
    if (!port_text.empty()) {
        if (port_text.size() > 5) {
            err = L"Invalid URL port in: " + url;
            return false;
        }
        port = 0;
        for (wchar_t ch : port_text) {
            if (ch < L'0' || ch > L'9') {
                err = L"Invalid URL port in: " + url;
                return false;
            }
            port = port * 10ul + static_cast<unsigned long>(ch - L'0');
        }
        if (port == 0 || port > 65535ul) {
            err = L"Invalid URL port in: " + url;
            return false;
        }
    }
    std::wstring path;
    if (authority_end < url.size()) {
        if (url[authority_end] == L'#') {
            err = L"Invalid URL (fragments are not supported): " + url;
            return false;
        }
        if (url[authority_end] == L'?') path = L"/" + url.substr(authority_end);
        else path = url.substr(authority_end);
    } else {
        path = L"/";
    }
    for (wchar_t ch : path) {
        if (ch < 0x20 || ch == 0x7F) {
            err = L"Invalid URL path in: " + url;
            return false;
        }
    }
    if (!out.secure && host != L"127.0.0.1" && host != L"::1" && !equals_ci(host, L"localhost")) {
        err = L"HTTPS is required outside loopback tests.";
        return false;
    }
    out.host = host;
    out.port = static_cast<INTERNET_PORT>(port);
    out.path = path;
    return true;
}

std::wstring winhttp_hint(DWORD code) {
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT: return L" (request timed out)";
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return L" (host name could not be resolved)";
        case ERROR_WINHTTP_CANNOT_CONNECT: return L" (cannot connect to server)";
        case ERROR_WINHTTP_CONNECTION_ERROR: return L" (connection error)";
        case ERROR_WINHTTP_SECURE_FAILURE: return L" (TLS certificate verification failed)";
        case ERROR_WINHTTP_INVALID_URL: return L" (invalid URL)";
        case ERROR_WINHTTP_UNRECOGNIZED_SCHEME: return L" (unsupported scheme)";
        case ERROR_WINHTTP_OPERATION_CANCELLED: return L" (operation cancelled)";
        case ERROR_WINHTTP_INVALID_SERVER_RESPONSE: return L" (invalid server response)";
        case ERROR_WINHTTP_REDIRECT_FAILED: return L" (redirect failed)";
        default: return {};
    }
}

std::wstring http_failure(const std::wstring& context, DWORD code) {
    return context + L": " + win_error(code) + winhttp_hint(code);
}

struct HttpHandles {
    HINTERNET session = nullptr;
    HINTERNET connect = nullptr;
    HINTERNET request = nullptr;

    ~HttpHandles() {
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        if (session) WinHttpCloseHandle(session);
    }
    HttpHandles() = default;
    HttpHandles(const HttpHandles&) = delete;
    HttpHandles& operator=(const HttpHandles&) = delete;
};

std::wstring http_status_text(DWORD status) {
    static const struct {
        DWORD code;
        const wchar_t* text;
    } table[] = {
        {200, L"OK"}, {301, L"Moved Permanently"}, {302, L"Found"},
        {303, L"See Other"}, {307, L"Temporary Redirect"}, {308, L"Permanent Redirect"},
        {400, L"Bad Request"}, {401, L"Unauthorized"}, {403, L"Forbidden"},
        {404, L"Not Found"}, {408, L"Request Timeout"}, {429, L"Too Many Requests"},
        {500, L"Internal Server Error"}, {502, L"Bad Gateway"},
        {503, L"Service Unavailable"}, {504, L"Gateway Timeout"}};
    for (const auto& entry : table) {
        if (entry.code == status) {
            return L"HTTP " + std::to_wstring(status) + L" " + entry.text;
        }
    }
    return L"HTTP " + std::to_wstring(status);
}

bool http_open(const std::wstring& url, HttpHandles& handles, DWORD& status,
               std::wstring& err) {
    UrlParts parts;
    if (!parse_http_url(url, parts, err)) return false;
    const std::wstring user_agent = L"NifeInstallationManager/" + managerVersionW();
    handles.session = WinHttpOpen(user_agent.c_str(), parts.secure ? WINHTTP_ACCESS_TYPE_DEFAULT_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!handles.session) {
        err = http_failure(L"Cannot initialize WinHTTP for " + url, GetLastError());
        return false;
    }
    // Resolve/connect/send/receive timeouts. TLS verification is left at the
    // WinHTTP default and is never disabled.
    WinHttpSetTimeouts(handles.session, 15000, 15000, 30000, 30000);
    handles.connect = WinHttpConnect(handles.session, parts.host.c_str(), parts.port, 0);
    if (!handles.connect) {
        err = http_failure(L"Cannot connect to " + parts.host + L" for " + url, GetLastError());
        return false;
    }
    const DWORD flags = parts.secure ? WINHTTP_FLAG_SECURE : 0;
    handles.request = WinHttpOpenRequest(handles.connect, L"GET", parts.path.c_str(),
                                         nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!handles.request) {
        err = http_failure(L"Cannot create HTTP request for " + url, GetLastError());
        return false;
    }
    WinHttpAddRequestHeaders(handles.request, L"Accept: application/json, */*\r\n",
                             static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    // Follow redirects (WinHTTP default disallows HTTPS -> HTTP downgrade).
    DWORD policy = parts.secure ? WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP
                                : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(handles.request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy))) {
        err = http_failure(L"Cannot secure redirects", GetLastError());
        return false;
    }
    DWORD max_redirects = 10;
    WinHttpSetOption(handles.request, WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS,
                     &max_redirects, sizeof(max_redirects));
    if (!WinHttpSendRequest(handles.request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        err = http_failure(L"Cannot send request to " + url, GetLastError());
        return false;
    }
    if (!WinHttpReceiveResponse(handles.request, nullptr)) {
        err = http_failure(L"Cannot receive response from " + url, GetLastError());
        return false;
    }
    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (!WinHttpQueryHeaders(handles.request,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        err = http_failure(L"Cannot read HTTP status from " + url, GetLastError());
        return false;
    }
    status = status_code;
    return true;
}

std::wstring response_snippet(const std::vector<std::uint8_t>& body, size_t limit = 400) {
    if (body.empty()) return {};
    const size_t take = std::min(body.size(), limit);
    std::string raw(reinterpret_cast<const char*>(body.data()), take);
    std::wstring text = utf8_to_wide(raw);
    replace_line_breaks(text);
    text = trim_ws(text);
    if (take < body.size()) text += L"...";
    return text;
}

std::wstring http_status_error(const std::wstring& prefix, const std::wstring& url,
                               DWORD status, const std::vector<std::uint8_t>& body) {
    std::wstring message = prefix + L": " + http_status_text(status) + L" for " + url;
    if (status == 403 || status == 429) {
        message += L" (GitHub API rate limit or access denied; retry later)";
    }
    const std::wstring snippet = response_snippet(body);
    if (!snippet.empty()) message += L": " + snippet;
    message += L".";
    return message;
}

bool http_read_body(HINTERNET request, const std::wstring& url, size_t max_bytes,
                    std::vector<std::uint8_t>& body, std::wstring& err,
                    const std::function<void(size_t)>& notify = {}) {
    body.clear();
    std::vector<std::uint8_t> buffer(65536);
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            err = http_failure(L"Cannot read response from " + url, GetLastError());
            return false;
        }
        if (available == 0) break;
        while (available > 0) {
            const DWORD want = std::min<DWORD>(available, static_cast<DWORD>(buffer.size()));
            DWORD got = 0;
            if (!WinHttpReadData(request, buffer.data(), want, &got)) {
                err = http_failure(L"Cannot read response from " + url, GetLastError());
                return false;
            }
            if (got == 0) break;
            if (got > max_bytes || body.size() > max_bytes - got) {
                err = L"Response from " + url + L" exceeds the " +
                      format_size(max_bytes) + L" response size limit.";
                return false;
            }
            body.insert(body.end(), buffer.begin(), buffer.begin() + got);
            if (notify) notify(body.size());
            available = got < available ? available - got : 0;
        }
    }
    return true;
}

struct HttpResponse {
    DWORD status = 0;
    std::vector<std::uint8_t> body;
};

bool http_get(const std::wstring& url, size_t max_bytes, HttpResponse& response,
              std::wstring& err) {
    response.status = 0;
    response.body.clear();
    HttpHandles handles;
    if (!http_open(url, handles, response.status, err)) return false;
    return http_read_body(handles.request, url, max_bytes, response.body, err);
}

void emit_progress(const ProgressCallback& progress, const std::wstring& operation,
                   const wchar_t* phase, std::uint64_t done, std::uint64_t total,
                   const std::wstring& message) {
    if (!progress) return;
    Progress event;
    event.operation = operation;
    event.phase = phase;
    event.done = done;
    event.total = total;
    event.message = message;
    progress(event);
}

// ---------------------------------------------------------------------------
// Release and catalog metadata parsing
// ---------------------------------------------------------------------------

bool is_ascii_digits(const std::wstring& value) {
    if (value.empty()) return false;
    for (wchar_t ch : value) {
        if (ch < L'0' || ch > L'9') return false;
    }
    return true;
}

bool is_semver_id(const std::wstring& value) {
    if (value.empty() || value.size() > 64) return false;
    size_t start = 0;
    int parts = 0;
    while (start <= value.size()) {
        const size_t dot = value.find(L'.', start);
        const std::wstring part = value.substr(
            start, dot == std::wstring::npos ? std::wstring::npos : dot - start);
        if (!is_ascii_digits(part)) return false;
        ++parts;
        if (dot == std::wstring::npos) break;
        start = dot + 1;
    }
    return parts == 3;
}

bool is_valid_version_id(const std::wstring& id) {
    return id == L"nightly" || is_semver_id(id);
}

bool parse_stable_tag(const std::wstring& tag, std::wstring& id) {
    if (tag.size() < 2 || tag[0] != L'v') return false;
    const std::wstring candidate = tag.substr(1);
    if (!is_semver_id(candidate)) return false;
    id = candidate;
    return true;
}

bool is_40_hex(const std::wstring& value) {
    if (value.size() != 40) return false;
    for (wchar_t ch : value) {
        const bool digit = ch >= L'0' && ch <= L'9';
        const bool lower = ch >= L'a' && ch <= L'f';
        const bool upper = ch >= L'A' && ch <= L'F';
        if (!digit && !lower && !upper) return false;
    }
    return true;
}

std::wstring commit_from_body(const std::wstring& body) {
    static const std::wstring marker = L"**Commit:**";
    size_t search = 0;
    while (search < body.size()) {
        const size_t found = body.find(marker, search);
        if (found == std::wstring::npos) break;
        size_t pos = found + marker.size();
        while (pos < body.size() && (body[pos] == L' ' || body[pos] == L'\t')) ++pos;
        if (pos < body.size() && body[pos] == L'[' && pos + 1 + 40 < body.size()) {
            const std::wstring candidate = body.substr(pos + 1, 40);
            if (is_40_hex(candidate) && body[pos + 1 + 40] == L']') {
                return candidate;
            }
        }
        search = found + marker.size();
    }
    return {};
}

bool match_nightly_asset(const std::wstring& name, std::wstring& base_version) {
    static const std::wstring prefix = L"nife-";
    static const std::wstring suffix = L"-windows-x64.zip";
    if (name.size() <= prefix.size() + suffix.size()) return false;
    if (name.compare(0, prefix.size(), prefix) != 0) return false;
    if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
    const std::wstring middle = name.substr(prefix.size(),
                                            name.size() - prefix.size() - suffix.size());
    if (!is_semver_id(middle)) return false;
    base_version = middle;
    return true;
}

bool parse_releases_json(const std::string& body, std::vector<Release>& out,
                         std::wstring& err) {
    out.clear();
    JsonValue root;
    if (!parse_json(body, root, err)) return false;
    if (root.type != JsonValue::Type::Array) {
        err = L"Release API response is not a JSON array.";
        return false;
    }
    std::set<std::wstring> seen_ids;
    for (const JsonValue& item : root.array) {
        if (item.type != JsonValue::Type::Object) continue;
        if (json_bool(item, L"draft", false)) continue;
        const JsonValue* tag_value = item.find(L"tag_name");
        if (!tag_value || tag_value->type != JsonValue::Type::String) continue;
        const std::wstring tag = tag_value->string;
        std::wstring id;
        bool nightly = false;
        if (tag == L"nightly") {
            id = L"nightly";
            nightly = true;
        } else if (parse_stable_tag(tag, id)) {
            nightly = false;
        } else {
            continue; // draft/other tags are ignored
        }
        if (seen_ids.count(id)) continue;

        const JsonValue* assets = item.find(L"assets");
        if (!assets || assets->type != JsonValue::Type::Array) continue;
        const JsonValue* chosen = nullptr;
        std::wstring base_version = id;
        for (const JsonValue& asset : assets->array) {
            if (asset.type != JsonValue::Type::Object) continue;
            const JsonValue* name_value = asset.find(L"name");
            if (!name_value || name_value->type != JsonValue::Type::String) continue;
            bool matches = false;
            if (nightly) {
                matches = match_nightly_asset(name_value->string, base_version);
            } else {
                matches = name_value->string == L"nife-" + id + L"-windows-x64.zip";
            }
            if (matches) {
                chosen = &asset;
                break;
            }
        }
        if (!chosen) continue;

        Release release;
        release.id = id;
        release.tag = tag;
        release.channel = nightly ? L"nightly" : L"stable";
        release.baseVersion = base_version;
        release.version = base_version;
        release.title = json_string(item, L"name", tag);
        if (release.title.empty()) release.title = tag;
        release.publishedAt = json_string(item, L"published_at");
        release.notes = json_string(item, L"body");
        release.prerelease = json_bool(item, L"prerelease", false);
        release.assetName = json_string(*chosen, L"name");
        std::uint64_t size = 0;
        if (json_uint64(chosen->find(L"size"), size)) release.assetSize = size;
        const JsonValue* digest_value = chosen->find(L"digest");
        if (digest_value && digest_value->type == JsonValue::Type::String) {
            release.digest = trim_ws(digest_value->string);
        }
        release.downloadUrl = json_string(*chosen, L"browser_download_url");
        std::wstring commit = commit_from_body(release.notes);
        if (commit.empty()) {
            const JsonValue* target = item.find(L"target_commitish");
            if (target && target->type == JsonValue::Type::String &&
                is_40_hex(trim_ws(target->string))) {
                commit = trim_ws(target->string);
            }
        }
        if (!nightly && release.prerelease) continue;
        release.commit = commit;
        release.catalogRef = nightly ? commit : tag;
        seen_ids.insert(id);
        out.push_back(std::move(release));
    }
    return true;
}

bool valid_component_id_chars(const std::wstring& id) {
    if (id.empty() || id.size() > 128) return false;
    for (wchar_t ch : id) {
        if (ch < 0x20 || ch == 0x7F) return false;
        if (ch == L'/' || ch == L'\\' || ch == L':' || ch == L'*' ||
            ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
            return false;
        }
    }
    return id != L"." && id != L"..";
}

std::vector<Component> standard_catalog_components(const Release& release, bool legacy) {
    std::vector<Component> components;
    Component compiler;
    compiler.id = L"compiler";
    compiler.name = L"Nife compiler";
    compiler.group = L"Core";
    compiler.description =
        L"nifec.exe - compiles .nife into native Windows x64 executables and DLLs.";
    components.push_back(std::move(compiler));

    if (legacy) {
        Component libraries;
        libraries.id = L"libraries";
        libraries.name = L"Standard libraries";
        libraries.group = L"Libraries";
        libraries.description =
            L"Standard .nife libraries bundled with this release (legacy catalog).";
        components.push_back(std::move(libraries));
    }

    Component examples;
    examples.id = L"examples";
    examples.name = L"Examples and shaders";
    examples.group = L"Examples";
    examples.description = L"Runnable .nife examples, shaders, and support library files.";
    components.push_back(std::move(examples));

    if (release.baseVersion != L"0.4.0") {
        Component engine;
        engine.id = L"engine";
        engine.name = L"NifeEngine host";
        engine.group = L"Engine";
        engine.description = L"NifeEngine.exe and gameplay.dll (needs .NET 10 for Windows).";
        components.push_back(std::move(engine));
    }

    Component docs;
    docs.id = L"docs";
    docs.name = L"Documentation";
    docs.group = L"Documentation";
    docs.description = L"README guides, component notes, and milestone plans.";
    components.push_back(std::move(docs));
    return components;
}

bool parse_catalog_json(const std::string& body, const Release& release, Catalog& out,
                        std::wstring& err) {
    out = Catalog{};
    out.version = release.id;
    out.legacy = false;

    JsonValue root;
    if (!parse_json(body, root, err)) return false;
    if (root.type != JsonValue::Type::Array) {
        err = L"Catalog response is not a JSON array.";
        return false;
    }

    struct RawLibrary {
        std::wstring id;
        std::wstring name;
        std::wstring group;
        std::wstring description;
        std::vector<std::wstring> required_names;
    };
    std::vector<RawLibrary> raw_libraries;
    std::set<std::wstring> lowered_ids;
    for (size_t index = 0; index < root.array.size(); ++index) {
        const JsonValue& item = root.array[index];
        if (item.type != JsonValue::Type::Object) {
            err = L"Catalog entry " + std::to_wstring(index) + L" is not an object.";
            return false;
        }
        const JsonValue* name_value = item.find(L"name");
        if (!name_value || name_value->type != JsonValue::Type::String) {
            err = L"Catalog entry " + std::to_wstring(index) + L" has no string name.";
            return false;
        }
        RawLibrary library;
        library.name = trim_ws(name_value->string);
        if (library.name.empty()) {
            err = L"Catalog entry " + std::to_wstring(index) + L" has an empty name.";
            return false;
        }
        library.id = L"lib-" + lower_ascii(library.name);
        if (!valid_component_id_chars(library.id) || library.id.size() <= 4) {
            err = L"Catalog library name '" + library.name +
                  L"' cannot form a safe component id.";
            return false;
        }
        const std::wstring lowered = lower_ascii(library.id);
        if (!lowered_ids.insert(lowered).second) {
            err = L"Catalog contains duplicate library name '" + library.name + L"'.";
            return false;
        }
        library.group = json_string(item, L"group", L"Libraries");
        if (library.group.empty()) library.group = L"Libraries";
        library.description = json_string(item, L"description");
        const JsonValue* requires_value = item.find(L"requires");
        if (requires_value) {
            if (requires_value->type != JsonValue::Type::Array) {
                err = L"Catalog library '" + library.name + L"' has a non-array requires.";
                return false;
            }
            for (const JsonValue& req : requires_value->array) {
                if (req.type != JsonValue::Type::String || trim_ws(req.string).empty()) {
                    err = L"Catalog library '" + library.name +
                          L"' has an invalid requires entry.";
                    return false;
                }
                library.required_names.push_back(trim_ws(req.string));
            }
        }
        raw_libraries.push_back(std::move(library));
    }

    std::vector<Component> library_components;
    library_components.reserve(raw_libraries.size());
    for (const RawLibrary& library : raw_libraries) {
        Component component;
        component.id = library.id;
        component.name = library.name;
        component.group = library.group;
        component.description = library.description;
        for (const std::wstring& required_name : library.required_names) {
            const std::wstring dep_id = L"lib-" + lower_ascii(required_name);
            if (!lowered_ids.count(lower_ascii(dep_id))) {
                err = L"Catalog library '" + library.name + L"' requires unknown library '" +
                      required_name + L"'.";
                return false;
            }
            component.dependencies.push_back(dep_id);
        }
        library_components.push_back(std::move(component));
    }

    std::vector<Component> components = standard_catalog_components(release, false);
    // Insert per-library components between compiler and examples.
    components.insert(components.begin() + 1, library_components.begin(),
                      library_components.end());
    out.components = std::move(components);
    return true;
}
std::wstring cp437_to_wide(const std::uint8_t* data, size_t size) {
    static const wchar_t high[128] = {
        0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
        0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
        0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
        0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
        0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
        0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
        0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
        0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
        0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
        0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
        0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
        0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
        0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
        0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
        0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
        0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0};
    std::wstring out;
    out.reserve(size);
    for (size_t i = 0; i < size; ++i) {
        if (data[i] < 0x80) out.push_back(static_cast<wchar_t>(data[i]));
        else out.push_back(high[data[i] - 0x80]);
    }
    return out;
}

bool reserved_windows_name(const std::wstring& segment) {
    std::wstring stem = segment;
    const size_t dot = stem.find(L'.');
    if (dot != std::wstring::npos) stem = stem.substr(0, dot);
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    stem = lower_ascii(stem);
    if (stem == L"con" || stem == L"prn" || stem == L"aux" || stem == L"nul" ||
        stem == L"conin$" || stem == L"conout$") return true;
    if (stem.size() == 4 && (stem.compare(0, 3, L"com") == 0 ||
                             stem.compare(0, 3, L"lpt") == 0)) {
        return (stem[3] >= L'1' && stem[3] <= L'9') || stem[3] == 0xb9 ||
               stem[3] == 0xb2 || stem[3] == 0xb3;
    }
    return false;
}

bool decode_and_validate_zip_name(const std::uint8_t* raw, size_t raw_size,
                                  bool utf8_flag, std::wstring& out,
                                  bool& is_trailing_dir, std::wstring& reason) {
    out.clear();
    is_trailing_dir = false;
    if (raw_size == 0) {
        reason = L"empty name";
        return false;
    }
    if (raw_size > 4096) {
        reason = L"name is too long";
        return false;
    }
    if (raw[0] == '/') {
        reason = L"absolute path";
        return false;
    }
    for (size_t i = 0; i < raw_size; ++i) {
        if (raw[i] == 0) {
            reason = L"contains NUL";
            return false;
        }
        if (raw[i] == '\\') {
            reason = L"contains backslash";
            return false;
        }
    }
    std::wstring name;
    if (utf8_flag) {
        const std::string bytes(reinterpret_cast<const char*>(raw), raw_size);
        if (!utf8_to_wide_strict(bytes, name)) {
            reason = L"invalid UTF-8 name";
            return false;
        }
    } else {
        name = cp437_to_wide(raw, raw_size);
    }
    if (name.empty()) {
        reason = L"empty name";
        return false;
    }
    if (name.front() == L'/') {
        reason = L"absolute path";
        return false;
    }
    if (name.back() == L'/') {
        is_trailing_dir = true;
        name.pop_back();
    }
    if (name.empty()) {
        reason = L"empty name";
        return false;
    }
    size_t start = 0;
    while (start <= name.size()) {
        const size_t slash = name.find(L'/', start);
        const std::wstring segment = name.substr(
            start, slash == std::wstring::npos ? std::wstring::npos : slash - start);
        if (segment.empty()) {
            reason = L"empty path segment";
            return false;
        }
        if (segment == L"." || segment == L"..") {
            reason = L"contains '.' or '..' segment";
            return false;
        }
        if (segment.back() == L'.' || segment.back() == L' ') {
            reason = L"segment ends with a dot or space";
            return false;
        }
        if (reserved_windows_name(segment)) {
            reason = L"uses a reserved Windows device name";
            return false;
        }
        for (wchar_t ch : segment) {
            if (ch == L':' || ch == L'\\') {
                reason = L"contains drive or colon";
                return false;
            }
            if (ch < 0x20 || ch == 0x7F) {
                reason = L"contains control character";
                return false;
            }
            if (ch == L'<' || ch == L'>' || ch == L'"' || ch == L'|' ||
                ch == L'?' || ch == L'*') {
                reason = L"contains Windows-invalid character";
                return false;
            }
        }
        if (slash == std::wstring::npos) break;
        start = slash + 1;
    }
    out = std::move(name);
    return true;
}

std::wstring zip_rel_to_windows(const std::wstring& rel) {
    std::wstring out = rel;
    for (wchar_t& ch : out) {
        if (ch == L'/') ch = L'\\';
    }
    return out;
}

bool fail(std::wstring& error, const std::wstring& message) {
    error = message;
    return false;
}

bool download(const Release& release, const std::wstring& operation,
              const ProgressCallback& progress, std::vector<std::uint8_t>& bytes,
              std::wstring& error) {
    std::string expected;
    if (!parse_sha256_digest(release.digest, expected))
        return fail(error, L"Missing or invalid SHA-256 digest for " + release.assetName);
    if (release.assetSize > kMaxAssetBytes) return fail(error, L"Release archive exceeds 256 MiB.");
    HttpHandles handles;
    DWORD status = 0;
    if (!http_open(release.downloadUrl, handles, status, error)) return false;
    if (status != 200)
        return fail(error, http_status_error(L"Download failed", release.downloadUrl, status, {}));
    auto notify = [&](size_t n) {
        emit_progress(progress, operation, L"download", n, release.assetSize,
                      L"Downloading " + release.assetName);
    };
    notify(0);
    if (!http_read_body(handles.request, release.downloadUrl, kMaxAssetBytes, bytes, error, notify))
        return false;
    emit_progress(progress, operation, L"verify", 0, 1, L"Verifying SHA-256");
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    UCHAR digest[32];
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
              BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0 &&
              BCryptHashData(hash, bytes.data(), static_cast<ULONG>(bytes.size()), 0) >= 0 &&
              BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return fail(error, L"Windows could not calculate SHA-256.");
    std::ostringstream actual;
    actual << std::hex << std::setfill('0');
    for (unsigned byte : digest) actual << std::setw(2) << byte;
    if (actual.str() != expected) return fail(error, L"SHA-256 mismatch for " + release.assetName);
    if (release.assetSize && release.assetSize != bytes.size())
        return fail(error, L"Release archive size mismatch.");
    return true;
}

std::wstring classify(const std::wstring& path, bool legacy) {
    if (path.starts_with(L"share/nife/lib/") && path.ends_with(L".nife")) {
        const auto name = path.substr(15, path.size() - 15 - 5);
        if (name.find(L'/') == std::wstring::npos)
            return legacy ? L"libraries" : L"lib-" + name;
    }
    if (path.starts_with(L"share/nife/examples/") || path.starts_with(L"share/nife/shaders/"))
        return L"examples";
    if (path.starts_with(L"engine/")) return L"engine";
    if (path.starts_with(L"share/doc/nife/")) return L"docs";
    return L"compiler";
}

struct Archive {
    mz_zip_archive zip{};
    ~Archive() { mz_zip_reader_end(&zip); }
};

using Names = std::set<std::wstring>;

bool extract(const std::vector<std::uint8_t>& bytes, const std::wstring& stage,
             const Names& selected, bool legacy, const Names& installed, Names& owned,
             const std::wstring& operation,
             const ProgressCallback& progress, std::wstring& error) {
    Archive archive;
    auto* zip = &archive.zip;
    if (!mz_zip_reader_init_mem(zip, bytes.data(), bytes.size(), 0))
        return fail(error, L"Invalid ZIP archive.");
    const auto count = mz_zip_reader_get_num_files(zip);
    if (!count || count > kMaxZipEntries) return fail(error, L"Invalid ZIP entry count.");
    Names paths, found;
    std::uint64_t total = 0;
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat stat{};
        auto len = mz_zip_reader_get_filename(zip, i, nullptr, 0);
        if (!len || len > 4097 || !mz_zip_reader_file_stat(zip, i, &stat))
            return fail(error, L"Invalid ZIP entry header.");
        std::vector<char> raw(len);
        mz_zip_reader_get_filename(zip, i, raw.data(), len);
        std::wstring name, reason;
        bool dir = false;
        if (!decode_and_validate_zip_name(reinterpret_cast<const uint8_t*>(raw.data()), len - 1,
                                          stat.m_bit_flag & 0x800, name, dir, reason))
            return fail(error, L"Unsafe ZIP entry path: " + reason);
        const auto key = lower_ascii(name);
        const auto type = (stat.m_external_attr >> 16) & 0170000;
        const auto local = stat.m_local_header_ofs;
        if (local > bytes.size() || bytes.size() - local < 30 ||
            (bytes[local + 6] | (bytes[local + 7] << 8)) != stat.m_bit_flag ||
            (bytes[local + 8] | (bytes[local + 9] << 8)) != stat.m_method)
            return fail(error, L"Inconsistent ZIP local header: " + name);
        if (!paths.insert(key).second || key == L".installed" || key.starts_with(L".installed/") ||
            (type && type != 0100000 && type != 0040000) ||
            (stat.m_external_attr & FILE_ATTRIBUTE_REPARSE_POINT) ||
            (stat.m_bit_flag & 0x2041) || (stat.m_method != 0 && stat.m_method != 8) ||
            stat.m_uncomp_size > kMaxEntryUncompressed ||
            (total += stat.m_uncomp_size) > kMaxTotalUncompressed ||
            std::count(key.begin(), key.end(), L'/') > 64)
            return fail(error, L"Unsafe or unsupported ZIP entry: " + name);
        if (dir || stat.m_is_directory || type == 0040000) {
            if (stat.m_uncomp_size) return fail(error, L"Invalid ZIP directory: " + name);
            continue;
        }
        emit_progress(progress, operation, L"extract", i + 1, count, L"Extracting " + name);
        std::vector<uint8_t> data(std::max<size_t>(1, stat.m_uncomp_size));
        if (!mz_zip_validate_file(zip, i, MZ_ZIP_FLAG_VALIDATE_HEADERS_ONLY) ||
            !mz_zip_reader_extract_to_mem(zip, i, data.data(), stat.m_uncomp_size, 0) ||
            (!stat.m_uncomp_size && stat.m_crc32))
            return fail(error, L"Invalid ZIP data or CRC mismatch: " + name);
        auto component = classify(key, legacy);
        if (installed.count(component)) owned.insert(zip_rel_to_windows(key));
        if (!selected.count(component)) continue;
        const auto path = join_path(stage, zip_rel_to_windows(name));
        if (!ensure_directory(parent_dir(path), error) ||
            !write_bytes_file(path, data.data(), stat.m_uncomp_size, error)) return false;
        if (component != L"compiler" || (key == L"bin/nifec.exe" && stat.m_uncomp_size))
            found.insert(component);
    }
    for (const auto& id : selected)
        if (!found.count(id)) return fail(error, L"Missing component in ZIP: " + id);
    auto markers = join_path(stage, L".installed");
    if (!ensure_directory(markers, error)) return false;
    for (const auto& id : selected)
        if (!write_text_file(join_path(markers, id), L"", error)) return false;
    return true;
}

bool reparse(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(to_extended(path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool managed(const std::wstring& path) {
    auto markers = join_path(path, L".installed");
    return !reparse(path) && !reparse(markers) && path_is_dir(markers);
}

bool preserve_local(const std::wstring& version, const std::wstring& stage,
                    const Names& owned, std::wstring& error) {
    std::vector<std::wstring> pending{L""};
    while (!pending.empty()) {
        const auto relative = std::move(pending.back());
        pending.pop_back();
        const auto dir = relative.empty() ? version : join_path(version, relative);
        WIN32_FIND_DATAW entry{};
        HANDLE search = FindFirstFileW(to_extended(join_path(dir, L"*")).c_str(), &entry);
        if (search == INVALID_HANDLE_VALUE) {
            const auto code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND) continue;
            return fail(error, L"Cannot read " + dir + L": " + win_error(code));
        }
        do {
            const std::wstring name = entry.cFileName;
            if (name == L"." || name == L"..") continue;
            const auto path = join_path(relative, name);
            const auto key = lower_ascii(path);
            const auto src = join_path(version, path);
            const auto dst = join_path(stage, path);
            if (entry.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) {
                FindClose(search);
                return fail(error, L"Unsafe local path: " + src);
            }
            if (key == L".installed" || key == L".baseversion" || key == L".commit") continue;
            if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!ensure_directory(dst, error)) {
                    FindClose(search);
                    return false;
                }
                pending.push_back(path);
            } else if (!owned.count(key) &&
                       !CreateHardLinkW(to_extended(dst).c_str(), to_extended(src).c_str(), nullptr)) {
                const auto code = GetLastError();
                FindClose(search);
                return fail(error, L"Cannot preserve " + src + L": " + win_error(code));
            }
        } while (FindNextFileW(search, &entry));
        const auto code = GetLastError();
        FindClose(search);
        if (code != ERROR_NO_MORE_FILES)
            return fail(error, L"Cannot read " + dir + L": " + win_error(code));
    }
    return true;
}

struct Transaction {
    std::wstring& error;
    std::wstring temp;
    std::vector<std::pair<std::wstring, std::wstring>> moves;
    HANDLE lock = nullptr;

    explicit Transaction(std::wstring& err) : error(err) {}

    bool begin(const std::wstring& root) {
        lock = CreateMutexW(nullptr, FALSE, L"Local\\NifeInstallationManagerToolchains");
        if (!lock || GetLastError() == ERROR_ALREADY_EXISTS)
            return fail(error, L"Another installation is in progress. Try again later.");
        if (!ensure_directory(root, error)) return false;
        auto path = join_path(root, L".nife-manager-tmp-" + std::to_wstring(GetCurrentProcessId()) +
                                     L"-" + std::to_wstring(GetTickCount64()));
        if (!CreateDirectoryW(to_extended(path).c_str(), nullptr))
            return fail(error, L"Cannot create staging directory: " + win_error(GetLastError()));
        temp = path;
        return true;
    }

    bool move(const std::wstring& src, const std::wstring& dst) {
        if (!MoveFileW(to_extended(src).c_str(), to_extended(dst).c_str()))
            return fail(error, L"Cannot move " + src + L": " + win_error(GetLastError()));
        moves.emplace_back(src, dst);
        return true;
    }

    bool replace(const std::wstring& path, const std::wstring& staged = {}) {
        if (path_exists(path) &&
            !move(path, join_path(temp, L"old-" + std::to_wstring(moves.size())))) return false;
        return staged.empty() || move(staged, path);
    }

    bool updateDefault(const std::wstring& root, const std::wstring& id) {
        const auto bin = join_path(root, L"bin");
        const auto exe = join_path(bin, L"nifec.exe");
        const auto marker = join_path(root, L".default");
        if (reparse(bin) || reparse(exe) || reparse(marker) || path_is_dir(exe) || path_is_dir(marker))
            return fail(error, L"Unsafe default compiler destination.");
        if (id.empty()) return replace(exe) && replace(marker);
        if (path_exists(exe) && !path_is_file(marker))
            return fail(error, L"Refusing to overwrite an unmanaged compiler: " + exe);
        const auto version = join_path(root, id);
        const auto src = join_path(version, L"bin\\nifec.exe");
        const auto copy = join_path(temp, L"compiler");
        const auto text = join_path(temp, L"default");
        if (!managed(version) || !path_is_file(join_path(version, L".installed\\compiler")) ||
            reparse(join_path(version, L"bin")) || reparse(src) || !path_is_file(src))
            return fail(error, L"Install the compiler before setting this version as default.");
        if (!CopyFileW(to_extended(src).c_str(), to_extended(copy).c_str(), TRUE))
            return fail(error, L"Cannot copy compiler: " + win_error(GetLastError()));
        return write_text_file(text, id + L"\n", error) && ensure_directory(bin, error) &&
               replace(exe, copy) && replace(marker, text);
    }

    bool commit(bool success) {
        if (success) moves.clear();
        return success;
    }

    ~Transaction() {
        bool restored = true;
        for (auto it = moves.rbegin(); it != moves.rend(); ++it)
            if (!MoveFileW(to_extended(it->second).c_str(), to_extended(it->first).c_str()))
                restored = false;
        std::wstring ignored;
        if (!restored) error += L" Rollback incomplete. Backup retained at " + temp;
        else if (!temp.empty()) remove_tree(temp, ignored);
        if (lock) CloseHandle(lock);
    }
};

std::wstring local_data() {
    std::wstring path;
    if (env_value(L"LOCALAPPDATA", path)) return path;
    return join_path(env_or(L"USERPROFILE", L"C:\\Users\\Default"), L"AppData\\Local");
}

std::wstring config_path() {
    return join_path(local_data(), L"NifeInstallationManager\\config");
}

bool enumerate(const std::wstring& dir, bool directories, std::vector<std::wstring>& result,
               std::wstring& error) {
    WIN32_FIND_DATAW entry{};
    HANDLE search = FindFirstFileW(to_extended(join_path(dir, L"*")).c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) {
        DWORD code = GetLastError();
        return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ||
               fail(error, L"Cannot read " + dir + L": " + win_error(code));
    }
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            bool(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directories) continue;
        std::wstring name = entry.cFileName;
        if (directories ? is_valid_version_id(name) : valid_component_id_chars(name))
            result.push_back(name);
    } while (FindNextFileW(search, &entry));
    DWORD code = GetLastError();
    FindClose(search);
    return code == ERROR_NO_MORE_FILES || fail(error, L"Cannot read " + dir + L": " + win_error(code));
}

}

std::string managerVersion() { return NIFE_MANAGER_VERSION; }
std::wstring managerVersionW() { return utf8_to_wide(managerVersion()); }
std::wstring defaultRootPath() { return join_path(local_data(), L"Nife"); }

Manager::Manager() : root_(defaultRootPath()) {
    std::wstring ignored;
    loadConfig(ignored);
}
Manager::~Manager() = default;
Manager::Manager(Manager&&) noexcept = default;
Manager& Manager::operator=(Manager&&) noexcept = default;

bool Manager::setRoot(const std::wstring& input, std::wstring& error) {
    std::wstring path;
    if (input.find(L'\0') != input.npos || input.find_first_of(L";%\r\n") != input.npos ||
        input.find(L"\\\\.\\") != input.npos)
        return fail(error, L"Invalid installation root.");
    if (!normalize_root(input, path, error) || !validate_root_target(path, error)) return false;
    const auto plain = from_extended_path(path);
    if (plain.size() <= 3 || plain[1] != L':' || plain.find(L':', 2) != plain.npos ||
        plain.find_first_of(L";%\r\n") != plain.npos)
        return fail(error, L"Choose a folder on a local drive.");
    root_ = path;
    return true;
}

bool Manager::loadConfig(std::wstring& error) {
    std::wstring path;
    if (!path_exists(config_path())) return true;
    if (!read_text_file(config_path(), path)) return fail(error, L"Cannot read manager settings.");
    return setRoot(path, error);
}

bool Manager::saveConfig(std::wstring& error) const {
    return ensure_directory(parent_dir(config_path()), error) &&
           write_text_file_atomic(config_path(), root_, error);
}

std::wstring Manager::defaultVersion() const {
    std::wstring id;
    read_text_file(join_path(root_, L".default"), id);
    return trim_ws(id);
}

bool Manager::openRoot(std::wstring& error) const {
    if (!ensure_directory(root_, error)) return false;
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", from_extended_path(root_).c_str(),
                                                   nullptr, nullptr, SW_SHOWNORMAL)) > 32 ||
           fail(error, L"Cannot open the installation folder.");
}

bool Manager::fetchReleases(std::vector<Release>& releases, std::wstring& error) const {
    auto url = strip_trailing_slashes_any(env_or(L"NIFE_MANAGER_API_BASE", L"https://api.github.com")) +
               L"/repos/DauphinDM/nife/releases?per_page=100";
    HttpResponse response;
    if (!http_get(url, kMaxReleasesResponse, response, error)) return false;
    if (response.status != 200)
        return fail(error, http_status_error(L"Release lookup failed", url, response.status, response.body));
    return parse_releases_json({response.body.begin(), response.body.end()}, releases, error);
}

bool Manager::fetchCatalog(const Release& release, Catalog& catalog, std::wstring& error) const {
    if (!is_valid_version_id(release.id)) return fail(error, L"Invalid release ID.");
    if (release.id == L"nightly" && !is_40_hex(release.commit))
        return fail(error, L"Nightly release has no pinned commit SHA. Refresh and retry.");
    auto ref = release.id == L"nightly" ? release.commit : L"v" + release.id;
    auto url = strip_trailing_slashes_any(env_or(L"NIFE_MANAGER_RAW_BASE", L"https://raw.githubusercontent.com")) +
               L"/DauphinDM/nife/" + ref + L"/lib/catalog.json";
    HttpResponse response;
    if (!http_get(url, kMaxCatalogResponse, response, error)) return false;
    if (response.status == 404)
        catalog = {release.id, true, standard_catalog_components(release, true)};
    else if (response.status != 200)
        return fail(error, http_status_error(L"Catalog lookup failed", url, response.status, response.body));
    else if (!parse_catalog_json({response.body.begin(), response.body.end()}, release, catalog, error))
        return false;
    const auto version = join_path(root_, release.id);
    if (managed(version))
        for (auto& component : catalog.components)
            component.installed = path_is_file(join_path(version, L".installed\\" + component.id));
    return true;
}

bool Manager::scanInstalled(std::vector<InstalledVersion>& installed, std::wstring& error) const {
    installed.clear();
    const auto current = defaultVersion();
    std::vector<std::wstring> ids;
    if (!enumerate(root_, true, ids, error)) return false;
    for (const auto& id : ids) {
        const auto version = join_path(root_, id);
        if (!managed(version)) continue;
        const bool nightly = id == L"nightly";
        InstalledVersion item{id, nightly ? L"" : id, nightly ? L"nightly" : L"stable", {}, id == current};
        if (!enumerate(join_path(version, L".installed"), false, item.components, error)) return false;
        std::sort(item.components.begin(), item.components.end());
        installed.push_back(std::move(item));
    }
    std::sort(installed.begin(), installed.end(), [](const auto& a, const auto& b) {
        if (a.id == L"nightly" || b.id == L"nightly") return a.id != b.id && a.id == L"nightly";
        std::wistringstream left(a.id), right(b.id);
        std::wstring x, y;
        while (std::getline(left, x, L'.') && std::getline(right, y, L'.'))
            if (x != y) return x.size() == y.size() ? x > y : x.size() > y.size();
        return false;
    });
    return true;
}

bool resolveComponentSelection(const Catalog& catalog, const std::vector<std::wstring>& requested,
                               std::vector<bool>& selected, std::wstring& error) {
    selected.assign(catalog.components.size(), false);
    std::map<std::wstring, size_t> indices;
    for (size_t i = 0; i < catalog.components.size(); ++i) {
        const auto& item = catalog.components[i];
        indices.emplace(lower_ascii(item.name), i);
        indices[item.id] = i;
    }
    auto queue = requested;
    while (!queue.empty()) {
        const auto key = lower_ascii(trim_ws(queue.back()));
        queue.pop_back();
        if (key == L"all" || (key == L"libraries" && !catalog.legacy)) {
            for (const auto& item : catalog.components)
                if (key == L"all" || item.id.starts_with(L"lib-")) queue.push_back(item.id);
            continue;
        }
        auto it = indices.find(key);
        if (it == indices.end()) return fail(error, L"Unknown component: " + key);
        const size_t index = it->second;
        if (selected[index]) continue;
        selected[index] = true;
        const auto& deps = catalog.components[index].dependencies;
        queue.insert(queue.end(), deps.begin(), deps.end());
    }
    return true;
}

static bool apply(const Manager& manager, const Release& release,
                  std::vector<std::wstring> desired, bool repair,
                  const ProgressCallback& progress, std::wstring& error) {
    if (!is_valid_version_id(release.id)) return fail(error, L"Invalid release ID.");
    const auto root = manager.root();
    const auto version = join_path(root, release.id);
    const std::wstring operation = repair ? L"repair" : L"install";
    Transaction tx(error);
    if (!tx.begin(root)) return false;
    const bool replacing = path_exists(version);
    if (replacing && !managed(version))
        return fail(error, L"Refusing to replace an unmanaged folder: " + version);
    if (repair) {
        if (!managed(version)) return fail(error, L"Version is not installed.");
        if (!enumerate(join_path(version, L".installed"), false, desired, error)) return false;
    }
    Catalog catalog;
    std::vector<bool> flags;
    if (!manager.fetchCatalog(release, catalog, error) ||
        !resolveComponentSelection(catalog, desired, flags, error)) return false;
    Names selected, installed, owned;
    for (size_t i = 0; i < flags.size(); ++i) {
        if (flags[i]) selected.insert(catalog.components[i].id);
        if (catalog.components[i].installed) installed.insert(catalog.components[i].id);
    }
    if (selected.empty()) return fail(error, L"Select at least one component.");
    const auto stage = join_path(tx.temp, L"new");
    std::vector<std::uint8_t> bytes;
    if (!download(release, operation, progress, bytes, error) ||
        !extract(bytes, stage, selected, catalog.legacy, installed, owned, operation, progress, error) ||
        !write_text_file(join_path(stage, L".baseVersion"), release.baseVersion, error) ||
        !write_text_file(join_path(stage, L".commit"), release.commit, error)) return false;
    if (replacing ? !managed(version) : path_exists(version))
        return fail(error, L"Installation changed during download: " + version);
    if (replacing && !preserve_local(version, stage, owned, error)) return false;
    emit_progress(progress, operation, L"install", 0, 1, L"Installing " + release.id);
    const auto current = manager.defaultVersion();
    if (!tx.replace(version, stage)) return false;
    if (current == release.id || (current.empty() && selected.count(L"compiler"))) {
        if (!tx.updateDefault(root, selected.count(L"compiler") ? release.id : L"")) return false;
    }
    if (!tx.commit(ensure_path_registry(root, error))) return false;
    emit_progress(progress, operation, L"done", 1, 1, L"Installed " + release.id);
    return true;
}

bool Manager::install(const Release& release, const std::vector<std::wstring>& desired,
                      const ProgressCallback& progress, std::wstring& error) {
    return apply(*this, release, desired, false, progress, error);
}

bool Manager::repair(const Release& release, const ProgressCallback& progress, std::wstring& error) {
    return apply(*this, release, {}, true, progress, error);
}

bool Manager::uninstall(const std::wstring& id, std::wstring& error) {
    if (!is_valid_version_id(id)) return fail(error, L"Invalid release ID.");
    Transaction tx(error);
    if (!tx.begin(root_)) return false;
    const auto version = join_path(root_, id);
    if (!managed(version)) return fail(error, L"Version is not installed.");
    if (!tx.replace(version)) return false;
    if (defaultVersion() == id && !tx.updateDefault(root_, L"")) return false;
    std::vector<InstalledVersion> remaining;
    if (!scanInstalled(remaining, error)) return false;
    return tx.commit(!remaining.empty() || remove_path_registry(root_, error));
}

bool Manager::setDefault(const std::wstring& id, std::wstring& error) {
    if (!is_valid_version_id(id)) return fail(error, L"Invalid release ID.");
    Transaction tx(error);
    return tx.begin(root_) && tx.updateDefault(root_, id) && tx.commit(ensure_path_registry(root_, error));
}

int runCli(const std::vector<std::wstring>& args) {
    Manager manager;
    std::wstring error;
    auto report = [&]() {
        std::fprintf(stderr, "error: %s\n", wide_to_utf8(error).c_str());
        return 1;
    };
    const auto command = args.empty() ? L"" : args.front();
    if (args.size() == 1) {
        if (command == L"--version") {
            std::printf("Nife Installation Manager %s\n", managerVersion().c_str());
            return 0;
        }
        if (command == L"--licenses") {
            std::puts(miniz_license);
            return 0;
        }
        if (command == L"--list") {
            std::vector<Release> releases;
            if (!manager.fetchReleases(releases, error)) return report();
            for (const auto& release : releases)
                std::puts(wide_to_utf8(release.id + L"\t" + release.title + L"\t" + release.assetName).c_str());
            return 0;
        }
    }
    if (args.size() >= 2 && !manager.setRoot(args[1], error)) return report();
    if (args.size() == 2 && command == L"--status") {
        std::vector<InstalledVersion> installed;
        if (!manager.scanInstalled(installed, error)) return report();
        std::puts(wide_to_utf8(L"Root: " + manager.root()).c_str());
        for (const auto& item : installed)
            std::puts(wide_to_utf8(item.id + (item.isDefault ? L" (default)\t" : L"\t") +
                                   join_strings(item.components, L",")).c_str());
        return 0;
    }
    if (args.size() == 3 && command == L"--default")
        return manager.setDefault(args[2], error) ? 0 : report();
    if (args.size() == 3 && command == L"--uninstall")
        return manager.uninstall(args[2], error) ? 0 : report();
    if ((args.size() == 3 && command == L"--repair") ||
        (args.size() == 4 && command == L"--install")) {
        std::vector<Release> releases;
        if (!manager.fetchReleases(releases, error)) return report();
        for (const auto& release : releases) {
            if (release.id != args[2]) continue;
            std::wstring phase;
            auto progress = [&](const Progress& event) {
                if (event.phase != phase) std::puts(wide_to_utf8(event.message).c_str());
                phase = event.phase;
            };
            if (command == L"--repair")
                return manager.repair(release, progress, error) ? 0 : report();
            std::wistringstream input(args[3]);
            std::vector<std::wstring> desired;
            std::wstring name;
            while (std::getline(input, name, L',')) desired.push_back(name);
            return manager.install(release, desired, progress, error) ? 0 : report();
        }
        error = L"Release not found: " + args[2];
        return report();
    }
    const bool help = args.size() == 1 && (command == L"--help" || command == L"-h");
    std::fprintf(help ? stdout : stderr,
                 "Usage: --version | --licenses | --list | --status ROOT | --install ROOT VERSION ID[,ID...] | "
                 "--repair ROOT VERSION | --default ROOT VERSION | --uninstall ROOT VERSION\n");
    return help ? 0 : 1;
}

#ifdef NIFE_MANAGER_DLL
namespace {
using std::string;
using std::wstring;
using std::to_string;

string quote(const wstring& value, size_t limit = string::npos) {
    auto text = wide_to_utf8(value);
    if (text.size() > limit) {
        while (limit && (text[limit] & 0xc0) == 0x80) --limit;
        text.resize(limit);
    }
    string result = "\"";
    for (unsigned char c : text) {
        if (c < 32) {
            constexpr char hex[] = "0123456789abcdef";
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        } else {
            if (c == '"' || c == '\\') result += '\\';
            result += c;
        }
    }
    return result + '"';
}

template<class T, class Encode>
string array_json(const std::vector<T>& values, Encode encode) {
    string result = "[";
    for (const auto& value : values) {
        if (result.size() > 1) result += ',';
        result += encode(value);
        if (result.size() > 65536) break;
    }
    return result + ']';
}

string names_json(const std::vector<wstring>& names) {
    return array_json(names, [](const auto& name) { return quote(name); });
}

string catalog_json(const Catalog& catalog, const wstring& version) {
    return "{\"version\":" + quote(version) + ",\"legacy\":" + (catalog.legacy ? "true" : "false") +
           ",\"components\":" + array_json(catalog.components, [](const Component& c) {
        return "{\"id\":" + quote(c.id) + ",\"name\":" + quote(c.name) +
               ",\"description\":" + quote(c.description) + ",\"group\":" + quote(c.group) +
               ",\"requires\":" + names_json(c.dependencies) +
               ",\"installed\":" + (c.installed ? "true" : "false") + "}";
    }) + "}";
}

string releases_json(const std::vector<Release>& releases, size_t notes) {
    return "{\"releases\":" + array_json(releases, [notes](const Release& r) {
        return "{\"id\":" + quote(r.id) + ",\"tag\":" + quote(r.tag) +
               ",\"version\":" + quote(r.version) + ",\"baseVersion\":" + quote(r.baseVersion) +
               ",\"channel\":" + quote(r.channel) + ",\"prerelease\":" + (r.isNightly() ? "true" : "false") +
               ",\"title\":" + quote(r.title, 128) + ",\"notes\":" + quote(r.notes, notes) +
               ",\"publishedAt\":" + quote(r.publishedAt) + ",\"assetName\":" + quote(r.assetName) +
               ",\"assetSize\":" + to_string(r.assetSize) + ",\"digest\":" + quote(r.digest) +
               ",\"commit\":" + quote(r.commit) + "}";
    }) + "}";
}

struct Lock {
    void lock() { AcquireSRWLockExclusive(&value); }
    void unlock() { ReleaseSRWLockExclusive(&value); }
    SRWLOCK value = SRWLOCK_INIT;
};

struct Worker {
    Manager manager;
    std::vector<Release> releases;
    Lock mutex;
    CONDITION_VARIABLE ready = CONDITION_VARIABLE_INIT;
    HANDLE thread = nullptr;
    bool stop = false;
    std::deque<string> requests, responses;
    string error, id;

    ~Worker() {
        if (!thread) return;
        {
            std::lock_guard guard(mutex);
            stop = true;
            WakeConditionVariable(&ready);
        }
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }

    void progress(const Progress& p) {
        std::lock_guard guard(mutex);
        if (stop && p.phase != L"done") throw wstring(L"Operation cancelled");
        if (responses.size() >= 63) return;
        responses.push_back("{\"event\":\"progress\",\"id\":" + id +
            ",\"operation\":" + quote(p.operation) + ",\"phase\":" + quote(p.phase) +
            ",\"done\":" + to_string(p.done) + ",\"total\":" + to_string(p.total) +
            ",\"message\":" + quote(p.message, 4095) + "}");
    }

    string snapshot() {
        std::vector<InstalledVersion> versions;
        wstring err;
        if (!manager.scanInstalled(versions, err)) throw err;
        return "{\"root\":" + quote(manager.root()) + ",\"defaultVersion\":" +
               quote(manager.defaultVersion()) + ",\"installed\":" +
               array_json(versions, [&](const InstalledVersion& v) {
            auto dir = join_path(manager.root(), v.id);
            wstring base = v.baseVersion, commit;
            auto basePath = join_path(dir, L".baseVersion");
            auto commitPath = join_path(dir, L".commit");
            if (v.id == L"nightly" && !reparse(basePath)) read_text_file(basePath, base);
            if (!reparse(commitPath)) read_text_file(commitPath, commit);
            return "{\"id\":" + quote(v.id) + ",\"baseVersion\":" + quote(trim_ws(base)) +
                   ",\"channel\":" + quote(v.channel) + ",\"components\":" + names_json(v.components) +
                   ",\"isDefault\":" + (v.isDefault ? "true" : "false") +
                   ",\"meta\":{\"commit\":" + quote(trim_ws(commit)) + "}}";
        }) + "}";
    }

    string execute(const JsonValue& request) {
        auto command = json_string(request, L"command");
        auto version = json_string(request, L"version");
        wstring err;
        if (command == L"snapshot") return snapshot();
        if (command == L"refresh") {
            progress({command, L"download", 0, 1, L"Fetching releases"});
            std::vector<Release> fresh;
            if (!manager.fetchReleases(fresh, err)) throw err;
            auto result = releases_json(fresh, 2048);
            if (result.size() > 65536 - 256) result = releases_json(fresh, 0);
            if (result.size() > 65536 - 256) throw wstring(L"Release metadata exceeds the message limit");
            releases.swap(fresh);
            progress({command, L"done", 1, 1, L"Releases updated"});
            return result;
        }
        if (command == L"open_folder") {
            if (env_or(L"NIFE_MANAGER_NO_DESKTOP", L"") == L"1")
                throw wstring(L"Desktop integration is disabled");
            if (version.empty()) {
                if (!manager.openRoot(err)) throw err;
            } else {
                auto path = join_path(manager.root(), version);
                if (!is_valid_version_id(version) || !managed(path)) throw wstring(L"Version not installed");
                if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", from_extended_path(path).c_str(),
                                                           nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
                    throw wstring(L"Cannot open the installation folder.");
            }
            return "{}";
        }
        if (!is_valid_version_id(version)) throw wstring(L"Invalid version");
        if (command == L"set_default") {
            if (!manager.setDefault(version, err)) throw err;
        } else if (command == L"uninstall") {
            progress({command, L"remove", 0, 1, L"Removing " + version});
            if (!manager.uninstall(version, err)) throw err;
            progress({command, L"done", 1, 1, L"Removed " + version});
        } else {
            if (command != L"catalog" && command != L"install" && command != L"repair")
                throw wstring(L"Unknown command");
            std::vector<wstring> desired;
            if (command == L"install") {
                auto items = request.find(L"components");
                if (!items || items->array.empty()) throw wstring(L"Select at least one component");
                for (const auto& item : items->array) {
                    if (!valid_component_id_chars(item.string)) throw wstring(L"Invalid component");
                    desired.push_back(item.string);
                }
            }
            if (releases.empty() && !manager.fetchReleases(releases, err)) throw err;
            auto release = std::find_if(releases.begin(), releases.end(),
                                        [&](const Release& r) { return r.id == version; });
            if (release == releases.end()) throw wstring(L"Release not found. Refresh releases.");
            if (command == L"catalog") {
                Catalog catalog;
                if (!manager.fetchCatalog(*release, catalog, err)) throw err;
                return catalog_json(catalog, version);
            }
            auto notify = [this](const Progress& p) { progress(p); };
            if (command == L"repair") {
                if (!manager.repair(*release, notify, err)) throw err;
            } else if (!manager.install(*release, desired, notify, err)) throw err;
        }
        return snapshot();
    }

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            while (!stop && (requests.empty() || responses.size() >= 64))
                SleepConditionVariableSRW(&ready, &mutex.value, INFINITE, 0);
            if (stop) return;
            auto text = std::move(requests.front());
            requests.pop_front();
            lock.unlock();
            id = "0";
            string response;
            wstring failure;
            try {
                JsonValue request;
                wstring err;
                if (!parse_json(text, request, err)) throw err;
                auto key = request.find(L"id");
                if (!key || key->type != JsonValue::Type::Number) throw wstring(L"Expected numeric request id");
                int64_t number;
                auto end = key->number.data() + key->number.size();
                auto parsed = std::from_chars(key->number.data(), end, number);
                if (parsed.ec != std::errc{} || parsed.ptr != end) throw wstring(L"Expected numeric request id");
                id = to_string(number);
                Names fields;
                for (const auto& field : request.object)
                    if (!fields.insert(field.first).second) throw wstring(L"Duplicate request field");
                auto data = execute(request);
                response = "{\"id\":" + id + ",\"ok\":true,\"data\":" + data + "}";
                if (response.size() > 65536) throw wstring(L"Response exceeds the bridge limit");
            } catch (const wstring& message) {
                failure = message.empty() ? L"Operation failed" : message;
            } catch (...) {
                failure = L"Operation failed";
            }
            lock.lock();
            if (!failure.empty()) {
                error = wide_to_utf8(failure.substr(0, 255));
                response = "{\"id\":" + id + ",\"ok\":false,\"error\":" + quote(failure, 4095) + "}";
            }
            responses.push_back(std::move(response));
        }
    }

    static unsigned __stdcall start(void* self) {
        static_cast<Worker*>(self)->run();
        return 0;
    }
};

Lock registry;
std::map<uint64_t, std::unique_ptr<Worker>> workers;
uint64_t nextHandle = 1;
thread_local string startupError;

int copy_text(const string& text, void* out, int capacity) {
    if (!out || capacity <= 0) return NIFEINSTALL_ERROR_INVALID_ARGUMENT;
    if (text.size() >= size_t(capacity)) return NIFEINSTALL_ERROR_BUFFER_TOO_SMALL;
    memcpy(out, text.c_str(), text.size() + 1);
    return static_cast<int>(text.size());
}
}

extern "C" {
__declspec(dllexport) uint32_t nifeinstall_abi_version() { return NIFEINSTALL_ABI_VERSION; }

__declspec(dllexport) uint64_t nifeinstall_create(const char* root) {
    try {
        auto worker = std::make_unique<Worker>();
        wstring path = env_or(L"NIFE_INSTALL_ROOT", L""), err;
        if (root && *root && !utf8_to_wide_strict(root, path)) throw wstring(L"Invalid UTF-8 path");
        if (path.empty()) path = worker->manager.root();
        if (!is_absolute_windows_path(path)) throw wstring(L"Choose an absolute installation directory");
        if (!worker->manager.setRoot(path, err) || !ensure_directory(worker->manager.root(), err)) throw err;
        worker->thread = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, Worker::start, worker.get(), 0, nullptr));
        if (!worker->thread) throw wstring(L"Cannot start installer worker");
        std::lock_guard guard(registry);
        auto handle = nextHandle++;
        workers.emplace(handle, std::move(worker));
        return handle;
    } catch (const wstring& message) {
        startupError = wide_to_utf8(message.substr(0, 255));
    } catch (...) {
        startupError = "Cannot initialize installer";
    }
    return 0;
}

__declspec(dllexport) int32_t nifeinstall_send(uint64_t handle, const void* json, int32_t length) {
    std::lock_guard guard(registry);
    auto it = workers.find(handle);
    if (it == workers.end()) return NIFEINSTALL_ERROR_UNKNOWN_HANDLE;
    auto& w = *it->second;
    std::lock_guard lock(w.mutex);
    if (!json || length <= 0 || length > NIFEINSTALL_MESSAGE_MAX) {
        w.error = "Invalid request buffer";
        return NIFEINSTALL_ERROR_INVALID_ARGUMENT;
    }
    if (w.requests.size() >= 64) {
        w.error = "Request queue is full";
        return NIFEINSTALL_ERROR_INTERNAL;
    }
    auto text = static_cast<const char*>(json);
    if (!text[length - 1]) --length;
    try {
        w.requests.emplace_back(text, length);
    } catch (...) {
        return NIFEINSTALL_ERROR_INTERNAL;
    }
    WakeConditionVariable(&w.ready);
    return 0;
}

__declspec(dllexport) int32_t nifeinstall_poll(uint64_t handle, void* out, int32_t capacity) {
    std::lock_guard guard(registry);
    auto it = workers.find(handle);
    if (it == workers.end()) return NIFEINSTALL_ERROR_UNKNOWN_HANDLE;
    auto& w = *it->second;
    std::lock_guard lock(w.mutex);
    if (w.responses.empty()) return copy_text({}, out, capacity);
    int size = copy_text(w.responses.front(), out, capacity);
    if (size > 0) {
        w.responses.pop_front();
        WakeConditionVariable(&w.ready);
    }
    return size;
}

__declspec(dllexport) int32_t nifeinstall_last_error(uint64_t handle, void* out, int32_t capacity) {
    if (!handle) return copy_text(startupError, out, capacity);
    std::lock_guard guard(registry);
    auto it = workers.find(handle);
    if (it == workers.end()) return NIFEINSTALL_ERROR_UNKNOWN_HANDLE;
    std::lock_guard lock(it->second->mutex);
    return copy_text(it->second->error, out, capacity);
}

__declspec(dllexport) void nifeinstall_destroy(uint64_t handle) {
    std::unique_ptr<Worker> worker;
    std::lock_guard guard(registry);
    if (auto node = workers.extract(handle)) worker = std::move(node.mapped());
}
}
#endif

}
