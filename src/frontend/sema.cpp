#include "frontend/sema.h"

namespace nife {

namespace {

bool isUntypedIntExpr(const Expr& e) {
    if (e.kind == Expr::Kind::IntLit) return true;
    if (e.kind == Expr::Kind::Unary && (e.op == TokenKind::Minus || e.op == TokenKind::Plus || e.op == TokenKind::Tilde) && e.a) {
        return isUntypedIntExpr(*e.a);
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
                return isUntypedIntExpr(*e.a) && isUntypedIntExpr(*e.b);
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

Sema::Sema(Program& program, Diagnostics& diagnostics)
    : program_(program), diags_(diagnostics) {}

const Sema::LocalInfo* Sema::findLocal(const std::string& name) const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        const auto found = it->find(name);
        if (found != it->end()) return &found->second;
    }
    return nullptr;
}

Type Sema::lookupLocal(const std::string& name, int* slot) const {
    const LocalInfo* info = findLocal(name);
    if (!info) {
        if (slot) *slot = -1;
        return Type::Error;
    }
    if (slot) *slot = info->slot;
    return info->type;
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

Type Sema::checkIntegerPair(Expr& a, Expr& b, Type expected, SourceLoc loc, const char* opName) {
    const bool aUntyped = isUntypedIntExpr(a);
    const bool bUntyped = isUntypedIntExpr(b);
    Type t = Type::Error;
    if (isInteger(expected)) {
        t = expected;
        checkExpr(a, t);
        checkExpr(b, t);
    } else if (!aUntyped) {
        t = checkExpr(a, Type::Error);
        checkExpr(b, t);
    } else if (!bUntyped) {
        t = checkExpr(b, Type::Error);
        checkExpr(a, t);
    } else {
        t = Type::I32;
        checkExpr(a, t);
        checkExpr(b, t);
    }
    if (t != Type::Error && !isInteger(t)) {
        diags_.error(loc, "E0311", std::string("operator '") + opName + "' requires integer operands");
        return Type::Error;
    }
    return t;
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
        case Expr::Kind::BoolLit:
            actual = Type::Bool;
            break;
        case Expr::Kind::Var: {
            int slot = -1;
            actual = lookupLocal(e.name, &slot);
            if (actual == Type::Error) {
                diags_.error(e.loc, "E0321", "use of undeclared identifier '" + e.name + "'");
            } else {
                e.symbol = slot;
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
            const Type operand = checkExpr(*e.a, isInteger(expected) ? expected : Type::Error);
            const Type t = isInteger(expected) ? expected : operand;
            if (t != Type::Error && !isInteger(t)) {
                diags_.error(e.loc, "E0312", std::string("unary operator '") + opSpelling(e.op) + "' requires an integer operand");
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
                const bool aUntyped = isUntypedIntExpr(*e.a);
                const bool bUntyped = isUntypedIntExpr(*e.b);
                Type t = Type::Error;
                if (!aUntyped) {
                    t = checkExpr(*e.a, Type::Error);
                    checkExpr(*e.b, t);
                } else if (!bUntyped) {
                    t = checkExpr(*e.b, Type::Error);
                    checkExpr(*e.a, t);
                } else {
                    t = Type::I32;
                    checkExpr(*e.a, t);
                    checkExpr(*e.b, t);
                }
                if (t != Type::Error && !isInteger(t) && t != Type::Bool) {
                    diags_.error(e.loc, "E0313", "equality operators require integer or bool operands of the same type");
                }
                actual = Type::Bool;
                break;
            }
            if (e.op == TokenKind::Lt || e.op == TokenKind::Le || e.op == TokenKind::Gt || e.op == TokenKind::Ge) {
                checkIntegerPair(*e.a, *e.b, Type::Error, e.loc, opSpelling(e.op));
                actual = Type::Bool;
                break;
            }
            actual = checkIntegerPair(*e.a, *e.b, expected, e.loc, opSpelling(e.op));
            break;
        }
        case Expr::Kind::Assign: {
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
            if (!info.isMutable) {
                diags_.error(e.loc, "E0320", "cannot assign to immutable variable '" + e.a->name + "'; declare it 'mut'");
            }
            if (e.op != TokenKind::Eq && info.type != Type::Error && !isInteger(info.type)) {
                diags_.error(e.loc, "E0323", "compound assignment requires an integer variable");
            }
            if (e.b) checkExpr(*e.b, info.type);
            actual = info.type;
            break;
        }
        case Expr::Kind::Call: {
            const auto it = functions_.find(e.name);
            if (it == functions_.end()) {
                diags_.error(e.loc, "E0330", "call to unknown function '" + e.name + "'");
                for (auto& arg : e.args) checkExpr(*arg, Type::Error);
                actual = Type::Error;
                break;
            }
            const Function& fn = *program_.functions[static_cast<std::size_t>(it->second)];
            if (e.args.size() != fn.params.size()) {
                diags_.error(e.loc, "E0331", "function '" + e.name + "' expects " + std::to_string(fn.params.size()) +
                                                   " argument(s), got " + std::to_string(e.args.size()));
            }
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                const Type pt = i < fn.params.size() ? fn.params[i].type : Type::Error;
                checkExpr(*e.args[i], pt);
            }
            e.symbol = it->second;
            actual = fn.returnType;
            break;
        }
        case Expr::Kind::Ternary: {
            if (!e.a || !e.b || !e.c) {
                actual = Type::Error;
                break;
            }
            checkExpr(*e.a, Type::Bool);
            Type t = Type::Error;
            if (expected != Type::Error) {
                checkExpr(*e.b, expected);
                checkExpr(*e.c, expected);
                t = expected;
            } else {
                const bool bUntyped = isUntypedIntExpr(*e.b);
                const bool cUntyped = isUntypedIntExpr(*e.c);
                if (!bUntyped) {
                    t = checkExpr(*e.b, Type::Error);
                    checkExpr(*e.c, t);
                } else if (!cUntyped) {
                    t = checkExpr(*e.c, Type::Error);
                    checkExpr(*e.b, t);
                } else {
                    t = Type::I32;
                    checkExpr(*e.b, t);
                    checkExpr(*e.c, t);
                }
            }
            if (t == Type::Void) {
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
            scopes_.emplace_back();
            for (auto& child : s.stmts) {
                if (child) checkStmt(*child, fn);
            }
            scopes_.pop_back();
            break;
        case Stmt::Kind::VarDecl: {
            if (s.declaredType == Type::Void) {
                diags_.error(s.loc, "E0303", "variable '" + s.name + "' cannot have type 'void'");
            }
            if (findLocal(s.name) != nullptr) {
                diags_.error(s.loc, "E0304", "redefinition of '" + s.name + "'");
            }
            if (s.expr) checkExpr(*s.expr, s.declaredType);
            const int slot = currentLocalCount_++;
            s.localSlot = slot;
            scopes_.back()[s.name] = LocalInfo{s.declaredType, s.isMut, slot};
            break;
        }
        case Stmt::Kind::ExprStmt:
            if (s.expr) checkExpr(*s.expr, Type::Error);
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
    scopes_.clear();
    scopes_.emplace_back();
    loopDepth_ = 0;
    currentLocalCount_ = 0;

    for (auto& p : fn.params) {
        if (p.type == Type::Void) {
            diags_.error(p.loc, "E0305", "parameter '" + p.name + "' cannot have type 'void'");
        }
        if (scopes_.back().count(p.name) != 0) {
            diags_.error(p.loc, "E0304", "redefinition of '" + p.name + "'");
        }
        const int slot = currentLocalCount_++;
        p.slot = slot;
        scopes_.back()[p.name] = LocalInfo{p.type, false, slot};
    }

    if (fn.body) checkStmt(*fn.body, fn);
    fn.localCount = currentLocalCount_;

    if (fn.returnType != Type::Void && fn.returnType != Type::Error) {
        if (!fn.body || !alwaysReturns(*fn.body)) {
            diags_.error(fn.loc, "E0340", "not all control paths return a value in '" + fn.name + "'");
        }
    }
}

bool Sema::analyze() {
    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
        Function& fn = *program_.functions[i];
        if (functions_.count(fn.name) != 0) {
            diags_.error(fn.loc, "E0306", "duplicate function '" + fn.name + "'");
            continue;
        }
        functions_[fn.name] = static_cast<int>(i);
        if (fn.name == "Main") mainIndex_ = static_cast<int>(i);
    }

    if (mainIndex_ < 0) {
        diags_.error(SourceLoc{}, "E0350", "program has no 'public i32 Main()' entry point");
    } else {
        Function& mainFn = *program_.functions[static_cast<std::size_t>(mainIndex_)];
        if (!mainFn.isPublic) {
            diags_.error(mainFn.loc, "E0351", "entry point 'Main' must be public");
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
