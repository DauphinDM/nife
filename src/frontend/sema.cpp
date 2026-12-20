#include "frontend/sema.h"
#include "frontend/builtins.h"

#include <algorithm>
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

std::string qualifyName(const std::string& ns, const std::string& name) {
    return ns.empty() ? name : ns + "." + name;
}

std::string methodKey(int ownerId, const std::string& name) {
    return std::to_string(ownerId) + "$" + name;
}

std::string qualifiedPath(const Expr& expr) {
    if (expr.kind == Expr::Kind::Var) return expr.name;
    if (expr.kind == Expr::Kind::Member && expr.a && !expr.name.empty()) {
        std::string base = qualifiedPath(*expr.a);
        if (base.empty()) return {};
        return base + "." + expr.name;
    }
    return {};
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

Type Sema::resolveType(Type type, const std::string& namespaceName,
                       const std::vector<std::string>& usings, SourceLoc loc) {
    if (!type.isAggregate()) return type;
    if (type.structId >= 0) return type;
    const std::string& name = type.name;
    int foundId = -1;
    bool ambiguous = false;
    bool privateFound = false;
    const auto consider = [&](const std::string& key) {
        const auto it = structs_.find(key);
        if (it == structs_.end()) return;
        const StructDef& def = *program_.structs[static_cast<std::size_t>(it->second)];
        if (!def.isPublic && def.namespaceName != namespaceName) {
            privateFound = true;
            return;
        }
        if (foundId < 0) foundId = it->second;
        else if (foundId != it->second) ambiguous = true;
    };
    if (name.find('.') != std::string::npos) {
        consider(name);
    } else {
        consider(qualifyName(namespaceName, name));
        if (foundId < 0) {
            for (const auto& ns : usings) consider(qualifyName(ns, name));
        }
    }
    if (ambiguous) {
        diags_.error(loc, "E0332", "ambiguous type '" + name + "'");
        return Type::Error;
    }
    if (foundId < 0) {
        if (privateFound) {
            diags_.error(loc, "E0318", "struct '" + name + "' is private");
        } else {
            diags_.error(loc, "E0205", "unknown type '" + name + "'");
        }
        return Type::Error;
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(foundId)];
    return Type::structType(foundId, def.name);
}

bool Sema::computeLayout(StructDef& def, std::vector<int>& state) {
    const int id = def.id;
    if (id < 0 || static_cast<std::size_t>(id) >= state.size()) return false;
    if (state[static_cast<std::size_t>(id)] == 2) return true;
    if (state[static_cast<std::size_t>(id)] == 3) return false;
    state[static_cast<std::size_t>(id)] = 1;
    std::uint64_t offset = 0;
    std::uint32_t maxAlign = 1;
    bool ok = true;
    for (auto& field : def.fields) {
        if (field.type == Type::Error) {
            ok = false;
            continue;
        }
        std::uint64_t size = 0;
        std::uint32_t align = 1;
        if (field.type.isAggregate()) {
            if (field.type.structId < 0 ||
                static_cast<std::size_t>(field.type.structId) >= program_.structs.size()) {
                ok = false;
                continue;
            }
            StructDef& nested = *program_.structs[static_cast<std::size_t>(field.type.structId)];
            if (state[static_cast<std::size_t>(nested.id)] == 1) {
                diags_.error(field.loc, "E0317", "struct '" + def.name +
                              "' has a recursive layout through field '" + field.name + "'");
                ok = false;
                continue;
            }
            if (!computeLayout(nested, state)) {
                ok = false;
                continue;
            }
            size = nested.size;
            align = nested.align;
        } else if (field.type == Type::Bool) {
            size = 1;
            align = 1;
        } else if (field.type == Type::I32 || field.type == Type::U32 || field.type == Type::F32) {
            size = 4;
            align = 4;
        } else if (field.type == Type::I64 || field.type == Type::U64 ||
                   field.type == Type::F64 || field.type == Type::Str) {
            size = 8;
            align = 8;
        } else {
            ok = false;
            continue;
        }
        offset = (offset + align - 1) & ~(static_cast<std::uint64_t>(align) - 1);
        if (offset + size > 0x7FFFFFFFULL) {
            diags_.error(field.loc, "E0319", "struct field '" + field.name + "' overflows the supported layout size");
            ok = false;
            continue;
        }
        field.offset = static_cast<std::uint32_t>(offset);
        offset += size;
        if (align > maxAlign) maxAlign = align;
    }
    if (ok) {
        const std::uint64_t total = (offset + maxAlign - 1) & ~(static_cast<std::uint64_t>(maxAlign) - 1);
        if (total > 0x7FFFFFFFULL) {
            diags_.error(def.loc, "E0319", "struct '" + def.name + "' overflows the supported layout size");
            ok = false;
        } else {
            def.align = maxAlign;
            def.size = static_cast<std::uint32_t>(total);
        }
    }
    if (!ok) {
        def.align = maxAlign;
        def.size = 0;
    }
    state[static_cast<std::size_t>(id)] = ok ? 2 : 3;
    return ok;
}

bool Sema::checkNumericStructFields(int structId, const std::string& prefix,
                                    std::vector<int>& active, std::vector<char>& valid,
                                    std::string& reason) const {
    if (structId < 0 || static_cast<std::size_t>(structId) >= program_.structs.size()) {
        reason = "invalid struct type";
        return false;
    }
    if (std::find(active.begin(), active.end(), structId) != active.end()) {
        reason = "recursive struct field path '" + (prefix.empty() ? std::string("<root>") : prefix) + "'";
        return false;
    }
    if (valid[static_cast<std::size_t>(structId)]) return true;
    const StructDef& def = *program_.structs[static_cast<std::size_t>(structId)];
    if (def.fields.empty()) {
        reason = "struct '" + def.name + "' must have at least one field";
        return false;
    }
    active.push_back(structId);
    for (const auto& field : def.fields) {
        const std::string path = prefix.empty() ? field.name : prefix + "." + field.name;
        if (field.type == Type::Error) {
            reason = "field '" + path + "' has an unknown or invalid type";
            active.pop_back();
            return false;
        }
        if (isNumeric(field.type)) continue;
        if (field.type.isAggregate()) {
            if (!checkNumericStructFields(field.type.structId, path, active, valid, reason)) {
                active.pop_back();
                return false;
            }
            continue;
        }
        reason = "field '" + path + "' has type '" + typeName(field.type) +
                 "'; only i32, u32, i64, u64, f32, and f64 fields are allowed";
        active.pop_back();
        return false;
    }
    active.pop_back();
    valid[static_cast<std::size_t>(structId)] = 1;
    return true;
}

bool Sema::checkNumericStruct(const Type& type, std::string& reason) const {
    if (isNumeric(type)) return true;
    if (!type.isAggregate()) {
        reason = "type '" + typeName(type) + "' is not an allowed C ABI type";
        return false;
    }
    std::vector<int> active;
    std::vector<char> valid(program_.structs.size(), 0);
    return checkNumericStructFields(type.structId, "", active, valid, reason);
}

void Sema::resolveStructsAndLayout() {
    for (auto& up : program_.structs) {
        StructDef& def = *up;
        if (def.fields.empty()) {
            diags_.error(def.loc, "E0326", "struct '" + def.name + "' must have at least one field");
        }
        std::unordered_map<std::string, int> fieldNames;
        for (auto& field : def.fields) {
            if (!fieldNames.emplace(field.name, 1).second) {
                diags_.error(field.loc, "E0316", "duplicate field '" + field.name + "' in struct '" + def.name + "'");
            }
            field.type = resolveType(field.type, def.namespaceName, def.usings, field.loc);
            if (field.type == Type::Error) continue;
            if (field.type == Type::Void || field.type == Type::Buffer) {
                diags_.error(field.loc, "E0319", "struct field '" + field.name + "' cannot have type '" +
                                                  typeName(field.type) + "'");
            } else if (!field.type.isAggregate() &&
                       !(isNumeric(field.type) || field.type == Type::Bool || field.type == Type::Str)) {
                diags_.error(field.loc, "E0319", "struct field '" + field.name +
                                                  "' must be a scalar or nested struct");
            }
        }
    }
    std::vector<int> state(program_.structs.size(), 0);
    for (auto& up : program_.structs) {
        if (up->id >= 0 && state[static_cast<std::size_t>(up->id)] == 0) computeLayout(*up, state);
    }
}

void Sema::resolveFunctionSignatures() {
    for (auto& up : program_.functions) {
        Function& fn = *up;
        fn.returnType = resolveType(fn.returnType, fn.namespaceName, fn.usings, fn.loc);
        for (auto& p : fn.params) {
            p.type = resolveType(p.type, fn.namespaceName, fn.usings, p.loc);
        }
    }
}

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
    switch (target.kind) {
        case Type::Kind::I32: return v <= (negated ? 0x80000000ULL : 0x7FFFFFFFULL);
        case Type::Kind::I64: return v <= (negated ? 0x8000000000000000ULL : 0x7FFFFFFFFFFFFFFFULL);
        case Type::Kind::U32: return v <= 0xFFFFFFFFULL;
        case Type::Kind::U64: return true;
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

Sema::CallLookup Sema::lookupCall(const std::string& name, const Function& caller) const {
    CallLookup result;
    const auto consider = [&](const std::string& key) {
        const auto sit = structs_.find(key);
        if (sit != structs_.end()) {
            const StructDef& def = *program_.structs[static_cast<std::size_t>(sit->second)];
            if (!def.isPublic && def.namespaceName != caller.namespaceName) {
                result.ctorPrivate = true;
            } else {
                if ((result.ctorId >= 0 && result.ctorId != sit->second) || !result.target.empty()) {
                    result.ambiguous = true;
                }
                result.ctorId = sit->second;
            }
        }
        const auto fit = functions_.find(key);
        if (fit != functions_.end()) {
            const auto& fn = *program_.functions[static_cast<std::size_t>(fit->second)];
            if (!fn.isPublic && fn.namespaceName != caller.namespaceName) {
                result.inaccessible = true;
                return;
            }
        } else if (!isBuiltin(key)) {
            return;
        }
        if ((!result.target.empty() && result.target != key) || result.ctorId >= 0) {
            result.ambiguous = true;
        }
        result.target = key;
    };
    if (name.find('.') != std::string::npos) {
        consider(name);
    } else {
        consider(qualifyName(caller.namespaceName, name));
    }
    if (result.ctorId < 0 && result.target.empty()) {
        for (const auto& ns : caller.usings) consider(qualifyName(ns, name));
    }
    return result;
}

Type Sema::checkCall(Expr& e) {
    const Function& caller = *currentFunction_;
    const CallLookup lookup = lookupCall(e.name, caller);
    if (lookup.ambiguous) {
        diags_.error(e.loc, "E0332", "ambiguous call to '" + e.name + "'");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    if (lookup.ctorId >= 0) {
        e.kind = Expr::Kind::Construct;
        e.symbol = lookup.ctorId;
        return checkConstruct(e);
    }
    if (lookup.target.empty()) {
        if (lookup.ctorPrivate) diags_.error(e.loc, "E0318", "struct '" + e.name + "' is private");
        else if (lookup.inaccessible) diags_.error(e.loc, "E0333", "function '" + e.name + "' is private");
        else diags_.error(e.loc, "E0330", "call to unknown function '" + e.name + "'");
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    const std::string& target = lookup.target;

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

Type Sema::checkConstruct(Expr& e) {
    if (e.symbol < 0 || static_cast<std::size_t>(e.symbol) >= program_.structs.size()) {
        for (auto& arg : e.args) checkExpr(*arg, Type::Error);
        return Type::Error;
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(e.symbol)];
    const Type result = Type::structType(e.symbol, def.name);
    if (e.args.size() != def.fields.size()) {
        diags_.error(e.loc, "E0335", "constructor for struct '" + def.name + "' expects " +
                                             std::to_string(def.fields.size()) + " field argument(s), got " +
                                             std::to_string(e.args.size()));
    }
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        if (arg.mode != Mode::Value) {
            diags_.error(arg.loc, "E0360", "constructor arguments must be passed by value");
        }
        if (i < def.fields.size()) checkExpr(arg, def.fields[i].type);
        else checkExpr(arg, Type::Error);
    }
    e.type = result;
    return result;
}

bool Sema::rewriteImplicitField(Expr& expr) {
    if (expr.kind != Expr::Kind::Var) return false;
    if (!currentFunction_ || !currentFunction_->isMethod) return false;
    if (expr.name == "this") return false;
    if (findLocal(expr.name) != nullptr) return false;
    const int ownerId = currentFunction_->ownerId;
    if (ownerId < 0 || static_cast<std::size_t>(ownerId) >= program_.structs.size()) return false;
    const StructDef& owner = *program_.structs[static_cast<std::size_t>(ownerId)];
    bool hasField = false;
    for (const auto& field : owner.fields) {
        if (field.name == expr.name) {
            hasField = true;
            break;
        }
    }
    if (!hasField) return false;
    auto receiver = std::make_unique<Expr>();
    receiver->kind = Expr::Kind::Var;
    receiver->loc = expr.loc;
    receiver->name = "this";
    expr.kind = Expr::Kind::Member;
    expr.a = std::move(receiver);
    return true;
}

Type Sema::checkMethodCall(Expr& e) {
    auto finishWithError = [&]() {
        for (auto& arg : e.args) {
            if (arg) checkExpr(*arg, Type::Error);
        }
        return Type::Error;
    };
    if (!e.a) return finishWithError();
    const std::string receiverPath = qualifiedPath(*e.a);
    if (!receiverPath.empty() && currentFunction_) {
        const std::string fullName = receiverPath + "." + e.name;
        const CallLookup probe = lookupCall(fullName, *currentFunction_);
        if (probe.ctorId >= 0 || !probe.target.empty() || probe.ambiguous ||
            probe.inaccessible || probe.ctorPrivate) {
            e.kind = Expr::Kind::Call;
            e.name = fullName;
            e.a.reset();
            return checkCall(e);
        }
        bool valueRoot = false;
        const Expr* base = e.a.get();
        while (base && base->kind == Expr::Kind::Member) base = base->a.get();
        if (base && base->kind == Expr::Kind::Var) {
            if (base->name == "this" || findLocal(base->name) != nullptr) {
                valueRoot = true;
            } else if (currentFunction_->isMethod && currentFunction_->ownerId >= 0 &&
                       static_cast<std::size_t>(currentFunction_->ownerId) < program_.structs.size()) {
                const StructDef& owner =
                    *program_.structs[static_cast<std::size_t>(currentFunction_->ownerId)];
                for (const auto& field : owner.fields) {
                    if (field.name == base->name) {
                        valueRoot = true;
                        break;
                    }
                }
            }
        }
        if (!valueRoot) {
            e.kind = Expr::Kind::Call;
            e.name = fullName;
            e.a.reset();
            return checkCall(e);
        }
    }
    const Expr* chain = e.a.get();
    while (chain && chain->kind == Expr::Kind::Member) chain = chain->a.get();
    if (!chain || chain->kind != Expr::Kind::Var) {
        diags_.error(e.loc, "E0406", "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
        return finishWithError();
    }
    const Type receiverType = checkExpr(*e.a, Type::Error);
    if (receiverType == Type::Error) return finishWithError();
    if (!receiverType.isAggregate()) {
        diags_.error(e.loc, "E0403", "type '" + typeName(receiverType) + "' has no method '" + e.name + "'");
        return finishWithError();
    }
    if (receiverType.structId < 0 ||
        static_cast<std::size_t>(receiverType.structId) >= program_.structs.size()) {
        return finishWithError();
    }
    const StructDef& def = *program_.structs[static_cast<std::size_t>(receiverType.structId)];
    const auto methodIt = methods_.find(methodKey(def.id, e.name));
    if (methodIt == methods_.end()) {
        diags_.error(e.loc, "E0403", "struct '" + def.name + "' has no method '" + e.name + "'");
        return finishWithError();
    }
    const int methodIndex = methodIt->second;
    const Function& method = *program_.functions[static_cast<std::size_t>(methodIndex)];
    if (!method.isPublic && currentFunction_ &&
        currentFunction_->namespaceName != def.namespaceName) {
        diags_.error(e.loc, "E0404", "method '" + e.name + "' of struct '" + def.name + "' is private");
    }
    const Expr* root = e.a.get();
    while (root && root->kind == Expr::Kind::Member) root = root->a.get();
    const LocalInfo* rootInfo =
        (root && root->kind == Expr::Kind::Var) ? findLocal(root->name) : nullptr;
    if (!root || !rootInfo) {
        diags_.error(e.loc, "E0406", "method receiver must be an lvalue rooted in a local, parameter, or 'this'");
        return finishWithError();
    }
    if (method.mutatesReceiver && !rootInfo->isMutable) {
        diags_.error(e.loc, "E0405", "cannot call mut method '" + e.name +
                                         "' on immutable receiver '" + root->name + "'");
    }
    const Mode receiverMode = method.mutatesReceiver ? Mode::Ref : Mode::In;
    e.a->mode = receiverMode;
    const std::size_t explicitParams = method.params.empty() ? 0 : method.params.size() - 1;
    if (e.args.size() != explicitParams) {
        diags_.error(e.loc, "E0331", "method '" + e.name + "' expects " + std::to_string(explicitParams) +
                                         " argument(s), got " + std::to_string(e.args.size()));
    }
    std::unordered_map<int, Mode> borrows;
    const int rootSlot = root->symbol >= 0 ? root->symbol : rootInfo->slot;
    if (rootSlot >= 0) borrows.emplace(rootSlot, receiverMode);
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        Expr& arg = *e.args[i];
        const std::size_t paramIndex = i + 1;
        const bool hasParam = paramIndex < method.params.size();
        checkExpr(arg, hasParam ? method.params[paramIndex].type : Type::Error);
        if (hasParam && arg.mode != method.params[paramIndex].mode) {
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
    std::vector<std::unique_ptr<Expr>> forwarded;
    forwarded.reserve(e.args.size() + 1);
    forwarded.push_back(std::move(e.a));
    for (auto& arg : e.args) forwarded.push_back(std::move(arg));
    e.args = std::move(forwarded);
    e.kind = Expr::Kind::Call;
    e.symbol = methodIndex;
    return method.returnType;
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
        case Expr::Kind::Member: {
            if (!e.a) {
                actual = Type::Error;
                break;
            }
            const bool lvalueBase = e.a->kind == Expr::Kind::Var || e.a->kind == Expr::Kind::Member;
            const Type baseType = checkExpr(*e.a, Type::Error);
            if (baseType == Type::Error) {
                actual = Type::Error;
                break;
            }
            if (!baseType.isAggregate() || !lvalueBase) {
                diags_.error(e.loc, "E0328", !baseType.isAggregate()
                                                ? "member access requires a struct"
                                                : "cannot access a field of an rvalue");
                actual = Type::Error;
                break;
            }
            if (baseType.structId < 0 ||
                static_cast<std::size_t>(baseType.structId) >= program_.structs.size()) {
                actual = Type::Error;
                break;
            }
            const StructDef& def = *program_.structs[static_cast<std::size_t>(baseType.structId)];
            int fieldIndex = -1;
            for (std::size_t i = 0; i < def.fields.size(); ++i) {
                if (def.fields[i].name == e.name) {
                    fieldIndex = static_cast<int>(i);
                    break;
                }
            }
            if (fieldIndex < 0) {
                diags_.error(e.loc, "E0327", "struct '" + def.name + "' has no field '" + e.name + "'");
                actual = Type::Error;
                break;
            }
            const StructField& field = def.fields[static_cast<std::size_t>(fieldIndex)];
            if (!field.isPublic && currentFunction_ &&
                currentFunction_->namespaceName != def.namespaceName) {
                diags_.error(e.loc, "E0329", "field '" + e.name + "' of struct '" + def.name + "' is private");
            }
            e.field = fieldIndex;
            actual = field.type;
            break;
        }
        case Expr::Kind::Construct:
            actual = checkConstruct(e);
            break;
        case Expr::Kind::Var: {
            if (e.name == "this" && !(currentFunction_ && currentFunction_->isMethod)) {
                diags_.error(e.loc, "E0401", "'this' is only valid inside a method");
                break;
            }
            const auto* local = findLocal(e.name);
            if (!local) {
                if (rewriteImplicitField(e)) return checkExpr(e, expected);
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
            if (e.a && e.a->kind == Expr::Kind::Var && e.a->name == "this" &&
                !(currentFunction_ && currentFunction_->isMethod)) {
                diags_.error(e.a->loc, "E0401", "'this' is only valid inside a method");
                if (e.b) checkExpr(*e.b, Type::Error);
                actual = Type::Error;
                break;
            }
            if (e.a && e.a->kind == Expr::Kind::Var) {
                rewriteImplicitField(*e.a);
            }
            if (e.a && e.a->kind == Expr::Kind::Index) {
                actual = checkIndex(e);
                break;
            }
            if (e.a && e.a->kind == Expr::Kind::Member) {
                const Type lhsType = checkExpr(*e.a, Type::Error);
                Expr* root = e.a->a.get();
                while (root && root->kind == Expr::Kind::Member) root = root->a.get();
                const LocalInfo* info = (root && root->kind == Expr::Kind::Var) ? findLocal(root->name) : nullptr;
                if (!info) {
                    if (lhsType != Type::Error) {
                        diags_.error(e.loc, "E0322", "left side of assignment must be a variable");
                    }
                    if (e.b) checkExpr(*e.b, Type::Error);
                    actual = Type::Error;
                    break;
                }
                if (!info->isMutable) {
                    if (root->kind == Expr::Kind::Var && root->name == "this" &&
                        currentFunction_ && currentFunction_->isMethod) {
                        diags_.error(e.loc, "E0407", "cannot assign to a field of the read-only receiver in method '" +
                                                        currentFunction_->name + "'");
                    } else {
                        diags_.error(e.loc, "E0320", "cannot assign to immutable variable '" + root->name +
                                                        "'; declare it 'mut'");
                    }
                }
                if (e.op != TokenKind::Eq) {
                    diags_.error(e.loc, "E0323", "compound assignment is not supported on fields");
                }
                if (e.b) checkExpr(*e.b, lhsType == Type::Error ? Type::Error : lhsType);
                actual = lhsType;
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
                if (e.a->name == "this" && currentFunction_ && currentFunction_->isMethod) {
                    diags_.error(e.loc, "E0407", "cannot assign to the receiver in read-only method '" +
                                                    currentFunction_->name + "'");
                } else {
                    diags_.error(e.loc, "E0320", "cannot assign to immutable variable '" + e.a->name +
                                                    "'; declare it 'mut'");
                }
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
        case Expr::Kind::MethodCall:
            actual = checkMethodCall(e);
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
            } else if (t.isAggregate()) {
                diags_.error(e.loc, "E0337", "conditional expressions cannot produce a struct");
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
            s.declaredType = resolveType(s.declaredType, fn.namespaceName, fn.usings, s.loc);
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
            int slots = 1;
            if (s.declaredType.isAggregate() && s.declaredType.structId >= 0 &&
                static_cast<std::size_t>(s.declaredType.structId) < program_.structs.size()) {
                const StructDef& def = *program_.structs[static_cast<std::size_t>(s.declaredType.structId)];
                slots = std::max(1, static_cast<int>((def.size + 7) / 8));
            }
            const int slot = currentLocalCount_;
            currentLocalCount_ += slots;
            s.localSlot = slot;
            scopes_.back()[s.name] = LocalInfo{s.declaredType, s.isMut, slot};
            break;
        }
        case Stmt::Kind::ExprStmt: {
            const Type type = s.expr ? checkExpr(*s.expr, Type::Error) : Type::Error;
            if (type == Type::Buffer) {
                diags_.error(s.loc, "E0376", "cannot discard a buffer");
            } else if (type.isAggregate() && (!s.expr || s.expr->kind != Expr::Kind::Assign)) {
                diags_.error(s.loc, "E0336", "cannot discard a struct");
            }
            break;
        }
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
        if (fn.returnType.isAggregate()) {
            std::string reason;
            if (!checkNumericStruct(fn.returnType, reason)) {
                diags_.error(fn.loc, "E0385", "native function cannot return struct '" +
                                              typeName(fn.returnType) + "': " + reason);
            }
        }
    }
    if (fn.isExport && !fn.isMethod) {
        if (fn.isExternal()) {
            diags_.error(fn.loc, "E0390", "exported function '" + fn.name + "' cannot be declared extern");
        }
        if (fn.returnType != Type::Void && fn.returnType != Type::Error) {
            if (isNumeric(fn.returnType)) {
                // allowed
            } else if (fn.returnType.isAggregate()) {
                std::string reason;
                if (!checkNumericStruct(fn.returnType, reason)) {
                    diags_.error(fn.loc, "E0391", "exported function '" + fn.name + "' cannot return struct '" +
                                                  typeName(fn.returnType) + "': " + reason);
                }
            } else {
                diags_.error(fn.loc, "E0391", "exported function '" + fn.name +
                                              "' must return void, a numeric scalar type, or a numeric-only struct");
            }
        }
        for (const auto& p : fn.params) {
            if (p.mode != Mode::Value) {
                diags_.error(p.loc, "E0392", "exported parameter '" + p.name + "' must be passed by value");
            }
            if (p.type == Type::Error) continue;
            if (isNumeric(p.type)) continue;
            if (p.type.isAggregate()) {
                std::string reason;
                if (!checkNumericStruct(p.type, reason)) {
                    diags_.error(p.loc, "E0393", "exported parameter '" + p.name + "' cannot use struct '" +
                                                  typeName(p.type) + "': " + reason);
                }
                continue;
            }
            diags_.error(p.loc, "E0393", "exported parameter '" + p.name +
                                          "' must use i32, i64, u32, u64, f32, f64, or a numeric-only struct");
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
        if (fn.isExternal() && p.type.isAggregate()) {
            std::string reason;
            if (!checkNumericStruct(p.type, reason)) {
                diags_.error(p.loc, "E0385", "native function parameter '" + p.name + "' cannot use struct '" +
                                              typeName(p.type) + "': " + reason);
            }
        }
        if (fn.isExternal() && p.type == Type::Str && p.mode == Mode::Ref) {
            diags_.error(p.loc, "E0383", "native functions cannot take 'ref str'");
        }
        if (fn.isExternal() && p.type == Type::Bool) {
            diags_.error(p.loc, "E0384", "native functions cannot take bool; use an explicit integer width");
        }
        int slots = 1;
        if (p.type.isAggregate() && p.mode == Mode::Value && p.type.structId >= 0 &&
            static_cast<std::size_t>(p.type.structId) < program_.structs.size()) {
            const StructDef& def = *program_.structs[static_cast<std::size_t>(p.type.structId)];
            slots = std::max(1, static_cast<int>((def.size + 7) / 8));
        }
        const int slot = currentLocalCount_;
        currentLocalCount_ += slots;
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
    structs_.clear();
    functions_.clear();
    methods_.clear();
    mainIndex_ = -1;

    for (std::size_t i = 0; i < program_.structs.size(); ++i) {
        StructDef& def = *program_.structs[i];
        def.id = static_cast<int>(i);
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (!structs_.emplace(key, static_cast<int>(i)).second) {
            diags_.error(def.loc, "E0316", "duplicate struct '" + key + "'");
        }
    }

    std::unordered_map<std::string, SourceLoc> exportNames;
    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        if (fn.isMethod) continue;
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

    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        if (!fn.isMethod) continue;
        const auto ownerIt = structs_.find(qualifyName(fn.namespaceName, fn.ownerName));
        if (ownerIt == structs_.end()) {
            diags_.error(fn.loc, "E0408", "method '" + fn.name + "' has no owner struct");
            continue;
        }
        const int ownerId = ownerIt->second;
        fn.ownerId = ownerId;
        const StructDef& owner = *program_.structs[static_cast<std::size_t>(ownerId)];
        bool collidesField = false;
        for (const auto& field : owner.fields) {
            if (field.name == fn.name) {
                collidesField = true;
                break;
            }
        }
        if (collidesField) {
            diags_.error(fn.loc, "E0402", "method '" + fn.name + "' collides with a field in struct '" + owner.name + "'");
        }
        if (!methods_.emplace(methodKey(ownerId, fn.name), static_cast<int>(i)).second) {
            diags_.error(fn.loc, "E0402", "duplicate method '" + fn.name + "' in struct '" + owner.name + "'");
        }
    }

    for (const auto& up : program_.structs) {
        const StructDef& def = *up;
        const std::string key = qualifyName(def.namespaceName, def.name);
        if (isBuiltin(key) || functions_.contains(key)) {
            diags_.error(def.loc, "E0316", "struct '" + def.name + "' conflicts with function or builtin '" + key + "'");
        }
    }

    resolveStructsAndLayout();
    resolveFunctionSignatures();

    for (auto& up : program_.functions) {
        Function& fn = *up;
        if (!fn.isMethod || fn.ownerId < 0) continue;
        const StructDef& owner = *program_.structs[static_cast<std::size_t>(fn.ownerId)];
        if (fn.params.empty() || fn.params.front().name != "this" ||
            fn.params.front().type != Type::structType(fn.ownerId, owner.name) ||
            fn.params.front().mode != (fn.mutatesReceiver ? Mode::Ref : Mode::In)) {
            diags_.error(fn.loc, "E0408", "method '" + fn.name + "' has an invalid receiver");
        }
    }

    if (shared_) {
        bool anyExport = false;
        for (const auto& fn : program_.functions) {
            if (fn->isExport && !fn->isMethod) {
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
