#include "codegen/codegen.h"

#include "codegen/x64.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nife {

namespace {

std::uint32_t alignUp(std::uint32_t v, std::uint32_t a) {
    return (v + a - 1) / a * a;
}

struct EmittedFunction {
    std::vector<std::uint8_t> bytes;
    std::vector<CallFixup> calls;
    std::vector<IatFixup> iatFixups;
};

class FunctionEmitter {
public:
    FunctionEmitter(const Program& program, const Function& fn, Target target)
        : program_(program), fn_(fn), target_(target), nextSlot_(fn.localCount) {}

    EmittedFunction emit() {
        emitParamSetup();
        if (fn_.body) genStmt(*fn_.body);
        emitEpilogue();
        asm_.finalizeLabels();

        std::vector<std::uint8_t> prologue;
        prologue.push_back(0x55);
        prologue.push_back(0x48);
        prologue.push_back(0x89);
        prologue.push_back(0xE5);

        const std::uint32_t slotBytes = static_cast<std::uint32_t>(nextSlot_) * 8u;
        const std::uint32_t outgoing = alignUp(static_cast<std::uint32_t>(maxOutgoing_), 16u);
        const std::uint32_t frameSize = alignUp(slotBytes + outgoing, 16u);
        if (frameSize > 0) {
            prologue.push_back(0x48);
            prologue.push_back(0x81);
            prologue.push_back(0xEC);
            for (int i = 0; i < 4; ++i) prologue.push_back(static_cast<std::uint8_t>(frameSize >> (8 * i)));
        }

        EmittedFunction out;
        const std::uint32_t prefix = static_cast<std::uint32_t>(prologue.size());
        out.bytes = std::move(prologue);
        out.bytes.insert(out.bytes.end(), asm_.code.begin(), asm_.code.end());
        for (const auto& c : asm_.calls) out.calls.push_back({c.dispOffset + prefix, c.target});
        for (const auto& f : asm_.iatFixups) out.iatFixups.push_back({f.dispOffset + prefix, f.symbol});
        return out;
    }

private:
    struct LoopLabels {
        std::uint32_t breakLabel = 0;
        std::uint32_t continueLabel = 0;
    };

    std::vector<x64::Reg> argRegs() const {
        if (target_ == Target::WindowsX64) {
            return {x64::Reg::RCX, x64::Reg::RDX, x64::Reg::R8, x64::Reg::R9};
        }
        return {x64::Reg::RDI, x64::Reg::RSI, x64::Reg::RDX, x64::Reg::RCX, x64::Reg::R8, x64::Reg::R9};
    }

    int shadowSpace() const { return target_ == Target::WindowsX64 ? 32 : 0; }

    std::int32_t slotDisp(int slot) const { return static_cast<std::int32_t>(-8 * (slot + 1)); }

    void loadSlot(x64::Reg dst, int slot, Type t) {
        asm_.movLoad(dst, x64::Reg::RBP, slotDisp(slot), is64Bit(t));
    }

    void storeSlot(x64::Reg src, int slot) {
        asm_.movStore(src, x64::Reg::RBP, slotDisp(slot), true);
    }

    void emitEpilogue() {
        asm_.movRspRbp();
        asm_.popRbp();
        asm_.ret();
    }

    void emitParamSetup() {
        const auto regs = argRegs();
        for (std::size_t i = 0; i < fn_.params.size(); ++i) {
            const Param& p = fn_.params[i];
            const bool w = is64Bit(p.type);
            if (i < regs.size()) {
                asm_.movRr(x64::Reg::RAX, regs[i], w);
            } else {
                std::int32_t off = 0;
                if (target_ == Target::WindowsX64) {
                    off = 0x30 + 8 * static_cast<std::int32_t>(i - 4);
                } else {
                    off = 0x10 + 8 * static_cast<std::int32_t>(i - 6);
                }
                asm_.movLoad(x64::Reg::RAX, x64::Reg::RBP, off, w);
            }
            storeSlot(x64::Reg::RAX, p.slot);
        }
    }

    static TokenKind compoundOp(TokenKind k) {
        switch (k) {
            case TokenKind::PlusEq: return TokenKind::Plus;
            case TokenKind::MinusEq: return TokenKind::Minus;
            case TokenKind::StarEq: return TokenKind::Star;
            case TokenKind::SlashEq: return TokenKind::Slash;
            case TokenKind::PercentEq: return TokenKind::Percent;
            default: return k;
        }
    }

    void emitBinaryOp(TokenKind op, Type operandType) {
        const bool w = is64Bit(operandType);
        const bool sgn = isSigned(operandType);
        switch (op) {
            case TokenKind::Plus: asm_.addRr(x64::Reg::RAX, x64::Reg::RCX, w); break;
            case TokenKind::Minus: asm_.subRr(x64::Reg::RAX, x64::Reg::RCX, w); break;
            case TokenKind::Star: asm_.imulRr(x64::Reg::RAX, x64::Reg::RCX, w); break;
            case TokenKind::Slash:
            case TokenKind::Percent: {
                if (sgn) {
                    if (w) asm_.cqo(); else asm_.cdq();
                    asm_.idivR(x64::Reg::RCX, w);
                } else {
                    asm_.xorRr(x64::Reg::RDX, x64::Reg::RDX, w);
                    asm_.divR(x64::Reg::RCX, w);
                }
                if (op == TokenKind::Percent) asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, w);
                break;
            }
            case TokenKind::Amp: asm_.andRr(x64::Reg::RAX, x64::Reg::RCX, w); break;
            case TokenKind::Pipe: asm_.orRr(x64::Reg::RAX, x64::Reg::RCX, w); break;
            case TokenKind::Caret: asm_.xorRr(x64::Reg::RAX, x64::Reg::RCX, w); break;
            case TokenKind::LtLt: asm_.shiftCl(x64::ShiftOp::Shl, x64::Reg::RAX, w); break;
            case TokenKind::GtGt:
                asm_.shiftCl(sgn ? x64::ShiftOp::Sar : x64::ShiftOp::Shr, x64::Reg::RAX, w);
                break;
            case TokenKind::EqEq:
            case TokenKind::BangEq:
            case TokenKind::Lt:
            case TokenKind::Le:
            case TokenKind::Gt:
            case TokenKind::Ge: {
                asm_.cmpRr(x64::Reg::RAX, x64::Reg::RCX, w);
                x64::Cond c = x64::Cond::E;
                if (op == TokenKind::EqEq) c = x64::Cond::E;
                else if (op == TokenKind::BangEq) c = x64::Cond::NE;
                else if (op == TokenKind::Lt) c = sgn ? x64::Cond::L : x64::Cond::B;
                else if (op == TokenKind::Le) c = sgn ? x64::Cond::LE : x64::Cond::BE;
                else if (op == TokenKind::Gt) c = sgn ? x64::Cond::G : x64::Cond::A;
                else if (op == TokenKind::Ge) c = sgn ? x64::Cond::GE : x64::Cond::AE;
                asm_.setccAl(c);
                break;
            }
            default: break;
        }
    }

    void genExpr(Expr& e) {
        switch (e.kind) {
            case Expr::Kind::IntLit:
                if (is64Bit(e.type)) asm_.movRi(x64::Reg::RAX, e.intValue, true);
                else asm_.movRi(x64::Reg::RAX, e.intValue & 0xFFFFFFFFULL, false);
                break;
            case Expr::Kind::BoolLit:
                asm_.movRi(x64::Reg::RAX, e.boolValue ? 1 : 0, false);
                break;
            case Expr::Kind::Var:
                loadSlot(x64::Reg::RAX, e.symbol, e.type);
                break;
            case Expr::Kind::Unary: {
                genExpr(*e.a);
                if (e.op == TokenKind::Minus) asm_.negR(x64::Reg::RAX, is64Bit(e.type));
                else if (e.op == TokenKind::Tilde) asm_.notR(x64::Reg::RAX, is64Bit(e.type));
                else if (e.op == TokenKind::Bang) asm_.xorEaxImm32(1);
                break;
            }
            case Expr::Kind::Binary: {
                if (e.op == TokenKind::AmpAmp) {
                    const std::uint32_t falseLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    genExpr(*e.a);
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jzLabel(falseLabel);
                    genExpr(*e.b);
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jzLabel(falseLabel);
                    asm_.movRi(x64::Reg::RAX, 1, false);
                    asm_.jmpLabel(endLabel);
                    asm_.bind(falseLabel);
                    asm_.movRi(x64::Reg::RAX, 0, false);
                    asm_.bind(endLabel);
                    break;
                }
                if (e.op == TokenKind::PipePipe) {
                    const std::uint32_t trueLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    genExpr(*e.a);
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jnzLabel(trueLabel);
                    genExpr(*e.b);
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jnzLabel(trueLabel);
                    asm_.movRi(x64::Reg::RAX, 0, false);
                    asm_.jmpLabel(endLabel);
                    asm_.bind(trueLabel);
                    asm_.movRi(x64::Reg::RAX, 1, false);
                    asm_.bind(endLabel);
                    break;
                }
                Type operandType = e.a->type != Type::Error ? e.a->type : e.b->type;
                if (operandType == Type::Error || operandType == Type::Void) operandType = Type::I32;
                const bool w = is64Bit(operandType);
                genExpr(*e.a);
                const int temp = nextSlot_++;
                storeSlot(x64::Reg::RAX, temp);
                genExpr(*e.b);
                asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
                loadSlot(x64::Reg::RAX, temp, operandType);
                emitBinaryOp(e.op, operandType);
                break;
            }
            case Expr::Kind::Assign: {
                const int slot = e.a->symbol;
                if (e.op == TokenKind::Eq) {
                    genExpr(*e.b);
                    storeSlot(x64::Reg::RAX, slot);
                    break;
                }
                const Type t = e.type;
                const bool w = is64Bit(t);
                const int temp = nextSlot_++;
                loadSlot(x64::Reg::RAX, slot, t);
                storeSlot(x64::Reg::RAX, temp);
                genExpr(*e.b);
                asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
                loadSlot(x64::Reg::RAX, temp, t);
                emitBinaryOp(compoundOp(e.op), t);
                storeSlot(x64::Reg::RAX, slot);
                break;
            }
            case Expr::Kind::Call: {
                std::vector<int> argSlots;
                argSlots.reserve(e.args.size());
                for (auto& arg : e.args) {
                    genExpr(*arg);
                    const int t = nextSlot_++;
                    storeSlot(x64::Reg::RAX, t);
                    argSlots.push_back(t);
                }
                const auto regs = argRegs();
                const std::size_t n = e.args.size();
                const std::size_t stackCount = n > regs.size() ? n - regs.size() : 0;
                const int shadow = shadowSpace();
                const int need = shadow + 8 * static_cast<int>(stackCount);
                if (need > maxOutgoing_) maxOutgoing_ = need;
                for (std::size_t k = 0; k < stackCount; ++k) {
                    const std::size_t i = regs.size() + k;
                    asm_.movLoad(x64::Reg::RAX, x64::Reg::RBP, slotDisp(argSlots[i]), true);
                    asm_.movStore(x64::Reg::RAX, x64::Reg::RSP,
                                  static_cast<std::int32_t>(shadow + 8 * static_cast<int>(k)), true);
                }
                const std::size_t regCount = std::min(n, regs.size());
                for (std::size_t i = 0; i < regCount; ++i) {
                    Type t = e.args[i]->type;
                    if (e.symbol >= 0 && static_cast<std::size_t>(e.symbol) < program_.functions.size()) {
                        const Function& callee = *program_.functions[static_cast<std::size_t>(e.symbol)];
                        if (i < callee.params.size()) t = callee.params[i].type;
                    }
                    loadSlot(regs[i], argSlots[i], t);
                }
                std::string calleeName = e.name;
                if (e.symbol >= 0 && static_cast<std::size_t>(e.symbol) < program_.functions.size()) {
                    calleeName = program_.functions[static_cast<std::size_t>(e.symbol)]->name;
                }
                asm_.callSymbol(calleeName);
                break;
            }
            case Expr::Kind::Ternary: {
                const std::uint32_t elseLabel = asm_.newLabel();
                const std::uint32_t endLabel = asm_.newLabel();
                genExpr(*e.a);
                asm_.testRr(x64::Reg::RAX, false);
                asm_.jzLabel(elseLabel);
                genExpr(*e.b);
                asm_.jmpLabel(endLabel);
                asm_.bind(elseLabel);
                genExpr(*e.c);
                asm_.bind(endLabel);
                break;
            }
        }
    }

    void genStmt(Stmt& s) {
        switch (s.kind) {
            case Stmt::Kind::Block:
                for (auto& child : s.stmts) {
                    if (child) genStmt(*child);
                }
                break;
            case Stmt::Kind::VarDecl:
                genExpr(*s.expr);
                storeSlot(x64::Reg::RAX, s.localSlot);
                break;
            case Stmt::Kind::ExprStmt:
                genExpr(*s.expr);
                break;
            case Stmt::Kind::Return:
                if (s.expr) genExpr(*s.expr);
                emitEpilogue();
                break;
            case Stmt::Kind::If: {
                genExpr(*s.expr);
                asm_.testRr(x64::Reg::RAX, false);
                if (s.elseBranch) {
                    const std::uint32_t elseLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    asm_.jzLabel(elseLabel);
                    genStmt(*s.thenBranch);
                    asm_.jmpLabel(endLabel);
                    asm_.bind(elseLabel);
                    genStmt(*s.elseBranch);
                    asm_.bind(endLabel);
                } else {
                    const std::uint32_t endLabel = asm_.newLabel();
                    asm_.jzLabel(endLabel);
                    genStmt(*s.thenBranch);
                    asm_.bind(endLabel);
                }
                break;
            }
            case Stmt::Kind::While: {
                const std::uint32_t condLabel = asm_.newLabel();
                const std::uint32_t endLabel = asm_.newLabel();
                asm_.bind(condLabel);
                genExpr(*s.expr);
                asm_.testRr(x64::Reg::RAX, false);
                asm_.jzLabel(endLabel);
                loops_.push_back({endLabel, condLabel});
                genStmt(*s.thenBranch);
                loops_.pop_back();
                asm_.jmpLabel(condLabel);
                asm_.bind(endLabel);
                break;
            }
            case Stmt::Kind::Break:
                if (!loops_.empty()) asm_.jmpLabel(loops_.back().breakLabel);
                break;
            case Stmt::Kind::Continue:
                if (!loops_.empty()) asm_.jmpLabel(loops_.back().continueLabel);
                break;
        }
    }

    const Program& program_;
    const Function& fn_;
    Target target_;
    x64::Assembler asm_;
    int nextSlot_ = 0;
    int maxOutgoing_ = 0;
    std::vector<LoopLabels> loops_;
};

}

Codegen::Codegen(const Program& program, Diagnostics& diagnostics, Target target)
    : program_(program), diags_(diagnostics), target_(target) {}

MachineModule Codegen::generate() {
    MachineModule module;
    module.entryOffset = 0;

    const Function* mainFn = nullptr;
    for (const auto& fn : program_.functions) {
        if (fn->name == "Main") {
            mainFn = fn.get();
            break;
        }
    }
    const Type mainRet = mainFn ? mainFn->returnType : Type::I32;

    x64::Assembler stub;
    if (target_ == Target::LinuxX64) {
        stub.callSymbol("Main");
        if (mainRet == Type::Void) stub.xorRr(x64::Reg::RDI, x64::Reg::RDI, false);
        else stub.movRr(x64::Reg::RDI, x64::Reg::RAX, false);
        stub.movRi(x64::Reg::RAX, 231, false);
        stub.syscall();
        stub.ud2();
    } else {
        stub.subRspImm8(0x28);
        stub.callSymbol("Main");
        if (mainRet == Type::Void) stub.xorRr(x64::Reg::RCX, x64::Reg::RCX, false);
        else stub.movRr(x64::Reg::RCX, x64::Reg::RAX, false);
        stub.callIat("ExitProcess");
        stub.ud2();
        module.imports.push_back("ExitProcess");
    }

    module.text.insert(module.text.end(), stub.code.begin(), stub.code.end());
    for (const auto& c : stub.calls) module.calls.push_back(c);
    for (const auto& f : stub.iatFixups) module.iatFixups.push_back(f);

    auto padTo16 = [&]() {
        while ((module.text.size() % 16u) != 0) module.text.push_back(0x90);
    };

    for (const auto& fn : program_.functions) {
        padTo16();
        const std::uint32_t base = static_cast<std::uint32_t>(module.text.size());
        module.symbols.push_back({fn->name, base});
        FunctionEmitter fe(program_, *fn, target_);
        EmittedFunction ef = fe.emit();
        module.text.insert(module.text.end(), ef.bytes.begin(), ef.bytes.end());
        for (const auto& c : ef.calls) {
            module.calls.push_back({base + c.dispOffset, c.target});
        }
        for (const auto& f : ef.iatFixups) {
            module.iatFixups.push_back({base + f.dispOffset, f.symbol});
        }
    }

    std::unordered_map<std::string, std::uint32_t> symbolOffsets;
    for (const auto& sym : module.symbols) symbolOffsets[sym.name] = sym.offset;

    for (const auto& c : module.calls) {
        const auto it = symbolOffsets.find(c.target);
        if (it == symbolOffsets.end()) {
            diags_.error(SourceLoc{}, "E9001", "internal error: unresolved call target '" + c.target + "'");
            continue;
        }
        const std::int64_t delta = static_cast<std::int64_t>(it->second) -
                                   static_cast<std::int64_t>(c.dispOffset + 4);
        if (delta < std::numeric_limits<std::int32_t>::min() || delta > std::numeric_limits<std::int32_t>::max()) {
            diags_.error(SourceLoc{}, "E9002", "internal error: call target out of range");
            continue;
        }
        const std::uint32_t v = static_cast<std::uint32_t>(static_cast<std::int32_t>(delta));
        for (int i = 0; i < 4; ++i) {
            module.text[c.dispOffset + static_cast<std::uint32_t>(i)] =
                static_cast<std::uint8_t>(v >> (8 * i));
        }
    }
    module.calls.clear();

    return module;
}

}
