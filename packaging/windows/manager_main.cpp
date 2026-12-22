#include "manager_core.h"

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

static int launchManager() {
    std::wstring dir(32768, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, dir.data(), static_cast<DWORD>(dir.size()));
    if (!length || length >= dir.size()) return 1;
    dir.resize(length);
    dir.resize(dir.find_last_of(L'\\') + 1);
    if (dir.empty()) return 1;
    for (auto file : {L"manager.nwap", L"nifeinstall.dll", L"nifeweb.dll", L"WebView2Loader.dll"}) {
        DWORD attrs = GetFileAttributesW((dir + file).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return 1;
    }
    const auto host = dir + L"NifeManagerHost.exe";
    const auto pack = dir + L"manager.nwap";
    auto command = L"\"" + host + L"\" \"" + pack + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, dir.c_str(), &startup, &process)) return 1;
    CloseHandle(process.hThread);
    DWORD status = 1;
    if (WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    return static_cast<int>(status);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (argv == nullptr) return 1;
    std::vector<std::wstring> args;
    for (int i = 1; i < count; ++i) args.emplace_back(argv[i]);
    LocalFree(argv);
    if (!args.empty()) return nife_manager::runCli(args);
    int status = launchManager();
    if (status != 0)
        MessageBoxW(nullptr, L"The manager window failed. Install or repair the Microsoft Edge "
                    L"WebView2 Runtime, then reinstall the complete Nife Installation Manager package.",
                    L"Nife Installation Manager", MB_OK | MB_ICONERROR);
    return status;
}
