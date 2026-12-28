#pragma once

#include "frontend/ast.h"

#include <string>
#include <vector>

namespace nife {

inline std::string usingFirstSegment(const std::string& path) {
    const std::size_t dot = path.find('.');
    return dot == std::string::npos ? path : path.substr(0, dot);
}

inline std::string usingLastSegment(const std::string& path) {
    const std::size_t dot = path.rfind('.');
    return dot == std::string::npos ? path : path.substr(dot + 1);
}

inline std::string usingQualify(const std::string& ns, const std::string& name) {
    return ns.empty() ? name : ns + "." + name;
}

inline const UsingDecl* findUsingAlias(const std::vector<UsingDecl>& usings,
                                       const std::string& name) {
    for (const auto& u : usings) {
        if (u.kind == UsingKind::Alias && u.alias == name) return &u;
    }
    return nullptr;
}

inline bool isUnqualifiedAlias(const std::string& name, const std::vector<UsingDecl>& usings) {
    return name.find('.') == std::string::npos && findUsingAlias(usings, name) != nullptr;
}

inline std::string rewriteUsingAlias(const std::string& path, const std::vector<UsingDecl>& usings) {
    const std::size_t dot = path.find('.');
    if (dot == std::string::npos) return path;
    const std::string first = path.substr(0, dot);
    if (const UsingDecl* alias = findUsingAlias(usings, first)) {
        return alias->target + path.substr(dot);
    }
    return path;
}

inline std::vector<std::string> simpleImportTargets(const std::string& name,
                                                    const std::vector<UsingDecl>& usings) {
    std::vector<std::string> out;
    const auto add = [&](std::string key) {
        for (const auto& existing : out) {
            if (existing == key) return;
        }
        out.push_back(std::move(key));
    };
    for (const auto& u : usings) {
        if (u.kind == UsingKind::Namespace) add(usingQualify(u.target, name));
    }
    for (const auto& u : usings) {
        if (u.kind == UsingKind::Selective && usingLastSegment(u.path) == name) {
            add(u.target);
        }
    }
    return out;
}

}
