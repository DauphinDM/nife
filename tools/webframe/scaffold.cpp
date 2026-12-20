#include "scaffold.hpp"

#include "manifest.hpp"
#include "scaffold_templates.hpp"

#include <fstream>
#include <initializer_list>
#include <system_error>
#include <utility>
#include <vector>

namespace nifewebpack {
namespace {

namespace fs = std::filesystem;

std::string renderTemplate(
    std::string_view input,
    std::initializer_list<std::pair<std::string_view, std::string_view>> vars) {
    std::string out;
    out.reserve(input.size());
    std::size_t pos = 0;
    while (pos < input.size()) {
        const std::size_t hit = input.find("{{", pos);
        if (hit == std::string_view::npos) {
            out.append(input.substr(pos));
            break;
        }
        out.append(input.substr(pos, hit - pos));
        const std::size_t end = input.find("}}", hit + 2);
        if (end == std::string_view::npos) {
            out.append(input.substr(hit));
            break;
        }
        const std::string_view token = input.substr(hit, end + 2 - hit);
        bool replaced = false;
        for (const auto& entry : vars) {
            if (entry.first == token) {
                out.append(entry.second);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            out.append(token);
        }
        pos = end + 2;
    }
    return out;
}

std::string escapeHtml(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        case '\'':
            out += "&#39;";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    return out;
}

std::string escapeNife(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '"') {
            out += "\\\"";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool writeText(const fs::path& path, std::string_view content, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot create '" + path.string() + "'";
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
    if (!out) {
        error = "cannot write '" + path.string() + "'";
        return false;
    }
    return true;
}

void removeCreatedDirs(const std::vector<fs::path>& dirs) {
    for (const fs::path& dir : dirs) {
        std::error_code ec;
        fs::remove(dir, ec);
    }
}

}

bool createScaffold(const fs::path& target, std::string_view name, std::string& error) {
    std::string nameError;
    if (!isValidDisplayName(name, nameError)) {
        error = "invalid --name: " + nameError;
        return false;
    }
    std::string raw = target.string();
    while (raw.size() > 1 && raw.back() == '/') {
        raw.pop_back();
    }
#ifdef _WIN32
    while (raw.size() > 1 && raw.back() == '\\') {
        raw.pop_back();
    }
#endif
    if (raw.empty() || raw == "." || raw == "..") {
        error = "invalid destination directory";
        return false;
    }
    const fs::path dest(raw);
    if (dest.filename().empty() || dest.filename() == "." || dest.filename() == "..") {
        error = "invalid destination directory";
        return false;
    }

    std::error_code statusEc;
    const fs::file_status status = fs::symlink_status(dest, statusEc);
    if (statusEc && statusEc != std::errc::no_such_file_or_directory) {
        error = "cannot inspect destination '" + dest.string() + "': " +
                statusEc.message();
        return false;
    }
    if (!statusEc && status.type() != fs::file_type::not_found &&
        status.type() != fs::file_type::none) {
        error = "destination already exists: " + dest.string();
        return false;
    }

    Manifest defaults;
    std::string templateError;
    if (!parseManifest(kTemplateManifest, defaults, templateError)) {
        error = "invalid embedded scaffold template: " + templateError;
        return false;
    }

    const std::string escapedJsonName = escapeJsonString(name);
    const std::string escapedHtmlTitle = escapeHtml(name);
    const std::string escapedNifeTitle = escapeNife(name);
    const std::string widthText = std::to_string(defaults.width);
    const std::string heightText = std::to_string(defaults.height);

    std::string manifest = renderTemplate(
        kTemplateManifest,
        {{"{{NAME}}", escapedJsonName},
         {"{{TITLE}}", escapedJsonName},
         {"{{ENTRY}}", defaults.entry},
         {"{{WIDTH}}", widthText},
         {"{{HEIGHT}}", heightText}});

    std::string html = renderTemplate(
        kTemplateIndexHtml,
        {{"{{TITLE}}", escapedHtmlTitle},
         {"{{NAME}}", escapedHtmlTitle},
         {"{{ENTRY}}", defaults.entry},
         {"{{WIDTH}}", widthText},
         {"{{HEIGHT}}", heightText}});

    std::string css = kTemplateAppCss;
    std::string js = kTemplateAppJs;

    std::string nife = renderTemplate(
        kTemplateAppNife,
        {{"{{TITLE}}", escapedNifeTitle},
         {"{{NAME}}", escapedNifeTitle},
         {"{{ENTRY}}", defaults.entry},
         {"{{WIDTH}}", widthText},
         {"{{HEIGHT}}", heightText}});

    std::string readme = renderTemplate(
        kTemplateReadme,
        {{"{{TITLE}}", name},
         {"{{NAME}}", name},
         {"{{ENTRY}}", defaults.entry},
         {"{{WIDTH}}", widthText},
         {"{{HEIGHT}}", heightText}});

    const fs::path parent = dest.has_parent_path() ? dest.parent_path() : fs::path(".");
    std::vector<fs::path> newDirs;
    fs::path cursor = parent;
    while (!cursor.empty()) {
        std::error_code existsEc;
        const fs::file_status cursorStatus = fs::symlink_status(cursor, existsEc);
        const bool exists =
            !existsEc && cursorStatus.type() != fs::file_type::not_found &&
            cursorStatus.type() != fs::file_type::none;
        if (exists) {
            break;
        }
        if (existsEc && existsEc != std::errc::no_such_file_or_directory) {
            error = "cannot inspect destination parent '" + cursor.string() +
                    "': " + existsEc.message();
            return false;
        }
        newDirs.push_back(cursor);
        const fs::path next = cursor.parent_path();
        if (next == cursor) {
            break;
        }
        cursor = next;
    }
    std::error_code mkdirEc;
    fs::create_directories(parent, mkdirEc);
    if (mkdirEc) {
        removeCreatedDirs(newDirs);
        error = "cannot create destination parent '" + parent.string() + "': " +
                mkdirEc.message();
        return false;
    }

    fs::path temp;
    bool madeTemp = false;
    for (int attempt = 0; attempt < 1000; ++attempt) {
        temp = parent / (".nifeweb-create-tmp-" + std::to_string(attempt));
        std::error_code tempEc;
        const bool created = fs::create_directory(temp, tempEc);
        if (created) {
            madeTemp = true;
            break;
        }
        if (!tempEc || tempEc == std::errc::file_exists) {
            continue;
        }
        error = "cannot create temporary directory in '" + parent.string() +
                "': " + tempEc.message();
        removeCreatedDirs(newDirs);
        return false;
    }
    if (!madeTemp) {
        removeCreatedDirs(newDirs);
        error = "cannot create unique temporary directory in '" + parent.string() + "'";
        return false;
    }

    const auto failCreation = [&](std::string message) {
        std::error_code cleanupEc;
        fs::remove_all(temp, cleanupEc);
        removeCreatedDirs(newDirs);
        error = std::move(message);
        return false;
    };

    std::error_code webEc;
    if (!fs::create_directory(temp / "web", webEc)) {
        return failCreation("cannot create scaffold web directory: " +
                            webEc.message());
    }
    if (!writeText(temp / "webframe.json", manifest, error) ||
        !writeText(temp / "web" / "index.html", html, error) ||
        !writeText(temp / "web" / "app.css", css, error) ||
        !writeText(temp / "web" / "app.js", js, error) ||
        !writeText(temp / "app.nife", nife, error) ||
        !writeText(temp / "README.md", readme, error)) {
        return failCreation(error);
    }

    std::error_code renameEc;
    fs::rename(temp, dest, renameEc);
    if (renameEc) {
        return failCreation("cannot create destination '" + dest.string() +
                            "': " + renameEc.message());
    }
    return true;
}

}
