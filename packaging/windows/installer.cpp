// Nife Installer - offline native Win32 component manager.
// Built as a single static x64 Windows GUI executable with MinGW-w64.
// Copyright: LicenseRef-Nife (no license file exists in this repository).

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef _WIN32_IE
#define _WIN32_IE 0x0600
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
#include <windowsx.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "catalog_data.h"

namespace {

constexpr int IDI_APP_ICON = 1;
constexpr int IDR_PAYLOAD = 100;
constexpr int ID_EDIT_PATH = 1001;

constexpr UINT WM_APP_PRIMARY = WM_APP + 1;
constexpr UINT WM_APP_ESCAPE = WM_APP + 2;
constexpr UINT WM_APP_TAB = WM_APP + 3;

#ifndef EM_SETMARGINS
#define EM_SETMARGINS 0x00D3
#endif
#ifndef EC_LEFTMARGIN
#define EC_LEFTMARGIN 0x0001
#define EC_RIGHTMARGIN 0x0002
#endif
#ifndef FW_SEMIBOLD
#define FW_SEMIBOLD 600
#endif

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
    const wchar_t* units[] = {L"B", L"KB", L"MB", L"GB"};
    double value = static_cast<double>(bytes);
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < 4) {
        value /= 1024.0;
        ++unit;
    }
    wchar_t buffer[64];
    if (unit == 0) {
        swprintf(buffer, 64, L"%llu", static_cast<unsigned long long>(bytes));
    } else if (value >= 100.0) {
        swprintf(buffer, 64, L"%.0f", value);
    } else {
        swprintf(buffer, 64, L"%.1f", value);
    }
    return std::wstring(buffer) + L" " + units[unit];
}

std::wstring join_strings(const std::vector<std::wstring>& parts, const std::wstring& sep) {
    std::wstring out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

// ---------------------------------------------------------------------------
// Paths and filesystem (all file APIs use extended-length paths)
// ---------------------------------------------------------------------------

std::wstring parent_dir(const std::wstring& path) {
    std::filesystem::path p(path);
    std::wstring parent = p.parent_path().wstring();
    if (parent.size() == 2 && parent[1] == L':') parent.push_back(L'\\');
    return parent;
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

bool validate_root_target(const std::wstring& root, std::wstring& err) {
    if (root.empty()) {
        err = L"Install location is empty.";
        return false;
    }
    const DWORD attrs = GetFileAttributesW(to_extended(root).c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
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
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) return true;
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
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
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
    HANDLE handle = CreateFileW(ext.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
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

bool delete_file_if_exists(const std::wstring& normal_path, std::wstring& err) {
    const std::wstring ext = to_extended(normal_path);
    const DWORD attrs = GetFileAttributesW(ext.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return true;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        err = L"Expected a file but found a directory: " + normal_path;
        return false;
    }
    if (!DeleteFileW(ext.c_str())) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
        err = L"Cannot delete '" + normal_path + L"': " + win_error(code);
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

bool copy_file_atomic(const std::wstring& src, const std::wstring& dst, std::wstring& err) {
    const std::wstring tmp = dst + L".tmp";
    const std::wstring ext_tmp = to_extended(tmp);
    DeleteFileW(ext_tmp.c_str());
    if (!CopyFileW(to_extended(src).c_str(), ext_tmp.c_str(), FALSE)) {
        err = L"Cannot copy '" + src + L"' to '" + dst + L"': " + win_error(GetLastError());
        return false;
    }
    if (!MoveFileExW(ext_tmp.c_str(), to_extended(dst).c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(ext_tmp.c_str());
        err = L"Cannot replace '" + dst + L"': " + win_error(code);
        return false;
    }
    return true;
}

void remove_empty_parents(const std::wstring& file_path, const std::wstring& stop_dir) {
    std::wstring dir = parent_dir(file_path);
    while (!dir.empty() && dir != stop_dir && dir.size() > stop_dir.size()) {
        if (!RemoveDirectoryW(to_extended(dir).c_str())) break;
        dir = parent_dir(dir);
    }
}

// ---------------------------------------------------------------------------
// User PATH registration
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
        const DWORD new_type =
            (existed && type == REG_SZ) ? REG_SZ : REG_EXPAND_SZ;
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

// ---------------------------------------------------------------------------
// Catalog and payload
// ---------------------------------------------------------------------------

struct Component {
    std::wstring id;
    std::wstring name;
    std::wstring description;
    std::vector<int> dependencies;
    std::uint32_t size = 0;
};

struct LibraryGroup {
    std::wstring name;
    std::vector<int> members;
};

constexpr int library_picker = -1;

struct Version {
    std::wstring id;
    bool latest = false;
    std::vector<Component> components;
    std::vector<int> overview;
    std::vector<int> libraries;
    std::vector<LibraryGroup> groups;
};

struct Catalog {
    std::vector<Version> versions;
};

Catalog make_catalog() {
    Catalog catalog;
    catalog.versions.resize(nife_catalog::kVersionCount);
    for (std::uint32_t i = 0; i < nife_catalog::kVersionCount; ++i) {
        catalog.versions[i].id = nife_catalog::kVersions[i].id;
        catalog.versions[i].latest = nife_catalog::kVersions[i].latest;
    }
    for (std::uint32_t i = 0; i < nife_catalog::kComponentCount; ++i) {
        const auto& def = nife_catalog::kComponents[i];
        if (def.version >= catalog.versions.size()) continue;
        Component comp;
        comp.id = def.id;
        comp.name = def.name;
        comp.description = def.description;
        comp.dependencies = def.dependencies;
        comp.size = def.size;
        auto& version = catalog.versions[def.version];
        version.components.push_back(std::move(comp));
        if (!*def.group) {
            version.overview.push_back(def.component);
            continue;
        }
        if (version.libraries.empty()) version.overview.push_back(library_picker);
        version.libraries.push_back(def.component);
        auto& groups = version.groups;
        auto group = std::find_if(groups.begin(), groups.end(),
                                  [&](const LibraryGroup& g) { return g.name == def.group; });
        if (group == groups.end()) {
            groups.push_back({def.group, {def.component}});
        } else {
            group->members.push_back(def.component);
        }
    }
    return catalog;
}

void include_dependencies(const Version& version, std::vector<bool>& selected) {
    bool added;
    do {
        added = false;
        for (int i : version.libraries) {
            if (!selected[i]) continue;
            for (int dep : version.components[i].dependencies) {
                if (!selected[dep]) {
                    selected[dep] = true;
                    added = true;
                }
            }
        }
    } while (added);
}

int find_version(const Catalog& catalog, const std::wstring& id) {
    for (size_t i = 0; i < catalog.versions.size(); ++i) {
        if (catalog.versions[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

int find_component(const Version& version, const std::wstring& id) {
    for (size_t i = 0; i < version.components.size(); ++i) {
        if (version.components[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

std::wstring component_id_list(const Version& version, const std::vector<bool>& selected) {
    std::vector<std::wstring> ids;
    for (size_t i = 0; i < version.components.size(); ++i) {
        if (i < selected.size() && selected[i]) ids.push_back(version.components[i].id);
    }
    return join_strings(ids, L", ");
}

struct Payload {
    bool loaded = false;
    const std::uint8_t* data = nullptr;
    size_t size = 0;
    std::wstring error;
};

Payload& get_payload() {
    static Payload state;
    if (state.loaded) return state;
    state.loaded = true;
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PAYLOAD), RT_RCDATA);
    if (!res) {
        state.error = L"Embedded payload resource is missing.";
        return state;
    }
    const DWORD size = SizeofResource(nullptr, res);
    HGLOBAL handle = LoadResource(nullptr, res);
    const void* data = handle ? LockResource(handle) : nullptr;
    if (!handle || !data) {
        state.error = L"Embedded payload resource cannot be loaded.";
        return state;
    }
    if (size != nife_catalog::kPayloadSize || size < 8 ||
        std::memcmp(data, nife_catalog::kPayloadMagic, 8) != 0) {
        state.error = L"Embedded payload is corrupt or does not match the catalog.";
        return state;
    }
    state.data = static_cast<const std::uint8_t*>(data);
    state.size = size;
    return state;
}

// ---------------------------------------------------------------------------
// Core install state and operations
// ---------------------------------------------------------------------------

using ProgressFn = std::function<void(int, int, const std::wstring&)>;

std::wstring version_dir(const std::wstring& root, const std::wstring& version_id) {
    return join_path(root, version_id);
}

std::wstring marker_file(const std::wstring& root, const std::wstring& version_id,
                         const std::wstring& component_id) {
    return join_path(join_path(version_dir(root, version_id), L".installed"), component_id);
}

std::vector<bool> read_installed(const std::wstring& root, const Version& version) {
    std::vector<bool> installed(version.components.size(), false);
    if (root.empty()) return installed;
    for (size_t i = 0; i < version.components.size(); ++i) {
        installed[i] = path_is_file(marker_file(root, version.id, version.components[i].id));
    }
    return installed;
}

bool any_true(const std::vector<bool>& values) {
    return std::any_of(values.begin(), values.end(), [](bool v) { return v; });
}

bool root_has_installed_releases(const Catalog& catalog, const std::wstring& root) {
    for (const auto& version : catalog.versions) {
        if (any_true(read_installed(root, version))) return true;
    }
    return false;
}

std::wstring read_default_version(const std::wstring& root) {
    if (root.empty()) return {};
    std::wstring text;
    if (!read_text_file(join_path(root, L".default"), text)) return {};
    return trim_ws(text);
}

bool clear_default(const std::wstring& root, std::wstring& err) {
    if (!delete_file_if_exists(join_path(root, L".default"), err)) return false;
    const std::wstring copy = join_path(join_path(root, L"bin"), L"nifec.exe");
    if (!delete_file_if_exists(copy, err)) return false;
    RemoveDirectoryW(to_extended(join_path(root, L"bin")).c_str());
    return true;
}

bool write_default_files(const std::wstring& root, const Version& version,
                         std::wstring& err) {
    const int compiler = find_component(version, L"compiler");
    if (compiler < 0) {
        err = L"Nife " + version.id + L" has no compiler component.";
        return false;
    }
    const std::wstring src =
        join_path(join_path(version_dir(root, version.id), L"bin"), L"nifec.exe");
    if (!path_is_file(src)) {
        err = L"Installed compiler file is missing for Nife " + version.id +
              L". Run Repair first.";
        return false;
    }
    if (!ensure_directory(root, err)) return false;
    const std::wstring bin = join_path(root, L"bin");
    if (!ensure_directory(bin, err)) return false;
    if (!copy_file_atomic(src, join_path(bin, L"nifec.exe"), err)) return false;
    if (!write_text_file(join_path(root, L".default"), version.id + L"\n", err)) return false;
    return true;
}

bool extract_component(const std::wstring& root, std::uint32_t version_index,
                       const Version& version, std::uint32_t component_index,
                       const Component& component, std::wstring& err) {
    Payload& payload = get_payload();
    if (!payload.data) {
        err = payload.error;
        return false;
    }
    const std::wstring vdir = version_dir(root, version.id);
    for (std::uint32_t i = 0; i < nife_catalog::kFileCount; ++i) {
        const auto& file = nife_catalog::kFiles[i];
        if (file.version != version_index || file.component != component_index) continue;
        if (file.offset > payload.size ||
            file.size > payload.size - static_cast<size_t>(file.offset)) {
            err = L"Embedded payload entry is out of bounds for component '" +
                  component.id + L"'.";
            return false;
        }
        const std::wstring dest = join_path(vdir, file.path);
        if (!ensure_directory(parent_dir(dest), err)) return false;
        if (!write_bytes_file(dest, payload.data + file.offset, file.size, err)) return false;
    }
    const std::wstring marker = marker_file(root, version.id, component.id);
    if (!ensure_directory(parent_dir(marker), err)) return false;
    if (!write_bytes_file(marker, nullptr, 0, err)) return false;
    return true;
}

bool remove_component_files(const std::wstring& root, const Version& version,
                            std::uint32_t version_index, std::uint32_t component_index,
                            const Component& component, std::wstring& err) {
    const std::wstring vdir = version_dir(root, version.id);
    for (std::uint32_t i = 0; i < nife_catalog::kFileCount; ++i) {
        const auto& file = nife_catalog::kFiles[i];
        if (file.version != version_index || file.component != component_index) continue;
        const std::wstring dest = join_path(vdir, file.path);
        if (!delete_file_if_exists(dest, err)) return false;
        remove_empty_parents(dest, vdir);
    }
    if (!delete_file_if_exists(marker_file(root, version.id, component.id), err)) {
        return false;
    }
    return true;
}

bool apply_install(const Catalog& catalog, const std::wstring& root, int version_index,
                   const std::vector<bool>& desired, const ProgressFn& progress,
                   std::wstring& err) {
    if (version_index < 0 || static_cast<size_t>(version_index) >= catalog.versions.size()) {
        err = L"Unknown Nife version.";
        return false;
    }
    const Version& version = catalog.versions[static_cast<size_t>(version_index)];
    if (desired.size() != version.components.size()) {
        err = L"Component selection does not match the catalog.";
        return false;
    }
    if (!validate_root_target(root, err)) return false;
    if (!any_true(desired)) {
        err = L"Select at least one component.";
        return false;
    }
    Payload& payload = get_payload();
    if (!payload.data) {
        err = payload.error;
        return false;
    }

    const std::vector<bool> installed = read_installed(root, version);
    if (!ensure_directory(root, err)) return false;

    int additions = 0;
    int removals = 0;
    for (size_t i = 0; i < version.components.size(); ++i) {
        if (installed[i] && !desired[i]) ++removals;
        if (!installed[i] && desired[i]) ++additions;
    }
    const int total = additions + removals + 2;
    int done = 0;
    if (progress) progress(done, total, L"Applying changes...");

    for (size_t i = version.components.size(); i-- > 0;) {
        if (!installed[i] || desired[i]) continue;
        if (!remove_component_files(root, version, static_cast<std::uint32_t>(version_index),
                                    static_cast<std::uint32_t>(i), version.components[i], err)) {
            return false;
        }
        ++done;
        if (progress) progress(done, total, L"Removing components...");
    }

    for (size_t i = 0; i < version.components.size(); ++i) {
        if (installed[i] || !desired[i]) continue;
        if (!extract_component(root, static_cast<std::uint32_t>(version_index), version,
                               static_cast<std::uint32_t>(i), version.components[i], err)) {
            return false;
        }
        ++done;
        if (progress) progress(done, total, L"Installing components...");
    }

    const int compiler_index = find_component(version, L"compiler");
    const bool compiler_selected =
        compiler_index >= 0 && static_cast<size_t>(compiler_index) < desired.size() &&
        desired[static_cast<size_t>(compiler_index)];
    const bool compiler_was_installed =
        compiler_index >= 0 && static_cast<size_t>(compiler_index) < installed.size() &&
        installed[static_cast<size_t>(compiler_index)];

    const std::wstring current_default = read_default_version(root);
    if (current_default == version.id && !compiler_selected) {
        if (!clear_default(root, err)) return false;
    } else if (compiler_selected) {
        const bool need_copy =
            current_default.empty() ||
            (current_default == version.id && !compiler_was_installed);
        if (need_copy) {
            if (!write_default_files(root, version, err)) return false;
        }
    }
    ++done;
    if (progress) progress(done, total, L"Updating environment...");

    if (!ensure_path_registry(root, err)) return false;
    ++done;
    if (progress) progress(total, total, L"Done.");
    return true;
}

bool apply_repair(const Catalog& catalog, const std::wstring& root, int version_index,
                  const ProgressFn& progress, std::wstring& err) {
    if (version_index < 0 || static_cast<size_t>(version_index) >= catalog.versions.size()) {
        err = L"Unknown Nife version.";
        return false;
    }
    const Version& version = catalog.versions[static_cast<size_t>(version_index)];
    if (!validate_root_target(root, err)) return false;
    auto installed = read_installed(root, version);
    include_dependencies(version, installed);
    if (!any_true(installed)) {
        err = L"Nife " + version.id + L" is not installed under " + root + L".";
        return false;
    }
    Payload& payload = get_payload();
    if (!payload.data) {
        err = payload.error;
        return false;
    }
    int total = 1;
    for (bool v : installed) if (v) ++total;
    int done = 0;
    if (progress) progress(done, total, L"Repairing Nife " + version.id + L"...");
    for (size_t i = 0; i < version.components.size(); ++i) {
        if (!installed[i]) continue;
        if (!extract_component(root, static_cast<std::uint32_t>(version_index), version,
                               static_cast<std::uint32_t>(i), version.components[i], err)) {
            return false;
        }
        ++done;
        if (progress) progress(done, total, L"Repairing files...");
    }
    const int compiler_index = find_component(version, L"compiler");
    const bool compiler_installed =
        compiler_index >= 0 && static_cast<size_t>(compiler_index) < installed.size() &&
        installed[static_cast<size_t>(compiler_index)];
    if (read_default_version(root) == version.id) {
        if (compiler_installed) {
            if (!write_default_files(root, version, err)) return false;
        } else if (!clear_default(root, err)) {
            return false;
        }
    }
    if (!ensure_path_registry(root, err)) return false;
    ++done;
    if (progress) progress(total, total, L"Done.");
    return true;
}

bool apply_uninstall(const Catalog& catalog, const std::wstring& root, int version_index,
                     std::wstring& err) {
    if (version_index < 0 || static_cast<size_t>(version_index) >= catalog.versions.size()) {
        err = L"Unknown Nife version.";
        return false;
    }
    const Version& version = catalog.versions[static_cast<size_t>(version_index)];
    if (!validate_root_target(root, err)) return false;
    const std::vector<bool> installed = read_installed(root, version);
    if (!any_true(installed)) {
        err = L"Nife " + version.id + L" is not installed under " + root + L".";
        return false;
    }
    const std::wstring vdir = version_dir(root, version.id);
    if (!remove_tree(vdir, err)) return false;
    if (read_default_version(root) == version.id) {
        if (!clear_default(root, err)) return false;
    }
    if (!root_has_installed_releases(catalog, root)) {
        if (!remove_path_registry(root, err)) return false;
    }
    return true;
}

bool apply_default(const Catalog& catalog, const std::wstring& root, int version_index,
                   std::wstring& err) {
    if (version_index < 0 || static_cast<size_t>(version_index) >= catalog.versions.size()) {
        err = L"Unknown Nife version.";
        return false;
    }
    const Version& version = catalog.versions[static_cast<size_t>(version_index)];
    if (!validate_root_target(root, err)) return false;
    const std::vector<bool> installed = read_installed(root, version);
    const int compiler_index = find_component(version, L"compiler");
    if (compiler_index < 0 || static_cast<size_t>(compiler_index) >= installed.size() ||
        !installed[static_cast<size_t>(compiler_index)]) {
        err = L"Nife " + version.id +
              L" compiler component is not installed; cannot set default.";
        return false;
    }
    if (!write_default_files(root, version, err)) return false;
    if (!ensure_path_registry(root, err)) return false;
    return true;
}

// ---------------------------------------------------------------------------
// CLI output and commands
// ---------------------------------------------------------------------------

void write_console(DWORD which, const std::string& text) {
    if (text.empty()) return;
    HANDLE handle = GetStdHandle(which);
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        static bool attached = false;
        if (!attached) {
            AttachConsole(ATTACH_PARENT_PROCESS);
            attached = true;
        }
        handle = GetStdHandle(which);
        if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
            handle = CreateFileW(L"CONOUT$", GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
        }
    }
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        OutputDebugStringA(text.c_str());
        return;
    }
    const char* cursor = text.data();
    size_t remaining = text.size();
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(handle, cursor, chunk, &written, nullptr) || written == 0) break;
        cursor += written;
        remaining -= written;
    }
}

void out_line(const std::wstring& line) {
    write_console(STD_OUTPUT_HANDLE, wide_to_utf8(line) + "\r\n");
}

void err_line(const std::wstring& line) {
    write_console(STD_ERROR_HANDLE, wide_to_utf8(line) + "\r\n");
}

const wchar_t* kUsage =
    L"Nife Installer - offline Windows component manager\n"
    L"\n"
    L"Usage:\n"
    L"  NifeInstaller.exe                                      Launch the graphical installer\n"
    L"  NifeInstaller.exe --list                               List releases and components\n"
    L"  NifeInstaller.exe --status <root>                      Show installed state and default\n"
    L"  NifeInstaller.exe --install <root> <version> <components>\n"
    L"                                                         Install or modify a release\n"
    L"  NifeInstaller.exe --repair <root> <version>            Re-extract installed components\n"
    L"  NifeInstaller.exe --uninstall <root> <version>         Remove an installed release\n"
    L"  NifeInstaller.exe --default <root> <version>           Set the default compiler version\n"
    L"  NifeInstaller.exe --help                               Show this help\n"
    L"\n"
    L"Arguments:\n"
    L"  <root>        Explicit install root directory\n"
    L"  <version>     Release id from --list (for example 0.9.0)\n"
    L"  <components>  Comma-separated component ids, or \"all\"\n"
    L"                Use \"libraries\" for all modules or individual ids like lib-base64.\n"
    L"                Required libraries are included automatically.\n"
    L"\n"
    L"--install on an already installed release applies the given set: newly listed\n"
    L"components are installed and installed components not listed are removed.\n"
    L"Set default copies <root>\\<version>\\bin\\nifec.exe to <root>\\bin\\nifec.exe.\n"
    L"Install and default also add <root>\\bin to the current user PATH.\n"
    L"\n"
    L"Exit status is 0 on success and nonzero on error.\n";

int usage_error(const std::wstring& message) {
    err_line(L"error: " + message);
    err_line(L"Run with --help for usage.");
    return 2;
}

bool parse_component_list(const Version& version, const std::wstring& spec,
                          std::vector<bool>& desired, std::wstring& err) {
    desired.assign(version.components.size(), false);
    const std::wstring trimmed = trim_ws(spec);
    if (trimmed.empty()) {
        err = L"Component list is empty.";
        return false;
    }
    if (lower_ascii(trimmed) == L"all") {
        std::fill(desired.begin(), desired.end(), true);
        return true;
    }
    size_t start = 0;
    while (start <= trimmed.size()) {
        const size_t comma = trimmed.find(L',', start);
        const std::wstring token = trim_ws(trimmed.substr(
            start, comma == std::wstring::npos ? std::wstring::npos : comma - start));
        if (token.empty()) {
            err = L"Empty component name in list.";
            return false;
        }
        const int index = find_component(version, token);
        if (token == L"libraries" && !version.libraries.empty()) {
            for (int i : version.libraries) desired[i] = true;
        } else if (index < 0) {
            std::vector<std::wstring> available;
            for (const auto& component : version.components) available.push_back(component.id);
            if (!version.libraries.empty()) available.push_back(L"libraries");
            err = L"Unknown component '" + token + L"' for version " + version.id +
                  L" (available: " + join_strings(available, L", ") + L").";
            return false;
        } else {
            desired[static_cast<size_t>(index)] = true;
        }
        if (comma == std::wstring::npos) break;
        start = comma + 1;
    }
    include_dependencies(version, desired);
    return true;
}

int run_cli(const std::vector<std::wstring>& args) {
    const std::wstring& command = args[0];
    if (command == L"--help" || command == L"-h") {
        if (args.size() != 1) return usage_error(L"--help does not take arguments.");
        write_console(STD_OUTPUT_HANDLE, wide_to_utf8(kUsage));
        return 0;
    }

    const Catalog catalog = make_catalog();

    if (command == L"--list") {
        if (args.size() != 1) return usage_error(L"--list does not take arguments.");
        out_line(L"Nife Installer catalog");
        for (const auto& version : catalog.versions) {
            out_line(version.id + (version.latest ? L" (Latest)" : L""));
            for (const auto& component : version.components) {
                std::vector<std::wstring> deps;
                for (int dep : component.dependencies) deps.push_back(version.components[dep].id);
                out_line(L"  " + component.id + L" - " + component.name + L": " +
                         component.description + (deps.empty() ? L"" : L"; requires " + join_strings(deps, L", ")) +
                         L" (" + std::to_wstring(component.size) +
                         L" bytes)");
            }
        }
        return 0;
    }

    if (command == L"--status") {
        if (args.size() != 2) return usage_error(L"--status expects <root>.");
        std::wstring root, err;
        if (!normalize_root(args[1], root, err)) return usage_error(err);
        if (!validate_root_target(root, err)) return usage_error(err);
        const std::wstring def = read_default_version(root);
        out_line(L"Root: " + root);
        out_line(L"Default: " + (def.empty() ? std::wstring(L"none") : def));
        for (const auto& version : catalog.versions) {
            const std::vector<bool> installed = read_installed(root, version);
            if (any_true(installed)) {
                out_line(version.id + L": installed " + component_id_list(version, installed));
            } else {
                out_line(version.id + L": not installed");
            }
        }
        return 0;
    }

    if (command == L"--install") {
        if (args.size() != 4) {
            return usage_error(L"--install expects <root> <version> <components>.");
        }
        std::wstring root, err;
        if (!normalize_root(args[1], root, err)) return usage_error(err);
        if (!validate_root_target(root, err)) return usage_error(err);
        const int vi = find_version(catalog, args[2]);
        if (vi < 0) {
            std::vector<std::wstring> ids;
            for (const auto& v : catalog.versions) ids.push_back(v.id);
            return usage_error(L"Unknown version '" + args[2] + L"' (available: " +
                               join_strings(ids, L", ") + L").");
        }
        const Version& version = catalog.versions[static_cast<size_t>(vi)];
        std::vector<bool> desired;
        if (!parse_component_list(version, args[3], desired, err)) return usage_error(err);
        const bool was_installed = any_true(read_installed(root, version));
        if (!apply_install(catalog, root, vi, desired, ProgressFn(), err)) {
            err_line(L"error: " + err);
            return 1;
        }
        out_line(std::wstring(was_installed ? L"Modified Nife " : L"Installed Nife ") +
                 version.id + L": " + component_id_list(version, desired));
        return 0;
    }

    if (command == L"--repair") {
        if (args.size() != 3) return usage_error(L"--repair expects <root> <version>.");
        std::wstring root, err;
        if (!normalize_root(args[1], root, err)) return usage_error(err);
        if (!validate_root_target(root, err)) return usage_error(err);
        const int vi = find_version(catalog, args[2]);
        if (vi < 0) {
            std::vector<std::wstring> ids;
            for (const auto& v : catalog.versions) ids.push_back(v.id);
            return usage_error(L"Unknown version '" + args[2] + L"' (available: " +
                               join_strings(ids, L", ") + L").");
        }
        if (!apply_repair(catalog, root, vi, ProgressFn(), err)) {
            err_line(L"error: " + err);
            return 1;
        }
        out_line(L"Repaired Nife " + catalog.versions[static_cast<size_t>(vi)].id + L".");
        return 0;
    }

    if (command == L"--uninstall") {
        if (args.size() != 3) return usage_error(L"--uninstall expects <root> <version>.");
        std::wstring root, err;
        if (!normalize_root(args[1], root, err)) return usage_error(err);
        if (!validate_root_target(root, err)) return usage_error(err);
        const int vi = find_version(catalog, args[2]);
        if (vi < 0) {
            std::vector<std::wstring> ids;
            for (const auto& v : catalog.versions) ids.push_back(v.id);
            return usage_error(L"Unknown version '" + args[2] + L"' (available: " +
                               join_strings(ids, L", ") + L").");
        }
        if (!apply_uninstall(catalog, root, vi, err)) {
            err_line(L"error: " + err);
            return 1;
        }
        out_line(L"Uninstalled Nife " + catalog.versions[static_cast<size_t>(vi)].id + L".");
        return 0;
    }

    if (command == L"--default") {
        if (args.size() != 3) return usage_error(L"--default expects <root> <version>.");
        std::wstring root, err;
        if (!normalize_root(args[1], root, err)) return usage_error(err);
        if (!validate_root_target(root, err)) return usage_error(err);
        const int vi = find_version(catalog, args[2]);
        if (vi < 0) {
            std::vector<std::wstring> ids;
            for (const auto& v : catalog.versions) ids.push_back(v.id);
            return usage_error(L"Unknown version '" + args[2] + L"' (available: " +
                               join_strings(ids, L", ") + L").");
        }
        if (!apply_default(catalog, root, vi, err)) {
            err_line(L"error: " + err);
            return 1;
        }
        out_line(L"Default version set to " + catalog.versions[static_cast<size_t>(vi)].id + L".");
        return 0;
    }

    return usage_error(L"Unknown option '" + command + L"'.");
}

// ---------------------------------------------------------------------------
// GUI
// ---------------------------------------------------------------------------

constexpr COLORREF CLR_NONE_VALUE = 0xFFFFFFFFu;

COLORREF rgb(unsigned r, unsigned g, unsigned b) {
    return RGB(r, g, b);
}

const COLORREF kSidebar = rgb(21, 23, 29);
const COLORREF kSidebarItem = rgb(27, 30, 38);
const COLORREF kSidebarHover = rgb(33, 37, 47);
const COLORREF kSidebarPressed = rgb(24, 27, 34);
const COLORREF kSidebarSelected = rgb(38, 44, 57);
const COLORREF kSidebarBorder = rgb(39, 44, 55);
const COLORREF kSidebarSelectedBorder = rgb(69, 79, 98);

const COLORREF kMain = rgb(31, 34, 42);
const COLORREF kCard = rgb(38, 42, 51);
const COLORREF kCardHover = rgb(46, 51, 63);
const COLORREF kCardPressed = rgb(34, 38, 47);
const COLORREF kCardBorder = rgb(55, 61, 74);
const COLORREF kBorderSoft = rgb(47, 52, 63);

const COLORREF kText = rgb(244, 241, 234);
const COLORREF kTextSecondary = rgb(190, 196, 209);
const COLORREF kTextMuted = rgb(152, 160, 176);
const COLORREF kTextDisabled = rgb(120, 127, 142);

const COLORREF kAccent = rgb(255, 138, 76);
const COLORREF kAccent2 = rgb(216, 85, 76);
const COLORREF kAccentHover = rgb(255, 158, 102);
const COLORREF kAccentPressed = rgb(226, 113, 58);
const COLORREF kButtonTextDark = rgb(29, 19, 14);

const COLORREF kInputBg = rgb(24, 27, 34);
const COLORREF kInputBorder = rgb(61, 68, 82);
const COLORREF kButton = rgb(43, 48, 59);
const COLORREF kButtonHover = rgb(54, 60, 74);
const COLORREF kButtonPressed = rgb(36, 40, 50);
const COLORREF kButtonBorder = rgb(64, 71, 86);
const COLORREF kButtonBorderHover = rgb(86, 95, 114);
const COLORREF kButtonDisabled = rgb(37, 41, 51);
const COLORREF kButtonDisabledBorder = rgb(55, 61, 73);

const COLORREF kDanger = rgb(240, 154, 147);
const COLORREF kDangerHover = rgb(232, 139, 132);
const COLORREF kDangerBorder = rgb(99, 68, 71);
const COLORREF kDangerBgHover = rgb(61, 42, 45);
const COLORREF kDangerBgPressed = rgb(48, 34, 37);

const COLORREF kGreen = rgb(106, 217, 162);
const COLORREF kGreenBg = rgb(31, 58, 48);
const COLORREF kAmber = rgb(255, 194, 122);
const COLORREF kAmberBg = rgb(61, 48, 31);
const COLORREF kLatestFg = rgb(255, 159, 106);
const COLORREF kLatestBg = rgb(72, 43, 31);
const COLORREF kNeutralPillBg = rgb(48, 53, 64);
const COLORREF kProgressTrack = rgb(48, 53, 64);

struct Target {
    enum class Type {
        None,
        Version,
        Group,
        ToggleGroup,
        ToggleLibraries,
        Back,
        Component,
        SelectAll,
        Browse,
        Primary,
        Repair,
        Uninstall,
        SetDefault,
        EditPath,
    };
    Type type = Type::None;
    int index = 0;
    bool operator==(const Target& other) const {
        return type == other.type && index == other.index;
    }
    bool operator!=(const Target& other) const { return !(*this == other); }
};

struct Layout {
    int w = 0;
    int h = 0;
    double scale = 1.0;
    int px(double v) const { return static_cast<int>(std::lround(v * scale)); }
    RECT sidebar{};
    RECT brandIcon{};
    RECT brandText{};
    RECT releasesLabel{};
    std::vector<RECT> sidebarRows;
    RECT eyebrow{};
    RECT heading{};
    RECT subtitle{};
    RECT componentsLabel{};
    RECT selectAll{};
    RECT groupToggle{};
    RECT back{};
    std::vector<RECT> compRows;
    std::vector<RECT> compChecks;
    RECT pathLabel{};
    RECT pathField{};
    RECT browse{};
    RECT hint{};
    RECT sep{};
    RECT status{};
    RECT progress{};
    RECT primary{};
    RECT repair{};
    RECT uninstall{};
    RECT setDefault{};
    RECT sidebarFooterLine{};
    RECT sidebarFooterTitle{};
    RECT sidebarFooterSub{};
    RECT sidebarViewport{};
    RECT sidebarScrollTrack{};
    RECT contentViewport{};
    RECT contentScrollTrack{};
    bool ultraDenseSidebar = false;
    bool denseSidebar = false;
    int sidebarFirst = 0;
    int sidebarVisible = 0;
    int contentFirst = 0;
    int contentVisible = 0;
    int contentX = 0;
    int contentW = 0;
    int contentRight = 0;
    int editChildX = 0;
    int editChildY = 0;
    int editChildW = 0;
    int editChildH = 0;
};

Layout compute_layout(int w, int h, double scale, size_t sidebar_count, size_t row_count,
                      bool picking, int sidebar_scroll, int content_scroll) {
    Layout L;
    L.w = w;
    L.h = h;
    L.scale = scale;
    auto P = [&L](double v) { return L.px(v); };
    L.sidebar = {0, 0, P(252), h};
    L.brandIcon = {P(24), P(26), P(58), P(60)};
    L.brandText = {P(68), P(22), P(236), P(64)};
    L.releasesLabel = {P(24), P(110), P(228), P(128)};
    const int sidebarTop = P(144);
    const int sidebarBottom = h - P(72);
    const int sidebarAvail = std::max(0, sidebarBottom - sidebarTop);
    const bool ultraDenseSidebar = !picking && sidebar_count > 8;
    const bool denseSidebar = !picking && sidebar_count > 7;
    L.ultraDenseSidebar = ultraDenseSidebar;
    L.denseSidebar = denseSidebar;
    const bool compactSidebar = !picking && sidebar_count > 6;
    int sidebarPitch = P(picking ? 50
                                 : (ultraDenseSidebar ? 48
                                                      : (denseSidebar ? 60
                                                                      : (compactSidebar ? 68 : 78))));
    int sidebarHeight = P(picking ? 44
                                  : (ultraDenseSidebar ? 44
                                                       : (denseSidebar ? 52
                                                                       : (compactSidebar ? 58 : 68))));
    if (picking && sidebar_count > 0) {
        const int gap = P(6);
        const int fit = (sidebarAvail + gap) / static_cast<int>(sidebar_count);
        sidebarPitch = std::clamp(fit, P(28), P(50));
        sidebarHeight = std::max(P(22), sidebarPitch - gap);
    }
    L.sidebarVisible = sidebar_count > 0
        ? std::max(1, std::min<int>(static_cast<int>(sidebar_count),
              (sidebarAvail - sidebarHeight) / std::max(1, sidebarPitch) + 1))
        : 0;
    const int sidebarMaxFirst = std::max(0, static_cast<int>(sidebar_count) - L.sidebarVisible);
    L.sidebarFirst = std::clamp(sidebar_scroll, 0, sidebarMaxFirst);
    L.sidebarViewport = {0, sidebarTop - P(4), P(252), sidebarBottom};
    L.sidebarScrollTrack = {P(240), sidebarTop, P(245), sidebarBottom};
    for (size_t i = 0; i < sidebar_count; ++i) {
        const int top = sidebarTop +
            (static_cast<int>(i) - L.sidebarFirst) * sidebarPitch;
        L.sidebarRows.push_back({P(16), top, P(236), top + sidebarHeight});
    }
    L.contentX = P(252) + P(32);
    L.contentRight = w - P(32);
    L.contentW = L.contentRight - L.contentX;
    L.eyebrow = {L.contentX, P(27), L.contentRight, P(43)};
    L.heading = {L.contentX, P(43), L.contentRight, P(82)};
    L.subtitle = {L.contentX, P(84), L.contentRight, P(104)};
    L.componentsLabel = {L.contentX, P(113), L.contentRight - P(280), P(138)};
    L.selectAll = {L.contentRight - P(picking ? 124 : 104), P(111), L.contentRight, P(137)};
    L.groupToggle = {L.selectAll.left - P(136), P(111), L.selectAll.left - P(16), P(137)};
    L.back = {L.contentX, P(44), L.contentX + P(134), P(80)};
    if (picking) L.heading.left = L.back.right + P(16);
    const int contentTop = P(144);
    const int contentBottom = P(472) - P(8);
    const int contentAvail = std::max(0, contentBottom - contentTop);
    const int contentPitch = P(picking ? 53 : 63);
    const int contentHeight = P(picking ? 48 : 56);
    L.contentVisible = row_count > 0
        ? std::max(1, std::min<int>(static_cast<int>(row_count),
              (contentAvail - contentHeight) / std::max(1, contentPitch) + 1))
        : 0;
    const int contentMaxFirst = std::max(0, static_cast<int>(row_count) - L.contentVisible);
    L.contentFirst = std::clamp(content_scroll, 0, contentMaxFirst);
    L.contentViewport = {L.contentX, contentTop - P(4), L.contentRight, contentBottom};
    L.contentScrollTrack = {L.contentRight + P(8), contentTop, L.contentRight + P(13),
                            contentBottom};
    for (size_t i = 0; i < row_count; ++i) {
        const int top = contentTop +
            (static_cast<int>(i) - L.contentFirst) * contentPitch;
        L.compRows.push_back({L.contentX, top, L.contentRight, top + contentHeight});
        const int cy = top + contentHeight / 2;
        L.compChecks.push_back({L.contentX + P(16), cy - P(10), L.contentX + P(36), cy + P(10)});
    }
    L.pathLabel = {L.contentX, P(472), L.contentRight, P(492)};
    L.pathField = {L.contentX, P(496), L.contentRight - P(92) - P(8), P(534)};
    L.browse = {L.contentRight - P(92), P(496), L.contentRight, P(534)};
    L.hint = {L.contentX, P(542), L.contentRight, P(558)};
    L.editChildX = L.pathField.left + P(2);
    L.editChildY = L.pathField.top + P(2);
    L.editChildW = (L.pathField.right - L.pathField.left) - P(4);
    L.editChildH = (L.pathField.bottom - L.pathField.top) - P(4);

    const int buttonY = h - P(78);
    const int buttonH = P(40);
    L.primary = {L.contentRight - P(108), buttonY, L.contentRight, buttonY + buttonH};
    L.repair = {L.primary.left - P(8) - P(86), buttonY, L.primary.left - P(8),
                buttonY + buttonH};
    L.uninstall = {L.repair.left - P(8) - P(100), buttonY, L.repair.left - P(8),
                   buttonY + buttonH};
    L.setDefault = {L.uninstall.left - P(8) - P(112), buttonY, L.uninstall.left - P(8),
                    buttonY + buttonH};
    L.sep = {L.contentX, h - P(126), L.contentRight, h - P(126) + 1};
    L.status = {L.contentX, buttonY, L.setDefault.left - P(16), buttonY + P(18)};
    L.progress = {L.contentX, buttonY + P(26), L.setDefault.left - P(16),
                  buttonY + P(30)};
    L.sidebarFooterLine = {P(24), h - P(64), P(228), h - P(64) + 1};
    L.sidebarFooterTitle = {P(24), h - P(54), P(228), h - P(37)};
    L.sidebarFooterSub = {P(24), h - P(34), P(228), h - P(18)};
    return L;
}

struct Fonts {
    HFONT brand = nullptr;
    HFONT eyebrow = nullptr;
    HFONT heading = nullptr;
    HFONT subtitle = nullptr;
    HFONT section = nullptr;
    HFONT version = nullptr;
    HFONT component = nullptr;
    HFONT desc = nullptr;
    HFONT button = nullptr;
    HFONT badge = nullptr;
    HFONT hint = nullptr;
    HFONT edit = nullptr;

    void destroy() {
        HFONT* all[] = {&brand, &eyebrow, &heading, &subtitle, &section, &version,
                        &component, &desc, &button, &badge, &hint, &edit};
        for (HFONT* f : all) {
            if (*f) {
                DeleteObject(*f);
                *f = nullptr;
            }
        }
    }
};

UINT query_dpi(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static GetDpiForWindowFn fn = reinterpret_cast<GetDpiForWindowFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"),
                                               "GetDpiForWindow")));
    UINT dpi = 0;
    if (fn && hwnd) dpi = fn(hwnd);
    if (dpi == 0) {
        HDC dc = GetDC(nullptr);
        if (dc) {
            dpi = static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX));
            ReleaseDC(nullptr, dc);
        }
    }
    return dpi ? dpi : 96;
}

std::wstring default_install_root() {
    std::wstring base;
    wchar_t buffer[32768];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, 32768);
    if (n > 0 && n < 32768) {
        base.assign(buffer, n);
    } else {
        wchar_t folder[MAX_PATH + 2] = {};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE,
                                       nullptr, SHGFP_TYPE_CURRENT, folder))) {
            base = folder;
        }
    }
    if (base.empty()) base = L".";
    std::wstring root, err;
    if (normalize_root(join_path(base, L"Nife"), root, err)) return root;
    return join_path(base, L"Nife");
}

std::wstring get_window_text_string(HWND hwnd) {
    const int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) return {};
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    const int got = GetWindowTextW(hwnd, text.data(), length + 1);
    text.resize(got > 0 ? static_cast<size_t>(got) : 0u);
    return text;
}

int CALLBACK browse_callback(HWND hwnd, UINT message, LPARAM, LPARAM data) {
    if (message == BFFM_INITIALIZED && data != 0) {
        const auto* initial = reinterpret_cast<const wchar_t*>(data);
        if (initial && *initial) {
            SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE,
                         reinterpret_cast<LPARAM>(initial));
        }
    }
    return 0;
}

std::wstring pick_folder(HWND owner, const std::wstring& initial) {
    BROWSEINFOW info{};
    info.hwndOwner = owner;
    info.lpszTitle = L"Select the Nife install location";
    info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
    info.lpfn = browse_callback;
    info.lParam = reinterpret_cast<LPARAM>(initial.c_str());
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&info);
    if (!pidl) return {};
    wchar_t path[32768] = {};
    const bool ok = SHGetPathFromIDListW(pidl, path) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) return {};
    return path;
}

LRESULT CALLBACK edit_subclass_proc(HWND edit, UINT msg, WPARAM wp, LPARAM lp);

class Gui {
public:
    explicit Gui(HINSTANCE instance) : hInst(instance), catalog(make_catalog()) {
        dpi = query_dpi(nullptr);
        scale = static_cast<double>(dpi) / 96.0;
    }

    ~Gui() { cleanup_resources(); }

    bool create() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &Gui::window_proc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.hIconSm = reinterpret_cast<HICON>(LoadImageW(
            hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        wc.lpszClassName = L"NifeInstallerWindow";
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
                            WS_CLIPCHILDREN;
        const UINT initial_dpi = query_dpi(nullptr);
        const int client_w = MulDiv(1040, static_cast<int>(initial_dpi), 96);
        const int client_h = MulDiv(700, static_cast<int>(initial_dpi), 96);
        RECT wr{0, 0, client_w, client_h};
        AdjustWindowRectEx(&wr, style, FALSE, 0);
        hwnd = CreateWindowExW(0, L"NifeInstallerWindow", L"Nife Installer", style,
                               CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left,
                               wr.bottom - wr.top, nullptr, nullptr, hInst, this);
        if (!hwnd) return false;
        RECT work{};
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
            RECT actual{};
            GetWindowRect(hwnd, &actual);
            const int ww = actual.right - actual.left;
            const int wh = actual.bottom - actual.top;
            const int x = work.left + std::max<int>(0, ((work.right - work.left) - ww) / 2);
            const int y = work.top + std::max<int>(0, ((work.bottom - work.top) - wh) / 2);
            SetWindowPos(hwnd, nullptr, x, y, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        apply_dark_titlebar();
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        SetFocus(hwnd);
        return true;
    }

private:
    friend LRESULT CALLBACK edit_subclass_proc(HWND, UINT, WPARAM, LPARAM);

    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    HWND hEdit = nullptr;
    WNDPROC old_edit_proc = nullptr;
    Catalog catalog;
    std::vector<std::vector<bool>> comp_installed;
    std::vector<bool> version_installed;
    std::vector<bool> ticks;
    int selected_version = 0;
    bool picking = false;
    int selected_group = 0;
    int sidebar_scroll = 0;
    int content_scroll = 0;
    std::wstring default_version;
    std::wstring root_abs;
    std::wstring root_error;
    bool root_valid = false;
    bool updating_edit = false;
    bool busy = false;
    bool show_focus = false;
    bool hover_tracking = false;
    bool status_is_error = false;
    double progress = 0.0;
    std::wstring status_text;

    Target hover{};
    Target pressed{};
    Target focus_target{};

    UINT dpi = 96;
    double scale = 1.0;
    Fonts fonts;
    HICON hIconBig = nullptr;
    HICON hIconSmall = nullptr;
    HICON brandIcon = nullptr;
    std::unordered_map<COLORREF, HBRUSH> brushes;
    HDC memDC = nullptr;
    HBITMAP memBmp = nullptr;
    HBITMAP memOldBmp = nullptr;
    int bufW = 0;
    int bufH = 0;

    // ---- resource handling ----

    void apply_dark_titlebar() {
        using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (!dwm) return;
        auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(
            reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
        if (!fn) return;
        const BOOL dark = TRUE;
        fn(hwnd, 20, &dark, sizeof(dark));
        fn(hwnd, 19, &dark, sizeof(dark));
    }

    void create_fonts() {
        auto make = [this](double points, int weight) -> HFONT {
            const int height = -std::max(1, static_cast<int>(
                std::lround(points * static_cast<double>(dpi) / 72.0)));
            return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        };
        Fonts fresh;
        fresh.brand = make(17.0, FW_BOLD);
        fresh.eyebrow = make(7.5, FW_SEMIBOLD);
        fresh.heading = make(22.0, FW_SEMIBOLD);
        fresh.subtitle = make(9.5, FW_NORMAL);
        fresh.section = make(9.5, FW_SEMIBOLD);
        fresh.version = make(12.5, FW_SEMIBOLD);
        fresh.component = make(10.5, FW_SEMIBOLD);
        fresh.desc = make(8.75, FW_NORMAL);
        fresh.button = make(9.5, FW_SEMIBOLD);
        fresh.badge = make(8.0, FW_SEMIBOLD);
        fresh.hint = make(9.0, FW_NORMAL);
        fresh.edit = make(10.0, FW_NORMAL);
        fonts.destroy();
        fonts = fresh;
    }

    void load_brand_icon() {
        if (brandIcon) {
            DestroyIcon(brandIcon);
            brandIcon = nullptr;
        }
        const int size = static_cast<int>(std::lround(34.0 * scale));
        brandIcon = reinterpret_cast<HICON>(LoadImageW(
            hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, size, size,
            LR_DEFAULTCOLOR));
    }

    void load_window_icons() {
        if (!hIconBig) {
            hIconBig = reinterpret_cast<HICON>(LoadImageW(
                hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                LR_DEFAULTCOLOR));
            if (hIconBig) SendMessageW(hwnd, WM_SETICON, ICON_BIG,
                                       reinterpret_cast<LPARAM>(hIconBig));
        }
        if (!hIconSmall) {
            hIconSmall = reinterpret_cast<HICON>(LoadImageW(
                hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                LR_DEFAULTCOLOR));
            if (hIconSmall) SendMessageW(hwnd, WM_SETICON, ICON_SMALL,
                                         reinterpret_cast<LPARAM>(hIconSmall));
        }
    }

    HBRUSH brush(COLORREF color) {
        auto it = brushes.find(color);
        if (it != brushes.end()) return it->second;
        HBRUSH created = CreateSolidBrush(color);
        brushes.emplace(color, created);
        return created;
    }

    void cleanup_resources() {
        if (hEdit && IsWindow(hEdit) && old_edit_proc) {
            SetWindowLongPtrW(hEdit, GWLP_WNDPROC,
                              reinterpret_cast<LONG_PTR>(old_edit_proc));
        }
        hEdit = nullptr;
        if (memDC) {
            if (memBmp) SelectObject(memDC, memOldBmp);
            if (memBmp) DeleteObject(memBmp);
            DeleteDC(memDC);
            memDC = nullptr;
            memBmp = nullptr;
            memOldBmp = nullptr;
        }
        fonts.destroy();
        for (auto& entry : brushes) {
            if (entry.second) DeleteObject(entry.second);
        }
        brushes.clear();
        if (brandIcon) {
            DestroyIcon(brandIcon);
            brandIcon = nullptr;
        }
        if (hIconSmall) {
            DestroyIcon(hIconSmall);
            hIconSmall = nullptr;
        }
        if (hIconBig) {
            DestroyIcon(hIconBig);
            hIconBig = nullptr;
        }
    }

    // ---- layout helpers ----

    Layout layout() const {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        return compute_layout(rc.right - rc.left, rc.bottom - rc.top, scale,
                              sidebar_count(), rows().size(), picking,
                              sidebar_scroll, content_scroll);
    }

    void ensure_focus_visible() {
        const Layout L = layout();
        if (focus_target.type == Target::Type::Version ||
            focus_target.type == Target::Type::Group) {
            const int count = sidebar_count();
            const int max_first = std::max(0, count - L.sidebarVisible);
            if (focus_target.index >= 0 && focus_target.index < count) {
                if (focus_target.index < L.sidebarFirst)
                    sidebar_scroll = focus_target.index;
                else if (focus_target.index >= L.sidebarFirst + L.sidebarVisible)
                    sidebar_scroll = focus_target.index - L.sidebarVisible + 1;
            }
            sidebar_scroll = std::clamp(sidebar_scroll, 0, max_first);
        } else if (focus_target.type == Target::Type::Component) {
            const int count = static_cast<int>(rows().size());
            const int max_first = std::max(0, count - L.contentVisible);
            if (focus_target.index >= 0 && focus_target.index < count) {
                if (focus_target.index < L.contentFirst)
                    content_scroll = focus_target.index;
                else if (focus_target.index >= L.contentFirst + L.contentVisible)
                    content_scroll = focus_target.index - L.contentVisible + 1;
            }
            content_scroll = std::clamp(content_scroll, 0, max_first);
        }
    }

    void scroll_list(int& offset, int count, int visible, int delta) {
        if (count <= 0 || visible <= 0 || delta == 0) return;
        offset = std::clamp(offset + delta, 0, std::max(0, count - visible));
    }

    const Version& selected_version_ref() const {
        return catalog.versions[static_cast<size_t>(selected_version)];
    }

    size_t selected_component_count() const {
        if (catalog.versions.empty()) return 0;
        return selected_version_ref().components.size();
    }

    int sidebar_count() const {
        return static_cast<int>(picking ? selected_version_ref().groups.size() : catalog.versions.size());
    }

    const std::vector<int>& rows() const {
        const auto& version = selected_version_ref();
        return picking ? version.groups[selected_group].members : version.overview;
    }

    static int checked_count(const std::vector<int>& members, const std::vector<bool>& values) {
        return static_cast<int>(std::count_if(members.begin(), members.end(),
                                              [&](int i) { return values[i]; }));
    }

    static int check_state(int count, size_t total) {
        return count == 0 ? 0 : (static_cast<size_t>(count) == total ? 1 : 2);
    }

    std::wstring selection_count(const std::vector<int>& members) const {
        return std::to_wstring(checked_count(members, ticks)) + L"/" + std::to_wstring(members.size());
    }

    void layout_edit() {
        if (!hEdit) return;
        const Layout L = layout();
        MoveWindow(hEdit, L.editChildX, L.editChildY, L.editChildW, L.editChildH, TRUE);
        const int margin_x = L.px(10);
        SendMessageW(hEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELPARAM(margin_x, margin_x));
    }

    // ---- state ----

    bool selected_installed() const {
        return selected_version < static_cast<int>(version_installed.size()) &&
               version_installed[static_cast<size_t>(selected_version)];
    }

    int compiler_index_selected() const {
        if (catalog.versions.empty()) return -1;
        return find_component(selected_version_ref(), L"compiler");
    }

    bool compiler_installed_selected() const {
        const int idx = compiler_index_selected();
        return idx >= 0 && selected_version < static_cast<int>(comp_installed.size()) &&
               static_cast<size_t>(idx) < comp_installed[static_cast<size_t>(selected_version)].size() &&
               comp_installed[static_cast<size_t>(selected_version)][static_cast<size_t>(idx)];
    }

    bool selected_is_default() const {
        return !catalog.versions.empty() && !default_version.empty() &&
               default_version == selected_version_ref().id;
    }

    void reset_ticks_to_state() {
        const size_t count = selected_component_count();
        ticks.assign(count, true);
        if (selected_installed() && ticks.size() == comp_installed[static_cast<size_t>(selected_version)].size()) {
            ticks = comp_installed[static_cast<size_t>(selected_version)];
            include_dependencies(selected_version_ref(), ticks);
        }
    }

    void refresh_state(bool reset_ticks) {
        const std::wstring raw = get_window_text_string(hEdit);
        std::wstring err;
        std::wstring abs;
        root_error.clear();
        root_valid = false;
        root_abs.clear();
        if (normalize_root(raw, abs, err)) {
            const DWORD attrs = GetFileAttributesW(to_extended(abs).c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                root_error = L"Install location is not a folder.";
            } else {
                root_abs = abs;
                root_valid = true;
            }
        } else {
            root_error = err;
        }
        default_version = root_valid ? read_default_version(root_abs) : std::wstring();
        comp_installed.assign(catalog.versions.size(), {});
        version_installed.assign(catalog.versions.size(), false);
        for (size_t i = 0; i < catalog.versions.size(); ++i) {
            if (root_valid) {
                comp_installed[i] = read_installed(root_abs, catalog.versions[i]);
            } else {
                comp_installed[i].assign(catalog.versions[i].components.size(), false);
            }
            version_installed[i] = any_true(comp_installed[i]);
        }
        if (reset_ticks || ticks.size() != selected_component_count()) {
            reset_ticks_to_state();
        }
    }

    void update_idle_status() {
        status_is_error = false;
        if (!root_valid && !trim_ws(get_window_text_string(hEdit)).empty() &&
            !root_error.empty()) {
            status_text = root_error;
            status_is_error = true;
            return;
        }
        if (!root_valid) {
            status_text = L"Enter an install location.";
            return;
        }
        const Version& version = selected_version_ref();
        int count = 0;
        std::uint64_t bytes = 0;
        for (size_t i = 0; i < version.components.size() && i < ticks.size(); ++i) {
            if (ticks[i]) {
                ++count;
                bytes += version.components[i].size;
            }
        }
        if (count == 0) {
            status_text = L"No components selected.";
        } else {
            status_text = L"Selected " + std::to_wstring(count) + L" of " +
                          std::to_wstring(version.components.size()) + L" components (" +
                          format_size(bytes) + L").";
        }
    }

    void reset_progress_idle() {
        progress = 0.0;
        status_is_error = false;
    }

    // ---- hit testing / enabling ----

    bool enabled_for(const Target& target) const {
        if (busy) return false;
        switch (target.type) {
            case Target::Type::None:
            case Target::Type::EditPath:
                return false;
            case Target::Type::Version:
                return target.index >= 0 &&
                       target.index < static_cast<int>(catalog.versions.size());
            case Target::Type::Component:
                return target.index >= 0 && target.index < static_cast<int>(rows().size());
            case Target::Type::Group:
                return picking && target.index >= 0 && target.index < sidebar_count();
            case Target::Type::Back:
            case Target::Type::ToggleGroup:
                return picking;
            case Target::Type::ToggleLibraries:
                return !selected_version_ref().libraries.empty();
            case Target::Type::SelectAll:
            case Target::Type::Browse:
            case Target::Type::Primary:
                return true;
            case Target::Type::Repair:
            case Target::Type::Uninstall:
                return selected_installed();
            case Target::Type::SetDefault:
                return selected_installed() && compiler_installed_selected() &&
                       !selected_is_default();
        }
        return false;
    }

    Target hit_test(int x, int y) const {
        const POINT pt{x, y};
        const Layout L = layout();
        if (PtInRect(&L.sidebarViewport, pt)) {
            const int end = std::min(sidebar_count(), L.sidebarFirst + L.sidebarVisible);
            for (int i = L.sidebarFirst; i < end; ++i) {
                if (PtInRect(&L.sidebarRows[i], pt)) {
                    return {picking ? Target::Type::Group : Target::Type::Version, i};
                }
            }
        }
        const auto& current_rows = rows();
        if (PtInRect(&L.contentViewport, pt)) {
            const int end = std::min(static_cast<int>(current_rows.size()),
                                     L.contentFirst + L.contentVisible);
            for (int i = L.contentFirst; i < end; ++i) {
                if (PtInRect(&L.compRows[static_cast<size_t>(i)], pt)) {
                    if (current_rows[static_cast<size_t>(i)] == library_picker &&
                        x < L.compChecks[i].right + L.px(10)) {
                        return {Target::Type::ToggleLibraries};
                    }
                    return {Target::Type::Component, i};
                }
            }
        }
        if (picking && PtInRect(&L.back, pt)) return {Target::Type::Back};
        if (picking && PtInRect(&L.groupToggle, pt)) return {Target::Type::ToggleGroup};
        if (PtInRect(&L.selectAll, pt))
            return {picking ? Target::Type::ToggleLibraries : Target::Type::SelectAll};
        if (PtInRect(&L.browse, pt)) return {Target::Type::Browse, 0};
        if (PtInRect(&L.primary, pt)) return {Target::Type::Primary, 0};
        if (PtInRect(&L.repair, pt)) return {Target::Type::Repair, 0};
        if (PtInRect(&L.uninstall, pt)) return {Target::Type::Uninstall, 0};
        if (PtInRect(&L.setDefault, pt)) return {Target::Type::SetDefault, 0};
        if (PtInRect(&L.pathField, pt)) return {Target::Type::EditPath, 0};
        return {Target::Type::None, 0};
    }

    std::vector<Target> focus_order() const {
        std::vector<Target> order;
        if (picking) order.push_back({Target::Type::Back});
        for (int i = 0; i < sidebar_count(); ++i) {
            order.push_back({picking ? Target::Type::Group : Target::Type::Version, i});
        }
        const auto& current_rows = rows();
        for (int i = 0; i < static_cast<int>(current_rows.size()); ++i) {
            order.push_back({Target::Type::Component, i});
            if (current_rows[static_cast<size_t>(i)] == library_picker) {
                order.push_back({Target::Type::ToggleLibraries});
            }
        }
        if (picking) order.push_back({Target::Type::ToggleGroup});
        order.push_back({picking ? Target::Type::ToggleLibraries : Target::Type::SelectAll});
        order.push_back({Target::Type::EditPath, 0});
        order.push_back({Target::Type::Browse, 0});
        order.push_back({Target::Type::SetDefault, 0});
        order.push_back({Target::Type::Repair, 0});
        order.push_back({Target::Type::Uninstall, 0});
        order.push_back({Target::Type::Primary, 0});
        return order;
    }

    void move_focus(bool backward) {
        const auto order = focus_order();
        if (order.empty()) return;
        int current = -1;
        for (size_t i = 0; i < order.size(); ++i) {
            if (order[i] == focus_target) {
                current = static_cast<int>(i);
                break;
            }
        }
        int next = 0;
        if (current < 0) {
            next = backward ? static_cast<int>(order.size()) - 1 : 0;
        } else {
            const int n = static_cast<int>(order.size());
            next = (current + (backward ? n - 1 : 1)) % n;
        }
        focus_target = order[static_cast<size_t>(next)];
        show_focus = true;
        ensure_focus_visible();
        if (focus_target.type == Target::Type::EditPath) {
            SetFocus(hEdit);
            SendMessageW(hEdit, EM_SETSEL, 0, -1);
        } else {
            SetFocus(hwnd);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    // ---- actions ----

    void select_version(int index) {
        if (index < 0 || index >= static_cast<int>(catalog.versions.size())) return;
        selected_version = index;
        content_scroll = 0;
        refresh_state(true);
        reset_progress_idle();
        update_idle_status();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void show_picker(bool open) {
        picking = open;
        const auto& overview = selected_version_ref().overview;
        const auto row = std::find(overview.begin(), overview.end(), library_picker);
        focus_target = open ? Target{Target::Type::Group, selected_group}
                            : Target{Target::Type::Component, static_cast<int>(row - overview.begin())};
        content_scroll = 0;
        if (!open) sidebar_scroll = 0;
        ensure_focus_visible();
        hover = {};
        SetFocus(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void toggle_selection(const std::vector<int>& members = {}) {
        const bool select = members.empty() ? std::find(ticks.begin(), ticks.end(), false) != ticks.end()
                                           : checked_count(members, ticks) != static_cast<int>(members.size());
        if (members.empty()) std::fill(ticks.begin(), ticks.end(), select);
        else for (int i : members) ticks[i] = select;
        include_dependencies(selected_version_ref(), ticks);
        reset_progress_idle();
        update_idle_status();
        if (!select && checked_count(members, ticks)) {
            status_text = L"Kept required libraries selected.";
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    bool resolve_edit_root(std::wstring& root) {
        const std::wstring raw = get_window_text_string(hEdit);
        std::wstring err;
        if (!normalize_root(raw, root, err)) {
            status_text = err;
            status_is_error = true;
            progress = 0.0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return false;
        }
        if (!validate_root_target(root, err)) {
            status_text = err;
            status_is_error = true;
            progress = 0.0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return false;
        }
        return true;
    }

    ProgressFn make_progress_callback() {
        return [this](int done, int total, const std::wstring& label) {
            progress = total > 0 ? static_cast<double>(done) / static_cast<double>(total)
                                 : 1.0;
            if (progress > 1.0) progress = 1.0;
            if (!label.empty()) status_text = label;
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
        };
    }

    void show_operation_error(const std::wstring& message) {
        refresh_state(true);
        status_text = L"Operation failed.";
        status_is_error = true;
        progress = 0.0;
        InvalidateRect(hwnd, nullptr, FALSE);
        MessageBoxW(hwnd, message.c_str(), L"Nife Installer", MB_OK | MB_ICONERROR);
    }

    void do_primary() {
        if (busy) return;
        std::wstring root;
        if (!resolve_edit_root(root)) return;
        refresh_state(false);
        const Version& version = selected_version_ref();
        const std::vector<bool> installed = comp_installed[static_cast<size_t>(selected_version)];
        const bool is_installed = version_installed[static_cast<size_t>(selected_version)];
        const int desired_count = static_cast<int>(
            std::count(ticks.begin(), ticks.end(), true));
        if (desired_count == 0) {
            status_text = is_installed ? L"Tick a component, or use Uninstall."
                                       : L"Select at least one component.";
            status_is_error = true;
            progress = 0.0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        if (is_installed && ticks == installed) {
            status_text = L"No changes to apply.";
            status_is_error = false;
            progress = 0.0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        const std::wstring default_before = default_version;
        const std::wstring version_id = version.id;
        busy = true;
        pressed = {};
        hover = {};
        progress = 0.0;
        status_is_error = false;
        status_text = is_installed ? L"Applying changes..." : L"Installing...";
        InvalidateRect(hwnd, nullptr, FALSE);
        UpdateWindow(hwnd);

        std::wstring err;
        const bool ok = apply_install(catalog, root, selected_version, ticks,
                                      make_progress_callback(), err);
        busy = false;
        if (!ok) {
            show_operation_error(err);
            return;
        }
        refresh_state(true);
        progress = 1.0;
        status_is_error = false;
        status_text = std::wstring(is_installed ? L"Modified Nife " : L"Installed Nife ") +
                      version_id + L".";
        if (default_before.empty() && default_version == version_id) {
            status_text += L" Set as default.";
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void do_repair() {
        if (busy) return;
        std::wstring root;
        if (!resolve_edit_root(root)) return;
        refresh_state(false);
        if (!selected_installed()) {
            status_text = L"Nife " + selected_version_ref().id + L" is not installed.";
            status_is_error = true;
            progress = 0.0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        const std::wstring version_id = selected_version_ref().id;
        busy = true;
        pressed = {};
        hover = {};
        progress = 0.0;
        status_is_error = false;
        status_text = L"Repairing Nife " + version_id + L"...";
        InvalidateRect(hwnd, nullptr, FALSE);
        UpdateWindow(hwnd);
        std::wstring err;
        const bool ok = apply_repair(catalog, root, selected_version,
                                     make_progress_callback(), err);
        busy = false;
        if (!ok) {
            show_operation_error(err);
            return;
        }
        refresh_state(true);
        progress = 1.0;
        status_is_error = false;
        status_text = L"Repaired Nife " + version_id + L".";
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void do_uninstall() {
        if (busy) return;
        std::wstring root;
        if (!resolve_edit_root(root)) return;
        refresh_state(false);
        if (!selected_installed()) {
            status_text = L"Nife " + selected_version_ref().id + L" is not installed.";
            status_is_error = true;
            progress = 0.0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        const std::wstring version_id = selected_version_ref().id;
        std::wstring prompt = L"Uninstall Nife " + version_id + L" from:\n" + root +
                              L"\n\nThis removes the release's files and installed markers";
        if (selected_is_default()) prompt += L", including the default compiler copy";
        prompt += L".";
        if (MessageBoxW(hwnd, prompt.c_str(), L"Uninstall Nife",
                        MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
            status_text = L"Uninstall cancelled.";
            status_is_error = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        busy = true;
        pressed = {};
        hover = {};
        progress = 0.0;
        status_is_error = false;
        status_text = L"Uninstalling Nife " + version_id + L"...";
        InvalidateRect(hwnd, nullptr, FALSE);
        UpdateWindow(hwnd);
        std::wstring err;
        const bool ok = apply_uninstall(catalog, root, selected_version, err);
        busy = false;
        if (!ok) {
            show_operation_error(err);
            return;
        }
        refresh_state(true);
        progress = 1.0;
        status_is_error = false;
        status_text = L"Uninstalled Nife " + version_id + L".";
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void do_set_default() {
        if (busy) return;
        std::wstring root;
        if (!resolve_edit_root(root)) return;
        refresh_state(false);
        const std::wstring version_id = selected_version_ref().id;
        if (!selected_installed() || !compiler_installed_selected()) {
            status_text = L"Install the compiler component first.";
            status_is_error = true;
            progress = 0.0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        if (selected_is_default()) {
            status_text = L"Nife " + version_id + L" is already the default.";
            status_is_error = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        busy = true;
        pressed = {};
        hover = {};
        progress = 0.0;
        status_is_error = false;
        status_text = L"Setting default version...";
        InvalidateRect(hwnd, nullptr, FALSE);
        UpdateWindow(hwnd);
        std::wstring err;
        const bool ok = apply_default(catalog, root, selected_version, err);
        busy = false;
        if (!ok) {
            show_operation_error(err);
            return;
        }
        refresh_state(true);
        progress = 1.0;
        status_is_error = false;
        status_text = L"Default version set to " + version_id + L".";
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void do_browse() {
        if (busy) return;
        std::wstring initial = root_abs;
        if (!initial.empty() && !path_is_dir(initial)) initial.clear();
        const std::wstring picked = pick_folder(hwnd, initial);
        if (picked.empty()) return;
        std::wstring abs, err;
        if (!normalize_root(picked, abs, err)) {
            status_text = err;
            status_is_error = true;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        updating_edit = true;
        SetWindowTextW(hEdit, abs.c_str());
        updating_edit = false;
        refresh_state(true);
        reset_progress_idle();
        update_idle_status();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void activate(const Target& target) {
        if (busy || !enabled_for(target)) return;
        switch (target.type) {
            case Target::Type::Version:
                select_version(target.index);
                break;
            case Target::Type::Component:
                if (rows()[target.index] == library_picker) show_picker(true);
                else toggle_selection({rows()[target.index]});
                break;
            case Target::Type::Group:
                selected_group = target.index;
                content_scroll = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
                break;
            case Target::Type::ToggleGroup:
                toggle_selection(rows());
                break;
            case Target::Type::ToggleLibraries:
                toggle_selection(selected_version_ref().libraries);
                break;
            case Target::Type::Back:
                show_picker(false);
                break;
            case Target::Type::SelectAll:
                toggle_selection();
                break;
            case Target::Type::Browse:
                do_browse();
                break;
            case Target::Type::Primary:
                do_primary();
                break;
            case Target::Type::Repair:
                do_repair();
                break;
            case Target::Type::Uninstall:
                do_uninstall();
                break;
            case Target::Type::SetDefault:
                do_set_default();
                break;
            default:
                break;
        }
    }

    void on_path_changed() {
        refresh_state(true);
        reset_progress_idle();
        update_idle_status();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void on_key_down(WPARAM key) {
        if (key == VK_ESCAPE) {
            close_if_idle();
            return;
        }
        if (busy) return;
        const auto type = focus_target.type;
        const bool picker_row = type == Target::Type::Component &&
                                rows()[focus_target.index] == library_picker;
        if (key == VK_SPACE || key == VK_RETURN) {
            if (key == VK_RETURN && !picking && !picker_row && type != Target::Type::ToggleLibraries)
                do_primary();
            else
                activate(focus_target);
            return;
        }
        if (key == VK_TAB) {
            move_focus((GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return;
        }
        if (key == VK_RIGHT && picker_row) {
            show_picker(true);
        } else if (key == VK_RIGHT && type == Target::Type::Group) {
            activate(focus_target);
            focus_target = {Target::Type::Component, 0};
        } else if (key == VK_LEFT && picking) {
            focus_target = {Target::Type::Group, selected_group};
        } else if (key == VK_UP || key == VK_DOWN) {
            const int direction = key == VK_DOWN ? 1 : -1;
            if (type != Target::Type::Component && type != Target::Type::Version &&
                type != Target::Type::Group) return;
            const Target next{type, focus_target.index + direction};
            if (!enabled_for(next)) return;
            focus_target = next;
            if (type == Target::Type::Group) activate(next);
        } else {
            return;
        }
        show_focus = true;
        ensure_focus_visible();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void close_if_idle() {
        if (busy) return;
        if (picking) show_picker(false);
        else PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }

    // ---- painting ----

    void fill_rect(HDC dc, const RECT& r, COLORREF color) {
        HBRUSH b = brush(color);
        FillRect(dc, &r, b);
    }

    void fill_round(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border,
                    int border_width = 1) {
        HBRUSH b = brush(fill);
        HPEN pen = border == CLR_NONE_VALUE ? reinterpret_cast<HPEN>(GetStockObject(NULL_PEN))
                                            : CreatePen(PS_SOLID, std::max(1, border_width), border);
        HGDIOBJ old_brush = SelectObject(dc, b);
        HGDIOBJ old_pen = SelectObject(dc, pen);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
        SelectObject(dc, old_brush);
        SelectObject(dc, old_pen);
        if (border != CLR_NONE_VALUE) DeleteObject(pen);
    }

    void outline_round(HDC dc, const RECT& r, int radius, COLORREF color, int width) {
        HPEN pen = CreatePen(PS_SOLID, std::max(1, width), color);
        HGDIOBJ old_pen = SelectObject(dc, pen);
        HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
        SelectObject(dc, old_brush);
        SelectObject(dc, old_pen);
        DeleteObject(pen);
    }

    void gradient_rect(HDC dc, const RECT& r, COLORREF from, COLORREF to) {
        const int width = r.right - r.left;
        if (width <= 0) return;
        const int bands = std::min(160, width);
        for (int i = 0; i < bands; ++i) {
            const double t = bands > 1 ? static_cast<double>(i) / (bands - 1) : 0.0;
            const int x0 = r.left + width * i / bands;
            const int x1 = r.left + width * (i + 1) / bands;
            const int rr = static_cast<int>(GetRValue(from) +
                                            (GetRValue(to) - GetRValue(from)) * t);
            const int gg = static_cast<int>(GetGValue(from) +
                                            (GetGValue(to) - GetGValue(from)) * t);
            const int bb = static_cast<int>(GetBValue(from) +
                                            (GetBValue(to) - GetBValue(from)) * t);
            RECT band{x0, r.top, x1, r.bottom};
            fill_rect(dc, band, RGB(rr, gg, bb));
        }
    }

    int text_width(HDC dc, const std::wstring& text, HFONT font) {
        HGDIOBJ old = SelectObject(dc, font);
        SIZE size{};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
        SelectObject(dc, old);
        return size.cx;
    }

    void draw_text(HDC dc, const std::wstring& text, const RECT& r, HFONT font,
                   COLORREF color,
                   UINT flags = DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS) {
        HGDIOBJ old = SelectObject(dc, font);
        SetTextColor(dc, color);
        SetBkMode(dc, TRANSPARENT);
        RECT copy = r;
        DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &copy,
                  flags | DT_NOPREFIX);
        SelectObject(dc, old);
    }

    int pill_width(HDC dc, const std::wstring& text, HFONT font) const {
        HGDIOBJ old = SelectObject(dc, font);
        SIZE size{};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
        SelectObject(dc, old);
        return size.cx + static_cast<int>(std::lround(16.0 * scale));
    }

    int draw_pill(HDC dc, int x, int y, const std::wstring& text, HFONT font,
                  COLORREF bg, COLORREF fg, bool outline = false) {
        const int h = static_cast<int>(std::lround(20 * scale));
        const int w = pill_width(dc, text, font);
        RECT r{x, y, x + w, y + h};
        fill_round(dc, r, h / 2, bg, outline ? kButtonBorder : CLR_NONE_VALUE);
        draw_text(dc, text, r, font, fg,
                  DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        return w;
    }

    void draw_checkbox(HDC dc, const RECT& box, int state, bool hovered, bool enabled) {
        // state: 0 unchecked, 1 checked, 2 mixed
        const bool active = state != 0;
        const COLORREF fill = !enabled ? kButtonDisabled : (active ? kAccent : kInputBg);
        const COLORREF border = !enabled ? kButtonDisabledBorder
                                         : (active ? kAccent : (hovered ? kTextSecondary : kInputBorder));
        fill_round(dc, box, static_cast<int>(std::lround(5.0 * scale)), fill, border, 1);
        const int w = box.right - box.left;
        const int h = box.bottom - box.top;
        if (state == 1 || state == 2) {
            HPEN pen = CreatePen(PS_SOLID, std::max(2, static_cast<int>(std::lround(2.0 * scale))),
                                 kButtonTextDark);
            HGDIOBJ old_pen = SelectObject(dc, pen);
            if (state == 1) {
                POINT pts[3] = {
                    {box.left + static_cast<int>(std::lround(w * 0.25)),
                     box.top + static_cast<int>(std::lround(h * 0.53))},
                    {box.left + static_cast<int>(std::lround(w * 0.43)),
                     box.top + static_cast<int>(std::lround(h * 0.71))},
                    {box.left + static_cast<int>(std::lround(w * 0.77)),
                     box.top + static_cast<int>(std::lround(h * 0.31))},
                };
                Polyline(dc, pts, 3);
            } else {
                const int y = box.top + h / 2;
                MoveToEx(dc, box.left + static_cast<int>(std::lround(w * 0.27)), y, nullptr);
                LineTo(dc, box.left + static_cast<int>(std::lround(w * 0.73)), y);
            }
            SelectObject(dc, old_pen);
            DeleteObject(pen);
        }
    }

    void draw_button(HDC dc, const RECT& r, const std::wstring& label,
                     const Target& target, const Layout& L, int style) {
        // style 0: primary, 1: secondary, 2: danger
        const bool enabled = enabled_for(target);
        const bool hov = enabled && hover == target;
        const bool press = enabled && pressed == target && hover == target;
        const int radius = L.px(8);
        COLORREF fill = kButton;
        COLORREF border = kButtonBorder;
        COLORREF text_color = enabled ? kText : kTextDisabled;
        if (!enabled) {
            fill = kButtonDisabled;
            border = kButtonDisabledBorder;
            text_color = kTextDisabled;
        } else if (style == 0) {
            fill = press ? kAccentPressed : (hov ? kAccentHover : kAccent);
            border = CLR_NONE_VALUE;
            text_color = kButtonTextDark;
        } else if (style == 2) {
            fill = press ? kDangerBgPressed : (hov ? kDangerBgHover : kButton);
            border = kDangerBorder;
            text_color = hov ? kDangerHover : kDanger;
        } else {
            fill = press ? kButtonPressed : (hov ? kButtonHover : kButton);
            border = hov ? kButtonBorderHover : kButtonBorder;
        }
        fill_round(dc, r, radius, fill, border, 1);
        if (show_focus && focus_target == target && enabled) {
            RECT inner = r;
            InflateRect(&inner, -L.px(2), -L.px(2));
            outline_round(dc, inner, std::max(1, radius - L.px(2)),
                          style == 0 ? kText : kAccent, std::max(1, L.px(2)));
        }
        draw_text(dc, label, r, fonts.button, text_color,
                  DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }

    void draw_toggle(HDC dc, const Layout& L, const RECT& r, Target target,
                     int state, const std::wstring& label) {
        const bool hov = enabled_for(target) && hover == target;
        if (hov) fill_round(dc, r, L.px(6), pressed == target ? kCardPressed : kCardHover,
                            kCardBorder);
        RECT box{r.left + L.px(6), r.top + L.px(4), r.left + L.px(24), r.bottom - L.px(4)};
        draw_checkbox(dc, box, state, hov, !busy);
        draw_text(dc, label, {box.right + L.px(8), r.top, r.right, r.bottom},
                  fonts.hint, hov ? kText : kTextSecondary);
        if (show_focus && focus_target == target)
            outline_round(dc, r, L.px(6), kAccent, std::max(1, L.px(2)));
    }

    void draw_scrollbar(HDC dc, const Layout& L, const RECT& track,
                        int total, int visible, int first) {
        if (total <= visible || visible <= 0) return;
        const int track_h = track.bottom - track.top;
        if (track_h <= 0) return;
        fill_round(dc, track, L.px(2), kBorderSoft, CLR_NONE_VALUE);
        const int thumb_h = std::min(track_h, std::max(L.px(20),
            static_cast<int>(std::lround(static_cast<double>(track_h) * visible / total))));
        const int range = std::max(1, total - visible);
        const int thumb_y = track.top +
            (track_h - thumb_h) * std::clamp(first, 0, range) / range;
        RECT thumb{track.left, thumb_y, track.right, thumb_y + thumb_h};
        fill_round(dc, thumb, L.px(2), kTextMuted, CLR_NONE_VALUE);
    }

    void paint(HDC dc, int w, int h) {
        const Layout L = layout();
        fill_rect(dc, {0, 0, w, h}, kMain);
        fill_rect(dc, L.sidebar, kSidebar);
        const RECT sidebarEdge{L.sidebar.right - 1, 0, L.sidebar.right, h};
        fill_rect(dc, sidebarEdge, kBorderSoft);
        gradient_rect(dc, {0, 0, w, L.px(3)}, kAccent, kAccent2);

        // Sidebar brand.
        if (brandIcon) {
            DrawIconEx(dc, L.brandIcon.left, L.brandIcon.top, brandIcon,
                       L.brandIcon.right - L.brandIcon.left,
                       L.brandIcon.bottom - L.brandIcon.top, 0, nullptr, DI_NORMAL);
        }
        draw_text(dc, L"nife", {L.px(68), L.px(23), L.px(232), L.px(50)}, fonts.brand,
                  kText);
        draw_text(dc, L"INSTALLER", {L.px(69), L.px(49), L.px(232), L.px(63)},
                  fonts.eyebrow, kTextMuted);

        const Version& version = selected_version_ref();
        draw_text(dc, picking ? L"CATEGORIES" : L"RELEASES", L.releasesLabel, fonts.eyebrow, kTextMuted);

        const int sidebarEnd = std::min(sidebar_count(),
                                        L.sidebarFirst + L.sidebarVisible);
        for (int i = L.sidebarFirst; i < sidebarEnd; ++i) {
            const RECT r = L.sidebarRows[i];
            const Target target{picking ? Target::Type::Group : Target::Type::Version, i};
            const bool selected = i == (picking ? selected_group : selected_version);
            const bool enabled = enabled_for(target);
            const bool hov = enabled && hover == target;
            const bool press = enabled && pressed == target && hover == target;
            COLORREF fill = kSidebarItem;
            COLORREF border = kSidebarBorder;
            if (selected) border = kSidebarSelectedBorder;
            if (press) {
                fill = kSidebarPressed;
            } else if (selected) {
                fill = kSidebarSelected;
            } else if (hov) {
                fill = kSidebarHover;
            }
            fill_round(dc, r, L.px(8), fill, border, 1);
            if (selected) {
                RECT bar{r.left, r.top + L.px(12), r.left + L.px(3), r.bottom - L.px(12)};
                fill_rect(dc, bar, kAccent);
            }
            if (show_focus && focus_target == target) {
                RECT ring = r;
                InflateRect(&ring, -L.px(1), -L.px(1));
                outline_round(dc, ring, L.px(7), kAccent, std::max(1, L.px(2)));
            }

            if (picking) {
                const auto& group = version.groups[i];
                draw_text(dc, group.name, {r.left + L.px(16), r.top, r.right - L.px(56), r.bottom},
                          fonts.component, selected ? kText : kTextSecondary);
                draw_text(dc, selection_count(group.members),
                          {r.right - L.px(56), r.top, r.right - L.px(16), r.bottom},
                          fonts.hint, selected ? kAccent : kTextMuted,
                          DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
                continue;
            }
            const Version& version = catalog.versions[static_cast<size_t>(i)];
            RECT title_rect{r.left + L.px(16), r.top + L.px(L.denseSidebar ? 4 : 8),
                            r.right - L.px(12), r.top + L.px(L.denseSidebar ? 25 : 32)};
            if (version.latest) {
                const int pw = pill_width(dc, L"Latest", fonts.badge);
                draw_pill(dc, r.right - L.px(12) - pw, r.top + L.px(L.denseSidebar ? 4 : 10),
                          L"Latest", fonts.badge, kLatestBg, kLatestFg);
                title_rect.right = r.right - L.px(12) - pw - L.px(6);
            }
            draw_text(dc, version.id, title_rect, fonts.version, kText);

            int x = r.left + L.px(16);
            const int badge_y = r.top + L.px(
                L.ultraDenseSidebar ? 26 : (L.denseSidebar ? 28 : 37));
            const bool is_def = !default_version.empty() && default_version == version.id;
            const bool is_inst = version_installed[static_cast<size_t>(i)];
            if (is_def) {
                const int pw = pill_width(dc, L"Default", fonts.badge);
                if (x + pw <= r.right - L.px(12)) {
                    draw_pill(dc, x, badge_y, L"Default", fonts.badge, kAmberBg, kAmber);
                    x += pw + L.px(5);
                }
            }
            if (is_inst) {
                const int pw = pill_width(dc, L"Installed", fonts.badge);
                if (x + pw <= r.right - L.px(12)) {
                    draw_pill(dc, x, badge_y, L"Installed", fonts.badge, kGreenBg, kGreen);
                    x += pw + L.px(5);
                }
            } else {
                RECT badge_rect{x, badge_y, r.right - L.px(12), badge_y + L.px(20)};
                draw_text(dc, L"Not installed", badge_rect, fonts.hint, kTextMuted);
            }
        }

        draw_scrollbar(dc, L, L.sidebarScrollTrack, sidebar_count(),
                       L.sidebarVisible, L.sidebarFirst);

        fill_rect(dc, L.sidebarFooterLine, kBorderSoft);
        draw_text(dc, L"Offline installer", L.sidebarFooterTitle, fonts.hint,
                  kTextSecondary);
        draw_text(dc, L"All components are embedded.", L.sidebarFooterSub, fonts.hint,
                  kTextMuted);

        // Main header.
        const bool is_installed = selected_installed();
        const bool is_default = selected_is_default();
        draw_text(dc, L"NIFE TOOLCHAIN", L.eyebrow, fonts.eyebrow, kAccent);

        {
            std::vector<std::pair<std::wstring, int>> badges;
            if (is_default) badges.emplace_back(L"Default", 1);
            if (is_installed) badges.emplace_back(L"Installed", 2);
            if (!is_installed) badges.emplace_back(L"Not installed", 3);
            int total_width = 0;
            std::vector<int> widths;
            for (const auto& badge : badges) {
                const HFONT font = fonts.badge;
                int wdt = 0;
                if (badge.second == 3) {
                    wdt = text_width(dc, badge.first, font) + L.px(18);
                } else {
                    wdt = pill_width(dc, badge.first, font);
                }
                widths.push_back(wdt);
                total_width += wdt;
            }
            total_width += static_cast<int>(badges.size() > 1 ? (badges.size() - 1) * L.px(8) : 0);
            int bx = L.contentRight - total_width;
            const int by = L.px(49);
            for (size_t bi = 0; bi < badges.size(); ++bi) {
                if (badges[bi].second == 1) {
                    draw_pill(dc, bx, by, badges[bi].first, fonts.badge, kAmberBg, kAmber);
                } else if (badges[bi].second == 2) {
                    draw_pill(dc, bx, by, badges[bi].first, fonts.badge, kGreenBg, kGreen);
                } else {
                    RECT r{bx, by, bx + widths[bi], by + L.px(20)};
                    fill_round(dc, r, L.px(10), kNeutralPillBg, kButtonBorder, 1);
                    draw_text(dc, badges[bi].first, r, fonts.badge, kTextSecondary,
                              DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                }
                bx += widths[bi] + L.px(8);
            }
        }

        draw_text(dc, picking ? L"Libraries" : L"Nife " + version.id, L.heading, fonts.heading, kText);
        std::wstring subtitle =
            is_installed
                ? L"Installed. Tick new components to add and untick installed components to remove."
                : L"Not installed yet. Choose the components to add under the install location below.";
        if (picking) {
            draw_button(dc, L.back, L"< Components", {Target::Type::Back}, L, 1);
            subtitle = L"Nife " + version.id + L"   /   " + selection_count(version.libraries) +
                       L" libraries selected. Required libraries stay selected automatically.";
        }
        draw_text(dc, subtitle, L.subtitle, fonts.subtitle, kTextSecondary);

        // Components header and select-all.
        draw_text(dc, picking ? version.groups[selected_group].name : L"Components",
                  L.componentsLabel, fonts.section, kText);
        const auto& current_rows = rows();
        const int library_state = check_state(checked_count(version.libraries, ticks), version.libraries.size());
        if (picking) {
            draw_toggle(dc, L, L.groupToggle, {Target::Type::ToggleGroup},
                        check_state(checked_count(current_rows, ticks), current_rows.size()), L"This group");
            draw_toggle(dc, L, L.selectAll, {Target::Type::ToggleLibraries}, library_state, L"All libraries");
        } else {
            draw_toggle(dc, L, L.selectAll, {Target::Type::SelectAll},
                        check_state(std::count(ticks.begin(), ticks.end(), true), ticks.size()), L"Select all");
        }

        // Component rows.
        const int reserved_status = std::max(
            pill_width(dc, L"Installed", fonts.badge),
            text_width(dc, L"Not installed", fonts.hint));
        const auto& installed_ticks = comp_installed[selected_version];
        const int compEnd = std::min(static_cast<int>(current_rows.size()),
                                     L.contentFirst + L.contentVisible);
        for (int i = L.contentFirst; i < compEnd; ++i) {
            const RECT r = L.compRows[static_cast<size_t>(i)];
            const int index = current_rows[static_cast<size_t>(i)];
            const bool summary = index == library_picker;
            const Target toggle{Target::Type::ToggleLibraries};
            const Target target{Target::Type::Component, i};
            const bool enabled = enabled_for(target);
            const bool hov = enabled && (hover == target || (summary && hover == toggle));
            const bool press = hov && pressed == hover;
            const int state = summary ? library_state : (ticks[index] ? 1 : 0);
            const int installed = summary ? checked_count(version.libraries, installed_ticks)
                                          : static_cast<int>(installed_ticks[index]);
            fill_round(dc, r, L.px(8), press ? kCardPressed : (hov ? kCardHover : kCard),
                       hov ? kCardBorder : kBorderSoft, 1);
            if (show_focus && focus_target == target) {
                RECT ring = r;
                InflateRect(&ring, -L.px(1), -L.px(1));
                outline_round(dc, ring, L.px(7), kAccent, std::max(1, L.px(2)));
            }
            draw_checkbox(dc, L.compChecks[i], state, hov, enabled);
            if (summary && show_focus && focus_target == toggle) {
                RECT ring = L.compChecks[i];
                InflateRect(&ring, L.px(4), L.px(4));
                outline_round(dc, ring, L.px(6), kAccent, L.px(2));
            }

            std::uint64_t size = 0;
            if (summary) {
                for (int member : version.libraries)
                    if (ticks[member]) size += version.components[member].size;
            } else {
                size = version.components[index].size;
            }
            const std::wstring size_text = format_size(size);
            const int size_w = text_width(dc, size_text, fonts.hint) + L.px(4);
            RECT size_rect{r.right - L.px(16) - size_w, r.top, r.right - L.px(16), r.bottom};
            draw_text(dc, size_text, size_rect, fonts.hint, kTextMuted,
                      DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

            const int status_right = size_rect.left - L.px(16);
            const int status_left = status_right - reserved_status;
            if (installed) {
                const bool partial = summary && static_cast<size_t>(installed) < version.libraries.size();
                const std::wstring label = partial ? L"Partial" : L"Installed";
                const int pw = pill_width(dc, label, fonts.badge);
                draw_pill(dc, status_right - pw, (r.top + r.bottom) / 2 - L.px(10),
                          label, fonts.badge, partial ? kAmberBg : kGreenBg, partial ? kAmber : kGreen);
            } else {
                RECT status_rect{status_left, r.top, status_right, r.bottom};
                draw_text(dc, L"Not installed", status_rect, fonts.hint, kTextMuted,
                          DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            }

            const int text_left = r.left + L.px(50);
            const int text_right = status_left - L.px(14);
            const int top = r.top - L.px(picking ? 4 : 0);
            RECT name_rect{text_left, top + L.px(8), text_right, top + L.px(29)};
            RECT desc_rect{text_left, top + L.px(28), text_right, top + L.px(48)};
            if (summary) {
                draw_text(dc, L"Standard libraries", name_rect, fonts.component, kText);
                draw_text(dc, selection_count(version.libraries) + L" modules selected",
                          desc_rect, fonts.desc, kTextSecondary);
                draw_button(dc, {text_right - L.px(166), r.top + L.px(11), text_right, r.bottom - L.px(11)},
                            L"Choose libraries  >", target, L, 1);
                continue;
            }
            const Component& comp = version.components[index];
            draw_text(dc, comp.name, name_rect, fonts.component, kText);
            draw_text(dc, comp.description, desc_rect, fonts.desc, kTextSecondary);
            if (!comp.dependencies.empty()) {
                std::vector<std::wstring> deps;
                for (int dep : comp.dependencies) deps.push_back(version.components[dep].name);
                draw_text(dc, L"Requires " + join_strings(deps, L", "), name_rect, fonts.hint, kAmber,
                          DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
            }
        }
        draw_scrollbar(dc, L, L.contentScrollTrack,
                       static_cast<int>(current_rows.size()),
                       L.contentVisible, L.contentFirst);

        // Install location.
        draw_text(dc, L"Install location", L.pathLabel, fonts.section, kText);
        {
            const bool edit_focused = GetFocus() == hEdit;
            fill_round(dc, L.pathField, L.px(8), kInputBg,
                       edit_focused ? kAccent : kInputBorder,
                       edit_focused ? std::max(2, L.px(2)) : 1);
        }
        {
            const Target target{Target::Type::Browse, 0};
            draw_button(dc, L.browse, L"Browse...", target, L, 1);
        }
        draw_text(dc,
                  L"Set default copies nifec.exe to <root>\\bin and adds it to your user PATH.",
                  L.hint, fonts.hint, kTextMuted);

        // Bottom bar.
        fill_rect(dc, L.sep, kBorderSoft);
        draw_text(dc, status_text, L.status, fonts.hint,
                  status_is_error ? kDanger : kTextSecondary);
        {
            const int radius = std::max(1, L.px(2));
            fill_round(dc, L.progress, radius, kProgressTrack, CLR_NONE_VALUE);
            const double clamped = std::clamp(progress, 0.0, 1.0);
            if (clamped > 0.0) {
                RECT fill = L.progress;
                const int pw = L.progress.right - L.progress.left;
                fill.right = fill.left + std::max(static_cast<int>(std::lround(radius * 2)),
                                                  static_cast<int>(std::lround(pw * clamped)));
                fill_round(dc, fill, radius, kAccent, CLR_NONE_VALUE);
            }
        }

        draw_button(dc, L.setDefault, L"Set default", {Target::Type::SetDefault, 0}, L, 1);
        draw_button(dc, L.repair, L"Repair", {Target::Type::Repair, 0}, L, 1);
        draw_button(dc, L.uninstall, L"Uninstall", {Target::Type::Uninstall, 0}, L, 2);
        draw_button(dc, L.primary, is_installed ? L"Modify" : L"Install",
                    {Target::Type::Primary, 0}, L, 0);
    }

    void on_paint() {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        if (!dc) return;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w > 0 && h > 0) {
            if (!memDC) memDC = CreateCompatibleDC(dc);
            if (memDC) {
                if (!memBmp || bufW != w || bufH != h) {
                    if (memBmp) {
                        SelectObject(memDC, memOldBmp);
                        DeleteObject(memBmp);
                    }
                    memBmp = CreateCompatibleBitmap(dc, w, h);
                    memOldBmp = static_cast<HBITMAP>(SelectObject(memDC, memBmp));
                    bufW = w;
                    bufH = h;
                }
                if (memBmp) {
                    paint(memDC, w, h);
                    BitBlt(dc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
                }
            }
        }
        EndPaint(hwnd, &ps);
    }

    // ---- window messages ----

    bool on_create() {
        dpi = query_dpi(hwnd);
        scale = static_cast<double>(dpi) / 96.0;
        create_fonts();
        load_window_icons();
        load_brand_icon();

        hEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                0, 0, 10, 10, hwnd,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_EDIT_PATH)),
                                hInst, nullptr);
        if (!hEdit) return false;
        SendMessageW(hEdit, WM_SETFONT, reinterpret_cast<WPARAM>(fonts.edit), TRUE);
        old_edit_proc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            hEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&edit_subclass_proc)));
        SetWindowLongPtrW(hEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

        selected_version = 0;
        const std::wstring initial_root = default_install_root();
        updating_edit = true;
        SetWindowTextW(hEdit, initial_root.c_str());
        updating_edit = false;
        layout_edit();
        refresh_state(true);
        reset_progress_idle();
        update_idle_status();
        focus_target = {Target::Type::Primary, 0};
        show_focus = false;
        return true;
    }

    void on_dpi_changed(WPARAM wParam, LPARAM lParam) {
        dpi = LOWORD(wParam) ? LOWORD(wParam) : query_dpi(hwnd);
        scale = static_cast<double>(dpi) / 96.0;
        create_fonts();
        if (hEdit) {
            SendMessageW(hEdit, WM_SETFONT, reinterpret_cast<WPARAM>(fonts.edit), TRUE);
        }
        load_brand_icon();
        if (lParam) {
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        layout_edit();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_CREATE:
                return on_create() ? 0 : -1;
            case WM_SIZE:
                layout_edit();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_DPICHANGED:
                on_dpi_changed(wp, lp);
                return 0;
            case WM_PAINT:
                on_paint();
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_CTLCOLOREDIT:
                if (reinterpret_cast<HWND>(lp) == hEdit) {
                    HDC dc = reinterpret_cast<HDC>(wp);
                    SetTextColor(dc, kText);
                    SetBkColor(dc, kInputBg);
                    return reinterpret_cast<LRESULT>(brush(kInputBg));
                }
                break;
            case WM_COMMAND:
                if (LOWORD(wp) == ID_EDIT_PATH && hEdit &&
                    reinterpret_cast<HWND>(lp) == hEdit) {
                    const WORD code = HIWORD(wp);
                    if (code == EN_CHANGE && !updating_edit) {
                        on_path_changed();
                    } else if (code == EN_SETFOCUS) {
                        focus_target = {Target::Type::EditPath, 0};
                        InvalidateRect(hwnd, nullptr, FALSE);
                    } else if (code == EN_KILLFOCUS) {
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                }
                break;
            case WM_MOUSEMOVE: {
                if (!hover_tracking) {
                    TRACKMOUSEEVENT tme{};
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd;
                    TrackMouseEvent(&tme);
                    hover_tracking = true;
                }
                const int x = GET_X_LPARAM(lp);
                const int y = GET_Y_LPARAM(lp);
                const Target target = hit_test(x, y);
                if (target != hover) {
                    hover = target;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                if (GetCapture() == hwnd && pressed.type != Target::Type::None) {
                    if (pressed.type == Target::Type::Component ||
                        pressed.type == Target::Type::Version) {
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                }
                return 0;
            }
            case WM_MOUSELEAVE:
                hover_tracking = false;
                if (hover != Target{}) {
                    hover = {};
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONDOWN: {
                const int x = GET_X_LPARAM(lp);
                const int y = GET_Y_LPARAM(lp);
                const Target target = hit_test(x, y);
                if (target.type == Target::Type::EditPath) {
                    SetFocus(hEdit);
                    return 0;
                }
                SetFocus(hwnd);
                focus_target = target;
                show_focus = false;
                if (target.type != Target::Type::None && enabled_for(target)) {
                    pressed = target;
                    SetCapture(hwnd);
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                } else {
                    pressed = {};
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            case WM_LBUTTONUP: {
                if (pressed.type == Target::Type::None) return 0;
                const Target target = pressed;
                pressed = {};
                if (GetCapture() == hwnd) ReleaseCapture();
                const int x = GET_X_LPARAM(lp);
                const int y = GET_Y_LPARAM(lp);
                const Target up = hit_test(x, y);
                InvalidateRect(hwnd, nullptr, FALSE);
                if (up == target && enabled_for(target)) activate(target);
                return 0;
            }
            case WM_CAPTURECHANGED:
                if (pressed.type != Target::Type::None) {
                    pressed = {};
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_SETCURSOR:
                if (LOWORD(lp) == HTCLIENT) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ScreenToClient(hwnd, &pt);
                    const Target target = hit_test(pt.x, pt.y);
                    const bool clickable = target.type != Target::Type::None &&
                                           target.type != Target::Type::EditPath &&
                                           enabled_for(target);
                    SetCursor(LoadCursorW(nullptr, clickable ? IDC_HAND : IDC_ARROW));
                    return TRUE;
                }
                break;
            case WM_MOUSEWHEEL: {
                if (busy) return 0;
                const int wheel = static_cast<short>(HIWORD(wp));
                if (wheel == 0) return 0;
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &pt);
                const Layout L = layout();
                const int delta = wheel > 0 ? -3 : 3;
                if (PtInRect(&L.sidebar, pt)) {
                    scroll_list(sidebar_scroll, sidebar_count(), L.sidebarVisible, delta);
                } else if (PtInRect(&L.contentViewport, pt)) {
                    scroll_list(content_scroll, static_cast<int>(rows().size()),
                                L.contentVisible, delta);
                } else {
                    return 0;
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            case WM_KEYDOWN:
                on_key_down(wp);
                return 0;
            case WM_APP_PRIMARY:
                do_primary();
                return 0;
            case WM_APP_ESCAPE:
                close_if_idle();
                return 0;
            case WM_APP_TAB:
                focus_target = {Target::Type::EditPath, 0};
                move_focus(wp != 0);
                return 0;
            case WM_CLOSE:
                if (busy) return 0;
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                cleanup_resources();
                PostQuitMessage(0);
                return 0;
            case WM_NCDESTROY:
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                break;
            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT CALLBACK edit_subclass(HWND edit, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_KEYDOWN) {
            if (wp == VK_RETURN) {
                PostMessageW(hwnd, WM_APP_PRIMARY, 0, 0);
                return 0;
            }
            if (wp == VK_ESCAPE) {
                PostMessageW(hwnd, WM_APP_ESCAPE, 0, 0);
                return 0;
            }
            if (wp == VK_TAB) {
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                PostMessageW(hwnd, WM_APP_TAB, shift ? 1 : 0, 0);
                return 0;
            }
        }
        return CallWindowProcW(old_edit_proc, edit, msg, wp, lp);
    }

    static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        Gui* gui = nullptr;
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            gui = static_cast<Gui*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(gui));
            if (gui) gui->hwnd = hwnd;
        } else {
            gui = reinterpret_cast<Gui*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (!gui) return DefWindowProcW(hwnd, msg, wp, lp);
        try {
            return gui->handle(msg, wp, lp);
        } catch (...) {
            if (msg == WM_PAINT || msg == WM_ERASEBKGND) return 0;
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }
};

LRESULT CALLBACK edit_subclass_proc(HWND edit, UINT msg, WPARAM wp, LPARAM lp) {
    Gui* gui = reinterpret_cast<Gui*>(GetWindowLongPtrW(edit, GWLP_USERDATA));
    if (!gui) return DefWindowProcW(edit, msg, wp, lp);
    return gui->edit_subclass(edit, msg, wp, lp);
}

int run_gui(HINSTANCE hInst) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int result = 0;
    {
        Gui gui(hInst);
        if (!gui.create()) {
            MessageBoxW(nullptr, L"Could not create the Nife Installer window.",
                        L"Nife Installer", MB_OK | MB_ICONERROR);
            if (SUCCEEDED(com)) CoUninitialize();
            return 1;
        }
        MSG msg{};
        BOOL ret = 0;
        while ((ret = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (ret < 0) result = 1;
        else result = static_cast<int>(msg.wParam);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* raw = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    if (raw) {
        for (int i = 1; i < argc; ++i) args.emplace_back(raw[i]);
        LocalFree(raw);
    }
    try {
        if (args.empty()) return run_gui(hInst);
        return run_cli(args);
    } catch (const std::exception& exc) {
        err_line(std::wstring(L"error: ") + utf8_to_wide(exc.what()));
        return 1;
    } catch (...) {
        err_line(L"error: unexpected failure.");
        return 1;
    }
}
