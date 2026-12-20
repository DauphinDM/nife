#ifndef NIFEWEB_PACK_MANIFEST_H
#define NIFEWEB_PACK_MANIFEST_H

#include <filesystem>
#include <string>
#include <string_view>

namespace nifewebpack {

struct Manifest {
    std::string name;
    std::string entry;
    int width = 0;
    int height = 0;
};

bool isValidDisplayName(std::string_view name, std::string& error);
bool parseManifest(std::string_view bytes, Manifest& out, std::string& error);
bool loadManifestFile(const std::filesystem::path& path, Manifest& out, std::string& error);
std::string escapeJsonString(std::string_view text);

}

#endif
