#pragma once

#include <ostream>
#include <string>
#include <vector>

namespace nife {

struct SourceLoc {
    int line = 1;
    int col = 1;
    std::size_t offset = 0;
};

struct Diagnostic {
    SourceLoc loc;
    std::string code;
    std::string message;
};

class Diagnostics {
public:
    void error(SourceLoc loc, std::string code, std::string message) {
        items_.push_back({loc, std::move(code), std::move(message)});
        ++errorCount_;
    }

    bool hasErrors() const { return errorCount_ != 0; }
    int errorCount() const { return errorCount_; }
    const std::vector<Diagnostic>& items() const { return items_; }

    void print(std::ostream& out, const std::string& path) const {
        for (const auto& d : items_) {
            out << path << ":" << d.loc.line << ":" << d.loc.col << ": error[" << d.code << "]: " << d.message << "\n";
        }
    }

private:
    std::vector<Diagnostic> items_;
    int errorCount_ = 0;
};

}
