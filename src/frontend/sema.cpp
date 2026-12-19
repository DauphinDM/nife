#include "frontend/sema.h"
#include "frontend/builtins.h"

#include <bit>
#include <charconv>
#include <cmath>

namespace nife {

namespace {

bool isOutput(std::string_view name) {
    return name == "Console.Write" || name == "Console.WriteLine";
}

bool isBuiltin(std::string_view name) {
    return name.starts_with("std.") && (isOutput(name.substr(4)) || findBuiltin(name.substr(4)));
}

bool validLibrary(std::string_view name) {
    return !name.empty() && name.front() != '.' && name.back() != '.' &&
           name.find("..") == std::string_view::npos &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.+") == std::string_view::npos;
}

template<typename Float, typename Bits>
bool parseFloat(Expr& e) {
    Float value;
    const char* end = e.name.data() + e.name.size();
    const auto result = std::from_chars(e.name.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value)) return false;
    e.intValue = std::bit_cast<Bits>(value);
    return true;
}

bool isUntypedNumericExpr(const Expr& e) {
    if (e.kind == Expr::Kind::IntLit || e.kind == Expr::Kind::FloatLit) return true;
    if (e.kind == Expr::Kind::Unary && (e.op == TokenKind::Minus || e.op == TokenKind::Plus || e.op == TokenKind::Tilde) && e.a) {
        return isUntypedNumericExpr(*e.a);
    }
    if (e.kind == Expr::Kind::Ternary && e.b && e.c) {
        return isUntypedNumericExpr(*e.b) && isUntypedNumericExpr(*e.c);
    }
    if (e.kind == Expr::Kind::Binary && e.a && e.b) {
        switch (e.op) {
            case TokenKind::Plus:
            case TokenKind::Minus:
            case TokenKind::Star:
            case TokenKind::Slash:
            case TokenKind::Percent:
            case TokenKind::Amp:
            case TokenKind::Pipe:
            case TokenKind::Caret:
            case TokenKind::LtLt:
            case TokenKind::GtGt:
                return isUntypedNumericExpr(*e.a) && isUntypedNumericExpr(*e.b);
            default:
                return false;
        }
    }
    return false;
}

const char* opSpelling(TokenKind k) {
    switch (k) {
        case TokenKind::Plus: return "+";
        case TokenKind::Minus: return "-";
        case TokenKind::Tilde: return "~";
        case TokenKind::Star: return "*";
        case TokenKind::Slash: return "/";
        case TokenKind::Percent: return "%";
        case TokenKind::Amp: return "&";
        case TokenKind::Pipe: return "|";
        case TokenKind::Caret: return "^";
        case TokenKind::LtLt: return "<<";
        case TokenKind::GtGt: return ">>";
        case TokenKind::EqEq: return "==";
        case TokenKind::BangEq: return "!=";
        case TokenKind::Lt: return "<";
        case TokenKind::Le: return "<=";
        case TokenKind::Gt: return ">";
        case TokenKind::Ge: return ">=";
        default: return "?";
    }
}

}

Sema::Sema(Program& program, Diagnostics& diagnostics, bool shared)
    : program_(program), diags_(diagnostics), shared_(shared) {}

const Sema::LocalInfo* Sema::findLocal(const std::string& name) const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        const auto found = it->find(name);
        if (found != it->end()) return &found->second;
    }
    return nullptr;
}

bool Sema::checkIntLiteralRange(const Expr& expr, Type target, bool negated) {
    if (expr.intOverflow) return false;
    const std::uint64_t v = expr.intValue;
    switch (target) {
        case Type::I32: return v <= (negated ? 0x80000000ULL : 0x7FFFFFFFULL);
        case Type::I64: return v <= (negated ? 0x8000000000000000ULL : 0x7FFFFFFFFFFFFFFFULL);
        case Type::U32: return v <= 0xFFFFFFFFULL;
        case Type::U64: return true;
        default: return false;
    }
}

Type Sema::finishType(Expr& expr, Type actual, Type expected, SourceLoc loc) {
    expr.type = actual;
    if (expected != Type::Error && actual != Type::Error && expected != actual) {
        diags_.error(loc, "E0310", std::string("type mismatch: expected '") + typeName(expected) +
                                     "', found '" + typeName(actual) + "'");
    }
    return actual;
}

Type Sema::checkPair(Expr& a, Expr& b, Type expected) {
    if (expected != Type::Error) {
        checkExpr(a, expected);
        checkExpr(b, expected);
        return expected;
    }
    if (isUntypedNumericExpr(a)) {
        const Type t = checkExpr(b, Type::Error);
        checkExpr(a, t);
        return t;
    }
    const Type t = checkExpr(a, Type::Error);
    checkExpr(b, t);
    return t;
}

void Sema::checkBorrow(const Expr& arg) {
    if (arg.kind != Expr::Kind::Var) {
        diags_.error(arg.loc, "E0361", "borrow requires a variable");
    } else if (arg.mode == Mode::Ref) {
        const auto* local = findLocal(arg.name);
        if (local && !local->isMutable) {
            diags_.error(arg.loc, "E0362", "cannot borrow immutable variable '" + arg.name + "' as 'ref'");
        }
    }
}

void Sema::checkOwner(Expr& e, bool returning) {
    if (checkExpr(e, Type::Buffer) != Type::Buffer || e.kind == Expr::Kind::Call) return;
    if (e.kind != Expr::Kind::Var || findLocal(e.name)->mode != Mode::Value) {
        diags_.error(e.loc, "E0371", "cannot transfer ownership of a borrowed buffer or an ambiguous expression");
        return;
    }
    auto it = scopes_.back().find(e.name);
    if (!returning && it == scopes_.back().end()) {
        diags_.error(e.loc, "E0372", "cannot move a buffer from an outer scope into a nested declaration");
        return;
    }
    e.take = true;
    if (it != scopes_.back().end()) it->second.moved = true;
}

Type Sema::checkIndex(Expr& e) {
    const bool write = e.kind == Expr::Kind::Assign;
    Expr& index = write ? *e.a : e;
    Expr& base = *index.a;
    const Type type = checkExpr(base, Type::Error);
    if (type == Type::Buffer) {
        base.mode = write ? Mode::Ref : Mode::In;
        checkBorrow(base);
        e.builtin = write ? "$Buffer.WriteByte" : "$Buffer.ReadByte";
    } else if (type == Type::Str && !write) {
        e.builtin = "$Str.ByteAt";
    } else {
        diags_.error(e.loc, "E0324", write ? "indexed assignment requires a mutable buffer" :
                                          "indexing requires a buffer or str");
        return Type::Error;
    }
    checkExpr(*index.b, Type::I32);
    e.args.push_back(std::move(index.a));
    e.args.push_back(std::move(index.b));
    if (write) {
        if (e.op != TokenKind::Eq) diags_.error(e.loc, "E0325", "compound indexed assignment is not supported");
        checkExpr(*e.b, Type::I32);
        e.args.push_back(std::move(e.b));
        e.a.reset();
    }
    e.kind = Expr::Kind::Call;
    return write ? Type::Void : Type::I32;
}

Type Sema::checkCall(Expr& e) {
    const Function& caller = *currentFunction_;
    std::string target;
    bool inaccessible = false;
    bool ambiguous = false;
    auto consider = [&](const std::string& key) {
        auto it = functions_.find(key);
        if (it != functions_.end()) {
            const auto& fn = *program_.functions[static_cast<std::size_t>(it->second)];
            if (!fn.isPublic && fn.namespaceName != caller.namespaceName) {
                inaccessible = true;
                return;
            }
        } else if (!isBuiltin(key)) {
            return;
        }
        if (!target.empty() && target != key) ambiguous = true;
        target = key;
    };
    if (e.name.find('.') != std::string::npos) {
        consider(e.name);
    } else {
        consider(caller.namespaceName.empty() ? e.name : caller.namespaceName + "." + e.name);
    }
    if (target.empty()) {
        for (const auto& ns : caller.usings) consider(ns + "." + e.name);
    }
    if (ambiguous || target.empty()) {
        if (ambiguous) diags_.error(e.loc, "E0332", "ambiguous call to '" + e.name + "'");
        else if (inaccessible) diags_.error(e.loc, "E0333", "function '" + e.name + "' is private");
        else diags_.error(e.loc, "E0330", "call to unknown function '" + e.name + "'");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }

    auto checkArgs = [&](const auto& params) {
        if (e.args.size() != params.size()) {
            diags_.error(e.loc, "E0331", "function '" + e.name + "' expects " + std::to_string(params.size()) +
                                               " argument(s), got " + std::to_string(e.args.size()));
        }
        std::unordered_map<int, Mode> borrows;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            Expr& arg = *e.args[i];
            checkExpr(arg, i < params.size() ? params[i].type : Type::Error);
            if (i < params.size() && arg.mode != params[i].mode) {
                diags_.error(arg.loc, "E0360", "argument mode does not match parameter of '" + e.name + "'");
            }
            if (arg.mode == Mode::Value) continue;
            checkBorrow(arg);
            if (arg.kind != Expr::Kind::Var || arg.symbol < 0) continue;
            const auto [it, inserted] = borrows.emplace(arg.symbol, arg.mode);
            if (!inserted && (arg.mode == Mode::Ref || it->second == Mode::Ref)) {
                diags_.error(arg.loc, "E0363", "conflicting borrows of '" + arg.name + "' in one call");
            }
        }
    };
    auto it = functions_.find(target);
    if (it != functions_.end()) {
        e.symbol = it->second;
        const auto& fn = *program_.functions[static_cast<std::size_t>(e.symbol)];
        if ((fn.isExternal() || fn.isUnsafe) && !unsafeDepth_ && !caller.isUnsafe) {
            diags_.error(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
        }
        checkArgs(fn.params);
        return fn.returnType;
    }
    const std::string name = target.substr(4);
    if (shared_ && name.starts_with("Args.")) {
        diags_.error(e.loc, "E0397", "Args built-ins are not available in shared libraries");
    }
    e.builtin = "$" + name;
    if (isOutput(name)) {
        if (name == "Console.WriteLine" && e.args.empty()) return Type::Bool;
        checkArgs(std::vector<BuiltinParam>{{Type::Error}});
        if (!e.args.empty()) {
            const Type t = e.args.front()->type;
            if (isInteger(t) || t == Type::Bool || t == Type::Str) e.builtin += std::string(".") + typeName(t);
            else if (t != Type::Error) diags_.error(e.loc, "E0334", "console output requires an integer, bool or str");
        }
        return Type::Bool;
    }
    const auto& builtin = *findBuiltin(name);
    if (builtin.requiresUnsafe && !unsafeDepth_ && !caller.isUnsafe) {
        diags_.error(e.loc, "E0380", "call to '" + e.name + "' requires an unsafe block or function");
    }
    checkArgs(builtin.params);
    return builtin.result;
}

Type Sema::checkExpr(Expr& e, Type expected) {
    Type actual = Type::Error;
    switch (e.kind) {
        case Expr::Kind::IntLit: {
            if (e.intOverflow) {
                diags_.error(e.loc, "E0301", "integer literal does not fit in 64 bits");
                return finishType(e, Type::Error, expected, e.loc);
            }
            const Type target = isInteger(expected) ? expected : Type::I32;
            if (!checkIntLiteralRange(e, target, false)) {
                diags_.error(e.loc, "E0302", std::string("integer literal out of range for '") + typeName(target) + "'");
                return finishType(e, Type::Error, expected, e.loc);
            }
            actual = target;
            break;
        }
        case Expr::Kind::FloatLit: {
            const Type target = isFloat(expected) ? expected : Type::F64;
            const bool valid = target == Type::F32 ? parseFloat<float, std::uint32_t>(e)
                                                   : parseFloat<double, std::uint64_t>(e);
            if (!valid) {
                diags_.error(e.loc, "E0308", std::string("invalid or out-of-range floating literal for '") + typeName(target) + "'");
            } else {
                actual = target;
            }
            break;
        }
        case Expr::Kind::BoolLit:
            actual = Type::Bool;
            break;
        case Expr::Kind::StringLit:
            if (e.name.find('\0') != std::string::npos) diags_.error(e.loc, "E0307", "str cannot contain NUL bytes");
            actual = Type::Str;
            break;
        case Expr::Kind::Cast: {
            const Type source = checkExpr(*e.a, Type::Error);
            if (!isNumeric(source) || !isNumeric(e.castType)) {
                diags_.error(e.loc, "E0315", "casts require numeric source and target types");
            } else {
                actual = e.castType;
            }
            break;
        }
        case Expr::Kind::Index:
            actual = checkIndex(e);
            break;
        case Expr::Kind::Var: {
            const auto* local = findLocal(e.name);
            if (!local) {
                diags_.error(e.loc, "E0321", "use of undeclared identifier '" + e.name + "'");
            } else {
                actual = local->type;
                e.symbol = local->slot;
                e.indirect = local->mode != Mode::Value && actual != Type::Buffer;
                if (local->moved) diags_.error(e.loc, "E0373", "use of moved buffer '" + e.name + "'");
            }
            break;
        }
        case Expr::Kind::Unary: {
            if (!e.a) {
                actual = Type::Error;
                break;
            }
            if (e.op == TokenKind::Minus && e.a->kind == Expr::Kind::IntLit) {
                const Type target = isInteger(expected) ? expected : Type::I32;
                if (e.a->intOverflow || !checkIntLiteralRange(*e.a, target, true)) {
                    diags_.error(e.loc, "E0302", std::string("integer literal out of range for '") + typeName(target) + "'");
                    actual = Type::Error;
                } else {
                    e.a->type = target;
                    actual = target;
                }
                break;
            }
            if (e.op == TokenKind::Bang) {
                checkExpr(*e.a, Type::Bool);
                actual = Type::Bool;
                break;
            }
            const Type t = checkExpr(*e.a, isNumeric(expected) ? expected : Type::Error);
            if (t != Type::Error && !(e.op == TokenKind::Tilde ? isInteger(t) : isNumeric(t))) {
                diags_.error(e.loc, "E0312", std::string("unary operator '") + opSpelling(e.op) +
                             "' cannot be applied to '" + typeName(t) + "'");
                actual = Type::Error;
            } else {
                actual = t;
            }
            break;
        }
        case Expr::Kind::Binary: {
            if (!e.a || !e.b) {
                actual = Type::Error;
                break;
            }
            if (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe) {
                checkExpr(*e.a, Type::Bool);
                checkExpr(*e.b, Type::Bool);
                actual = Type::Bool;
                break;
            }
            if (e.op == TokenKind::EqEq || e.op == TokenKind::BangEq) {
                const Type t = checkPair(*e.a, *e.b, Type::Error);
                if (t == Type::Str) {
                    e.kind = Expr::Kind::Call;
                    e.builtin = e.op == TokenKind::EqEq ? "$Str.Equal" : "$Str.NotEqual";
                    e.args.push_back(std::move(e.a));
                    e.args.push_back(std::move(e.b));
                } else if (t != Type::Error && !isNumeric(t) && t != Type::Bool) {
                    diags_.error(e.loc, "E0313", "equality operators require numeric, bool or str operands of the same type");
                }
                actual = Type::Bool;
                break;
            }
            const bool comparison = e.op == TokenKind::Lt || e.op == TokenKind::Le ||
                                    e.op == TokenKind::Gt || e.op == TokenKind::Ge;
            const bool numeric = comparison || e.op == TokenKind::Plus || e.op == TokenKind::Minus ||
                                 e.op == TokenKind::Star || e.op == TokenKind::Slash;
            const Type t = checkPair(*e.a, *e.b, !comparison && isNumeric(expected) ? expected : Type::Error);
            if (t != Type::Error && !(numeric ? isNumeric(t) : isInteger(t))) {
                diags_.error(e.loc, "E0311", std::string("operator '") + opSpelling(e.op) +
                             (numeric ? "' requires numeric operands" : "' requires integer operands"));
            } else {
                actual = comparison ? Type::Bool : t;
            }
            break;
        }
        case Expr::Kind::Assign: {
            if (e.a && e.a->kind == Expr::Kind::Index) {
                actual = checkIndex(e);
                break;
            }
            if (!e.a || e.a->kind != Expr::Kind::Var) {
                diags_.error(e.loc, "E0322", "left side of assignment must be a variable");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            const LocalInfo* found = findLocal(e.a->name);
            if (!found) {
                diags_.error(e.a->loc, "E0321", "use of undeclared identifier '" + e.a->name + "'");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            const LocalInfo info = *found;
            e.a->symbol = info.slot;
            e.a->type = info.type;
            e.a->indirect = info.mode != Mode::Value && info.type != Type::Buffer;
            if (info.type == Type::Buffer) diags_.error(e.loc, "E0374", "cannot reassign a buffer");
            if (!info.isMutable) {
                diags_.error(e.loc, "E0320", "cannot assign to immutable variable '" + e.a->name + "'; declare it 'mut'");
            }
            if (e.op != TokenKind::Eq && info.type != Type::Error &&
                (!isNumeric(info.type) || (e.op == TokenKind::PercentEq && isFloat(info.type)))) {
                diags_.error(e.loc, "E0323", e.op == TokenKind::PercentEq ? "'%=' requires an integer variable" :
                                                                          "compound assignment requires a numeric variable");
            }
            if (e.b) checkExpr(*e.b, info.type);
            actual = info.type;
            break;
        }
        case Expr::Kind::Call:
            actual = checkCall(e);
            break;
        case Expr::Kind::Ternary: {
            if (!e.a || !e.b || !e.c) {
                actual = Type::Error;
                break;
            }
            checkExpr(*e.a, Type::Bool);
            const Type t = checkPair(*e.b, *e.c, expected);
            if (t == Type::Buffer) {
                diags_.error(e.loc, "E0375", "conditional expressions cannot produce a buffer");
                actual = Type::Error;
            } else if (t == Type::Void) {
                diags_.error(e.loc, "E0314", "conditional expression branches must produce a value");
                actual = Type::Error;
            } else {
                actual = t;
            }
            break;
        }
    }
    return finishType(e, actual, expected, e.loc);
}

void Sema::checkStmt(Stmt& s, Function& fn) {
    switch (s.kind) {
        case Stmt::Kind::Block:
            if (s.unsafeBlock) ++unsafeDepth_;
            scopes_.emplace_back();
            for (auto& child : s.stmts) {
                if (child) checkStmt(*child, fn);
            }
            scopes_.pop_back();
            if (s.unsafeBlock) --unsafeDepth_;
            break;
        case Stmt::Kind::VarDecl: {
            if (s.declaredType == Type::Void) {
                diags_.error(s.loc, "E0303", "variable '" + s.name + "' cannot have type 'void'");
            }
            if (findLocal(s.name) != nullptr) {
                diags_.error(s.loc, "E0304", "redefinition of '" + s.name + "'");
            }
            if (s.expr) {
                if (s.declaredType == Type::Buffer) checkOwner(*s.expr, false);
                else checkExpr(*s.expr, s.declaredType);
            }
            const int slot = currentLocalCount_++;
            s.localSlot = slot;
            scopes_.back()[s.name] = LocalInfo{s.declaredType, s.isMut, slot};
            break;
        }
        case Stmt::Kind::ExprStmt:
            if (s.expr && checkExpr(*s.expr, Type::Error) == Type::Buffer) {
                diags_.error(s.loc, "E0376", "cannot discard a buffer");
            }
            break;
        case Stmt::Kind::Return: {
            if (fn.returnType == Type::Void) {
                if (s.expr) {
                    diags_.error(s.loc, "E0341", "void function '" + fn.name + "' cannot return a value");
                    checkExpr(*s.expr, Type::Error);
                }
            } else if (!s.expr) {
                diags_.error(s.loc, "E0342", "function '" + fn.name + "' must return a value of type '" +
                                                 typeName(fn.returnType) + "'");
            } else if (fn.returnType == Type::Buffer) {
                checkOwner(*s.expr, true);
            } else {
                checkExpr(*s.expr, fn.returnType);
            }
            break;
        }
        case Stmt::Kind::If:
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            scopes_.emplace_back();
            if (s.elseBranch) checkStmt(*s.elseBranch, fn);
            scopes_.pop_back();
            break;
        case Stmt::Kind::While:
            if (s.expr) checkExpr(*s.expr, Type::Bool);
            ++loopDepth_;
            scopes_.emplace_back();
            if (s.thenBranch) checkStmt(*s.thenBranch, fn);
            scopes_.pop_back();
            --loopDepth_;
            break;
        case Stmt::Kind::Break:
            if (loopDepth_ == 0) diags_.error(s.loc, "E0343", "'break' outside of a loop");
            break;
        case Stmt::Kind::Continue:
            if (loopDepth_ == 0) diags_.error(s.loc, "E0344", "'continue' outside of a loop");
            break;
    }
}

bool Sema::alwaysReturns(const Stmt& s) const {
    switch (s.kind) {
        case Stmt::Kind::Return: return true;
        case Stmt::Kind::Block:
            for (const auto& child : s.stmts) {
                if (child && alwaysReturns(*child)) return true;
            }
            return false;
        case Stmt::Kind::If:
            return s.thenBranch && s.elseBranch && alwaysReturns(*s.thenBranch) && alwaysReturns(*s.elseBranch);
        default:
            return false;
    }
}

void Sema::checkFunction(Function& fn) {
    currentFunction_ = &fn;
    scopes_.clear();
    scopes_.emplace_back();
    loopDepth_ = 0;
    currentLocalCount_ = 0;

    if (!fn.body || fn.isExternal()) {
        if (!validLibrary(fn.linuxLibrary) || !validLibrary(fn.windowsLibrary)) {
            diags_.error(fn.loc, "E0381", "invalid native library name; use a bare library filename");
        }
        if (fn.returnType == Type::Str || fn.returnType == Type::Buffer) {
            diags_.error(fn.loc, "E0382", "native functions cannot return str or buffer");
        }
        if (fn.returnType == Type::Bool) {
            diags_.error(fn.loc, "E0384", "native functions cannot return bool; use an explicit integer width");
        }
    }
    if (fn.isExport) {
        if (fn.isExternal()) {
            diags_.error(fn.loc, "E0390", "exported function '" + fn.name + "' cannot be declared extern");
        }
        if (fn.returnType != Type::Void && fn.returnType != Type::Error &&
            !(isInteger(fn.returnType) || isFloat(fn.returnType))) {
            diags_.error(fn.loc, "E0391", "exported function '" + fn.name +
                                          "' must return void or a numeric scalar type");
        }
        for (const auto& p : fn.params) {
            if (p.mode != Mode::Value) {
                diags_.error(p.loc, "E0392", "exported parameter '" + p.name + "' must be passed by value");
            }
            if (p.type == Type::Bool || p.type == Type::Str || p.type == Type::Buffer) {
                diags_.error(p.loc, "E0393", "exported parameter '" + p.name +
                                              "' must use i32, i64, u32, u64, f32, or f64");
            }
        }
    }

    for (auto& p : fn.params) {
        if (p.type == Type::Void) {
            diags_.error(p.loc, "E0305", "parameter '" + p.name + "' cannot have type 'void'");
        }
        if (scopes_.back().count(p.name) != 0) {
            diags_.error(p.loc, "E0304", "redefinition of '" + p.name + "'");
        }
        if (p.type == Type::Buffer && p.mode == Mode::Value) {
            diags_.error(p.loc, "E0370", "buffer parameters require 'in' or 'ref'");
        }
        if (fn.isExternal() && p.type == Type::Str && p.mode == Mode::Ref) {
            diags_.error(p.loc, "E0383", "native functions cannot take 'ref str'");
        }
        if (fn.isExternal() && p.type == Type::Bool) {
            diags_.error(p.loc, "E0384", "native functions cannot take bool; use an explicit integer width");
        }
        const int slot = currentLocalCount_++;
        p.slot = slot;
        scopes_.back()[p.name] = LocalInfo{p.type, p.mode == Mode::Ref, slot, p.mode};
    }

    if (fn.body) checkStmt(*fn.body, fn);
    fn.localCount = currentLocalCount_;

    if (!fn.isExternal() && fn.returnType != Type::Void && fn.returnType != Type::Error) {
        if (!fn.body || !alwaysReturns(*fn.body)) {
            diags_.error(fn.loc, "E0340", "not all control paths return a value in '" + fn.name + "'");
        }
    }
}

bool Sema::analyze() {
    std::unordered_map<std::string, SourceLoc> exportNames;
    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        const std::string key = fn.linkName();
        if (isBuiltin(key) || !functions_.emplace(key, static_cast<int>(i)).second) {
            diags_.error(fn.loc, "E0306", "duplicate function '" + key + "'");
            continue;
        }
        if (fn.isExport) {
            if (!exportNames.emplace(fn.name, fn.loc).second) {
                diags_.error(fn.loc, "E0394", "duplicate exported function '" + fn.name + "'");
            }
        }
        if (!shared_ && fn.name == "Main") {
            if (mainIndex_ >= 0) diags_.error(fn.loc, "E0306", "duplicate entry point 'Main'");
            else mainIndex_ = static_cast<int>(i);
        }
    }

    if (shared_) {
        bool anyExport = false;
        for (const auto& fn : program_.functions) {
            if (fn->isExport) {
                anyExport = true;
                break;
            }
        }
        if (!anyExport) {
            diags_.error(SourceLoc{}, "E0396", "shared library has no exported functions");
        }
    } else if (mainIndex_ < 0) {
        diags_.error(SourceLoc{}, "E0350", "program has no public 'i32 Main()' or 'void Main()' entry point");
    } else {
        Function& mainFn = *program_.functions[static_cast<std::size_t>(mainIndex_)];
        if (!mainFn.isPublic) {
            diags_.error(mainFn.loc, "E0351", "entry point 'Main' must be public");
        }
        if (mainFn.isExternal()) {
            diags_.error(mainFn.loc, "E0354", "entry point 'Main' cannot be native");
        }
        if (!mainFn.params.empty()) {
            diags_.error(mainFn.loc, "E0352", "entry point 'Main' must not take parameters");
        }
        if (mainFn.returnType != Type::I32 && mainFn.returnType != Type::Void && mainFn.returnType != Type::Error) {
            diags_.error(mainFn.loc, "E0353", "entry point 'Main' must return 'i32' or 'void'");
        }
    }

    for (auto& fn : program_.functions) {
        checkFunction(*fn);
    }

    return !diags_.hasErrors();
}

}
