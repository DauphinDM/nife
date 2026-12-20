#ifndef NIFEWEB_PACK_SCAFFOLD_H
#define NIFEWEB_PACK_SCAFFOLD_H

#include <filesystem>
#include <string>
#include <string_view>

namespace nifewebpack {

bool createScaffold(const std::filesystem::path& target, std::string_view name,
                    std::string& error);

}

#endif
