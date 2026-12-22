#include "../native/installer/nifeinstall.h"
#include <windows.h>
#include <cstdio>
#include <cstring>

int main(int argc, char **argv) {
    if (argc < 3 || nifeinstall_abi_version() != 1) return 1;
    auto handle = nifeinstall_create(argv[1]);
    static char reply[NIFEINSTALL_MESSAGE_MAX];
    if (!handle) {
        nifeinstall_last_error(0, reply, sizeof(reply));
        std::fprintf(stderr, "%s\n", reply);
        return 2;
    }
    for (int i = 2; i < argc; ++i) {
        if (nifeinstall_send(handle, argv[i], std::strlen(argv[i])) != 0) return 3;
        const auto deadline = GetTickCount64() + 15000;
        for (;;) {
            if (GetTickCount64() >= deadline) return 4;
            auto result = nifeinstall_poll(handle, reply, 1);
            if (!result) {
                Sleep(10);
                continue;
            }
            if (result != NIFEINSTALL_ERROR_BUFFER_TOO_SMALL) return 5;
            auto size = nifeinstall_poll(handle, reply, sizeof(reply));
            if (size <= 0 || size >= NIFEINSTALL_MESSAGE_MAX || reply[size]) return 6;
            std::puts(reply);
            if (std::strstr(reply, "\"ok\"")) break;
        }
    }
    nifeinstall_destroy(handle);
    return nifeinstall_poll(handle, reply, sizeof(reply)) == NIFEINSTALL_ERROR_UNKNOWN_HANDLE ? 0 : 7;
}
