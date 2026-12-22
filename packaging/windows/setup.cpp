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
#ifndef NIFE_MANAGER_VERSION
#define NIFE_MANAGER_VERSION L"0.0.0"
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlguid.h>
#include <objbase.h>
#include <commctrl.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr int IDR_MANAGER = 100;
constexpr int IDI_APP = 1;
constexpr wchar_t kAppName[] = L"Nife Installation Manager";
constexpr wchar_t kUninstallKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\NifeInstallationManager";
constexpr wchar_t kWindowClass[] = L"NifeInstallationManagerSetupWindow";
constexpr wchar_t kMarkerName[] = L".install-mode";
constexpr wchar_t kManagerExeName[] = L"NifeInstallationManager.exe";
constexpr const wchar_t* kPayloadNames[] = {
    kManagerExeName, L"NifeManagerHost.exe", L"manager.nwap", L"nifeinstall.dll",
    L"nifeweb.dll", L"WebView2Loader.dll", L"WebView2-LICENSE.txt",
};
constexpr wchar_t kUninstallerExeName[] = L"Uninstall.exe";
constexpr wchar_t kShortcutName[] = L"Nife Installation Manager.lnk";

constexpr UINT WM_APP_PROGRESS = WM_APP + 1;
constexpr UINT WM_APP_DONE = WM_APP + 2;

constexpr int IDC_TITLE = 1001;
constexpr int IDC_EXPLAIN = 1002;
constexpr int IDC_RADIO_USER = 1003;
constexpr int IDC_RADIO_ALL = 1004;
constexpr int IDC_NOTE_USER = 1005;
constexpr int IDC_NOTE_ALL = 1006;
constexpr int IDC_LOC_LABEL = 1007;
constexpr int IDC_LOCATION = 1008;
constexpr int IDC_STATUS = 1009;
constexpr int IDC_PROGRESS = 1010;
constexpr int IDC_LAUNCH = 1011;
constexpr int IDC_PRIMARY = 1012;
constexpr int IDC_CANCEL = 1013;

enum class Mode { Unset, User, All };
enum class Page { InstallOptions, UninstallConfirm, Progress, InstallDone, UninstallDone, Failed };

struct Options {
    bool silent = false;
    bool allUsers = false;
    bool noLaunch = false;
    bool uninstall = false;
    bool elevated = false;
    bool help = false;
    bool version = false;
    bool hasInstallDir = false;
    bool hasTarget = false;
    std::wstring installDir;
    std::wstring target;
    Mode mode = Mode::Unset;
};

std::wstring trim_ws(const std::wstring& value) {
    size_t first = 0;
    while (first < value.size() &&
           (value[first] == L' ' || value[first] == L'\t' ||
            value[first] == L'\r' || value[first] == L'\n')) {
        ++first;
    }
    size_t last = value.size();
    while (last > first &&
           (value[last - 1] == L' ' || value[last - 1] == L'\t' ||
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

bool iequals(const std::wstring& a, const std::wstring& b) {
    return lower_ascii(a) == lower_ascii(b);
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

std::wstring hresult_text(HRESULT hr) {
    wchar_t buffer[32] = {};
    std::swprintf(buffer, 32, L"0x%08lX", static_cast<unsigned long>(hr));
    return buffer;
}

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
        const DWORD chunk = remaining > (1u << 20)
                                ? (1u << 20)
                                : static_cast<DWORD>(remaining);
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

bool get_env(const wchar_t* name, std::wstring& out) {
    const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
    if (need == 0) return false;
    std::vector<wchar_t> buffer(need);
    const DWORD got = GetEnvironmentVariableW(name, buffer.data(), need);
    if (got == 0 || got >= need) return false;
    out.assign(buffer.data(), got);
    return true;
}

bool known_folder(int csidl, std::wstring& out) {
    wchar_t buffer[MAX_PATH + 2] = {};
    if (FAILED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, buffer))) {
        return false;
    }
    out = buffer;
    return true;
}

std::wstring join_path(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

std::wstring strip_trailing_slashes(std::wstring value) {
    while (value.size() > 3 &&
           (value.back() == L'\\' || value.back() == L'/')) {
        value.pop_back();
    }
    if (value.size() == 2 && value[1] == L':') value.push_back(L'\\');
    return value;
}

std::wstring parent_dir(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    if (pos == 2 && path.size() >= 3 && path[1] == L':') return path.substr(0, 3);
    if (pos == 0) return path.substr(0, 1);
    return path.substr(0, pos);
}

std::wstring file_name_of(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

bool normalize_path(const std::wstring& input, std::wstring& out, std::wstring& err) {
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
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const DWORD got = GetFullPathNameW(s.c_str(), static_cast<DWORD>(buffer.size()),
                                           buffer.data(), nullptr);
        if (got == 0) {
            err = L"Cannot resolve path '" + s + L"': " + win_error(GetLastError());
            return false;
        }
        if (got < buffer.size()) {
            out.assign(buffer.data(), got);
            break;
        }
        buffer.resize(static_cast<size_t>(got) + 1);
    }
    out = strip_trailing_slashes(out);
    if (out.empty()) {
        err = L"Path is empty.";
        return false;
    }
    return true;
}

bool is_root_path(const std::wstring& path) {
    if (path.size() == 3 && path[1] == L':' && path[2] == L'\\' &&
        ((path[0] >= L'A' && path[0] <= L'Z') ||
         (path[0] >= L'a' && path[0] <= L'z'))) {
        return true;
    }
    if (path.size() == 1 && path[0] == L'\\') return true;
    if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') {
        size_t i = 2;
        int components = 0;
        while (i < path.size()) {
            while (i < path.size() && path[i] == L'\\') ++i;
            if (i >= path.size()) break;
            ++components;
            while (i < path.size() && path[i] != L'\\') ++i;
        }
        return components <= 2;
    }
    return false;
}

bool has_invalid_path_chars(const std::wstring& path) {
    for (size_t i = 0; i < path.size(); ++i) {
        const wchar_t ch = path[i];
        if (ch < 32) return true;
        if (ch == L'<' || ch == L'>' || ch == L'"' || ch == L'|' ||
            ch == L'?' || ch == L'*') {
            return true;
        }
        if (ch == L':' && i != 1) return true;
    }
    if (!path.empty() && (path.back() == L' ' || path.back() == L'.')) return true;
    return false;
}

struct ProtectedDir {
    std::wstring path;
    bool no_descendants;
};

void add_protected(std::vector<ProtectedDir>& list, const std::wstring& raw,
                   bool no_descendants) {
    if (raw.empty()) return;
    std::wstring normalized;
    std::wstring err;
    if (!normalize_path(raw, normalized, err)) return;
    const std::wstring key = lower_ascii(normalized);
    for (ProtectedDir& entry : list) {
        if (entry.path == key) {
            entry.no_descendants = entry.no_descendants || no_descendants;
            return;
        }
    }
    list.push_back({key, no_descendants});
}

std::vector<ProtectedDir> protected_dirs() {
    std::vector<ProtectedDir> list;
    std::wstring value;
    if (get_env(L"SystemRoot", value) || get_env(L"windir", value)) {
        add_protected(list, value, true);
    }
    if (known_folder(CSIDL_WINDOWS, value)) add_protected(list, value, true);
    if (get_env(L"ProgramFiles", value)) add_protected(list, value, false);
    if (get_env(L"ProgramW6432", value)) add_protected(list, value, false);
    if (get_env(L"ProgramFiles(x86)", value)) add_protected(list, value, false);
    if (known_folder(CSIDL_PROGRAM_FILES, value)) add_protected(list, value, false);
#ifdef CSIDL_PROGRAM_FILESX86
    if (known_folder(CSIDL_PROGRAM_FILESX86, value)) add_protected(list, value, false);
#endif
    if (get_env(L"ProgramData", value)) add_protected(list, value, false);
    if (known_folder(CSIDL_COMMON_APPDATA, value)) add_protected(list, value, false);
    if (get_env(L"USERPROFILE", value)) add_protected(list, value, false);
    if (known_folder(CSIDL_PROFILE, value)) add_protected(list, value, false);
    if (get_env(L"LOCALAPPDATA", value)) add_protected(list, value, false);
    if (known_folder(CSIDL_LOCAL_APPDATA, value)) add_protected(list, value, false);
    if (get_env(L"APPDATA", value)) add_protected(list, value, false);
    if (known_folder(CSIDL_APPDATA, value)) add_protected(list, value, false);
    if (known_folder(CSIDL_SYSTEM, value)) add_protected(list, value, true);
    return list;
}

bool is_same_or_child(const std::wstring& path, const std::wstring& base) {
    if (base.empty()) return false;
    if (path == base) return true;
    if (base.back() == L'\\') {
        return path.size() > base.size() && path.compare(0, base.size(), base) == 0;
    }
    return path.size() > base.size() && path.compare(0, base.size(), base) == 0 &&
           path[base.size()] == L'\\';
}

bool validate_target_path(const std::wstring& input, std::wstring& normalized,
                          std::wstring& err) {
    if (!normalize_path(input, normalized, err)) return false;
    if (is_root_path(normalized)) {
        err = L"Install location cannot be a drive or share root: " + normalized;
        return false;
    }
    if (has_invalid_path_chars(normalized)) {
        err = L"Install location contains invalid characters: " + normalized;
        return false;
    }
    const std::wstring target = lower_ascii(normalized);
    for (const ProtectedDir& entry : protected_dirs()) {
        if (target == entry.path) {
            err = L"Install location cannot be a system folder: " + normalized;
            return false;
        }
        if (entry.no_descendants && is_same_or_child(target, entry.path)) {
            err = L"Install location cannot be inside a system folder: " + normalized;
            return false;
        }
        if (is_same_or_child(entry.path, target)) {
            err = L"Install location cannot contain a system folder: " + normalized;
            return false;
        }
    }
    for (std::wstring path = normalized; !is_root_path(path); path = parent_dir(path)) {
        const DWORD flags = GetFileAttributesW(path.c_str());
        if (path.empty() || (flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_REPARSE_POINT))) {
            err = L"Install location must not pass through a junction or symbolic link.";
            return false;
        }
    }
    const DWORD attrs = GetFileAttributesW(normalized.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        err = L"Install location is not a folder: " + normalized;
        return false;
    }
    return true;
}

bool file_exists(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

bool dir_exists(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool ensure_directory(const std::wstring& dir, std::wstring& err) {
    if (dir.empty()) {
        err = L"Cannot create an empty folder path.";
        return false;
    }
    DWORD attrs = GetFileAttributesW(dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) return true;
        err = L"Path exists and is not a folder: " + dir;
        return false;
    }
    const std::wstring parent = parent_dir(dir);
    if (parent.empty() || parent == dir) {
        err = L"Cannot create folder '" + dir + L"': parent folder is missing.";
        return false;
    }
    if (!ensure_directory(parent, err)) return false;
    if (!CreateDirectoryW(dir.c_str(), nullptr)) {
        const DWORD code = GetLastError();
        if (code == ERROR_ALREADY_EXISTS) {
            attrs = GetFileAttributesW(dir.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                return true;
            }
        }
        err = L"Cannot create folder '" + dir + L"': " + win_error(code);
        return false;
    }
    return true;
}

bool write_file_bytes(const std::wstring& path, const void* data, size_t size,
                      std::wstring& err) {
    const std::wstring tmp = path + L".tmp";
    HANDLE handle = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        err = L"Cannot write '" + path + L"': " + win_error(GetLastError());
        return false;
    }
    const unsigned char* cursor = static_cast<const unsigned char*>(data);
    size_t remaining = size;
    while (remaining > 0) {
        const DWORD chunk = remaining > (1u << 20)
                                ? (1u << 20)
                                : static_cast<DWORD>(remaining);
        DWORD written = 0;
        if (!WriteFile(handle, cursor, chunk, &written, nullptr) || written == 0) {
            const DWORD code = GetLastError();
            CloseHandle(handle);
            DeleteFileW(tmp.c_str());
            err = L"Cannot write '" + path + L"': " + win_error(code);
            return false;
        }
        cursor += written;
        remaining -= written;
    }
    if (!CloseHandle(handle)) {
        const DWORD code = GetLastError();
        DeleteFileW(tmp.c_str());
        err = L"Cannot write '" + path + L"': " + win_error(code);
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(),
                     MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(tmp.c_str());
        err = L"Cannot write '" + path + L"': " + win_error(code);
        return false;
    }
    return true;
}

bool copy_file_atomic(const std::wstring& src, const std::wstring& dst,
                      std::wstring& err) {
    const std::wstring tmp = dst + L".tmp";
    if (!CopyFileW(src.c_str(), tmp.c_str(), TRUE)) {
        const DWORD code = GetLastError();
        err = L"Cannot write '" + dst + L"': " + win_error(code);
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), dst.c_str(),
                     MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(tmp.c_str());
        err = L"Cannot write '" + dst + L"': " + win_error(code);
        return false;
    }
    return true;
}

bool remove_file(const std::wstring& path, std::wstring& err) {
    if (DeleteFileW(path.c_str())) return true;
    const DWORD code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
    err = L"Cannot remove '" + path + L"': " + win_error(code);
    return false;
}

uint64_t file_size_bytes(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    ULARGE_INTEGER size{};
    size.LowPart = data.nFileSizeLow;
    size.HighPart = data.nFileSizeHigh;
    return size.QuadPart;
}

std::wstring module_path() {
    std::vector<wchar_t> buffer(MAX_PATH + 2);
    for (;;) {
        const DWORD got = GetModuleFileNameW(nullptr, buffer.data(),
                                             static_cast<DWORD>(buffer.size()));
        if (got == 0) return {};
        if (got < buffer.size()) return std::wstring(buffer.data(), got);
        if (buffer.size() >= 32768) return {};
        buffer.resize(buffer.size() * 2);
    }
}

bool check_elevation(bool& elevated) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size);
    CloseHandle(token);
    elevated = elevation.TokenIsElevated != 0;
    return ok;
}

bool elevated_process = false;

std::wstring quote_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    for (size_t i = 0;; ++i) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++i;
            ++backslashes;
        }
        if (i == arg.size()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}

std::wstring quote_always(const std::wstring& arg) {
    return L"\"" + arg + L"\"";
}

bool relaunch_elevated(const std::vector<std::wstring>& args, std::wstring& err) {
    std::wstring parameters;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) parameters.push_back(L' ');
        parameters += quote_arg(args[i]);
    }
    const std::wstring self = module_path();
    if (self.empty()) {
        err = L"Cannot determine the setup executable path.";
        return false;
    }
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"runas";
    info.lpFile = self.c_str();
    info.lpParameters = parameters.empty() ? nullptr : parameters.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        if (code == ERROR_CANCELLED) {
            err = L"Administrator approval was cancelled.";
        } else {
            err = L"Cannot start elevated setup: " + win_error(code);
        }
        return false;
    }
    DWORD code = 1;
    if (info.hProcess) {
        if (WaitForSingleObject(info.hProcess, INFINITE) == WAIT_OBJECT_0)
            GetExitCodeProcess(info.hProcess, &code);
        CloseHandle(info.hProcess);
    }
    if (code != 0) err = L"Administrator setup failed. Check the installation folder and permissions.";
    return code == 0;
}

bool get_programs_dir(bool allUsers, bool create, std::wstring& dir, std::wstring& err) {
    std::wstring base;
    if (!allUsers && get_env(L"APPDATA", base) && !base.empty()) {
        std::wstring normalized;
        if (!normalize_path(base, normalized, err)) return false;
        dir = join_path(normalized, L"Microsoft\\Windows\\Start Menu\\Programs");
    } else {
        wchar_t buffer[MAX_PATH + 2] = {};
        const int csidl = allUsers ? CSIDL_COMMON_PROGRAMS : CSIDL_PROGRAMS;
        const DWORD flags = create ? CSIDL_FLAG_CREATE : 0;
        if (FAILED(SHGetFolderPathW(nullptr, csidl | flags, nullptr,
                                    SHGFP_TYPE_CURRENT, buffer))) {
            err = L"Cannot locate the Start Menu Programs folder.";
            return false;
        }
        if (!normalize_path(buffer, dir, err)) return false;
    }
    if (create) return ensure_directory(dir, err);
    return true;
}

bool shortcut_path(bool allUsers, bool create, std::wstring& path, std::wstring& err) {
    std::wstring dir;
    if (!get_programs_dir(allUsers, create, dir, err)) return false;
    path = join_path(dir, kShortcutName);
    return true;
}

bool create_shortcut(const std::wstring& lnk, const std::wstring& target,
                     const std::wstring& workdir, std::wstring& err) {
    IShellLinkW* link = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&link));
    if (FAILED(hr)) {
        err = L"Cannot create Start Menu shortcut: " + hresult_text(hr);
        return false;
    }
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(workdir.c_str());
    link->SetDescription(kAppName);
    link->SetIconLocation(target.c_str(), 0);
    IPersistFile* file = nullptr;
    hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
    if (SUCCEEDED(hr)) {
        hr = file->Save(lnk.c_str(), TRUE);
        file->Release();
    }
    link->Release();
    if (FAILED(hr)) {
        DeleteFileW(lnk.c_str());
        err = L"Cannot create Start Menu shortcut: " + hresult_text(hr);
        return false;
    }
    return true;
}

HKEY root_for_mode(Mode mode) {
    return mode == Mode::All ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
}

REGSAM reg_view() {
    return KEY_WOW64_64KEY;
}

bool registry_key_exists(Mode mode) {
    HKEY key = nullptr;
    const LONG rc = RegOpenKeyExW(root_for_mode(mode), kUninstallKey, 0,
                                  KEY_READ | reg_view(), &key);
    if (rc == ERROR_SUCCESS) {
        RegCloseKey(key);
        return true;
    }
    return false;
}

bool read_reg_sz(HKEY key, const wchar_t* name, std::wstring& value) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS) {
        return false;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    if (bytes == 0) {
        value.clear();
        return true;
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2);
    if (RegQueryValueExW(key, name, nullptr, &type,
                         reinterpret_cast<BYTE*>(buffer.data()), &bytes) != ERROR_SUCCESS) {
        return false;
    }
    buffer.back() = L'\0';
    value = buffer.data();
    return true;
}

bool set_reg_sz(HKEY key, const wchar_t* name, const std::wstring& value,
                std::wstring& err) {
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LONG rc = RegSetValueExW(key, name, 0, REG_SZ,
                                   reinterpret_cast<const BYTE*>(value.c_str()), bytes);
    if (rc != ERROR_SUCCESS) {
        err = std::wstring(L"Cannot write registry value '") + name +
              L"': " + win_error(static_cast<DWORD>(rc));
        return false;
    }
    return true;
}

bool set_reg_dword(HKEY key, const wchar_t* name, DWORD value, std::wstring& err) {
    const LONG rc = RegSetValueExW(key, name, 0, REG_DWORD,
                                   reinterpret_cast<const BYTE*>(&value), sizeof(value));
    if (rc != ERROR_SUCCESS) {
        err = std::wstring(L"Cannot write registry value '") + name +
              L"': " + win_error(static_cast<DWORD>(rc));
        return false;
    }
    return true;
}

std::wstring uninstall_command(const std::wstring& dir, Mode mode, bool silent) {
    const std::wstring exe = join_path(dir, kUninstallerExeName);
    std::wstring command = quote_always(exe) + L" ";
    if (silent) command += L"--silent ";
    command += L"--uninstall --target " + quote_always(dir) + L" --mode ";
    command += mode == Mode::All ? L"all" : L"user";
    return command;
}

bool delete_uninstall_registry(Mode mode, std::wstring& err) {
    const LONG rc = RegDeleteKeyExW(root_for_mode(mode), kUninstallKey, reg_view(), 0);
    if (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) {
        return true;
    }
    err = L"Cannot remove Apps & Features registry entry: " +
          win_error(static_cast<DWORD>(rc));
    return false;
}

bool register_uninstall(const std::wstring& dir, Mode mode, DWORD estimated_kb,
                        bool& created, std::wstring& err) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    created = false;
    LONG rc = RegCreateKeyExW(root_for_mode(mode), kUninstallKey, 0, nullptr, 0,
                              KEY_WRITE | reg_view(), nullptr, &key, &disposition);
    if (rc != ERROR_SUCCESS) {
        err = L"Cannot open Apps & Features registry key: " +
              win_error(static_cast<DWORD>(rc));
        return false;
    }
    created = disposition == REG_CREATED_NEW_KEY;
    const std::wstring manager_exe = join_path(dir, kManagerExeName);
    bool ok = true;
    ok = ok && set_reg_sz(key, L"DisplayName", kAppName, err);
    ok = ok && set_reg_sz(key, L"DisplayVersion", NIFE_MANAGER_VERSION, err);
    ok = ok && set_reg_sz(key, L"Publisher", L"Nife", err);
    ok = ok && set_reg_sz(key, L"InstallLocation", dir, err);
    ok = ok && set_reg_sz(key, L"DisplayIcon", manager_exe, err);
    ok = ok && set_reg_sz(key, L"UninstallString", uninstall_command(dir, mode, false), err);
    ok = ok && set_reg_sz(key, L"QuietUninstallString", uninstall_command(dir, mode, true), err);
    ok = ok && set_reg_dword(key, L"EstimatedSize", estimated_kb, err);
    ok = ok && set_reg_dword(key, L"NoModify", 1, err);
    ok = ok && set_reg_dword(key, L"NoRepair", 1, err);
    ok = ok && set_reg_sz(key, L"ManagerPayload", L"WebFrame1", err);
    RegCloseKey(key);
    if (!ok && created) {
        std::wstring ignored;
        delete_uninstall_registry(mode, ignored);
    }
    return ok;
}

bool registered_install(const std::wstring& dir, Mode mode, bool* sidecars = nullptr) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root_for_mode(mode), kUninstallKey, 0,
                      KEY_READ | reg_view(), &key) != ERROR_SUCCESS) return false;
    std::wstring location, command;
    const bool match = read_reg_sz(key, L"InstallLocation", location) &&
                       read_reg_sz(key, L"UninstallString", command) &&
                       iequals(location, dir) && iequals(command, uninstall_command(dir, mode, false));
    if (sidecars) {
        std::wstring layout;
        *sidecars = match && read_reg_sz(key, L"ManagerPayload", layout) && layout == L"WebFrame1";
    }
    RegCloseKey(key);
    return match;
}

bool check_destination(const std::wstring& path, bool managed, std::wstring& err) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
    } else if (managed && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return true;
    }
    err = L"Conflicting or unsafe installation file: " + path;
    return false;
}

bool read_ascii_file(const std::wstring& path, std::string& out) {
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    char buffer[64] = {};
    DWORD got = 0;
    const BOOL ok = ReadFile(handle, buffer, sizeof(buffer), &got, nullptr);
    CloseHandle(handle);
    if (!ok || got == sizeof(buffer)) return false;
    std::string text(buffer, got);
    size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        out.clear();
        return true;
    }
    size_t last = text.find_last_not_of(" \t\r\n");
    out = text.substr(first, last - first + 1);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return true;
}

Mode detect_mode_from_marker(const std::wstring& dir) {
    std::string text;
    if (!read_ascii_file(join_path(dir, kMarkerName), text)) return Mode::Unset;
    if (text == "all") return Mode::All;
    if (text == "user") return Mode::User;
    return Mode::Unset;
}

bool default_install_dir(bool allUsers, std::wstring& out, std::wstring& err) {
    std::wstring base;
    if (allUsers) {
        if (!get_env(L"ProgramFiles", base) || base.empty()) {
            if (!get_env(L"ProgramW6432", base) || base.empty()) {
                if (!known_folder(CSIDL_PROGRAM_FILES, base)) {
                    err = L"Cannot locate the Program Files folder.";
                    return false;
                }
            }
        }
    } else {
        if (!get_env(L"LOCALAPPDATA", base) || base.empty()) {
            if (!known_folder(CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, base)) {
                err = L"Cannot locate the local application data folder.";
                return false;
            }
        }
    }
    std::wstring normalized;
    if (!normalize_path(base, normalized, err)) return false;
    const std::wstring joined = allUsers
                                    ? join_path(normalized, kAppName)
                                    : join_path(normalized,
                                                std::wstring(L"Programs\\") + kAppName);
    return normalize_path(joined, out, err);
}

bool launch_manager(const std::wstring& dir, std::wstring& err) {
    if (elevated_process) {
        err = L"Start the manager from the Start Menu without administrator privileges.";
        return false;
    }
    const std::wstring exe = join_path(dir, kManagerExeName);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, FALSE, 0,
                        nullptr, dir.c_str(), &startup, &process)) {
        err = L"Could not launch Nife Installation Manager: " + win_error(GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

void report_progress(HWND notify, int percent, const std::wstring& text) {
    if (!notify) return;
    auto* payload = new std::wstring(text);
    if (!PostMessageW(notify, WM_APP_PROGRESS, static_cast<WPARAM>(percent),
                      reinterpret_cast<LPARAM>(payload))) {
        delete payload;
    }
}

bool perform_install(const Options& options, const std::wstring& dir, bool allUsers,
                     HWND notify, std::wstring& err) {
    report_progress(notify, 5, L"Preparing installation...");
    std::wstring normalized;
    if (!validate_target_path(dir, normalized, err)) return false;
    const Mode mode = allUsers ? Mode::All : Mode::User;
    if (allUsers && !elevated_process) {
        if (options.elevated) {
            err = L"Administrator privileges are required for an all-users installation.";
            return false;
        }
        return relaunch_elevated({L"--silent", L"--all-users", L"--elevated", L"--no-launch",
                                  L"--install-dir", normalized}, err);
    }
    std::wstring lnk;
    if (!shortcut_path(allUsers, true, lnk, err)) return false;

    const std::wstring manager_exe = join_path(normalized, kManagerExeName);
    const std::wstring uninstaller_exe = join_path(normalized, kUninstallerExeName);
    const std::wstring marker = join_path(normalized, kMarkerName);
    const bool dir_existed = dir_exists(normalized);
    const bool registry_existed = registry_key_exists(mode);
    bool sidecars = false;
    std::vector<std::wstring> targets{uninstaller_exe, marker, lnk};
    for (const auto& path : targets) {
        if (!check_destination(path, registry_existed, err)) return false;
    }
    if (registry_existed && (!registered_install(normalized, mode, &sidecars) ||
                             detect_mode_from_marker(normalized) != mode)) {
        err = L"An installation or conflicting file already exists. Uninstall the existing manager first.";
        return false;
    }
    for (const auto* name : kPayloadNames) {
        targets.push_back(join_path(normalized, name));
        if (!check_destination(targets.back(), name == kManagerExeName ? registry_existed : sidecars, err))
            return false;
    }

    bool created_dir = false;
    const std::wstring suffix = L".bak." + std::to_wstring(GetCurrentProcessId());
    std::vector<std::wstring> backups, written;
    auto rollback = [&]() {
        for (const auto& path : written) DeleteFileW(path.c_str());
        for (const auto& path : backups) {
            if (!MoveFileW((path + suffix).c_str(), path.c_str()))
                err += L"\nCould not restore " + path + suffix;
        }
        if (created_dir) RemoveDirectoryW(normalized.c_str());
    };

    report_progress(notify, 20, L"Creating install folder...");
    if (!dir_existed) {
        if (!ensure_directory(normalized, err)) return false;
        created_dir = true;
    }

    report_progress(notify, 35, L"Installing Nife Installation Manager...");
    if (registry_existed) {
        for (const auto& path : targets) {
            if (!file_exists(path)) continue;
            if (!MoveFileW(path.c_str(), (path + suffix).c_str())) {
                err = L"Cannot back up " + path + L": " + win_error(GetLastError());
                rollback();
                return false;
            }
            backups.push_back(path);
        }
    }
    uint64_t payload_size = 0;
    int id = IDR_MANAGER;
    for (const auto* name : kPayloadNames) {
        const auto path = join_path(normalized, name);
        HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        ++id;
        HGLOBAL loaded = resource ? LoadResource(nullptr, resource) : nullptr;
        const DWORD size = resource ? SizeofResource(nullptr, resource) : 0;
        const void* data = loaded ? LockResource(loaded) : nullptr;
        if (!data || !size) err = L"Missing setup resource: " + path;
        if (!data || !size || !write_file_bytes(path, data, size, err)) {
            rollback();
            return false;
        }
        payload_size += size;
        written.push_back(path);
    }

    report_progress(notify, 55, L"Installing uninstaller...");
    const std::wstring self = module_path();
    if (self.empty()) {
        err = L"Cannot determine the setup executable path.";
        rollback();
        return false;
    }
    if (!copy_file_atomic(self, uninstaller_exe, err)) {
        rollback();
        return false;
    }
    written.push_back(uninstaller_exe);

    report_progress(notify, 68, L"Finalizing installation...");
    const std::string mode_text = allUsers ? "all" : "user";
    if (!write_file_bytes(marker, mode_text.data(), mode_text.size(), err)) {
        rollback();
        return false;
    }
    written.push_back(marker);

    report_progress(notify, 80, L"Creating Start Menu shortcut...");
    if (!create_shortcut(lnk, manager_exe, normalized, err)) {
        rollback();
        return false;
    }
    written.push_back(lnk);

    report_progress(notify, 92, L"Registering application...");
    const uint64_t total_size = payload_size + file_size_bytes(self);
    DWORD estimated_kb = static_cast<DWORD>((total_size + 1023) / 1024);
    if (estimated_kb == 0) estimated_kb = 1;
    bool registry_created = false;
    if (!register_uninstall(normalized, mode, estimated_kb, registry_created, err)) {
        rollback();
        return false;
    }
    for (const auto& path : backups) DeleteFileW((path + suffix).c_str());

    report_progress(notify, 100, L"Installation complete.");
    return true;
}

std::wstring pending_cleanup;

void finish_cleanup() {
    if (pending_cleanup.empty()) return;
    wchar_t system[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    const std::wstring cmd = join_path(system, L"cmd.exe");
    if (!SetEnvironmentVariableW(L"NIFE_SETUP_DIR", parent_dir(pending_cleanup).c_str()) ||
        !SetEnvironmentVariableW(L"NIFE_SETUP_FILE", pending_cleanup.c_str())) return;
    std::wstring command = quote_arg(cmd) +
        L" /d /v:on /c for /L %i in (1,1,30) do @("
        L"if exist \"!NIFE_SETUP_FILE!\" ("
        L"if not exist \"!NIFE_SETUP_FILE!\\*\" del /q \"!NIFE_SETUP_FILE!\" 2>nul & "
        L"if exist \"!NIFE_SETUP_FILE!\" .\\ping.exe -n 2 127.0.0.1 >nul"
        L") else (rd \"!NIFE_SETUP_DIR!\" 2>nul & exit))";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(cmd.c_str(), command.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, system, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    } else {
        MoveFileExW(pending_cleanup.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
}

bool perform_uninstall(const Options& options, const std::wstring& dir, Mode mode, HWND notify,
                       std::wstring& err) {
    report_progress(notify, 5, L"Preparing to uninstall...");
    std::wstring normalized;
    if (!validate_target_path(dir, normalized, err)) return false;
    bool sidecars = false;
    if (!check_destination(join_path(normalized, kMarkerName), true, err)) return false;
    if (mode == Mode::Unset || detect_mode_from_marker(normalized) != mode ||
        !registered_install(normalized, mode, &sidecars)) {
        err = L"The folder does not match a registered installation.";
        return false;
    }
    if (mode == Mode::All && !elevated_process) {
        if (options.elevated) {
            err = L"Administrator privileges are required to remove an all-users installation.";
            return false;
        }
        return relaunch_elevated({L"--silent", L"--uninstall", L"--elevated", L"--mode",
                                  L"all", L"--target", normalized}, err);
    }
    std::wstring lnk;
    if (!shortcut_path(mode == Mode::All, false, lnk, err)) return false;
    const std::wstring uninstaller_exe = join_path(normalized, kUninstallerExeName);
    const std::wstring marker = join_path(normalized, kMarkerName);

    report_progress(notify, 20, L"Removing Nife Installation Manager...");
    if (!check_destination(lnk, true, err) || !check_destination(uninstaller_exe, true, err))
        return false;
    std::vector<std::wstring> payload;
    for (const auto* name : kPayloadNames) {
        if (!sidecars && name != kManagerExeName) continue;
        payload.push_back(join_path(normalized, name));
        if (!check_destination(payload.back(), true, err)) return false;
    }
    for (const auto& path : payload) {
        if (!remove_file(path, err)) return false;
    }

    report_progress(notify, 40, L"Removing Start Menu shortcut...");
    if (!remove_file(lnk, err)) return false;
    report_progress(notify, 60, L"Removing uninstaller...");
    if (!remove_file(uninstaller_exe, err)) {
        if (!iequals(module_path(), uninstaller_exe)) return false;
        const std::wstring renamed = uninstaller_exe + L"." + std::to_wstring(GetCurrentProcessId()) +
                                     L"." + std::to_wstring(GetTickCount64());
        if (!MoveFileW(uninstaller_exe.c_str(), renamed.c_str())) return false;
        pending_cleanup = renamed;
    }
    report_progress(notify, 80, L"Removing registry entries...");
    if (!delete_uninstall_registry(mode, err) || !remove_file(marker, err)) return false;
    RemoveDirectoryW(normalized.c_str());
    report_progress(notify, 100, L"Uninstall complete.");
    return true;
}

bool parse_mode_value(const std::wstring& value, Mode& mode) {
    const std::wstring lower = lower_ascii(value);
    if (lower == L"user") {
        mode = Mode::User;
        return true;
    }
    if (lower == L"all") {
        mode = Mode::All;
        return true;
    }
    return false;
}

bool parse_args(const std::vector<std::wstring>& argv, Options& options,
                std::wstring& err) {
    for (size_t i = 0; i < argv.size(); ++i) {
        const std::wstring& arg = argv[i];
        const size_t eq = arg.find(L'=');
        const std::wstring name = eq == std::wstring::npos ? arg : arg.substr(0, eq);
        auto take_value = [&](std::wstring& value) -> bool {
            if (eq != std::wstring::npos) {
                value = arg.substr(eq + 1);
                return !value.empty();
            }
            if (i + 1 >= argv.size()) return false;
            value = argv[++i];
            return !value.empty();
        };
        if (name == L"--silent" && eq == std::wstring::npos) {
            options.silent = true;
        } else if (name == L"--all-users" && eq == std::wstring::npos) {
            options.allUsers = true;
        } else if (name == L"--no-launch" && eq == std::wstring::npos) {
            options.noLaunch = true;
        } else if (name == L"--uninstall" && eq == std::wstring::npos) {
            options.uninstall = true;
        } else if (name == L"--elevated" && eq == std::wstring::npos) {
            options.elevated = true;
        } else if ((name == L"--help" || name == L"-h") && eq == std::wstring::npos) {
            options.help = true;
        } else if (name == L"--version" && eq == std::wstring::npos) {
            options.version = true;
        } else if (name == L"--install-dir") {
            if (!take_value(options.installDir)) {
                err = L"--install-dir requires a folder path.";
                return false;
            }
            options.hasInstallDir = true;
        } else if (name == L"--target") {
            if (!take_value(options.target)) {
                err = L"--target requires a folder path.";
                return false;
            }
            options.hasTarget = true;
        } else if (name == L"--mode") {
            std::wstring value;
            if (!take_value(value)) {
                err = L"--mode requires user or all.";
                return false;
            }
            if (!parse_mode_value(value, options.mode)) {
                err = L"Invalid mode '" + value + L"'. Use user or all.";
                return false;
            }
        } else {
            err = L"Unknown option: " + arg;
            return false;
        }
    }
    if (options.mode == Mode::All) options.allUsers = true;
    return true;
}

const wchar_t* kUsage =
    L"Nife Installation Manager Setup\n"
    L"\n"
    L"Usage:\n"
    L"  NifeInstallationManagerSetup.exe\n"
    L"  NifeInstallationManagerSetup.exe --silent [--all-users] [--install-dir <dir>] [--no-launch]\n"
    L"  NifeInstallationManagerSetup.exe --silent --uninstall [--target <dir>] [--mode user|all]\n"
    L"  NifeInstallationManagerSetup.exe --help\n"
    L"  NifeInstallationManagerSetup.exe --version\n"
    L"\n"
    L"Options:\n"
    L"  --silent             Install or uninstall without a window\n"
    L"  --all-users          Install for all users (requires administrator approval)\n"
    L"  --install-dir <dir>  Install to this folder\n"
    L"  --no-launch          Do not launch Nife Installation Manager after installing\n"
    L"  --uninstall          Remove Nife Installation Manager\n"
    L"  --target <dir>       Install folder to remove\n"
    L"  --mode user|all      Install scope for uninstall\n"
    L"  --help               Show this help\n"
    L"  --version            Show the setup version\n";

int report_fatal(bool silent, const wchar_t* title, const std::wstring& message,
                 int code) {
    if (silent) {
        err_line(L"error: " + message);
    } else {
        MessageBoxW(nullptr, message.c_str(), title, MB_OK | MB_ICONERROR);
    }
    return code;
}

int run_setup(Options options, const std::wstring& self);
int run_gui(const Options& options, const std::wstring& dir, Mode mode, bool uninstall);

struct WorkResult {
    bool ok;
    std::wstring error;
    bool uninstall;
};

struct WorkCtx {
    HWND hwnd;
    bool uninstall;
    bool allUsers;
    std::wstring dir;
    Mode mode;
    Options options;
};

struct UiState {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    HWND hTitle = nullptr;
    HWND hExplain = nullptr;
    HWND hRadioUser = nullptr;
    HWND hRadioAll = nullptr;
    HWND hNoteUser = nullptr;
    HWND hNoteAll = nullptr;
    HWND hLocLabel = nullptr;
    HWND hLoc = nullptr;
    HWND hStatus = nullptr;
    HWND hProgress = nullptr;
    HWND hLaunch = nullptr;
    HWND hPrimary = nullptr;
    HWND hCancel = nullptr;
    HFONT fontRegular = nullptr;
    HFONT fontTitle = nullptr;
    UINT dpi = 96;
    Options options;
    bool isUninstall = false;
    Mode mode = Mode::User;
    bool allUsers = false;
    std::wstring installDir;
    Page page = Page::InstallOptions;
    bool busy = false;
    int exitCode = 0;
    HANDLE worker = nullptr;
    std::wstring errorText;
};

int scale_px(const UiState* state, int value) {
    return MulDiv(value, static_cast<int>(state->dpi), 96);
}

HFONT make_font(UINT dpi, int points, int weight) {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(points, static_cast<int>(dpi), 72);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
    lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfPitchAndFamily = DEFAULT_PITCH | FF_SWISS;
    lstrcpynW(lf.lfFaceName, L"Segoe UI", LF_FACESIZE);
    return CreateFontIndirectW(&lf);
}

HMENU control_id(int id) {
    return reinterpret_cast<HMENU>(static_cast<INT_PTR>(id));
}

void set_font(HWND control, HFONT font) {
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

HWND add_control(HWND parent, DWORD ex_style, const wchar_t* cls, const wchar_t* text,
                 DWORD style, int x, int y, int w, int h, int id) {
    return CreateWindowExW(ex_style, cls, text, style, x, y, w, h, parent,
                           control_id(id), GetModuleHandleW(nullptr), nullptr);
}

bool create_controls(UiState* state) {
    const HWND hwnd = state->hwnd;
    const int margin = scale_px(state, 28);
    const int content_w = scale_px(state, 600) - margin * 2;
    const int rx = margin + scale_px(state, 8);
    const int rw = content_w - scale_px(state, 8);

    state->hTitle = add_control(hwnd, 0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                margin, scale_px(state, 22), content_w,
                                scale_px(state, 34), IDC_TITLE);
    state->hExplain = add_control(hwnd, 0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                  margin, scale_px(state, 60), content_w,
                                  scale_px(state, 46), IDC_EXPLAIN);
    state->hRadioUser = add_control(hwnd, 0, L"BUTTON", L"Install for me only",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                        BS_AUTORADIOBUTTON | WS_GROUP,
                                    rx, scale_px(state, 116), rw, scale_px(state, 22),
                                    IDC_RADIO_USER);
    state->hRadioAll = add_control(hwnd, 0, L"BUTTON", L"Install for all users",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON,
                                   rx, scale_px(state, 168), rw, scale_px(state, 22),
                                   IDC_RADIO_ALL);
    state->hNoteUser = add_control(hwnd, 0, L"STATIC",
                                   L"No administrator rights required.",
                                   WS_CHILD | WS_VISIBLE | SS_LEFT,
                                   rx + scale_px(state, 20), scale_px(state, 138),
                                   rw - scale_px(state, 20), scale_px(state, 18),
                                   IDC_NOTE_USER);
    state->hNoteAll = add_control(hwnd, 0, L"STATIC",
                                  L"Requires administrator approval.",
                                  WS_CHILD | WS_VISIBLE | SS_LEFT,
                                  rx + scale_px(state, 20), scale_px(state, 190),
                                  rw - scale_px(state, 20), scale_px(state, 18),
                                  IDC_NOTE_ALL);
    state->hLocLabel = add_control(hwnd, 0, L"STATIC", L"Install location:",
                                   WS_CHILD | WS_VISIBLE | SS_LEFT,
                                   margin, scale_px(state, 232), content_w,
                                   scale_px(state, 18), IDC_LOC_LABEL);
    state->hLoc = add_control(hwnd, 0, L"STATIC", L"",
                              WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE |
                                  SS_PATHELLIPSIS | WS_BORDER,
                              margin, scale_px(state, 252), content_w, scale_px(state, 24),
                              IDC_LOCATION);
    state->hProgress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr,
                                       WS_CHILD | PBS_SMOOTH, margin, scale_px(state, 274),
                                       content_w, scale_px(state, 18), hwnd,
                                       control_id(IDC_PROGRESS), state->hInst, nullptr);
    state->hStatus = add_control(hwnd, 0, L"STATIC", L"", WS_CHILD | SS_LEFT,
                                 margin, scale_px(state, 302), content_w,
                                 scale_px(state, 52), IDC_STATUS);
    state->hLaunch = add_control(hwnd, 0, L"BUTTON", L"Launch Nife Installation Manager",
                                 WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP,
                                 margin, scale_px(state, 124), content_w, scale_px(state, 24),
                                 IDC_LAUNCH);
    const int button_w = scale_px(state, 96);
    const int button_h = scale_px(state, 30);
    const int button_y = scale_px(state, 420) - scale_px(state, 20) - button_h;
    const int primary_x = scale_px(state, 600) - margin - button_w;
    const int cancel_x = primary_x - scale_px(state, 12) - button_w;
    state->hPrimary = add_control(hwnd, 0, L"BUTTON", L"Install",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                  primary_x, button_y, button_w, button_h, IDC_PRIMARY);
    state->hCancel = add_control(hwnd, 0, L"BUTTON", L"Cancel",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                 cancel_x, button_y, button_w, button_h, IDC_CANCEL);

    if (!state->hTitle || !state->hExplain || !state->hRadioUser || !state->hRadioAll ||
        !state->hNoteUser || !state->hNoteAll || !state->hLocLabel || !state->hLoc ||
        !state->hProgress || !state->hStatus || !state->hLaunch || !state->hPrimary ||
        !state->hCancel) {
        return false;
    }
    set_font(state->hTitle, state->fontTitle);
    for (HWND control : {state->hExplain, state->hRadioUser, state->hRadioAll,
                         state->hNoteUser, state->hNoteAll, state->hLocLabel,
                         state->hLoc, state->hStatus, state->hLaunch,
                         state->hPrimary, state->hCancel}) {
        set_font(control, state->fontRegular);
    }
    SendMessageW(state->hProgress, PBM_SETRANGE32, 0, 100);
    SendMessageW(state->hProgress, PBM_SETPOS, 0, 0);
    return true;
}

void show_control(HWND control, bool visible) {
    ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
}

void focus_page(UiState* state) {
    if (!state->hwnd) return;
    HWND target = state->hPrimary;
    if (state->page == Page::InstallOptions) {
        target = state->allUsers ? state->hRadioAll : state->hRadioUser;
    } else if (state->page == Page::Progress) {
        target = nullptr;
    }
    if (target && IsWindowVisible(target) && IsWindowEnabled(target)) SetFocus(target);
}

void apply_page(UiState* state) {
    const bool uninstall = state->isUninstall;
    const Page page = state->page;
    const wchar_t* title = uninstall ? L"Uninstall Nife Installation Manager"
                                     : L"Nife Installation Manager Setup";
    SetWindowTextW(state->hwnd, title);
    SetWindowTextW(state->hTitle, title);

    std::wstring explain;
    const wchar_t* primary = L"Install";
    switch (page) {
        case Page::InstallOptions:
            explain = L"This wizard installs Nife Installation Manager on your computer. "
                      L"Choose who should be able to use it.";
            primary = L"Install";
            break;
        case Page::UninstallConfirm:
            explain = L"Remove Nife Installation Manager from this computer. Installed "
                      L"toolchains and libraries will not be removed.";
            primary = L"Remove";
            break;
        case Page::Progress:
            explain = uninstall ? L"Removing Nife Installation Manager..."
                                : L"Installing Nife Installation Manager...";
            primary = uninstall ? L"Remove" : L"Install";
            break;
        case Page::InstallDone:
            explain = L"Nife Installation Manager is installed.";
            primary = L"Finish";
            break;
        case Page::UninstallDone:
            explain = L"Nife Installation Manager was removed.";
            primary = L"Finish";
            break;
        case Page::Failed:
            explain = uninstall ? L"Uninstall could not complete."
                                : L"Setup could not complete.";
            primary = L"Close";
            break;
    }
    SetWindowTextW(state->hExplain, explain.c_str());
    SetWindowTextW(state->hPrimary, primary);

    const bool options_page = page == Page::InstallOptions || page == Page::UninstallConfirm;
    const bool radios = page == Page::InstallOptions;
    const bool progress = page == Page::Progress;
    const bool status = progress || page == Page::Failed;
    const bool launch = page == Page::InstallDone;
    const bool primary_visible = page != Page::Progress;
    const bool cancel_visible = options_page;

    show_control(state->hTitle, true);
    show_control(state->hExplain, true);
    show_control(state->hRadioUser, radios);
    show_control(state->hRadioAll, radios);
    show_control(state->hNoteUser, radios);
    show_control(state->hNoteAll, radios);
    show_control(state->hLocLabel, options_page);
    show_control(state->hLoc, options_page);
    show_control(state->hStatus, status);
    show_control(state->hProgress, progress);
    show_control(state->hLaunch, launch);
    show_control(state->hPrimary, primary_visible);
    show_control(state->hCancel, cancel_visible);

    if (page == Page::InstallOptions) {
        SendMessageW(state->hRadioUser, BM_SETCHECK,
                     state->allUsers ? BST_UNCHECKED : BST_CHECKED, 0);
        SendMessageW(state->hRadioAll, BM_SETCHECK,
                     state->allUsers ? BST_CHECKED : BST_UNCHECKED, 0);
        SetWindowTextW(state->hLoc, state->installDir.c_str());
        SetWindowTextW(state->hStatus, L"");
    } else if (page == Page::UninstallConfirm) {
        SetWindowTextW(state->hLoc, state->installDir.c_str());
        SetWindowTextW(state->hStatus, L"");
    } else if (page == Page::Progress) {
        SetWindowTextW(state->hStatus, uninstall ? L"Preparing to uninstall..."
                                                 : L"Preparing installation...");
        SendMessageW(state->hProgress, PBM_SETPOS, 0, 0);
    } else if (page == Page::InstallDone) {
        SendMessageW(state->hLaunch, BM_SETCHECK,
                     state->options.noLaunch ? BST_UNCHECKED : BST_CHECKED, 0);
        EnableWindow(state->hLaunch, state->options.noLaunch ? FALSE : TRUE);
        SetWindowTextW(state->hStatus, L"");
    } else if (page == Page::Failed) {
        SetWindowTextW(state->hStatus, state->errorText.c_str());
    } else {
        SetWindowTextW(state->hStatus, L"");
    }
    InvalidateRect(state->hStatus, nullptr, TRUE);
    InvalidateRect(state->hwnd, nullptr, TRUE);
    focus_page(state);
}

void update_location_for_mode(UiState* state) {
    if (state->options.hasInstallDir) {
        SetWindowTextW(state->hLoc, state->installDir.c_str());
        return;
    }
    std::wstring dir;
    std::wstring err;
    if (default_install_dir(state->allUsers, dir, err)) {
        state->installDir = dir;
    }
    SetWindowTextW(state->hLoc, state->installDir.c_str());
}

DWORD WINAPI worker_thread(LPVOID param) {
    auto* ctx = static_cast<WorkCtx*>(param);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring err;
    bool ok = false;
    if (ctx->uninstall) {
        ok = perform_uninstall(ctx->options, ctx->dir, ctx->mode, ctx->hwnd, err);
    } else {
        ok = perform_install(ctx->options, ctx->dir, ctx->allUsers, ctx->hwnd, err);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    auto* result = new WorkResult{ok, err, ctx->uninstall};
    if (!PostMessageW(ctx->hwnd, WM_APP_DONE, 0,
                      reinterpret_cast<LPARAM>(result))) {
        delete result;
    }
    delete ctx;
    return 0;
}

bool start_worker(UiState* state, bool uninstall) {
    auto* ctx = new WorkCtx;
    ctx->hwnd = state->hwnd;
    ctx->uninstall = uninstall;
    ctx->allUsers = state->allUsers;
    ctx->dir = state->installDir;
    ctx->mode = state->mode;
    ctx->options = state->options;
    state->busy = true;
    state->worker = CreateThread(nullptr, 0, worker_thread, ctx, 0, nullptr);
    if (!state->worker) {
        const DWORD code = GetLastError();
        delete ctx;
        state->busy = false;
        state->exitCode = 1;
        state->errorText = L"Cannot start operation: " + win_error(code);
        state->page = Page::Failed;
        apply_page(state);
        return false;
    }
    return true;
}

void start_install(UiState* state) {
    std::wstring dir;
    std::wstring err;
    if (state->options.hasInstallDir) {
        dir = state->options.installDir;
    } else if (!default_install_dir(state->allUsers, dir, err)) {
        MessageBoxW(state->hwnd, err.c_str(), L"Nife Installation Manager Setup",
                    MB_OK | MB_ICONERROR);
        return;
    }
    if (!validate_target_path(dir, dir, err)) {
        MessageBoxW(state->hwnd, err.c_str(), L"Nife Installation Manager Setup",
                    MB_OK | MB_ICONERROR);
        return;
    }
    state->installDir = dir;
    state->mode = state->allUsers ? Mode::All : Mode::User;
    state->errorText.clear();
    state->exitCode = 0;
    state->page = Page::Progress;
    apply_page(state);
    start_worker(state, false);
}

void start_uninstall(UiState* state) {
    state->errorText.clear();
    state->exitCode = 0;
    state->page = Page::Progress;
    apply_page(state);
    start_worker(state, true);
}

void finish_primary(UiState* state) {
    if (state->page == Page::InstallDone) {
        const bool checked = SendMessageW(state->hLaunch, BM_GETCHECK, 0, 0) == BST_CHECKED;
        if (checked && !state->options.noLaunch) {
            std::wstring err;
            if (!launch_manager(state->installDir, err)) {
                MessageBoxW(state->hwnd, err.c_str(),
                            L"Nife Installation Manager Setup",
                            MB_OK | MB_ICONWARNING);
            }
        }
        state->exitCode = 0;
        DestroyWindow(state->hwnd);
    } else if (state->page == Page::UninstallDone) {
        state->exitCode = 0;
        DestroyWindow(state->hwnd);
    } else if (state->page == Page::Failed) {
        state->exitCode = 1;
        DestroyWindow(state->hwnd);
    }
}

void on_primary(UiState* state) {
    switch (state->page) {
        case Page::InstallOptions:
            start_install(state);
            break;
        case Page::UninstallConfirm:
            start_uninstall(state);
            break;
        case Page::InstallDone:
        case Page::UninstallDone:
        case Page::Failed:
            finish_primary(state);
            break;
        default:
            break;
    }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return TRUE;
    }
    auto* state = reinterpret_cast<UiState*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!state) return DefWindowProcW(hwnd, message, wp, lp);
    switch (message) {
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            const int code = HIWORD(wp);
            if (id == IDC_RADIO_USER && code == BN_CLICKED) {
                state->allUsers = false;
                update_location_for_mode(state);
                return 0;
            }
            if (id == IDC_RADIO_ALL && code == BN_CLICKED) {
                state->allUsers = true;
                update_location_for_mode(state);
                return 0;
            }
            if (id == IDC_PRIMARY && code == BN_CLICKED) {
                on_primary(state);
                return 0;
            }
            if (id == IDC_CANCEL && code == BN_CLICKED) {
                if (!state->busy) DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_APP_PROGRESS: {
            auto* text = reinterpret_cast<std::wstring*>(lp);
            const int percent = wp > 100 ? 100 : static_cast<int>(wp);
            SendMessageW(state->hProgress, PBM_SETPOS, static_cast<WPARAM>(percent), 0);
            if (text) {
                if (!text->empty()) SetWindowTextW(state->hStatus, text->c_str());
                delete text;
            }
            return 0;
        }
        case WM_APP_DONE: {
            auto* result = reinterpret_cast<WorkResult*>(lp);
            if (state->worker) {
                WaitForSingleObject(state->worker, 5000);
                CloseHandle(state->worker);
                state->worker = nullptr;
            }
            state->busy = false;
            if (result) {
                const bool ok = result->ok;
                const bool uninstall = result->uninstall;
                const std::wstring error = result->error;
                delete result;
                if (ok) {
                    state->exitCode = 0;
                    state->page = uninstall ? Page::UninstallDone : Page::InstallDone;
                } else {
                    state->exitCode = 1;
                    state->errorText = error.empty() ? L"Operation failed." : error;
                    state->page = Page::Failed;
                }
                apply_page(state);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND control = reinterpret_cast<HWND>(lp);
            if (control == state->hLoc) {
                SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
                SetBkColor(dc, GetSysColor(COLOR_WINDOW));
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
            }
            if (control == state->hStatus && state->page == Page::Failed) {
                SetTextColor(dc, RGB(176, 0, 32));
            } else if (control == state->hNoteUser || control == state->hNoteAll) {
                SetTextColor(dc, RGB(90, 90, 90));
            } else {
                SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            }
            SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        }
        case WM_CLOSE:
            if (state->busy) return 0;
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (state->worker) {
                WaitForSingleObject(state->worker, 30000);
                CloseHandle(state->worker);
                state->worker = nullptr;
            }
            PostQuitMessage(state->exitCode);
            return 0;
        case WM_NCDESTROY:
            if (state->fontRegular) {
                DeleteObject(state->fontRegular);
                state->fontRegular = nullptr;
            }
            if (state->fontTitle) {
                DeleteObject(state->fontTitle);
                state->fontTitle = nullptr;
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

bool handle_key_message(HWND hwnd, const MSG& msg) {
    if (msg.message != WM_KEYDOWN) return false;
    if (msg.wParam != VK_RETURN && msg.wParam != VK_ESCAPE) return false;
    auto* state = reinterpret_cast<UiState*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!state) return false;
    if (GetActiveWindow() != hwnd) return false;
    if (msg.wParam == VK_ESCAPE) {
        if (!state->busy) PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return true;
    }
    if (state->busy) return true;
    if (state->page == Page::InstallOptions || state->page == Page::UninstallConfirm) {
        if (GetFocus() == state->hCancel) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return true;
        }
        on_primary(state);
        return true;
    }
    if (state->page == Page::InstallDone || state->page == Page::UninstallDone ||
        state->page == Page::Failed) {
        on_primary(state);
        return true;
    }
    return true;
}

UINT system_dpi() {
    HDC dc = GetDC(nullptr);
    if (!dc) return 96;
    const UINT dpi = static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX));
    ReleaseDC(nullptr, dc);
    return dpi ? dpi : 96;
}

int run_gui(const Options& options, const std::wstring& dir, Mode mode, bool uninstall) {
    UiState state;
    state.hInst = GetModuleHandleW(nullptr);
    state.options = options;
    state.isUninstall = uninstall;
    state.mode = mode;
    state.allUsers = !uninstall && options.allUsers;
    state.installDir = dir;
    state.page = uninstall ? Page::UninstallConfirm : Page::InstallOptions;
    state.dpi = system_dpi();

    INITCOMMONCONTROLSEX common{};
    common.dwSize = sizeof(common);
    common.dwICC = ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&common);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = state.hInst;
    wc.hIcon = LoadIconW(state.hInst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(
        state.hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const DWORD ex_style = WS_EX_CONTROLPARENT;
    RECT rect{0, 0, scale_px(&state, 600), scale_px(&state, 420)};
    AdjustWindowRectEx(&rect, style, FALSE, ex_style);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + ((work.right - work.left) - width) / 2;
    int y = work.top + ((work.bottom - work.top) - height) / 2;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;

    const wchar_t* title = uninstall ? L"Uninstall Nife Installation Manager"
                                     : L"Nife Installation Manager Setup";
    HWND hwnd = CreateWindowExW(ex_style, kWindowClass, title, style, x, y, width, height,
                                nullptr, nullptr, state.hInst, &state);
    if (!hwnd) return 1;
    state.hwnd = hwnd;
    if (wc.hIcon) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(wc.hIcon));
    if (wc.hIconSm) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(wc.hIconSm));
    state.fontRegular = make_font(state.dpi, 9, FW_NORMAL);
    state.fontTitle = make_font(state.dpi, 18, FW_BOLD);
    if (!state.fontRegular || !state.fontTitle || !create_controls(&state)) {
        DestroyWindow(hwnd);
        return 1;
    }
    apply_page(&state);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    focus_page(&state);

    MSG msg{};
    BOOL ret = 0;
    while ((ret = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (handle_key_message(hwnd, msg)) continue;
        if ((msg.hwnd == hwnd || IsChild(hwnd, msg.hwnd)) &&
            IsDialogMessageW(hwnd, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    const int result = ret < 0 ? 1 : static_cast<int>(msg.wParam);
    UnregisterClassW(kWindowClass, state.hInst);
    return result;
}

int run_setup(Options options, const std::wstring& self) {
    std::wstring err;
    if (options.uninstall) {
        std::wstring target_dir;
        if (options.hasTarget || options.hasInstallDir) {
            if (!validate_target_path(options.hasTarget ? options.target : options.installDir, target_dir, err)) {
                return report_fatal(options.silent, L"Uninstall Nife Installation Manager",
                                    err, 1);
            }
        } else {
            if (!iequals(file_name_of(self), kUninstallerExeName)) {
                return report_fatal(
                    options.silent, L"Uninstall Nife Installation Manager",
                    L"Cannot determine the install folder. Run Uninstall.exe from the "
                    L"install folder or pass --target <dir>.",
                    2);
            }
            if (!validate_target_path(parent_dir(self), target_dir, err)) {
                return report_fatal(options.silent, L"Uninstall Nife Installation Manager",
                                    err, 1);
            }
        }
        if (iequals(file_name_of(self), kUninstallerExeName) && !iequals(parent_dir(self), target_dir)) {
            return report_fatal(options.silent, L"Uninstall Nife Installation Manager",
                                L"Run Uninstall.exe from the registered installation folder.", 1);
        }
        const Mode mode = detect_mode_from_marker(target_dir);
        if (mode == Mode::Unset || (options.mode != Mode::Unset && options.mode != mode) ||
            (options.allUsers && mode != Mode::All) || !registered_install(target_dir, mode)) {
            return report_fatal(options.silent, L"Uninstall Nife Installation Manager",
                                L"The folder does not match a registered installation.", 1);
        }
        if (options.silent) {
            if (!perform_uninstall(options, target_dir, mode, nullptr, err)) {
                err_line(L"error: " + err);
                return 1;
            }
            return 0;
        }
        return run_gui(options, target_dir, mode, true);
    }

    const bool all_users = options.allUsers;
    std::wstring initial_dir;
    if (options.hasInstallDir) {
        if (!validate_target_path(options.installDir, initial_dir, err)) {
            return report_fatal(options.silent, L"Nife Installation Manager Setup",
                                err, 1);
        }
    } else if (!default_install_dir(all_users, initial_dir, err) ||
               !validate_target_path(initial_dir, initial_dir, err)) {
        return report_fatal(options.silent, L"Nife Installation Manager Setup",
                            err, 1);
    }
    if (options.silent) {
        if (!perform_install(options, initial_dir, all_users, nullptr, err)) {
            err_line(L"error: " + err);
            return 1;
        }
        if (!options.noLaunch) {
            std::wstring launch_err;
            if (!launch_manager(initial_dir, launch_err)) {
                err_line(L"warning: " + launch_err);
            }
        }
        return 0;
    }
    return run_gui(options, initial_dir, all_users ? Mode::All : Mode::User, false);
}

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* raw = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> argv;
    if (raw) {
        for (int i = 1; i < argc; ++i) argv.emplace_back(raw[i]);
        LocalFree(raw);
    }
    Options options;
    std::wstring err;
    if (!parse_args(argv, options, err)) {
        err_line(L"error: " + err);
        err_line(L"Run with --help for usage.");
        return 2;
    }
    if (options.help) {
        write_console(STD_OUTPUT_HANDLE, wide_to_utf8(kUsage) + "\r\n");
        return 0;
    }
    if (options.version) {
        out_line(std::wstring(L"Nife Installation Manager Setup ") + NIFE_MANAGER_VERSION);
        return 0;
    }
    const std::wstring self = module_path();
    if (!self.empty() && iequals(file_name_of(self), kUninstallerExeName)) {
        options.uninstall = true;
    }
    if (!check_elevation(elevated_process)) {
        return report_fatal(options.silent, L"Nife Installation Manager Setup",
                            L"Cannot determine the setup process privileges.", 1);
    }
    if (elevated_process) options.noLaunch = true;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const int result = run_setup(options, self);
    finish_cleanup();
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
