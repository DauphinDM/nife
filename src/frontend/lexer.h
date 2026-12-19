#pragma once

#include "frontend/token.h"

#include <string_view>
#include <vector>

namespace nife {

class Lexer {
public:
    Lexer(std::string_view source, Diagnostics& diagnostics);

    std::vector<Token> lex();

private:
    bool atEnd() const;
    char peek(std::size_t ahead = 0) const;
    char advance();
    void skipSpaceAndComments();
    Token lexIdentifierOrKeyword();
    Token lexNumber();
    Token lexString();

    std::string_view source_;
    Diagnostics& diags_;
    std::size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
};

}
