#include "codegen/codegen.h"

#include "codegen/float.h"
#include "codegen/runtime.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nife {

namespace {

class FunctionEmitter {
public:
    FunctionEmitter(const Program& program, const Function& fn, Target target)
        : program_(program), fn_(fn), target_(target), maxSlots_(fn.localCount) {}

    x64::Assembler emit() {
        emitParamSetup();
        genScope(*fn_.body);
        leaveFrame(asm_);
        asm_.finalizeLabels();

        x64::Assembler prologue;
        const auto bytes = (static_cast<std::uint32_t>(maxSlots_) * 8u + maxOutgoing_ + 15u) & ~15u;
        enterFrame(prologue, 0);
        if (target_ == Target::WindowsX64) {
            for (std::uint32_t page = 4096; page <= bytes; page += 4096) {
                prologue.movLoad(x64::Reg::RAX, x64::Reg::RBP, -static_cast<std::int32_t>(page), false);
            }
        }
        if (bytes != 0) prologue.subRspImm32(bytes);
        const auto prefix = static_cast<std::uint32_t>(prologue.code.size());
        asm_.code.insert(asm_.code.begin(), prologue.code.begin(), prologue.code.end());
        for (auto& c : asm_.calls) c.dispOffset += prefix;
        for (auto& f : asm_.iatFixups) f.dispOffset += prefix;
        return std::move(asm_);
    }

private:
    struct LoopLabels {
        std::uint32_t breakLabel = 0;
        std::uint32_t continueLabel = 0;
        std::size_t ownerCount = 0;
    };

    struct ArgLocation {
        Type type;
        unsigned reg;
        int stackOffset = -1;
    };

    struct ArgLayout {
        Target target;
        int outgoing;
        unsigned gpr = 0;
        unsigned xmm = 0;

        ArgLocation next(Type type, Mode mode) {
            if (mode != Mode::Value) type = Type::U64;
            const bool win = target == Target::WindowsX64;
            const bool fp = isFloat(type);
            const unsigned reg = !win && fp ? xmm++ : gpr++;
            const unsigned limit = win ? 4 : (fp ? 8 : 6);
            if (reg < limit) return {type, reg};
            outgoing += 8;
            return {type, 0, outgoing - 8};
        }
    };

    int shadowSpace() const { return target_ == Target::WindowsX64 ? 32 : 0; }

    std::int32_t slotDisp(int slot) const { return static_cast<std::int32_t>(-8 * (slot + 1)); }

    void loadSlot(x64::Reg dst, int slot, Type t) {
        asm_.movLoad(dst, x64::Reg::RBP, slotDisp(slot), is64Bit(t));
    }

    void storeSlot(x64::Reg src, int slot) {
        asm_.movStore(src, x64::Reg::RBP, slotDisp(slot), true);
    }

    int spill() {
        const int slot = nextSlot_++;
        maxSlots_ = std::max(maxSlots_, nextSlot_);
        storeSlot(x64::Reg::RAX, slot);
        return slot;
    }

    void emitParamSetup() {
        ArgLayout layout{target_, shadowSpace()};
        for (const auto& p : fn_.params) {
            const auto loc = layout.next(p.type, p.mode);
            if (loc.stackOffset >= 0) {
                asm_.movLoad(x64::Reg::RAX, x64::Reg::RBP, 16 + loc.stackOffset, is64Bit(loc.type));
            } else if (isFloat(loc.type)) {
                fromXmm(asm_, x64::Reg::RAX, loc.reg, loc.type);
            } else {
                asm_.movRr(x64::Reg::RAX, argReg(target_, loc.reg), is64Bit(loc.type));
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
        if (isFloat(operandType)) return emitFloatBinary(asm_, op, operandType);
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
        const int base = nextSlot_;
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
                if (is64Bit(e.type)) asm_.movRi(x64::Reg::RAX, e.intValue, true);
                else asm_.movRi(x64::Reg::RAX, e.intValue & 0xFFFFFFFFULL, false);
                break;
            case Expr::Kind::BoolLit:
                asm_.movRi(x64::Reg::RAX, e.boolValue ? 1 : 0, false);
                break;
            case Expr::Kind::StringLit:
                asm_.leaString(x64::Reg::RAX, e.name);
                break;
            case Expr::Kind::Index:
                throw std::logic_error("unlowered index expression");
            case Expr::Kind::Cast:
                genExpr(*e.a);
                if (isFloat(e.type) || isFloat(e.a->type)) emitFloatCast(asm_, e.a->type, e.type);
                else if (is64Bit(e.type) && e.a->type == Type::I32) asm_.movsxd(x64::Reg::RAX, x64::Reg::RAX);
                else if (!is64Bit(e.type) || !is64Bit(e.a->type)) asm_.movRr(x64::Reg::RAX, x64::Reg::RAX, false);
                break;
            case Expr::Kind::Var:
                if (e.indirect && e.type != Type::Buffer) {
                    loadSlot(x64::Reg::RAX, e.symbol, Type::U64);
                    asm_.movLoad(x64::Reg::RAX, x64::Reg::RAX, 0, is64Bit(e.type));
                } else {
                    loadSlot(x64::Reg::RAX, e.symbol, e.type);
                }
                if (e.take) {
                    asm_.xorRr(x64::Reg::RCX, x64::Reg::RCX, false);
                    storeSlot(x64::Reg::RCX, e.symbol);
                }
                break;
            case Expr::Kind::Unary: {
                genExpr(*e.a);
                if (e.op == TokenKind::Minus && isFloat(e.type)) {
                    asm_.movRi(x64::Reg::RCX, 1ULL << (bitWidth(e.type) - 1), is64Bit(e.type));
                    asm_.xorRr(x64::Reg::RAX, x64::Reg::RCX, is64Bit(e.type));
                } else if (e.op == TokenKind::Minus) asm_.negR(x64::Reg::RAX, is64Bit(e.type));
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
                const int temp = spill();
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
                } else {
                    const Type t = e.a->type;
                    genExpr(*e.a);
                    const int temp = spill();
                    genExpr(*e.b);
                    asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, is64Bit(t));
                    loadSlot(x64::Reg::RAX, temp, t);
                    emitBinaryOp(compoundOp(e.op), t);
                }
                if (e.a->indirect && e.a->type != Type::Buffer) {
                    loadSlot(x64::Reg::RCX, slot, Type::U64);
                    asm_.movStore(x64::Reg::RAX, x64::Reg::RCX, 0, is64Bit(e.a->type));
                } else {
                    storeSlot(x64::Reg::RAX, slot);
                }
                break;
            }
            case Expr::Kind::Call: {
                for (auto& arg : e.args) {
                    if (arg->mode != Mode::Value && arg->type != Type::Buffer) {
                        if (arg->indirect) loadSlot(x64::Reg::RAX, arg->symbol, Type::U64);
                        else asm_.lea(x64::Reg::RAX, x64::Reg::RBP, slotDisp(arg->symbol));
                    } else {
                        genExpr(*arg);
                    }
                    spill();
                }
                ArgLayout layout{target_, shadowSpace()};
                for (unsigned i = 0; i < e.args.size(); ++i) {
                    const int slot = base + static_cast<int>(i);
                    const Expr& arg = *e.args[i];
                    const auto loc = layout.next(arg.type, arg.mode);
                    if (loc.stackOffset >= 0) {
                        loadSlot(x64::Reg::RAX, slot, Type::U64);
                        asm_.movStore(x64::Reg::RAX, x64::Reg::RSP, loc.stackOffset, true);
                    } else if (isFloat(loc.type)) {
                        loadSlot(x64::Reg::RAX, slot, loc.type);
                        toXmm(asm_, loc.reg, x64::Reg::RAX, loc.type);
                    } else {
                        loadSlot(argReg(target_, loc.reg), slot, loc.type);
                    }
                }
                maxOutgoing_ = std::max(maxOutgoing_, layout.outgoing);
                if (!e.builtin.empty()) {
                    asm_.callSymbol(e.builtin);
                } else {
                    const auto& fn = *program_.functions.at(static_cast<std::size_t>(e.symbol));
                    if (fn.isExternal()) {
                        const auto& library = target_ == Target::LinuxX64 ? fn.linuxLibrary : fn.windowsLibrary;
                        asm_.callIat(library + '!' + fn.name);
                    } else {
                        asm_.callSymbol(fn.linkName());
                    }
                }
                if (isFloat(e.type)) fromXmm(asm_, x64::Reg::RAX, 0, e.type);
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
        nextSlot_ = base;
    }

    void dropOwners(std::size_t keep) {
        for (auto i = owners_.size(); i > keep; --i) {
            maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
            loadSlot(argReg(target_, 0), owners_[i - 1], Type::Buffer);
            asm_.callSymbol("$Buffer.Drop");
        }
    }

    void genScope(Stmt& s) {
        const auto keep = owners_.size();
        if (s.kind == Stmt::Kind::Block) {
            for (auto& child : s.stmts) {
                if (child) genStmt(*child);
            }
        } else {
            genStmt(s);
        }
        dropOwners(keep);
        owners_.resize(keep);
    }

    void genStmt(Stmt& s) {
        switch (s.kind) {
            case Stmt::Kind::Block:
                genScope(s);
                break;
            case Stmt::Kind::VarDecl:
                genExpr(*s.expr);
                storeSlot(x64::Reg::RAX, s.localSlot);
                if (s.expr->type == Type::Buffer) owners_.push_back(s.localSlot);
                break;
            case Stmt::Kind::ExprStmt:
                genExpr(*s.expr);
                break;
            case Stmt::Kind::Return:
                if (s.expr) genExpr(*s.expr);
                if (!owners_.empty()) {
                    if (s.expr) spill();
                    dropOwners(0);
                    if (s.expr) loadSlot(x64::Reg::RAX, --nextSlot_, fn_.returnType);
                }
                if (isFloat(fn_.returnType)) toXmm(asm_, 0, x64::Reg::RAX, fn_.returnType);
                leaveFrame(asm_);
                break;
            case Stmt::Kind::If: {
                genExpr(*s.expr);
                asm_.testRr(x64::Reg::RAX, false);
                if (s.elseBranch) {
                    const std::uint32_t elseLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    asm_.jzLabel(elseLabel);
                    genScope(*s.thenBranch);
                    asm_.jmpLabel(endLabel);
                    asm_.bind(elseLabel);
                    genScope(*s.elseBranch);
                    asm_.bind(endLabel);
                } else {
                    const std::uint32_t endLabel = asm_.newLabel();
                    asm_.jzLabel(endLabel);
                    genScope(*s.thenBranch);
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
                loops_.push_back({endLabel, condLabel, owners_.size()});
                genScope(*s.thenBranch);
                loops_.pop_back();
                asm_.jmpLabel(condLabel);
                asm_.bind(endLabel);
                break;
            }
            case Stmt::Kind::Break:
            case Stmt::Kind::Continue: {
                const auto& loop = loops_.back();
                dropOwners(loop.ownerCount);
                asm_.jmpLabel(s.kind == Stmt::Kind::Break ? loop.breakLabel : loop.continueLabel);
                break;
            }
        }
    }

    const Program& program_;
    const Function& fn_;
    Target target_;
    x64::Assembler asm_;
    int nextSlot_ = fn_.localCount;
    int maxSlots_;
    int maxOutgoing_ = 0;
    std::vector<int> owners_;
    std::vector<LoopLabels> loops_;
};

}

Codegen::Codegen(const Program& program, Diagnostics& diagnostics, Target target, bool shared)
    : program_(program), diags_(diagnostics), target_(target), shared_(shared) {}

MachineModule Codegen::generate() {
    MachineModule module;
    module.shared = shared_;
    const Function* mainFn = nullptr;
    std::vector<const Function*> exportFns;
    std::unordered_map<std::string, const Function*> functions;
    for (const auto& fn : program_.functions) {
        if (fn->isExternal()) continue;
        functions.emplace(fn->linkName(), fn.get());
        if (fn->isExport) exportFns.push_back(fn.get());
        if (fn->name == "Main" && fn->isPublic) mainFn = fn.get();
    }
    if (shared_) {
        if (exportFns.empty()) {
            diags_.error(SourceLoc{}, "E9001", "internal error: missing exported function");
            return module;
        }
    } else if (!mainFn) {
        diags_.error(SourceLoc{}, "E9001", "internal error: missing entry point");
        return module;
    }

    std::unordered_set<std::string> seen;
    std::vector<std::string> pending;
    std::vector<std::string> literals;
    std::vector<std::pair<std::string, x64::Assembler>> emitted;
    auto schedule = [&](const std::string& name) {
        if (!seen.insert(name).second) return;
        if (name.starts_with("$str:")) literals.push_back(name);
        else pending.push_back(name);
    };

    bool usesArgs = false;
    if (shared_) {
        for (const Function* fn : exportFns) schedule(fn->linkName());
    } else {
        schedule(mainFn->linkName());
    }
    for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto name = pending[i];
        x64::Assembler a;
        if (const auto it = functions.find(name); it != functions.end()) {
            a = FunctionEmitter(program_, *it->second, target_).emit();
        } else {
            if (!emitIo(a, target_, name) && !emitArgs(a, target_, name) && !emitMath(a, target_, name) && !emitMemory(a, target_, name)) {
                diags_.error(SourceLoc{}, "E9001", "internal error: unresolved call target '" + name + "'");
                return module;
            }
            a.finalizeLabels();
            if (name.starts_with("$Args.")) {
                usesArgs = true;
                if (target_ == Target::WindowsX64) schedule("$Args.Init");
            }
        }
        for (const auto& c : a.calls) schedule(c.target);
        emitted.emplace_back(name, std::move(a));
    }

    if (shared_) {
        module.text = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
    } else {
        const Type mainRet = mainFn->returnType;
        const bool linuxDynamic = target_ == Target::LinuxX64 &&
            std::any_of(emitted.begin(), emitted.end(), [](const auto& item) { return !item.second.iatFixups.empty(); });
        if (linuxDynamic) {
            x64::Assembler crtMain;
            if (usesArgs) {
                const auto copyLoop = crtMain.newLabel();
                const auto copyDone = crtMain.newLabel();
                crtMain.pushReg(x64::Reg::RBP);
                crtMain.movRr(x64::Reg::RBP, x64::Reg::RSP, true);
                crtMain.pushReg(x64::Reg::R15);
                crtMain.movRr(x64::Reg::RAX, x64::Reg::RDI, false);
                crtMain.movRi(x64::Reg::R10, 8, false);
                crtMain.imulRr(x64::Reg::RAX, x64::Reg::R10, true);
                crtMain.lea(x64::Reg::RAX, x64::Reg::RAX, 8);
                crtMain.lea(x64::Reg::RAX, x64::Reg::RAX, 15);
                crtMain.movRi(x64::Reg::R11, 0xFFFFFFFFFFFFFFF0ULL, true);
                crtMain.andRr(x64::Reg::RAX, x64::Reg::R11, true);
                crtMain.lea(x64::Reg::RAX, x64::Reg::RAX, 8);
                crtMain.subRr(x64::Reg::RSP, x64::Reg::RAX, true);
                crtMain.movRr(x64::Reg::R15, x64::Reg::RSP, true);
                crtMain.movRr(x64::Reg::RAX, x64::Reg::RDI, false);
                crtMain.movStore(x64::Reg::RAX, x64::Reg::R15, 0, true);
                crtMain.movRr(x64::Reg::R9, x64::Reg::RAX, true);
                crtMain.movRr(x64::Reg::RDX, x64::Reg::RSI, true);
                crtMain.lea(x64::Reg::R8, x64::Reg::R15, 8);
                crtMain.xorRr(x64::Reg::RCX, x64::Reg::RCX, true);
                crtMain.bind(copyLoop);
                crtMain.cmpRr(x64::Reg::RCX, x64::Reg::R9, true);
                crtMain.jccLabel(x64::Cond::AE, copyDone);
                crtMain.movLoad(x64::Reg::RAX, x64::Reg::RDX, 0, true);
                crtMain.movStore(x64::Reg::RAX, x64::Reg::R8, 0, true);
                crtMain.lea(x64::Reg::RDX, x64::Reg::RDX, 8);
                crtMain.lea(x64::Reg::R8, x64::Reg::R8, 8);
                crtMain.lea(x64::Reg::RCX, x64::Reg::RCX, 1);
                crtMain.jmpLabel(copyLoop);
                crtMain.bind(copyDone);
                crtMain.callSymbol(mainFn->linkName());
                if (mainRet == Type::Void) crtMain.xorRr(x64::Reg::RAX, x64::Reg::RAX, false);
                crtMain.lea(x64::Reg::RSP, x64::Reg::RBP, -8);
                crtMain.popReg(x64::Reg::R15);
                crtMain.popRbp();
                crtMain.ret();
            } else {
                crtMain.pushRbp();
                crtMain.movRbpRsp();
                crtMain.callSymbol(mainFn->linkName());
                if (mainRet == Type::Void) crtMain.xorRr(x64::Reg::RAX, x64::Reg::RAX, false);
                crtMain.movRspRbp();
                crtMain.popRbp();
                crtMain.ret();
            }
            crtMain.finalizeLabels();
            emitted.emplace_back("$crt_main", std::move(crtMain));
        }

        x64::Assembler stub;
        if (target_ == Target::LinuxX64) {
            if (usesArgs) stub.movRr(x64::Reg::R15, x64::Reg::RSP, true);
            if (linuxDynamic) stub.movRr(x64::Reg::R9, x64::Reg::RDX, true);
            stub.subRspImm8(32);
            stub.movRi(x64::Reg::RAX, 1, false);
            stub.movStore(x64::Reg::RAX, x64::Reg::RSP, 0, true);
            stub.xorRr(x64::Reg::RAX, x64::Reg::RAX, false);
            stub.movStore(x64::Reg::RAX, x64::Reg::RSP, 8, true);
            stub.movStore(x64::Reg::RAX, x64::Reg::RSP, 16, true);
            stub.movStore(x64::Reg::RAX, x64::Reg::RSP, 24, true);
            stub.movRi(x64::Reg::RAX, 13, false);
            stub.movRi(x64::Reg::RDI, 13, false);
            stub.movRr(x64::Reg::RSI, x64::Reg::RSP, true);
            stub.xorRr(x64::Reg::RDX, x64::Reg::RDX, false);
            stub.movRi(x64::Reg::R10, 8, false);
            stub.syscall();
            stub.lea(x64::Reg::RSP, x64::Reg::RSP, 32);
            if (linuxDynamic) {
                stub.movLoad(x64::Reg::RSI, x64::Reg::RSP, 0, false);
                stub.lea(x64::Reg::RDX, x64::Reg::RSP, 8);
                stub.code.insert(stub.code.end(), {0x48, 0x83, 0xE4, 0xF0});
                stub.code.push_back(0x50);
                stub.code.push_back(0x54);
                stub.xorRr(x64::Reg::RCX, x64::Reg::RCX, false);
                stub.xorRr(x64::Reg::R8, x64::Reg::R8, false);
                stub.leaSymbol(x64::Reg::RDI, "$crt_main");
                stub.callIat("libc.so.6!__libc_start_main");
                stub.ud2();
            } else {
                stub.callSymbol(mainFn->linkName());
                if (mainRet == Type::Void) stub.xorRr(x64::Reg::RDI, x64::Reg::RDI, false);
                else stub.movRr(x64::Reg::RDI, x64::Reg::RAX, false);
                stub.movRi(x64::Reg::RAX, 231, false);
                stub.syscall();
                stub.ud2();
            }
        } else {
            stub.subRspImm8(0x28);
            if (usesArgs) {
                stub.callSymbol("$Args.Init");
                stub.movRr(x64::Reg::R15, x64::Reg::RAX, true);
            }
            stub.callSymbol(mainFn->linkName());
            if (mainRet == Type::Void) stub.xorRr(x64::Reg::RCX, x64::Reg::RCX, false);
            else stub.movRr(x64::Reg::RCX, x64::Reg::RAX, false);
            stub.callIat("ExitProcess");
            stub.ud2();
        }

        module.text = std::move(stub.code);
        module.calls = std::move(stub.calls);
        module.iatFixups = std::move(stub.iatFixups);
    }
    for (const auto& [name, a] : emitted) {
        while ((module.text.size() % 16u) != 0) module.text.push_back(0x90);
        const std::uint32_t base = static_cast<std::uint32_t>(module.text.size());
        module.symbols.push_back({name, base});
        module.text.insert(module.text.end(), a.code.begin(), a.code.end());
        for (const auto& c : a.calls) {
            module.calls.push_back({base + c.dispOffset, c.target});
        }
        for (const auto& f : a.iatFixups) {
            module.iatFixups.push_back({base + f.dispOffset, f.symbol});
        }
    }
    for (const auto& name : literals) {
        module.symbols.push_back({name, static_cast<std::uint32_t>(module.text.size())});
        module.text.insert(module.text.end(), name.begin() + 5, name.end());
        module.text.push_back(0);
    }
    std::unordered_set<std::string> imports;
    for (const auto& f : module.iatFixups) {
        if (imports.insert(f.symbol).second) module.imports.push_back(f.symbol);
    }

    std::unordered_map<std::string, std::uint32_t> symbolOffsets;
    for (const auto& sym : module.symbols) symbolOffsets[sym.name] = sym.offset;
    if (shared_) {
        for (const Function* fn : exportFns) {
            const auto it = symbolOffsets.find(fn->linkName());
            if (it == symbolOffsets.end()) {
                diags_.error(SourceLoc{}, "E9003", "internal error: unresolved exported function '" + fn->name + "'");
                continue;
            }
            module.exports.push_back({fn->name, it->second});
        }
    }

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
