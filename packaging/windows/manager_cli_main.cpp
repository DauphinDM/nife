#include "manager_core.h"

int wmain(int argc, wchar_t** argv) {
    return nife_manager::runCli({argv + 1, argv + argc});
}
