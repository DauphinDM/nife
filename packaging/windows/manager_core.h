#ifndef NIFE_MANAGER_CORE_H
#define NIFE_MANAGER_CORE_H

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#ifndef NIFE_MANAGER_VERSION
#define NIFE_MANAGER_VERSION "0.8.1"
#endif

namespace nife_manager {

struct Release {
    std::wstring id;
    std::wstring tag;
    std::wstring version;
    std::wstring baseVersion;
    std::wstring channel;
    std::wstring title;
    std::wstring publishedAt;
    std::wstring notes;
    bool prerelease = false;
    std::wstring assetName;
    std::uint64_t assetSize = 0;
    std::wstring digest;
    std::wstring downloadUrl;
    std::wstring commit;
    std::wstring catalogRef;

    bool isNightly() const { return channel == L"nightly"; }
};

struct Component {
    std::wstring id;
    std::wstring name;
    std::wstring description;
    std::wstring group;
    std::vector<std::wstring> dependencies;
    bool installed = false;
    std::uint64_t size = 0;
};

struct Catalog {
    std::wstring version;
    bool legacy = false;
    std::vector<Component> components;
};

struct InstalledVersion {
    std::wstring id;
    std::wstring baseVersion;
    std::wstring channel;
    std::vector<std::wstring> components;
    bool isDefault = false;
};

struct Progress {
    std::wstring operation;
    std::wstring phase;
    std::uint64_t done = 0;
    std::uint64_t total = 0;
    std::wstring message;
};

using ProgressCallback = std::function<void(const Progress&)>;

std::string managerVersion();
std::wstring managerVersionW();

std::wstring defaultRootPath();

bool resolveComponentSelection(const Catalog& catalog,
                               const std::vector<std::wstring>& requested,
                               std::vector<bool>& selected,
                               std::wstring& error);

class Manager {
public:
    Manager();
    ~Manager();
    Manager(Manager&&) noexcept;
    Manager& operator=(Manager&&) noexcept;
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    std::wstring root() const { return root_; }

    bool setRoot(const std::wstring& input, std::wstring& error);

    bool loadConfig(std::wstring& error);
    bool saveConfig(std::wstring& error) const;

    std::wstring defaultVersion() const;

    bool fetchReleases(std::vector<Release>& releases, std::wstring& error) const;

    bool fetchCatalog(const Release& release, Catalog& catalog,
                      std::wstring& error) const;

    bool scanInstalled(std::vector<InstalledVersion>& installed,
                       std::wstring& error) const;

    bool install(const Release& release,
                 const std::vector<std::wstring>& desiredComponents,
                 const ProgressCallback& progress, std::wstring& error);

    bool repair(const Release& release, const ProgressCallback& progress,
                std::wstring& error);

    bool uninstall(const std::wstring& versionId, std::wstring& error);

    bool setDefault(const std::wstring& versionId, std::wstring& error);

    bool openRoot(std::wstring& error) const;

private:
    std::wstring root_;
};

int runCli(const std::vector<std::wstring>& args);

}

#endif
