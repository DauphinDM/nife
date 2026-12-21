#include "manager_core.h"

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

int runManagerGui(HINSTANCE instance, int show);

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int count = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (argv == nullptr) return 1;
    std::vector<std::wstring> args;
    for (int i = 1; i < count; ++i) args.emplace_back(argv[i]);
    LocalFree(argv);
    if (!args.empty()) return nife_manager::runCli(args);
    return runManagerGui(instance, show);
}
