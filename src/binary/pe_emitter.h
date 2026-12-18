#pragma once

#include <cstdint>
#include <vector>

#include "machine/module.h"

namespace nife {

std::vector<std::uint8_t> emit_pe(const MachineModule& module);

}
