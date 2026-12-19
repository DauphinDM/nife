#include "frontend/parser.h"

#include <memory>
#include <utility>

namespace nife {

namespace {

std::unique_ptr<Expr> makeExpr(Expr::Kind kind, SourceLoc loc) {
    auto e = std::make_unique<Expr>();
    e->kind = kind;
    e->loc = loc;
    return e;
}

std::unique_ptr<Stmt> makeStmt(Stmt::Kind kind, SourceLoc loc) {
    auto s = std::make_unique<Stmt>();
    s->kind = kind;
    s->loc = loc;
    return s;
}

int binaryPrecedence(TokenKind k) {
    switch (k) {
        case TokenKind::PipePipe: return 1;
        case TokenKind::AmpAmp: return 2;
        case TokenKind::Pipe: return 3;
        case TokenKind::Caret: return 4;
        case TokenKind::Amp: return 5;
        case TokenKind::EqEq:
        case TokenKind::BangEq: return 6;
        case TokenKind::Lt:
        case TokenKind::Le:
        case TokenKind::Gt:
        case TokenKind::Ge: return 7;
        case TokenKind::LtLt:
        case TokenKind::GtGt: return 8;
        case TokenKind::Plus:
        case TokenKind::Minus: return 9;
        case TokenKind::Star:
        case TokenKind::Slash:
        case TokenKind::Percent: return 10;
        default: return 0;
    }
}

bool isAssignOp(TokenKind k) {
    return k == TokenKind::Eq || k == TokenKind::PlusEq || k == TokenKind::MinusEq ||
           k == TokenKind::StarEq || k == TokenKind::SlashEq || k == TokenKind::PercentEq;
}

}

Parser::Parser(std::vector<Token> tokens, Diagnostics& diagnostics)
    : tokens_(std::move(tokens)), diags_(diagnostics) {}

const Token& Parser::peek(std::size_t ahead) const {
    const std::size_t i = pos_ + ahead;
    return i < tokens_.size() ? tokens_[i] : tokens_.back();
}

const Token& Parser::advance() {
    const Token& t = peek();
    if (pos_ + 1 < tokens_.size()) ++pos_;
    return t;
}

bool Parser::at(TokenKind kind) const { return peek().kind == kind; }
bool Parser::match(TokenKind kind) {
    if (!at(kind)) return false;
    advance();
    return true;
}
bool Parser::atEnd() const { return at(TokenKind::End); }

void Parser::errorAt(const Token& tok, const std::string& code, const std::string& message) {
    diags_.error(tok.loc, code, message);
}

void Parser::errorHere(const std::string& code, const std::string& message) {
    diags_.error(peek().loc, code, message);
}

Token Parser::expect(TokenKind kind, const std::string& what) {
    if (at(kind)) return advance();
    Token synthetic;
    synthetic.kind = kind;
    synthetic.loc = peek().loc;
    diags_.error(peek().loc, "E0200", "expected " + what);
    return synthetic;
}

std::string Parser::parseQualifiedName() {
    std::string result;
    if (!at(TokenKind::Identifier)) {
        errorHere("E0202", "expected identifier");
        return result;
    }
    result = advance().text;
    while (match(TokenKind::Dot)) {
        if (!at(TokenKind::Identifier)) {
            errorHere("E0202", "expected identifier after '.'");
            break;
        }
        result += ".";
        result += advance().text;
    }
    return result;
}

Type Parser::parseType() {
    if (!at(TokenKind::Identifier)) {
        errorHere("E0203", "expected type name");
        return Type::Error;
    }
    const Token tok = advance();
    if (tok.text == "i32") return Type::I32;
    if (tok.text == "f32") return Type::F32;
    if (tok.text == "f64") return Type::F64;
    if (tok.text == "i64" || tok.text == "isize") return Type::I64;
    if (tok.text == "u32") return Type::U32;
    if (tok.text == "u64" || tok.text == "usize") return Type::U64;
    if (tok.text == "bool") return Type::Bool;
    if (tok.text == "void") return Type::Void;
    if (tok.text == "str") return Type::Str;
    if (tok.text == "buffer") return Type::Buffer;
    if (tok.text == "string") {
        errorAt(tok, "E0204", "type '" + tok.text + "' is not supported in this compiler slice");
        return Type::Error;
    }
    std::string name = tok.text;
    while (match(TokenKind::Dot)) {
        if (!at(TokenKind::Identifier)) {
            errorHere("E0202", "expected identifier after '.'");
            return Type::Error;
        }
        name += ".";
        name += advance().text;
    }
    return Type::structType(-1, std::move(name));
}

Mode Parser::parseMode() {
    if (match(TokenKind::In)) return Mode::In;
    if (match(TokenKind::Ref)) return Mode::Ref;
    return Mode::Value;
}

std::string Parser::parseLibrary() {
    const Token tok = expect(TokenKind::StringLiteral, "library filename");
    if (tok.text.empty() || tok.text == "." || tok.text == ".." ||
        tok.text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-+_") != std::string::npos) {
        errorAt(tok, "E0212", "invalid native library filename");
    }
    return tok.text;
}

void Parser::skipUnsupportedItem() {
    const Token tok = peek();
    errorAt(tok, "E0210", "'" + tok.text + "' items are not supported in this compiler slice");
    if (!atEnd()) advance();
    int depth = 0;
    while (!atEnd()) {
        if (depth == 0 && (at(TokenKind::Public) || at(TokenKind::Private) || at(TokenKind::Namespace) ||
                           at(TokenKind::Using) || at(TokenKind::Enum) ||
                           at(TokenKind::Interface) || at(TokenKind::Impl))) {
            break;
        }
        if (at(TokenKind::LBrace)) {
            ++depth;
            advance();
            continue;
        }
        if (at(TokenKind::RBrace)) {
            advance();
            if (depth > 0) --depth;
            if (depth == 0) break;
            continue;
        }
        if (depth == 0 && at(TokenKind::Semicolon)) {
            advance();
            break;
        }
        advance();
    }
}

std::unique_ptr<StructDef> Parser::parseStruct(bool isPublic) {
    auto def = std::make_unique<StructDef>();
    def->isPublic = isPublic;
    def->loc = expect(TokenKind::Struct, "'struct'").loc;
    const Token nameTok = expect(TokenKind::Identifier, "struct name");
    def->name = nameTok.kind == TokenKind::Identifier ? nameTok.text : "<error>";
    expect(TokenKind::LBrace, "'{' after struct name");
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        bool fieldPublic = false;
        if (match(TokenKind::Public)) fieldPublic = true;
        else match(TokenKind::Private);
        StructField field;
        field.isPublic = fieldPublic;
        field.loc = peek().loc;
        field.type = parseType();
        const Token fn = expect(TokenKind::Identifier, "field name");
        field.name = fn.kind == TokenKind::Identifier ? fn.text : "<error>";
        if (at(TokenKind::LParen)) {
            errorAt(fn, "E0210", "struct methods are not supported in this compiler slice");
            int parens = 0;
            while (!atEnd()) {
                if (at(TokenKind::LParen)) {
                    ++parens;
                    advance();
                    continue;
                }
                if (at(TokenKind::RParen)) {
                    if (parens > 0) --parens;
                    advance();
                    if (parens == 0 && at(TokenKind::Arrow)) {
                        while (!atEnd() && !at(TokenKind::Semicolon) && !at(TokenKind::RBrace)) advance();
                        match(TokenKind::Semicolon);
                        break;
                    }
                    continue;
                }
                if (parens == 0 && at(TokenKind::LBrace)) {
                    int braces = 0;
                    while (!atEnd()) {
                        if (at(TokenKind::LBrace)) {
                            ++braces;
                            advance();
                        } else if (at(TokenKind::RBrace)) {
                            --braces;
                            advance();
                            if (braces == 0) break;
                        } else {
                            advance();
                        }
                    }
                    match(TokenKind::Semicolon);
                    break;
                }
                if (parens == 0 && at(TokenKind::Semicolon)) {
                    advance();
                    break;
                }
                advance();
            }
            if (pos_ == before) advance();
            continue;
        }
        expect(TokenKind::Semicolon, "';' after field declaration");
        def->fields.push_back(std::move(field));
        if (pos_ == before) advance();
    }
    expect(TokenKind::RBrace, "'}' after struct body");
    match(TokenKind::Semicolon);
    return def;
}

std::unique_ptr<Function> Parser::parseFunction(bool isPublic) {
    auto fn = std::make_unique<Function>();
    fn->isPublic = isPublic;
    fn->loc = peek().loc;
    fn->isUnsafe = match(TokenKind::Unsafe);
    const bool external = match(TokenKind::Extern);
    if (external) {
        expect(TokenKind::LParen, "'(' after 'extern'");
        fn->linuxLibrary = parseLibrary();
        expect(TokenKind::Comma, "',' between library filenames");
        fn->windowsLibrary = parseLibrary();
        expect(TokenKind::RParen, "')' after library filenames");
    }
    fn->returnType = parseType();
    const Token nameTok = expect(TokenKind::Identifier, "function name");
    fn->name = nameTok.kind == TokenKind::Identifier ? nameTok.text : "<error>";
    expect(TokenKind::LParen, "'(' after function name");
    if (!at(TokenKind::RParen) && !atEnd()) {
        for (;;) {
            Param p;
            p.loc = peek().loc;
            p.mode = parseMode();
            p.type = parseType();
            const Token pn = expect(TokenKind::Identifier, "parameter name");
            p.name = pn.kind == TokenKind::Identifier ? pn.text : "<error>";
            fn->params.push_back(std::move(p));
            if (match(TokenKind::Comma)) {
                if (at(TokenKind::RParen)) break;
                continue;
            }
            break;
        }
    }
    expect(TokenKind::RParen, "')' after parameter list");

    if (external) {
        expect(TokenKind::Semicolon, "';' after external declaration");
    } else if (match(TokenKind::Arrow)) {
        auto ret = makeStmt(Stmt::Kind::Return, peek().loc);
        ret->expr = parseExpr();
        expect(TokenKind::Semicolon, "';' after expression-bodied function");
        auto block = makeStmt(Stmt::Kind::Block, fn->loc);
        block->stmts.push_back(std::move(ret));
        fn->body = std::move(block);
    } else {
        fn->body = parseBlock();
    }
    return fn;
}

std::unique_ptr<Stmt> Parser::parseBlock() {
    auto block = makeStmt(Stmt::Kind::Block, peek().loc);
    if (!match(TokenKind::LBrace)) {
        errorHere("E0220", "expected '{'");
        return block;
    }
    while (!atEnd() && !at(TokenKind::RBrace)) {
        const std::size_t before = pos_;
        auto s = parseStatement();
        if (s) block->stmts.push_back(std::move(s));
        if (pos_ == before) advance();
    }
    if (!match(TokenKind::RBrace)) errorHere("E0221", "expected '}'");
    return block;
}

std::unique_ptr<Stmt> Parser::parseVarDecl(bool isMut) {
    auto s = makeStmt(Stmt::Kind::VarDecl, peek().loc);
    s->isMut = isMut;
    s->declaredType = parseType();
    const Token n = expect(TokenKind::Identifier, "variable name");
    s->name = n.kind == TokenKind::Identifier ? n.text : "<error>";
    expect(TokenKind::Eq, "'=' in variable declaration");
    s->expr = parseExpr();
    expect(TokenKind::Semicolon, "';' after variable declaration");
    return s;
}

std::unique_ptr<Stmt> Parser::parseStatement() {
    if (at(TokenKind::LBrace)) return parseBlock();
    if (match(TokenKind::Unsafe)) {
        auto block = parseBlock();
        block->unsafeBlock = true;
        return block;
    }

    if (at(TokenKind::If)) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::If, kw.loc);
        expect(TokenKind::LParen, "'(' after 'if'");
        s->expr = parseExpr();
        expect(TokenKind::RParen, "')' after if condition");
        s->thenBranch = parseStatement();
        if (match(TokenKind::Else)) s->elseBranch = parseStatement();
        return s;
    }
    if (at(TokenKind::While)) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::While, kw.loc);
        expect(TokenKind::LParen, "'(' after 'while'");
        s->expr = parseExpr();
        expect(TokenKind::RParen, "')' after while condition");
        s->thenBranch = parseStatement();
        return s;
    }
    if (at(TokenKind::Break)) {
        auto s = makeStmt(Stmt::Kind::Break, advance().loc);
        expect(TokenKind::Semicolon, "';' after 'break'");
        return s;
    }
    if (at(TokenKind::Continue)) {
        auto s = makeStmt(Stmt::Kind::Continue, advance().loc);
        expect(TokenKind::Semicolon, "';' after 'continue'");
        return s;
    }
    if (at(TokenKind::Return)) {
        const Token kw = advance();
        auto s = makeStmt(Stmt::Kind::Return, kw.loc);
        if (!match(TokenKind::Semicolon)) {
            s->expr = parseExpr();
            expect(TokenKind::Semicolon, "';' after return");
        }
        return s;
    }
    if (at(TokenKind::Mut)) {
        advance();
        return parseVarDecl(true);
    }
    if (at(TokenKind::Enum) || at(TokenKind::Interface) || at(TokenKind::Impl)) {
        skipUnsupportedItem();
        return makeStmt(Stmt::Kind::Block, peek().loc);
    }
    if (at(TokenKind::Struct)) {
        const Token kw = advance();
        errorAt(kw, "E0210", "struct declarations must be top-level");
        while (!atEnd() && !at(TokenKind::LBrace) && !at(TokenKind::Semicolon)) advance();
        if (at(TokenKind::LBrace)) {
            int depth = 0;
            while (!atEnd()) {
                if (at(TokenKind::LBrace)) {
                    ++depth;
                    advance();
                } else if (at(TokenKind::RBrace)) {
                    --depth;
                    advance();
                    if (depth == 0) break;
                } else {
                    advance();
                }
            }
        }
        match(TokenKind::Semicolon);
        return makeStmt(Stmt::Kind::Block, kw.loc);
    }
    if (at(TokenKind::Identifier)) {
        std::size_t j = 1;
        while (peek(j).kind == TokenKind::Dot && peek(j + 1).kind == TokenKind::Identifier) j += 2;
        if (peek(j).kind == TokenKind::Identifier) return parseVarDecl(false);
    }

    auto s = makeStmt(Stmt::Kind::ExprStmt, peek().loc);
    s->expr = parseExpr();
    expect(TokenKind::Semicolon, "';' after expression");
    return s;
}

std::unique_ptr<Expr> Parser::parseExpr() { return parseAssignment(); }

std::unique_ptr<Expr> Parser::parseAssignment() {
    auto lhs = parseTernary();
    if (isAssignOp(peek().kind)) {
        const Token op = advance();
        auto rhs = parseAssignment();
        auto e = makeExpr(Expr::Kind::Assign, op.loc);
        e->op = op.kind;
        e->a = std::move(lhs);
        e->b = std::move(rhs);
        return e;
    }
    return lhs;
}

std::unique_ptr<Expr> Parser::parseTernary() {
    auto cond = parseBinary(1);
    if (match(TokenKind::Question)) {
        auto thenExpr = parseExpr();
        expect(TokenKind::Colon, "':' in conditional expression");
        auto elseExpr = parseAssignment();
        auto e = makeExpr(Expr::Kind::Ternary, cond->loc);
        e->a = std::move(cond);
        e->b = std::move(thenExpr);
        e->c = std::move(elseExpr);
        return e;
    }
    return cond;
}

std::unique_ptr<Expr> Parser::parseBinary(int minPrec) {
    auto left = parseUnary();
    for (;;) {
        const int prec = binaryPrecedence(peek().kind);
        if (prec == 0 || prec < minPrec) break;
        const Token op = advance();
        auto right = parseBinary(prec + 1);
        auto e = makeExpr(Expr::Kind::Binary, op.loc);
        e->op = op.kind;
        e->a = std::move(left);
        e->b = std::move(right);
        left = std::move(e);
    }
    return left;
}

std::unique_ptr<Expr> Parser::parseUnary() {
    const TokenKind k = peek().kind;
    if (k == TokenKind::Minus || k == TokenKind::Plus || k == TokenKind::Bang || k == TokenKind::Tilde) {
        const Token op = advance();
        auto operand = parseUnary();
        auto e = makeExpr(Expr::Kind::Unary, op.loc);
        e->op = op.kind;
        e->a = std::move(operand);
        return e;
    }
    auto operand = parsePrimary();
    while (at(TokenKind::LBracket) || at(TokenKind::As) || at(TokenKind::Dot)) {
        const Token& op = advance();
        if (op.kind == TokenKind::Dot) {
            auto member = makeExpr(Expr::Kind::Member, op.loc);
            if (!at(TokenKind::Identifier)) {
                errorHere("E0202", "expected field name after '.'");
            } else {
                const Token nameTok = advance();
                member->loc = nameTok.loc;
                member->name = nameTok.text;
            }
            member->a = std::move(operand);
            operand = std::move(member);
        } else if (op.kind == TokenKind::LBracket) {
            auto index = makeExpr(Expr::Kind::Index, op.loc);
            index->a = std::move(operand);
            index->b = parseExpr();
            expect(TokenKind::RBracket, "']' after index");
            operand = std::move(index);
        } else {
            auto cast = makeExpr(Expr::Kind::Cast, op.loc);
            cast->a = std::move(operand);
            cast->castType = parseType();
            operand = std::move(cast);
        }
    }
    return operand;
}

std::unique_ptr<Expr> Parser::parseCall(std::string name, SourceLoc loc) {
    expect(TokenKind::LParen, "'('");
    auto e = makeExpr(Expr::Kind::Call, loc);
    e->name = std::move(name);
    if (!at(TokenKind::RParen) && !atEnd()) {
        for (;;) {
            const Mode mode = parseMode();
            auto arg = parseExpr();
            arg->mode = mode;
            e->args.push_back(std::move(arg));
            if (match(TokenKind::Comma)) {
                if (at(TokenKind::RParen)) break;
                continue;
            }
            break;
        }
    }
    expect(TokenKind::RParen, "')' after arguments");
    return e;
}

std::unique_ptr<Expr> Parser::parsePrimary() {
    if (at(TokenKind::FloatLiteral)) {
        const Token& tok = advance();
        auto e = makeExpr(Expr::Kind::FloatLit, tok.loc);
        e->name = tok.text;
        return e;
    }
    if (at(TokenKind::Integer)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::IntLit, tok.loc);
        e->intValue = tok.intValue;
        e->intOverflow = tok.intOverflow;
        return e;
    }
    if (at(TokenKind::True) || at(TokenKind::False)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::BoolLit, tok.loc);
        e->boolValue = tok.kind == TokenKind::True;
        return e;
    }
    if (at(TokenKind::This)) {
        const Token tok = advance();
        errorAt(tok, "E0210", "'this' is not supported in this compiler slice");
        return makeExpr(Expr::Kind::IntLit, tok.loc);
    }
    if (at(TokenKind::Identifier)) {
        const SourceLoc loc = peek().loc;
        std::size_t j = 1;
        while (peek(j).kind == TokenKind::Dot && peek(j + 1).kind == TokenKind::Identifier) j += 2;
        if (peek(j).kind == TokenKind::LParen) {
            auto name = parseQualifiedName();
            return parseCall(std::move(name), loc);
        }
        auto e = makeExpr(Expr::Kind::Var, loc);
        e->name = advance().text;
        return e;
    }
    if (at(TokenKind::StringLiteral)) {
        const Token tok = advance();
        auto e = makeExpr(Expr::Kind::StringLit, tok.loc);
        e->name = tok.text;
        return e;
    }
    if (match(TokenKind::LParen)) {
        auto e = parseExpr();
        expect(TokenKind::RParen, "')'");
        return e;
    }

    const SourceLoc loc = peek().loc;
    errorHere("E0201", "expected expression");
    if (!atEnd() && !at(TokenKind::Semicolon) && !at(TokenKind::RParen) && !at(TokenKind::RBrace) &&
        !at(TokenKind::Comma) && !at(TokenKind::Colon)) {
        advance();
    }
    return makeExpr(Expr::Kind::IntLit, loc);
}

Program Parser::parse() {
    Program program;
    while (!atEnd()) {
        const std::size_t before = pos_;
        if (match(TokenKind::Namespace)) {
            if (!program.namespaceName.empty()) errorHere("E0207", "duplicate namespace declaration");
            program.namespaceName = parseQualifiedName();
            expect(TokenKind::Semicolon, "';' after namespace declaration");
            continue;
        }
        if (match(TokenKind::Using)) {
            program.usings.push_back(parseQualifiedName());
            expect(TokenKind::Semicolon, "';' after using directive");
            continue;
        }

        bool isPublic = false;
        bool isExport = false;
        for (;;) {
            if (match(TokenKind::Public)) {
                isPublic = true;
            } else if (match(TokenKind::Private)) {
                isPublic = false;
            } else if (match(TokenKind::Export)) {
                isExport = true;
            } else if (!match(TokenKind::Static)) {
                break;
            }
        }

        if (at(TokenKind::Enum) || at(TokenKind::Interface) || at(TokenKind::Impl)) {
            skipUnsupportedItem();
            continue;
        }
        if (at(TokenKind::Struct)) {
            program.structs.push_back(parseStruct(isPublic));
            if (pos_ == before) advance();
            continue;
        }

        auto fn = parseFunction(isPublic);
        fn->isExport = isExport;
        program.functions.push_back(std::move(fn));
        if (pos_ == before) advance();
    }
    for (auto& def : program.structs) {
        def->namespaceName = program.namespaceName;
        def->usings = program.usings;
    }
    for (auto& fn : program.functions) {
        fn->namespaceName = program.namespaceName;
        fn->usings = program.usings;
    }
    return program;
}

}
