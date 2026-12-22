#include "nifeinstall.h"

#include <archive.h>
#include <archive_entry.h>
#include <curl/curl.h>
#include <glib.h>
#include <json-c/json.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <stdexcept>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
namespace fs = std::filesystem;
using std::string;
using Names = std::set<string>;
constexpr size_t kBridgeLimit = 65536;
constexpr size_t kMaxJsonBodyBytes = 16u << 20;
constexpr size_t kMaxDecompressedBytes = 512u << 20;
constexpr size_t kMaxFileBytes = 256u << 20;
constexpr size_t kMaxEntries = 65536;
constexpr size_t kMaxPathBytes = 4096;
thread_local string g_threadError;

void check(bool valid, const string &message) {
    if (!valid) throw std::runtime_error(message);
}

string env(const char *key, string fallback = {}) {
    const auto value = g_getenv(key);
    return value && *value ? value : fallback;
}

string lowerAscii(string value) {
    for (char &ch : value) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return value;
}

string truncateUtf8(string text, size_t limit) {
    if (text.size() > limit) {
        while (limit && (text[limit] & 0xc0) == 0x80) --limit;
        text.resize(limit);
    }
    return text;
}

struct Json {
    std::shared_ptr<json_object> value;
    explicit Json(json_object *owned) : value(owned, json_object_put) {}
    Json() : Json(json_object_new_object()) {}
    Json(const string &s) : Json(json_object_new_string_len(s.data(), s.size())) {}
    Json(const char *s) : Json(string(s)) {}
    Json(bool b) : Json(json_object_new_boolean(b)) {}
    Json(int64_t n) : Json(json_object_new_int64(n)) {}
    Json(std::initializer_list<std::pair<const char *, Json>> fields) : Json() {
        for (auto &[key, item] : fields) set(key, item);
    }
    static Json parse(const string &text) {
        std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new(), json_tokener_free);
        json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
        Json result(json_tokener_parse_ex(parser.get(), text.data(), text.size()));
        check(result.value && json_tokener_get_parse_end(parser.get()) == text.size(), "Invalid JSON");
        return result;
    }
    static Json array() { return Json(json_object_new_array()); }
    bool is(json_type type) const { return json_object_is_type(value.get(), type); }
    Json operator[](const char *name) const {
        return Json(json_object_get(json_object_object_get(value.get(), name)));
    }
    void set(const char *name, const Json &item) {
        json_object_object_add(value.get(), name, json_object_get(item.value.get()));
    }
    void add(const Json &item) { json_object_array_add(value.get(), json_object_get(item.value.get())); }
    std::vector<Json> items() const {
        check(is(json_type_array), "Expected a JSON array");
        std::vector<Json> result;
        for (size_t i = 0; i < json_object_array_length(value.get()); ++i)
            result.emplace_back(json_object_get(json_object_array_get_idx(value.get(), i)));
        return result;
    }
    string text() const {
        if (!is(json_type_string)) return {};
        string s = json_object_get_string(value.get());
        check(s.size() == size_t(json_object_get_string_len(value.get())), "Invalid NUL in string");
        return s;
    }
    int64_t number() const { return is(json_type_int) ? json_object_get_int64(value.get()) : 0; }
    bool flag() const { return json_object_get_boolean(value.get()); }
    string dump() const { return json_object_to_json_string_ext(value.get(), JSON_C_TO_STRING_PLAIN); }
};

Json names(const Names &values) {
    auto result = Json::array();
    for (auto &value : values) result.add(value);
    return result;
}

bool validVersion(const string &id) {
    static const std::regex stable(R"([0-9]+\.[0-9]+\.[0-9]+)");
    return id == "nightly" || (id.size() <= 64 && std::regex_match(id, stable));
}

struct Transfer {
    string bytes;
    size_t limit;
    const std::atomic<bool> &stop;

    static size_t receive(char *data, size_t size, size_t count, void *ctx) noexcept {
        auto &self = *static_cast<Transfer *>(ctx);
        size_t length = size * count;
        if (self.stop || length > self.limit - self.bytes.size()) return 0;
        try {
            self.bytes.append(data, length);
            return length;
        } catch (...) {
            return 0;
        }
    }
    static int cancel(void *ctx, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        return static_cast<Transfer *>(ctx)->stop.load();
    }
};

string fetch(const string &url, const std::atomic<bool> &stop, size_t limit = kMaxJsonBodyBytes,
             bool allowMissing = false) {
    static const std::regex local(R"(^http://(localhost|127\.0\.0\.1|\[::1\])(:[0-9]{1,5})?/)");
    const bool fixture = std::regex_search(url, local);
    check(fixture || url.starts_with("https://"), "HTTPS required except for localhost fixtures");
    Transfer data{{}, limit, stop};
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    auto c = curl.get();
    check(c, "Cannot initialize libcurl");
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Nife-Installation-Manager");
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, fixture ? "http" : "https");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    if (fixture) curl_easy_setopt(c, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 180L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Transfer::receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &data);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, Transfer::cancel);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &data);
    auto code = curl_easy_perform(c);
    check(code == CURLE_OK, string("Download failed: ") + curl_easy_strerror(code));
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (allowMissing && status == 404) return {};
    check(status == 200 && !data.bytes.empty(), "Download failed (HTTP " + std::to_string(status) + ")");
    return std::move(data.bytes);
}

struct Release {
    Json info;
    string url;
};

string commitSha(const Json &release) {
    static const std::regex pin(R"(\*\*Commit:\*\*\s{0,16}\[([a-fA-F0-9]{40})\])");
    static const std::regex sha("[a-fA-F0-9]{40}");
    const string body = release["body"].text();
    std::smatch match;
    if (std::regex_search(body, match, pin)) return match[1];
    auto target = release["target_commitish"].text();
    return std::regex_match(target, sha) ? target : "";
}

using Releases = std::map<string, Release>;

Json refresh(Releases &cache, const std::atomic<bool> &stop) {
    auto api = env("NIFE_MANAGER_API_BASE", "https://api.github.com");
    auto list = Json::parse(fetch(api + "/repos/DauphinDM/nife/releases?per_page=100", stop));
    static const std::regex assetName(R"(nife-([0-9]+\.[0-9]+\.[0-9]+)-linux-x64\.tar\.gz)");
    Releases fresh;
    auto result = Json::array();
    constexpr size_t budget = kBridgeLimit - 256;
    size_t serialized = 2;
    for (auto &release : list.items()) {
        string tag = release["tag_name"].text();
        bool nightly = tag == "nightly";
        if (release["draft"].flag() || (!nightly && (!tag.starts_with("v") || release["prerelease"].flag()))) continue;
        if (!release["assets"].is(json_type_array)) continue;
        for (auto &asset : release["assets"].items()) {
            auto name = asset["name"].text();
            std::smatch match;
            if (name.size() > 128 || !std::regex_match(name, match, assetName)) continue;
            string base = match[1], id = nightly ? tag : base;
            if (!validVersion(base) || (!nightly && tag != "v" + base) || fresh.contains(id)) continue;
            Json info{{"id", id}, {"tag", tag}, {"version", base}, {"baseVersion", base},
                      {"channel", nightly ? "nightly" : "stable"}, {"prerelease", nightly},
                      {"title", truncateUtf8(release["name"].text(), 128)},
                      {"notes", truncateUtf8(release["body"].text(), 2048)},
                      {"publishedAt", release["published_at"].text()}, {"assetName", name},
                      {"assetSize", asset["size"].number()}, {"digest", asset["digest"].text()},
                      {"commit", commitSha(release)}};
            serialized += info.dump().size() + 1;
            fresh.emplace(id, Release{info, asset["browser_download_url"].text()});
            result.add(info);
            break;
        }
    }
    auto entries = result.items();
    for (auto i = entries.rbegin(); i != entries.rend() && serialized > budget; ++i) {
        serialized -= (*i)["notes"].dump().size() - 2;
        i->set("notes", "");
    }
    check(serialized <= budget, "Release metadata exceeds the message limit");
    cache.swap(fresh);
    return {{"releases", result}};
}

struct Component {
    string name, description, group;
    Names dependencies;
};

struct Catalog {
    std::map<string, Component> components;
    Names files;
    bool legacy = false;

    Catalog(const Release &release, const std::atomic<bool> &stop) {
        const auto &info = release.info;
        bool nightly = info["id"].text() == "nightly";
        string ref = info[nightly ? "commit" : "tag"].text();
        check(!ref.empty(), "Nightly requires a pinned commit SHA. Refresh releases.");
        string raw = env("NIFE_MANAGER_RAW_BASE", "https://raw.githubusercontent.com");
        auto data = fetch(raw + "/DauphinDM/nife/" + ref + "/lib/catalog.json", stop, kMaxJsonBodyBytes, !nightly);
        components["compiler"] = {"Compiler", "Nife compiler and native tools", "Toolchain", {}};
        components["examples"] = {"Examples", "Examples and shaders", "Extras", {}};
        components["docs"] = {"Documentation", "Offline documentation", "Extras", {}};
        if (info["baseVersion"].text() != "0.4.0")
            components["engine"] = {"Engine", "Engine sources", "Extras", {}};
        legacy = data.empty();
        if (legacy) {
            components["libraries"] = {"Libraries", "All libraries", "Libraries", {}};
            return;
        }
        static const std::regex identifier("[A-Za-z_][A-Za-z_0-9]*");
        auto libraries = Json::parse(data).items();
        check(!libraries.empty() && libraries.size() <= 512, "Invalid library catalog");
        for (auto &lib : libraries) {
            auto name = lib["name"].text();
            string id = "lib-" + lowerAscii(name);
            check(name.size() <= 128 && std::regex_match(name, identifier) && !components.contains(id),
                  "Invalid or duplicate library name in catalog");
            auto &component = components[id];
            component = {name, lib["description"].text(), lib["group"].text(), {}};
            if (lib["requires"].value)
                for (auto &dep : lib["requires"].items())
                    component.dependencies.insert("lib-" + lowerAscii(dep.text()));
            files.insert("share/nife/lib/" + name + ".nife");
        }
        for (auto &[id, component] : components)
            for (auto &dep : component.dependencies)
                check(components.contains(dep), "Missing library dependency: " + dep);
    }

    Json describe(const string &version, const Names &installed) const {
        Json items = Json::array();
        for (auto &[id, c] : components)
            items.add({{"id", id}, {"name", c.name}, {"description", c.description}, {"group", c.group},
                       {"requires", names(c.dependencies)}, {"installed", installed.contains(id)}});
        return {{"version", version}, {"legacy", legacy}, {"components", items}};
    }

    Names expand(Names wanted) const {
        if (wanted.erase("all"))
            for (auto &[id, c] : components) wanted.insert(id);
        check(!wanted.empty(), "Select at least one component");
        Names expanded;
        while (!wanted.empty()) {
            string id = *wanted.begin();
            wanted.erase(wanted.begin());
            check(components.contains(id), "Unknown component: " + id);
            if (!expanded.insert(id).second) continue;
            const auto &deps = components.at(id).dependencies;
            wanted.insert(deps.begin(), deps.end());
        }
        return expanded;
    }

    string classify(const string &path) const {
        if (path.starts_with("share/nife/lib/") && path.ends_with(".nife")) {
            check(legacy || files.contains(path), "Library does not match catalog: " + path);
            return legacy ? "libraries" : "lib-" + lowerAscii(fs::path(path).stem().string());
        }
        if (path.starts_with("share/nife/examples/") || path.starts_with("share/nife/shaders/")) return "examples";
        if (path.starts_with("engine/") || path.starts_with("share/nife/engine/")) return "engine";
        if (path.starts_with("share/doc/nife/")) return "docs";
        return "compiler";
    }
};

bool directory(const fs::path &path) { return fs::is_directory(fs::symlink_status(path)); }
bool regular(const fs::path &path) { return fs::is_regular_file(fs::symlink_status(path)); }

void writeFile(const fs::path &path, const string &data) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path);
    out << data;
    out.close();
}

string readMarker(const fs::path &path) {
    if (!regular(path) || fs::file_size(path) > 256) return {};
    std::ifstream in(path);
    string value;
    in >> value;
    return value;
}

Names installed(const fs::path &version) {
    Names ids;
    if (!directory(version) || !directory(version / ".installed")) return ids;
    for (auto &item : fs::directory_iterator(version / ".installed")) {
        string name = item.path().filename();
        if (regular(item.path()) && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == string::npos)
            ids.insert(name);
    }
    return ids;
}

Json snapshot(const fs::path &root) {
    auto active = readMarker(root / ".default");
    auto versions = Json::array();
    for (auto &item : fs::directory_iterator(root)) {
        string id = item.path().filename();
        if (!validVersion(id)) continue;
        auto components = installed(item.path());
        if (components.empty()) continue;
        string base = id == "nightly" ? readMarker(item.path() / ".baseVersion") : id;
        versions.add({{"id", id}, {"baseVersion", base}, {"channel", id == "nightly" ? "nightly" : "stable"},
                      {"components", names(components)}, {"isDefault", active == id},
                      {"meta", Json{{"commit", readMarker(item.path() / ".commit")}}}});
    }
    return {{"root", root.string()}, {"defaultVersion", active}, {"installed", versions}};
}

struct Stage {
    fs::path path;
    explicit Stage(const fs::path &root) {
        string pattern = root / ".nife-XXXXXX";
        check(mkdtemp(pattern.data()), "Cannot create staging directory in " + root.string());
        path = pattern;
    }
    ~Stage() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

string download(const Release &release, const std::atomic<bool> &stop) {
    auto digest = lowerAscii(release.info["digest"].text());
    static const std::regex sha("sha256:[a-f0-9]{64}");
    check(std::regex_match(digest, sha), "Missing or invalid SHA-256 asset digest");
    auto size = release.info["assetSize"].number();
    check(size > 0 && size <= int64_t(kMaxFileBytes), "Invalid asset size");
    string bytes = fetch(release.url, stop, size);
    std::unique_ptr<gchar, decltype(&g_free)> hash(
        g_compute_checksum_for_data(G_CHECKSUM_SHA256, reinterpret_cast<const guchar *>(bytes.data()), bytes.size()),
        g_free);
    check(bytes.size() == size_t(size) && hash && digest.substr(7) == hash.get(), "SHA-256 checksum mismatch");
    return bytes;
}

Names extract(const string &bytes, const string &asset, const fs::path &stage, const Catalog &catalog,
              const Names &wanted, const Names &existing, const std::atomic<bool> &stop) {
    std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    auto ar = reader.get();
    check(ar && archive_read_support_filter_gzip(ar) == ARCHIVE_OK &&
              archive_read_support_format_tar(ar) == ARCHIVE_OK &&
              archive_read_open_memory(ar, bytes.data(), bytes.size()) == ARCHIVE_OK &&
              archive_filter_code(ar, 0) == ARCHIVE_FILTER_GZIP,
          "Invalid tar.gz archive");
    const string top = asset.substr(0, asset.size() - strlen(".tar.gz"));
    size_t entries = 0, total = 0;
    Names seen, present, libraries, managed;
    archive_entry *entry;
    int status;
    std::array<char, 65536> block;
    while ((status = archive_read_next_header(ar, &entry)) == ARCHIVE_OK) {
        check(!stop && ++entries <= kMaxEntries, "Extraction cancelled or too many archive entries");
        auto type = archive_entry_filetype(entry);
        check((type == AE_IFDIR || type == AE_IFREG) && !archive_entry_hardlink(entry) &&
                  !archive_entry_symlink(entry) && !archive_entry_is_encrypted(entry) &&
                  !archive_entry_sparse_count(entry), "Unsafe link or special file in archive");
        auto size = archive_entry_size(entry);
        check(size >= 0 && size <= int64_t(kMaxFileBytes) && (type == AE_IFREG || !size) &&
                  (total += size) <= kMaxDecompressedBytes, "Invalid archive entry size");
        const char *path = archive_entry_pathname(entry);
        check(path && strlen(path) <= kMaxPathBytes && !strchr(path, '\\'), "Invalid archive path");
        string name(path);
        if (type == AE_IFDIR && name.ends_with('/')) name.pop_back();
        if (name == top && type == AE_IFDIR) continue;
        check(name.starts_with(top + "/"), "Wrong archive root");
        name.erase(0, top.size() + 1);
        check(!name.empty() && name.front() != '/' && name.front() != '.' && !name.ends_with('/') &&
                  name.find("//") == string::npos && name.find("/../") == string::npos &&
                  name.find("/./") == string::npos && !name.ends_with("/..") && !name.ends_with("/.") &&
                  seen.insert(name).second, "Unsafe or duplicate archive path");
        if (type == AE_IFDIR) continue;
        const auto component = catalog.classify(name);
        if (component.starts_with("lib-")) libraries.insert(name);
        present.insert(component);
        if (existing.contains(component)) managed.insert(name);
        if (!wanted.contains(component)) continue;
        auto file = stage / name;
        fs::create_directories(file.parent_path());
        std::ofstream out;
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.open(file, std::ios::binary);
        while (size > 0) {
            auto n = archive_read_data(ar, block.data(), block.size());
            check(!stop && n > 0 && n <= size, "Incomplete archive entry");
            out.write(block.data(), n);
            size -= n;
        }
        out.close();
        if ((archive_entry_perm(entry) & 0111) || name == "bin/nifec")
            fs::permissions(file, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                            fs::perm_options::add);
    }
    check(status == ARCHIVE_EOF && archive_read_close(ar) == ARCHIVE_OK, "Corrupt archive");
    check(libraries == catalog.files, "Archive libraries do not match the catalog");
    for (auto &component : wanted)
        check(present.contains(component), "Archive missing component: " + component);
    check(!wanted.contains("compiler") || (regular(stage / "bin/nifec") && fs::file_size(stage / "bin/nifec")),
          "Archive missing compiler");
    return managed;
}

void preserveLocal(const fs::path &target, const fs::path &tree, const Names &managed,
                   const std::atomic<bool> &stop) {
    for (const auto &item : fs::recursive_directory_iterator(target)) {
        check(!stop, "Installation cancelled");
        auto relative = item.path().lexically_relative(target);
        auto status = item.symlink_status();
        check(fs::is_regular_file(status) || fs::is_directory(status),
              "Unsafe link or special file: " + relative.string());
        if (*relative.begin() == ".installed" || relative == ".baseVersion" || relative == ".commit") continue;
        auto destination = tree / relative;
        if (fs::is_directory(status)) {
            fs::create_directory(destination, item.path());
        } else if (!managed.contains(relative.string())) {
            fs::create_hard_link(item.path(), destination);
        }
    }
}

fs::path home() { return env("HOME", g_get_home_dir()); }
fs::path dataHome() { return env("XDG_DATA_HOME", home() / ".local/share"); }

void desktop() {
    string app = env("APPIMAGE");
    if (env("NIFE_MANAGER_NO_DESKTOP") == "1" || !fs::path(app).is_absolute() ||
        app.find_first_of("\"\\`$%\r\n") != string::npos || !regular(app)) return;
    auto apps = dataHome() / "applications";
    fs::create_directories(apps);
    Stage temp(apps);
    string icon = "nife-installation-manager";
    auto source = env("NIFE_MANAGER_ICON");
    if (regular(source)) {
        auto icons = dataHome() / "icons/hicolor/256x256/apps";
        fs::create_directories(icons);
        Stage image(icons);
        fs::copy_file(source, image.path / "icon.png");
        fs::rename(image.path / "icon.png", icons / (icon + ".png"));
    }
    writeFile(temp.path / "entry", "[Desktop Entry]\nType=Application\nName=Nife Installation Manager\nExec=\"" +
              app + "\"\nIcon=" + icon + "\nTerminal=false\nCategories=Development;\n");
    fs::rename(temp.path / "entry", apps / (icon + ".desktop"));
}

bool pointsInto(const fs::path &link, const fs::path &root) {
    if (!fs::is_symlink(link)) return false;
    auto target = (link.parent_path() / fs::read_symlink(link)).lexically_normal();
    auto relative = target.lexically_relative(root);
    return !relative.empty() && *relative.begin() != "..";
}

void setDefault(const fs::path &root, const string &id) {
    auto tool = root / id / "bin/nifec";
    auto bin = root / "bin";
    auto link = bin / "nifec";
    check(installed(root / id).contains("compiler") && directory(tool.parent_path()) && regular(tool) &&
              access(tool.c_str(), X_OK) == 0, "Install or repair the compiler first");
    fs::create_directory(bin);
    check(directory(bin) && (!fs::exists(fs::symlink_status(link)) || pointsInto(link, root)),
          "Refusing to overwrite an unrelated compiler");
    Stage stage(root);
    writeFile(stage.path / "default", id + "\n");
    fs::create_symlink(tool, stage.path / "nifec");
    if (fs::is_symlink(link)) fs::copy_symlink(link, stage.path / "old");
    fs::rename(stage.path / "nifec", link);
    try {
        fs::rename(stage.path / "default", root / ".default");
    } catch (...) {
        if (fs::is_symlink(stage.path / "old")) fs::rename(stage.path / "old", link);
        else fs::remove(link);
        throw;
    }
    auto user = home() / ".local/bin/nifec";
    if (user == link) return;
    fs::create_directories(user.parent_path());
    if (pointsInto(user, root)) {
        Stage local(user.parent_path());
        fs::create_symlink(link, local.path / "nifec");
        fs::rename(local.path / "nifec", user);
    } else if (!fs::exists(fs::symlink_status(user))) fs::create_symlink(link, user);
}

void clearDefault(const fs::path &root, const fs::path &stage) {
    auto link = root / "bin/nifec";
    auto marker = root / ".default";
    bool managed = directory(root / "bin") && pointsInto(link, root);
    if (managed) fs::rename(link, stage / "nifec");
    try {
        fs::rename(marker, stage / "default");
        auto user = home() / ".local/bin/nifec";
        if (pointsInto(user, root)) fs::remove(user);
    } catch (...) {
        if (fs::exists(stage / "default")) fs::rename(stage / "default", marker);
        if (managed) fs::rename(stage / "nifec", link);
        throw;
    }
}

void publish(Stage &stage, const fs::path &from, const fs::path &to, unsigned flags,
             const fs::path &root, bool clear) {
    if (renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), flags))
        throw std::system_error(errno, std::generic_category(), "Cannot publish installation");
    if (!clear) return;
    try {
        clearDefault(root, stage.path);
    } catch (...) {
        if (renameat2(AT_FDCWD, to.c_str(), AT_FDCWD, from.c_str(), flags)) {
            auto backup = std::move(stage.path);
            stage.path.clear();
            throw std::runtime_error("Rollback failed; retained backup in " + backup.string());
        }
        throw;
    }
}

struct RootLock {
    int fd;
    explicit RootLock(const fs::path &root) : fd(open(root.c_str(), O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)) {
        if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) {
            if (fd >= 0) close(fd);
            throw std::runtime_error("Installation root inaccessible or busy");
        }
    }
    ~RootLock() { close(fd); }
};

struct Manager {
    fs::path root;
    Releases releases;
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<string> requests, responses;
    string error, command;
    int64_t id = 0;
    std::atomic<bool> stop{false};
    std::thread worker;

    explicit Manager(fs::path path) : root(std::move(path)) {
        check(root.is_absolute() && root != root.root_path(), "Choose an absolute installation directory");
        fs::create_directories(root);
        root = fs::canonical(root);
        check(root != root.root_path(), "Cannot install at filesystem root");
        worker = std::thread([this] { run(); });
    }
    ~Manager() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        ready.notify_all();
        worker.join();
    }

    void progress(const string &phase, int64_t done, int64_t total, const string &message) {
        Json event{{"event", "progress"}, {"id", id}, {"operation", command}, {"phase", phase},
                   {"done", done}, {"total", total}, {"message", message}};
        std::lock_guard lock(mutex);
        if (responses.size() < 64) responses.push_back(event.dump());
    }

    Json execute(const Json &request) {
        command = request["command"].text();
        if (command == "refresh") {
            progress("download", 0, 1, "Fetching releases");
            auto result = refresh(releases, stop);
            progress("done", 1, 1, "Releases updated");
            return result;
        }
        if (command == "snapshot") return snapshot(root);
        string version = request["version"].text();
        if (command == "open_folder" && version.empty()) {
            openFolder(root);
            return {};
        }
        check(validVersion(version), "Invalid version");
        auto target = root / version;
        if (command == "open_folder") {
            check(!installed(target).empty(), "Version not installed");
            openFolder(target);
            return {};
        }
        RootLock lock(root);
        auto existing = installed(target);
        bool active = readMarker(root / ".default") == version;
        if (command == "set_default") {
            setDefault(root, version);
        } else if (command == "uninstall") {
            check(!existing.empty(), "Version not installed");
            progress("remove", 0, 1, "Removing " + version);
            Stage stage(root);
            publish(stage, target, stage.path / "removed", RENAME_NOREPLACE, root, active);
            progress("done", 1, 1, "Removed " + version);
        } else {
            check(command == "catalog" || command == "install" || command == "repair", "Unknown command");
            if (releases.empty()) refresh(releases, stop);
            check(releases.contains(version), "Release not found. Refresh releases.");
            const auto &release = releases.at(version);
            Catalog catalog(release, stop);
            if (command == "catalog") return catalog.describe(version, existing);
            check(!existing.empty() || !fs::exists(fs::symlink_status(target)),
                  "Refusing to replace an unmanaged directory");
            Names selected;
            if (command == "repair") {
                check(!existing.empty(), "Version not installed");
                selected = existing;
            } else {
                for (auto &item : request["components"].items()) selected.insert(item.text());
            }
            auto wanted = catalog.expand(selected);
            progress("download", 0, 3, "Downloading " + version);
            auto content = download(release, stop);
            progress("extract", 1, 3, "Extracting verified files");
            Stage stage(root);
            auto tree = stage.path / "tree";
            fs::create_directory(tree);
            auto managed = extract(content, release.info["assetName"].text(), tree, catalog, wanted, existing, stop);
            progress("install", 2, 3, "Installing " + version);
            if (!existing.empty()) preserveLocal(target, tree, managed, stop);
            writeFile(tree / ".baseVersion", release.info["baseVersion"].text());
            writeFile(tree / ".commit", release.info["commit"].text());
            fs::create_directory(tree / ".installed");
            for (auto &component : wanted) writeFile(tree / ".installed" / component, version + "\n");
            check(!stop, "Installation cancelled");
            auto flags = existing.empty() ? RENAME_NOREPLACE : RENAME_EXCHANGE;
            publish(stage, tree, target, flags, root, active && !wanted.contains("compiler"));
            progress("done", 3, 3, "Installed " + version);
        }
        return snapshot(root);
    }

    void openFolder(const fs::path &path) {
        check(env("NIFE_MANAGER_NO_DESKTOP") != "1", "Desktop integration is disabled");
        string program = "xdg-open", folder = path;
        gchar *args[] = {program.data(), folder.data(), nullptr};
        check(g_spawn_async(nullptr, args, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr),
              "Cannot start xdg-open");
    }

    void run() {
        try {
            desktop();
        } catch (const std::exception &) {
        }
        for (;;) {
            std::unique_lock lock(mutex);
            ready.wait(lock, [&] { return stop || (!requests.empty() && responses.size() < 64); });
            if (stop) return;
            auto input = std::move(requests.front());
            requests.pop_front();
            lock.unlock();
            id = 0;
            string response, failure;
            try {
                auto request = Json::parse(input);
                check(request.is(json_type_object) && request["id"].is(json_type_int), "Expected numeric request id");
                id = request["id"].number();
                auto data = execute(request);
                response = Json{{"id", id}, {"ok", true}, {"data", data}}.dump();
                check(response.size() <= kBridgeLimit && g_utf8_validate(response.data(), response.size(), nullptr),
                      "Response exceeds the bridge limit or contains invalid UTF-8");
            } catch (const std::exception &e) {
                failure = g_utf8_validate(e.what(), -1, nullptr) ? truncateUtf8(e.what(), 4095) : "Operation failed";
                response = Json{{"id", id}, {"ok", false}, {"error", failure}}.dump();
            }
            lock.lock();
            if (!failure.empty()) error = failure;
            responses.push_back(std::move(response));
        }
    }
};

std::mutex handlesMutex;
std::map<uint64_t, std::unique_ptr<Manager>> handles;
uint64_t nextHandle = 1;

int32_t copyText(const string &text, void *out, int32_t capacity) {
    if (!out || capacity <= 0) return NIFEINSTALL_ERROR_INVALID_ARGUMENT;
    if (text.size() >= size_t(capacity)) return NIFEINSTALL_ERROR_BUFFER_TOO_SMALL;
    memcpy(out, text.c_str(), text.size() + 1);
    return static_cast<int32_t>(text.size());
}
}

extern "C" {
uint32_t nifeinstall_abi_version() { return NIFEINSTALL_ABI_VERSION; }

uint64_t nifeinstall_create(const char *root_override) {
    try {
        static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
        check(init == CURLE_OK, "Cannot initialize libcurl");
        string root = root_override && *root_override ? root_override : env("NIFE_INSTALL_ROOT", dataHome() / "nife");
        auto manager = std::make_unique<Manager>(root);
        std::lock_guard lock(handlesMutex);
        auto handle = nextHandle++;
        handles.emplace(handle, std::move(manager));
        return handle;
    } catch (const std::exception &e) {
        g_threadError = truncateUtf8(e.what(), 4095);
        return 0;
    }
}

int32_t nifeinstall_send(uint64_t handle, const void *json, int32_t length) {
    std::lock_guard guard(handlesMutex);
    if (!handles.contains(handle)) return NIFEINSTALL_ERROR_UNKNOWN_HANDLE;
    auto &manager = *handles.at(handle);
    std::lock_guard lock(manager.mutex);
    if (!json || length <= 0 || length > NIFEINSTALL_MESSAGE_MAX) {
        manager.error = "Invalid request buffer";
        return NIFEINSTALL_ERROR_INVALID_ARGUMENT;
    }
    if (manager.requests.size() >= 64) {
        manager.error = "Request queue is full";
        return NIFEINSTALL_ERROR_INTERNAL;
    }
    auto text = static_cast<const char *>(json);
    if (!text[length - 1]) --length;
    try {
        manager.requests.emplace_back(text, length);
    } catch (...) {
        return NIFEINSTALL_ERROR_INTERNAL;
    }
    manager.ready.notify_one();
    return 0;
}

int32_t nifeinstall_poll(uint64_t handle, void *out, int32_t capacity) {
    std::lock_guard guard(handlesMutex);
    if (!handles.contains(handle)) return NIFEINSTALL_ERROR_UNKNOWN_HANDLE;
    auto &manager = *handles.at(handle);
    std::lock_guard lock(manager.mutex);
    if (manager.responses.empty()) return copyText({}, out, capacity);
    auto size = copyText(manager.responses.front(), out, capacity);
    if (size > 0) {
        manager.responses.pop_front();
        manager.ready.notify_one();
    }
    return size;
}

int32_t nifeinstall_last_error(uint64_t handle, void *out, int32_t capacity) {
    if (!handle) return copyText(g_threadError, out, capacity);
    std::lock_guard guard(handlesMutex);
    if (!handles.contains(handle)) return NIFEINSTALL_ERROR_UNKNOWN_HANDLE;
    auto &manager = *handles.at(handle);
    std::lock_guard lock(manager.mutex);
    return copyText(manager.error, out, capacity);
}

void nifeinstall_destroy(uint64_t handle) {
    std::unique_ptr<Manager> manager;
    std::lock_guard guard(handlesMutex);
    if (auto node = handles.extract(handle)) manager = std::move(node.mapped());
}
}
