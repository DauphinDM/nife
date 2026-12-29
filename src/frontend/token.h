#pragma once

#include "support/diagnostics.h"

#include <cstdint>
#include <string>

namespace nife {

enum class TokenKind {
    End,
    Identifier,
    Integer,
    FloatLiteral,
    StringLiteral,
    Namespace,
    Using,
    Public,
    Export,
    Private,
    Static,
    Extern,
    Unsafe,
    Struct,
    Enum,
    Interface,
    Impl,
    In,
    Ref,
    Mut,
    This,
    As,
    Match,
    If,
    Else,
    While,
    Break,
    Continue,
    Return,
    True,
    False,
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Amp,
    Pipe,
    Caret,
    Tilde,
    Bang,
    AmpAmp,
    PipePipe,
    Eq,
    EqEq,
    BangEq,
    Lt,
    Le,
    Gt,
    Ge,
    LtLt,
    GtGt,
    PlusEq,
    MinusEq,
    StarEq,
    SlashEq,
    PercentEq,
    AmpEq,
    PipeEq,
    CaretEq,
    LtLtEq,
    GtGtEq,
    Question,
    Colon,
    ColonColon,
    Arrow,
    Dot,
    DotDot,
    DotDotEq,
    Comma,
    Semicolon,
    LParen,
    RParen,
    LBrace,
    RBrace,
    LBracket,
    RBracket
};

struct Token {
    TokenKind kind = TokenKind::End;
    std::string text;
    SourceLoc loc;
    std::uint64_t intValue = 0;
    bool intOverflow = false;
};

}
