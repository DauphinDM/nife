#include "codegen/codegen.h"

#include "codegen/abi.h"
#include "codegen/float.h"
#include "codegen/runtime.h"
#include "frontend/generics.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nife {

namespace {

struct FrameTooLarge {};

class FunctionEmitter {
public:
    FunctionEmitter(const Program& program, const Function& fn, Target target,
                    std::unordered_map<std::string, Type>* dropTypes = nullptr)
        : program_(program), fn_(fn), target_(target), maxSlots_(fn.localCount),
          dropTypes_(dropTypes) {}

    x64::Assembler emit() {
        if (fn_.localCount > std::numeric_limits<std::int32_t>::max() / 8) throw FrameTooLarge{};
        const FastReturnPlan fastReturn = analyzeFastReturn();
        if (fn_.body) collectBindingSlots(*fn_.body, bindingSlots_);
        allocateLoopSlots();
        if (needsHiddenSret(fn_.returnType)) {
            // Codegen-only slot outside fn.localCount: survives owner drops and
            // epilogue register reloads and is not eligible for register allocation.
            sretSlot_ = nextSlot_++;
            maxSlots_ = std::max(maxSlots_, nextSlot_);
        }
        if (!registers_.empty()) epilogue_ = asm_.newLabel();
        for (const auto& [slot, reg] : registers_) storeSlot(reg, slot);
        emitParamSetup();
        genScope(*fn_.body);
        dropOwners(0);
        if (!registers_.empty()) asm_.bind(epilogue_);
        for (const auto& [slot, reg] : registers_) {
            asm_.movLoad(reg, x64::Reg::RBP, slotDisp(slot), true);
        }
        leaveFrame(asm_);
        if (boundsFail_) {
            asm_.bind(*boundsFail_);
            asm_.callSymbol("$Buffer.BoundsFail");
        }
        if (arrayBoundsFail_) {
            asm_.bind(*arrayBoundsFail_);
            asm_.callSymbol("$Array.BoundsFail");
        }
        asm_.finalizeLabels();

        x64::Assembler fast;
        if (fastReturn.active) {
            const std::uint32_t slowLabel = fast.newLabel();
            fastEmitCondJump(fast, *fastReturn.cond, !fastReturn.branchWhenTrue, slowLabel,
                             fastReturn);
            fastEmitLeafReturn(fast, *fastReturn.leaf, fastReturn);
            fast.bind(slowLabel);
            fast.finalizeLabels();
            if (!fast.calls.empty() || !fast.iatFixups.empty() || !fast.dataFixups.empty()) {
                throw std::logic_error("fast return path emitted fixups");
            }
        }

        x64::Assembler prologue;
        const auto aligned = (std::int64_t{maxSlots_} * 8 + maxOutgoing_ + 15) & ~15LL;
        if (aligned > std::numeric_limits<std::int32_t>::max()) throw FrameTooLarge{};
        const auto bytes = static_cast<std::uint32_t>(aligned);
        enterFrame(prologue, 0);
        if (target_ == Target::WindowsX64 && bytes >= 65536) {
            using enum x64::Reg;
            prologue.movRr(R11, RBP, true);
            prologue.movRi(R10, bytes / 4096, false);
            const auto probe = prologue.newLabel();
            prologue.bind(probe);
            prologue.subImm(R11, 4096, true);
            prologue.movLoad(RAX, R11, 0, false);
            prologue.subImm(R10, 1, false);
            prologue.jccLabel(x64::Cond::NE, probe);
            prologue.finalizeLabels();
        } else if (target_ == Target::WindowsX64) {
            for (std::uint32_t page = 4096; page <= bytes; page += 4096) {
                prologue.movLoad(x64::Reg::RAX, x64::Reg::RBP, -static_cast<std::int32_t>(page), false);
            }
        }
        if (bytes != 0) prologue.subRspImm32(bytes);
        const auto prefix = static_cast<std::uint32_t>(fast.code.size() + prologue.code.size());
        std::vector<std::uint8_t> header;
        header.reserve(prefix);
        header.insert(header.end(), fast.code.begin(), fast.code.end());
        header.insert(header.end(), prologue.code.begin(), prologue.code.end());
        asm_.code.insert(asm_.code.begin(), header.begin(), header.end());
        for (auto& c : asm_.calls) c.dispOffset += prefix;
        for (auto& f : asm_.iatFixups) f.dispOffset += prefix;
        for (auto& f : asm_.dataFixups) f.dispOffset += prefix;
        return std::move(asm_);
    }

private:
    struct LoopLabels {
        std::uint32_t breakLabel = 0;
        std::uint32_t continueLabel = 0;
        std::size_t ownerCount = 0;
    };

    struct FastParamInfo {
        int slot = -1;
        Type type = Type::Error;
        x64::Reg reg = x64::Reg::RAX;
        bool inRegister = false;
    };

    struct FastReturnPlan {
        bool active = false;
        const Expr* cond = nullptr;
        const Expr* leaf = nullptr;
        bool branchWhenTrue = true;
        std::vector<FastParamInfo> params;
    };

    enum class ArgKind {
        Scalar,
        SysVRegAggregate,
        SysVStackAggregate,
        WindowsDirectAggregate,
        WindowsByRefAggregate,
    };

    struct ArgLocation {
        Type type;
        ArgKind kind = ArgKind::Scalar;
        unsigned reg = 0;
        int stackOffset = -1;
        unsigned chunkCount = 0;
        abi::SysVClass chunkClass[2] = {abi::SysVClass::NoClass, abi::SysVClass::NoClass};
        unsigned chunkReg[2] = {0, 0};
        int byRefOffset = -1;
    };

    struct ArgLayout {
        Target target;
        int outgoing;
        unsigned gpr = 0;
        unsigned xmm = 0;

        ArgLayout(Target t, int initialOutgoing, bool hiddenSret = false)
            : target(t), outgoing(initialOutgoing) {
            if (hiddenSret) gpr = 1;
        }

        int reserve(std::uint32_t size) {
            if (std::int64_t{outgoing} + size + 16 > std::numeric_limits<std::int32_t>::max())
                throw FrameTooLarge{};
            const int offset = outgoing;
            outgoing += static_cast<int>(size);
            return offset;
        }

        ArgLocation next(Type type, Mode mode) {
            if (mode != Mode::Value) type = Type::U64;
            const bool win = target == Target::WindowsX64;
            const bool fp = isFloat(type);
            const unsigned limit = win ? 4 : (fp ? 8 : 6);
            unsigned reg;
            if (win) {
                // Windows positional slots continue past the register limit so
                // stack arguments keep their slot-based stack offsets.
                reg = gpr++;
            } else if (fp) {
                reg = xmm;
                if (xmm < limit) ++xmm;
            } else {
                reg = gpr;
                if (gpr < limit) ++gpr;
            }
            ArgLocation loc;
            loc.type = type;
            if (reg < limit) {
                loc.reg = reg;
                return loc;
            }
            loc.stackOffset = reserve(8);
            return loc;
        }

        ArgLocation nextAggregate(const Type& type, const Program& program) {
            ArgLocation loc;
            loc.type = type;
            if (target == Target::WindowsX64) {
                const auto win = abi::classifyWindowsAggregate(type, program);
                loc.kind = win.direct ? ArgKind::WindowsDirectAggregate
                                      : ArgKind::WindowsByRefAggregate;
                const unsigned slot = gpr++;
                if (slot < abi::kWindowsPositionalSlotCount) {
                    loc.reg = slot;
                } else {
                    loc.stackOffset = reserve(8);
                }
                return loc;
            }
            const auto sysv = abi::classifySysVAggregate(type, program);
            // Check before consuming: a register-class aggregate that does not
            // fit goes wholly on the stack and leaves both register counters untouched.
            if (abi::sysVCanFitInRegisters(sysv, abi::SysVRegisterState{gpr, xmm})) {
                loc.kind = ArgKind::SysVRegAggregate;
                loc.chunkCount = static_cast<unsigned>(sysv.chunks.size());
                for (std::size_t j = 0; j < sysv.chunks.size() && j < 2; ++j) {
                    loc.chunkClass[j] = sysv.chunks[j];
                    if (sysv.chunks[j] == abi::SysVClass::Integer) {
                        loc.chunkReg[j] = gpr++;
                    } else if (sysv.chunks[j] == abi::SysVClass::Sse) {
                        loc.chunkReg[j] = xmm++;
                    }
                }
                return loc;
            }
            loc.kind = ArgKind::SysVStackAggregate;
            const std::uint32_t rounded = abi::roundUpTo8(sysv.size);
            loc.stackOffset = reserve(rounded);
            return loc;
        }
    };

    static bool fastScalarType(const Type& t) {
        return t == Type::I32 || t == Type::U32 || t == Type::I64 ||
               t == Type::U64 || t == Type::Bool;
    }

    static bool fastIntLiteralBits(const Expr& e, Type t, std::uint64_t& bits) {
        if (!isInteger(t) || e.type != t) return false;
        std::uint64_t raw = 0;
        if (negativeIntLiteral(e, raw)) {
            bits = maskInteger(raw, t);
            return true;
        }
        if (e.kind != Expr::Kind::IntLit || e.intOverflow) return false;
        bits = maskInteger(e.intValue, t);
        return true;
    }

    const FastParamInfo* fastFindParam(const FastReturnPlan& plan, int slot) const {
        for (const auto& p : plan.params) {
            if (p.slot == slot) return &p;
        }
        return nullptr;
    }

    bool fastParamOperand(const Expr& e, const FastReturnPlan& plan,
                          const FastParamInfo*& out) const {
        out = nullptr;
        if (e.kind != Expr::Kind::Var || e.indirect || e.take || e.symbol < 0) return false;
        const FastParamInfo* p = fastFindParam(plan, e.symbol);
        if (!p || !p->inRegister || p->type != e.type) return false;
        out = p;
        return true;
    }

    bool fastLeafSupported(const Expr& e, const FastReturnPlan& plan) const {
        const Type rt = fn_.returnType;
        if (e.type != rt) return false;
        if (e.kind == Expr::Kind::Var) {
            const FastParamInfo* p = nullptr;
            return fastParamOperand(e, plan, p) && p->type == rt;
        }
        if (rt == Type::Bool) return e.kind == Expr::Kind::BoolLit;
        std::uint64_t bits = 0;
        return fastIntLiteralBits(e, rt, bits);
    }

    bool fastCondSupported(const Expr& e, const FastReturnPlan& plan) const {
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang && e.a) {
            return e.type == Type::Bool && fastCondSupported(*e.a, plan);
        }
        if (e.kind == Expr::Kind::BoolLit) return e.type == Type::Bool;
        if (e.kind == Expr::Kind::Var && e.type == Type::Bool) {
            const FastParamInfo* p = nullptr;
            return fastParamOperand(e, plan, p) && p->type == Type::Bool;
        }
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b || e.type != Type::Bool) return false;
        if (e.op != TokenKind::EqEq && e.op != TokenKind::BangEq &&
            e.op != TokenKind::Lt && e.op != TokenKind::Le &&
            e.op != TokenKind::Gt && e.op != TokenKind::Ge) {
            return false;
        }
        const Type t = e.a->type;
        if (e.b->type != t) return false;
        if (t == Type::Bool) {
            if (e.op != TokenKind::EqEq && e.op != TokenKind::BangEq) return false;
            const auto boolOperandOk = [&](const Expr& x) {
                if (x.kind == Expr::Kind::BoolLit) return true;
                if (x.kind != Expr::Kind::Var || x.type != Type::Bool) return false;
                const FastParamInfo* p = nullptr;
                return fastParamOperand(x, plan, p) && p->type == Type::Bool;
            };
            if (!boolOperandOk(*e.a) || !boolOperandOk(*e.b)) return false;
            return e.a->kind != Expr::Kind::BoolLit || e.b->kind != Expr::Kind::BoolLit;
        }
        if (!isInteger(t)) return false;
        const auto intOperandOk = [&](const Expr& x) {
            std::uint64_t bits = 0;
            if (fastIntLiteralBits(x, t, bits)) return true;
            const FastParamInfo* p = nullptr;
            return fastParamOperand(x, plan, p) && p->type == t;
        };
        if (!intOperandOk(*e.a) || !intOperandOk(*e.b)) return false;
        std::uint64_t lhsBits = 0;
        std::uint64_t rhsBits = 0;
        const bool lhsLit = fastIntLiteralBits(*e.a, t, lhsBits);
        const bool rhsLit = fastIntLiteralBits(*e.b, t, rhsBits);
        return !(lhsLit && rhsLit);
    }

    FastReturnPlan analyzeFastReturn() const {
        FastReturnPlan plan;
        if (fn_.isUnsafe || fn_.isExport || fn_.isMethod || fn_.isClosure ||
            fn_.isExternal() || !fn_.body) {
            return plan;
        }
        if (fn_.body->kind != Stmt::Kind::Block || fn_.body->unsafeBlock ||
            fn_.body->stmts.empty()) {
            return plan;
        }
        if (!fastScalarType(fn_.returnType)) return plan;

        ArgLayout layout(target_, shadowSpace(), false);
        for (const auto& p : fn_.params) {
            if (p.mode != Mode::Value || !fastScalarType(p.type) || p.slot < 0) return plan;
            const auto loc = layout.next(p.type, p.mode);
            FastParamInfo info;
            info.slot = p.slot;
            info.type = p.type;
            info.inRegister = loc.stackOffset < 0;
            if (info.inRegister) info.reg = argReg(target_, loc.reg);
            plan.params.push_back(info);
        }

        const Stmt* first = fn_.body->stmts.front().get();
        if (!first) return plan;
        const Expr* cond = nullptr;
        const Expr* leaf = nullptr;
        bool branchWhenTrue = true;
        if (first->kind == Stmt::Kind::If) {
            if (first->elseBranch || !first->expr || !first->thenBranch) return plan;
            const Stmt* thenStmt = first->thenBranch.get();
            if (thenStmt->kind == Stmt::Kind::Block) {
                if (thenStmt->unsafeBlock || thenStmt->stmts.size() != 1 ||
                    !thenStmt->stmts[0]) {
                    return plan;
                }
                thenStmt = thenStmt->stmts[0].get();
            }
            if (!thenStmt || thenStmt->kind != Stmt::Kind::Return || !thenStmt->expr) {
                return plan;
            }
            cond = first->expr.get();
            leaf = thenStmt->expr.get();
            branchWhenTrue = true;
        } else if (first->kind == Stmt::Kind::Return && first->expr &&
                   first->expr->kind == Expr::Kind::Ternary) {
            const Expr& tern = *first->expr;
            if (!tern.a || !tern.b || !tern.c) return plan;
            cond = tern.a.get();
            if (fastLeafSupported(*tern.b, plan)) {
                leaf = tern.b.get();
                branchWhenTrue = true;
            } else if (fastLeafSupported(*tern.c, plan)) {
                leaf = tern.c.get();
                branchWhenTrue = false;
            } else {
                return plan;
            }
        } else {
            return plan;
        }
        if (!cond || !leaf || !fastCondSupported(*cond, plan) ||
            !fastLeafSupported(*leaf, plan)) {
            return plan;
        }
        plan.active = true;
        plan.cond = cond;
        plan.leaf = leaf;
        plan.branchWhenTrue = branchWhenTrue;
        return plan;
    }

    void fastEmitCondJump(x64::Assembler& a, const Expr& e, bool jumpWhenTrue,
                          std::uint32_t label, const FastReturnPlan& plan) const {
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang && e.a) {
            fastEmitCondJump(a, *e.a, !jumpWhenTrue, label, plan);
            return;
        }
        if (e.kind == Expr::Kind::BoolLit) {
            if (e.boolValue == jumpWhenTrue) a.jmpLabel(label);
            return;
        }
        if (e.kind == Expr::Kind::Var && e.type == Type::Bool) {
            const FastParamInfo* p = nullptr;
            if (!fastParamOperand(e, plan, p)) {
                throw std::logic_error("invalid fast return condition");
            }
            a.testRr(p->reg, false);
            if (jumpWhenTrue) a.jnzLabel(label);
            else a.jzLabel(label);
            return;
        }
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) {
            throw std::logic_error("invalid fast return condition");
        }
        const Type t = e.a->type;
        if (t == Type::Bool) {
            const FastParamInfo* pa = nullptr;
            const FastParamInfo* pb = nullptr;
            const bool aLit = e.a->kind == Expr::Kind::BoolLit;
            const bool bLit = e.b->kind == Expr::Kind::BoolLit;
            if ((aLit && bLit) ||
                (!aLit && !fastParamOperand(*e.a, plan, pa)) ||
                (!bLit && !fastParamOperand(*e.b, plan, pb))) {
                throw std::logic_error("invalid fast return condition");
            }
            if (!aLit && !bLit) {
                a.cmpRr(pa->reg, pb->reg, false);
            } else {
                const bool value = aLit ? e.a->boolValue : e.b->boolValue;
                const x64::Reg reg = aLit ? pb->reg : pa->reg;
                a.cmpImm(reg, value ? 1 : 0, false);
            }
            x64::Cond cond = comparisonCond(e.op, false);
            if (!jumpWhenTrue) cond = inverseCond(cond);
            a.jccLabel(cond, label);
            return;
        }
        std::uint64_t lhsBits = 0;
        std::uint64_t rhsBits = 0;
        const bool lhsLit = fastIntLiteralBits(*e.a, t, lhsBits);
        const bool rhsLit = fastIntLiteralBits(*e.b, t, rhsBits);
        const FastParamInfo* pa = nullptr;
        const FastParamInfo* pb = nullptr;
        if ((!lhsLit && !fastParamOperand(*e.a, plan, pa)) ||
            (!rhsLit && !fastParamOperand(*e.b, plan, pb)) || (lhsLit && rhsLit)) {
            throw std::logic_error("invalid fast return condition");
        }
        const bool w = is64Bit(t);
        if (!lhsLit && !rhsLit) {
            a.cmpRr(pa->reg, pb->reg, w);
        } else if (!lhsLit) {
            std::uint32_t immBits = 0;
            if (immediate32(*e.b, t, immBits)) {
                a.cmpImm(pa->reg, static_cast<std::int32_t>(immBits), w);
            } else {
                a.movRi(x64::Reg::R10, rhsBits, w);
                a.cmpRr(pa->reg, x64::Reg::R10, w);
            }
        } else {
            a.movRi(x64::Reg::R10, lhsBits, w);
            a.cmpRr(x64::Reg::R10, pb->reg, w);
        }
        x64::Cond cond = comparisonCond(e.op, isSigned(t));
        if (!jumpWhenTrue) cond = inverseCond(cond);
        a.jccLabel(cond, label);
    }

    void fastEmitLeafReturn(x64::Assembler& a, const Expr& leaf,
                            const FastReturnPlan& plan) const {
        const Type rt = fn_.returnType;
        if (leaf.kind == Expr::Kind::Var) {
            const FastParamInfo* p = nullptr;
            if (!fastParamOperand(leaf, plan, p)) {
                throw std::logic_error("invalid fast return leaf");
            }
            a.movRr(x64::Reg::RAX, p->reg, is64Bit(rt));
            a.ret();
            return;
        }
        std::uint64_t bits = 0;
        if (rt == Type::Bool) {
            if (leaf.kind != Expr::Kind::BoolLit) {
                throw std::logic_error("invalid fast return leaf");
            }
            bits = leaf.boolValue ? 1u : 0u;
        } else if (!fastIntLiteralBits(leaf, rt, bits)) {
            throw std::logic_error("invalid fast return leaf");
        }
        a.movRi(x64::Reg::RAX, bits, is64Bit(rt));
        a.ret();
    }

    bool needsHiddenSret(const Type& type) const {
        if (!type.isAggregate()) return false;
        if (target_ == Target::WindowsX64) {
            return !abi::classifyWindowsAggregate(type, program_).direct;
        }
        return abi::classifySysVAggregate(type, program_).memory;
    }

    static std::uint32_t roundUpSize8(std::uint32_t size) { return (size + 7u) & ~7u; }

    int shadowSpace() const { return target_ == Target::WindowsX64 ? 32 : 0; }

    void reserveSlots(int slots) {
        if (slots > std::numeric_limits<std::int32_t>::max() / 8 - nextSlot_) throw FrameTooLarge{};
        nextSlot_ += slots;
        maxSlots_ = std::max(maxSlots_, nextSlot_);
    }

    std::int32_t slotDisp(int slot) const {
        if (slot >= std::numeric_limits<std::int32_t>::max() / 8) throw FrameTooLarge{};
        return -8 * (slot + 1);
    }
    std::int32_t structBaseDisp(int slot, const Type& t) const {
        const int slots = std::max(1, static_cast<int>((sizeOf(t) + 7u) / 8u));
        return slotDisp(slot + slots - 1);
    }

    const StructDef& defOf(const Type& t) const {
        return *program_.structs.at(static_cast<std::size_t>(t.structId));
    }

    const EnumDef* enumDefOf(const Type& t) const {
        if (t.enumId < 0 || static_cast<std::size_t>(t.enumId) >= program_.enums.size()) {
            return nullptr;
        }
        return program_.enums[static_cast<std::size_t>(t.enumId)].get();
    }

    std::uint32_t sizeOf(const Type& t) const {
        return abi::detail::valueSize(t, program_);
    }

    void loadField(x64::Reg dst, x64::Reg base, std::int32_t disp, const Type& t) {
        if (t == Type::Bool) asm_.movLoad8(dst, base, disp);
        else asm_.movLoad(dst, base, disp, is64Bit(t));
    }

    void storeField(x64::Reg src, x64::Reg base, std::int32_t disp, const Type& t) {
        if (t == Type::Bool) asm_.movStore8(src, base, disp);
        else asm_.movStore(src, base, disp, is64Bit(t));
    }

    static bool isLvalueExpr(const Expr& e) {
        if (e.kind == Expr::Kind::Var || e.kind == Expr::Kind::Index ||
            e.kind == Expr::Kind::EnvLoad || e.kind == Expr::Kind::Try) {
            return true;
        }
        if (e.kind == Expr::Kind::Member) return e.a && isLvalueExpr(*e.a);
        return false;
    }

    void emitLvalueAddress(const Expr& e, x64::Reg dst) {
        if (e.kind == Expr::Kind::Index) {
            using enum x64::Reg;
            emitStructValue(*e.a);
            const int base = spill();
            genExpr(*e.b);
            asm_.cmpImm(RAX, static_cast<std::int32_t>(e.a->type.arrayLength), false);
            if (!arrayBoundsFail_) arrayBoundsFail_ = asm_.newLabel();
            asm_.jccLabel(x64::Cond::AE, *arrayBoundsFail_);
            maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
            asm_.imulImm(RAX, RAX, static_cast<std::int32_t>(sizeOf(e.type)), false);
            loadSlot(R11, base, Type::U64);
            asm_.addRr(RAX, R11, true);
            if (dst != RAX) asm_.movRr(dst, RAX, true);
            nextSlot_ = base;
            return;
        }
        if (e.kind == Expr::Kind::Var) {
            if (e.indirect) loadSlot(dst, e.symbol, Type::U64);
            else asm_.lea(dst, x64::Reg::RBP, structBaseDisp(e.symbol, e.type));
            return;
        }
        if (e.kind == Expr::Kind::EnvLoad) {
            emitEnvLoad(e, dst);
            return;
        }
        if (e.kind == Expr::Kind::Member) {
            if (!e.a) throw std::logic_error("member without base");
            if (e.a->kind == Expr::Kind::Try || !isLvalueExpr(*e.a)) {
                emitStructValue(*e.a);
                if (dst != x64::Reg::RAX) asm_.movRr(dst, x64::Reg::RAX, true);
            } else {
                emitLvalueAddress(*e.a, dst);
            }
            const StructDef& def = defOf(e.a->type);
            if (e.field < 0 || static_cast<std::size_t>(e.field) >= def.fields.size()) {
                throw std::logic_error("invalid struct field");
            }
            const auto offset = def.fields[static_cast<std::size_t>(e.field)].offset;
            if (offset != 0) asm_.lea(dst, dst, static_cast<std::int32_t>(offset));
            return;
        }
        throw std::logic_error("expression is not an lvalue");
    }

    void emitCopyBytes(x64::Reg dst, x64::Reg src, std::uint32_t size) {
        if (size > 64) {
            using enum x64::Reg;
            const auto forward = asm_.newLabel();
            const auto backward = asm_.newLabel();
            const auto next = asm_.newLabel();
            const auto done = asm_.newLabel();
            asm_.pushReg(RCX);
            asm_.cmpRr(dst, src, true);
            asm_.jccLabel(x64::Cond::BE, forward);
            asm_.movRi(RCX, size, false);
            asm_.bind(backward);
            asm_.subImm(RCX, 1, false);
            asm_.movLoad8Indexed(RAX, src, RCX, 0);
            asm_.movStore8Indexed(RAX, dst, RCX, 0);
            asm_.jccLabel(x64::Cond::NE, backward);
            asm_.jmpLabel(done);
            asm_.bind(forward);
            asm_.xorRr(RCX, RCX, false);
            asm_.bind(next);
            asm_.movLoad8Indexed(RAX, src, RCX, 0);
            asm_.movStore8Indexed(RAX, dst, RCX, 0);
            asm_.addImm(RCX, 1, false);
            asm_.cmpImm(RCX, static_cast<std::int32_t>(size), false);
            asm_.jccLabel(x64::Cond::B, next);
            asm_.bind(done);
            asm_.popReg(RCX);
            return;
        }
        std::uint32_t offset = 0;
        while (size - offset >= 8) {
            asm_.movLoad(x64::Reg::RAX, src, static_cast<std::int32_t>(offset), true);
            asm_.movStore(x64::Reg::RAX, dst, static_cast<std::int32_t>(offset), true);
            offset += 8;
        }
        if (size - offset >= 4) {
            asm_.movLoad(x64::Reg::RAX, src, static_cast<std::int32_t>(offset), false);
            asm_.movStore(x64::Reg::RAX, dst, static_cast<std::int32_t>(offset), false);
            offset += 4;
        }
        if (size - offset >= 2) {
            asm_.movLoad16(x64::Reg::RAX, src, static_cast<std::int32_t>(offset));
            asm_.movStore16(x64::Reg::RAX, dst, static_cast<std::int32_t>(offset));
            offset += 2;
        }
        while (offset < size) {
            asm_.movLoad8(x64::Reg::RAX, src, static_cast<std::int32_t>(offset));
            asm_.movStore8(x64::Reg::RAX, dst, static_cast<std::int32_t>(offset));
            ++offset;
        }
    }

    // Exact-width load/store helpers for 1..8-byte aggregate chunks. Reads and
    // writes never cross past the declared object size/page bounds.
    void emitLoadExact(x64::Reg dst, x64::Reg base, std::int32_t disp, std::uint32_t bytes,
                       x64::Reg scratch) {
        if (bytes == 0) return;
        if (bytes >= 8) {
            asm_.movLoad(dst, base, disp, true);
        } else if (bytes == 4) {
            asm_.movLoad(dst, base, disp, false);
        } else if (bytes == 2) {
            asm_.movLoad16(dst, base, disp);
        } else if (bytes == 1) {
            asm_.movLoad8(dst, base, disp);
        } else {
            asm_.movLoad8(dst, base, disp + static_cast<std::int32_t>(bytes - 1));
            for (int i = static_cast<int>(bytes) - 2; i >= 0; --i) {
                asm_.shiftImm(x64::ShiftOp::Shl, dst, 8, true);
                asm_.movLoad8(scratch, base, disp + i);
                asm_.orRr(dst, scratch, true);
            }
        }
    }

    void emitStoreExact(x64::Reg src, x64::Reg base, std::int32_t disp, std::uint32_t bytes,
                        x64::Reg scratch) {
        if (bytes == 0) return;
        if (bytes >= 8) {
            asm_.movStore(src, base, disp, true);
        } else if (bytes == 4) {
            asm_.movStore(src, base, disp, false);
        } else if (bytes == 2) {
            asm_.movStore16(src, base, disp);
        } else if (bytes == 1) {
            asm_.movStore8(src, base, disp);
        } else {
            asm_.movRr(scratch, src, true);
            for (std::uint32_t i = 0; i < bytes; ++i) {
                asm_.movStore8(scratch, base, disp + static_cast<std::int32_t>(i));
                if (i + 1 < bytes) asm_.shiftImm(x64::ShiftOp::Shr, scratch, 8, true);
            }
        }
    }

    void emitZeroBytes(x64::Reg base, std::uint32_t size) {
        asm_.xorRr(x64::Reg::RAX, x64::Reg::RAX, true);
        if (size > 64) {
            using enum x64::Reg;
            asm_.pushReg(RCX);
            asm_.movRi(RCX, size, false);
            const auto loop = asm_.newLabel();
            asm_.bind(loop);
            asm_.subImm(RCX, 1, false);
            asm_.movStore8Indexed(RAX, base, RCX, 0);
            asm_.jccLabel(x64::Cond::NE, loop);
            asm_.popReg(RCX);
            return;
        }
        std::uint32_t offset = 0;
        while (size - offset >= 8) {
            asm_.movStore(x64::Reg::RAX, base, static_cast<std::int32_t>(offset), true);
            offset += 8;
        }
        if (size - offset >= 4) {
            asm_.movStore(x64::Reg::RAX, base, static_cast<std::int32_t>(offset), false);
            offset += 4;
        }
        if (size - offset >= 2) {
            asm_.movStore16(x64::Reg::RAX, base, static_cast<std::int32_t>(offset));
            offset += 2;
        }
        while (offset < size) {
            asm_.movStore8(x64::Reg::RAX, base, static_cast<std::int32_t>(offset));
            ++offset;
        }
    }

    void emitArrayLiteral(Expr& e) {
        using enum x64::Reg;
        const auto& element = e.type.arrayElement();
        const auto stride = sizeOf(element);
        const int tempSlot = nextSlot_;
        const auto disp = structBaseDisp(tempSlot, e.type);
        reserveSlots(std::max(1, static_cast<int>((sizeOf(e.type) + 7u) / 8u)));
        const int end = nextSlot_;
        if (program_.isMove(e.type)) {
            asm_.lea(R10, RBP, disp);
            emitZeroBytes(R10, sizeOf(e.type));
            addOwner(tempSlot, e.type);
        }
        const auto store = [&](Expr& item, std::int32_t offset) {
            if (element.isAggregate()) {
                emitStructValue(item);
                asm_.movRr(R11, RAX, true);
                asm_.lea(R10, RBP, disp + offset);
                emitCopyBytes(R10, R11, stride);
            } else {
                genExpr(item);
                storeField(RAX, RBP, disp + offset, element);
            }
            nextSlot_ = end;
        };
        if (e.kind == Expr::Kind::ArrayRepeat) {
            store(*e.a, 0);
            if (e.type.arrayLength > 1) {
                asm_.lea(R11, RBP, disp);
                asm_.movRr(R10, R11, true);
                asm_.movRi(RCX, e.type.arrayLength - 1, false);
                const auto loop = asm_.newLabel();
                asm_.bind(loop);
                asm_.addImm(R10, static_cast<std::int32_t>(stride), true);
                emitCopyBytes(R10, R11, stride);
                asm_.subImm(RCX, 1, false);
                asm_.jccLabel(x64::Cond::NE, loop);
            }
        } else {
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                store(*e.args[i], static_cast<std::int32_t>(i * stride));
            }
        }
        asm_.lea(RAX, RBP, disp);
        nextSlot_ = end;
        removeOwner(tempSlot);
    }

    const EqualityOpBinding* findEqualityBinding(const Expr& root, const Type& type) const {
        for (const auto& binding : root.equalityBindings) {
            if (binding.type == type) return &binding;
        }
        return nullptr;
    }

    void emitValueCompare(const Expr& root, const Type& type, int leftPtrSlot,
                          int rightPtrSlot, std::uint32_t mismatchLabel) {
        using enum x64::Reg;
        const int savedNext = nextSlot_;
        if (type.isArray()) {
            const Type& element = type.arrayElement();
            const std::uint32_t length = type.arrayLength;
            const std::uint32_t stride = sizeOf(element);
            const int leftCur = nextSlot_;
            reserveSlots(3);
            const int rightCur = leftCur + 1;
            const int countSlot = leftCur + 2;
            loadSlot(R10, leftPtrSlot, Type::U64);
            storeSlot(R10, leftCur);
            loadSlot(R10, rightPtrSlot, Type::U64);
            storeSlot(R10, rightCur);
            if (length > 1) {
                asm_.movRi(RCX, length, false);
                storeSlotTyped(RCX, countSlot, Type::I32);
            }
            const std::uint32_t loop = asm_.newLabel();
            asm_.bind(loop);
            emitValueCompare(root, element, leftCur, rightCur, mismatchLabel);
            if (length > 1) {
                loadSlot(R10, leftCur, Type::U64);
                asm_.addImm(R10, static_cast<std::int32_t>(stride), true);
                storeSlot(R10, leftCur);
                loadSlot(R10, rightCur, Type::U64);
                asm_.addImm(R10, static_cast<std::int32_t>(stride), true);
                storeSlot(R10, rightCur);
                loadSlot(RCX, countSlot, Type::I32);
                asm_.subImm(RCX, 1, false);
                storeSlotTyped(RCX, countSlot, Type::I32);
                asm_.jccLabel(x64::Cond::NE, loop);
            }
            nextSlot_ = savedNext;
            return;
        }
        if (type == Type::Str) {
            loadSlot(R10, leftPtrSlot, Type::U64);
            asm_.movLoad(R11, R10, 0, true);
            const auto arg0 = argReg(target_, 0);
            const auto arg1 = argReg(target_, 1);
            asm_.movRr(arg0, R11, true);
            loadSlot(R10, rightPtrSlot, Type::U64);
            asm_.movLoad(R11, R10, 0, true);
            asm_.movRr(arg1, R11, true);
            maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
            asm_.callSymbol("$Str.Equal");
            asm_.cmpImm(RAX, 0, false);
            asm_.jccLabel(x64::Cond::E, mismatchLabel);
            invalidateForCall();
            nextSlot_ = savedNext;
            return;
        }
        if (type == Type::Bool || isNumeric(type) || type.kind == Type::Kind::Enum) {
            loadSlot(R10, leftPtrSlot, Type::U64);
            loadField(RAX, R10, 0, type);
            loadSlot(R11, rightPtrSlot, Type::U64);
            loadField(RCX, R11, 0, type);
            if (isFloat(type)) {
                emitFloatBinary(asm_, TokenKind::EqEq, type);
                asm_.cmpImm(RAX, 0, false);
                asm_.jccLabel(x64::Cond::E, mismatchLabel);
            } else {
                asm_.cmpRr(RAX, RCX, is64Bit(type));
                asm_.jccLabel(x64::Cond::NE, mismatchLabel);
            }
            nextSlot_ = savedNext;
            return;
        }
        if (type.kind == Type::Kind::Struct || type.isPayloadEnum()) {
            if (const EqualityOpBinding* binding = findEqualityBinding(root, type)) {
                const std::uint32_t size = sizeOf(type);
                const int slots = std::max(1, static_cast<int>((size + 7u) / 8u));
                const int leftTemp = nextSlot_;
                reserveSlots(slots);
                const int rightTemp = nextSlot_;
                reserveSlots(slots);
                loadSlot(R11, leftPtrSlot, Type::U64);
                asm_.lea(R10, RBP, structBaseDisp(leftTemp, type));
                emitCopyBytes(R10, R11, size);
                loadSlot(R11, rightPtrSlot, Type::U64);
                asm_.lea(R10, RBP, structBaseDisp(rightTemp, type));
                emitCopyBytes(R10, R11, size);
                Expr call;
                call.kind = Expr::Kind::Call;
                call.type = Type::Bool;
                call.symbol = binding->functionIndex;
                auto leftArg = std::make_unique<Expr>();
                leftArg->kind = Expr::Kind::Var;
                leftArg->type = type;
                leftArg->symbol = leftTemp;
                auto rightArg = std::make_unique<Expr>();
                rightArg->kind = Expr::Kind::Var;
                rightArg->type = type;
                rightArg->symbol = rightTemp;
                call.args.push_back(std::move(leftArg));
                call.args.push_back(std::move(rightArg));
                emitAggregateCall(call);
                if (binding->negated) {
                    asm_.testRr(RAX, false);
                    asm_.jccLabel(x64::Cond::NE, mismatchLabel);
                } else {
                    asm_.cmpImm(RAX, 0, false);
                    asm_.jccLabel(x64::Cond::E, mismatchLabel);
                }
                invalidateForCall();
                nextSlot_ = savedNext;
                return;
            }
            if (type.kind == Type::Kind::Struct) {
                const StructDef& def = defOf(type);
                if (!def.fields.empty()) {
                    const int fieldLeft = nextSlot_;
                    reserveSlots(2);
                    const int fieldRight = fieldLeft + 1;
                    for (const auto& field : def.fields) {
                        loadSlot(R10, leftPtrSlot, Type::U64);
                        if (field.offset != 0) {
                            asm_.addImm(R10, static_cast<std::int32_t>(field.offset), true);
                        }
                        storeSlot(R10, fieldLeft);
                        loadSlot(R10, rightPtrSlot, Type::U64);
                        if (field.offset != 0) {
                            asm_.addImm(R10, static_cast<std::int32_t>(field.offset), true);
                        }
                        storeSlot(R10, fieldRight);
                        emitValueCompare(root, field.type, fieldLeft, fieldRight,
                                         mismatchLabel);
                    }
                }
                nextSlot_ = savedNext;
                return;
            }
            const EnumDef* def = enumDefOf(type);
            if (!def) throw std::logic_error("invalid payload enum equality type");
            loadSlot(R10, leftPtrSlot, Type::U64);
            loadField(RAX, R10, 0, Type::I32);
            loadSlot(R11, rightPtrSlot, Type::U64);
            loadField(RCX, R11, 0, Type::I32);
            asm_.cmpRr(RAX, RCX, false);
            asm_.jccLabel(x64::Cond::NE, mismatchLabel);
            bool hasPayload = false;
            for (const auto& variant : def->variants) {
                if (!variant.payloadTypes.empty()) {
                    hasPayload = true;
                    break;
                }
            }
            int fieldLeft = -1;
            int fieldRight = -1;
            if (hasPayload) {
                fieldLeft = nextSlot_;
                reserveSlots(2);
                fieldRight = fieldLeft + 1;
            }
            const std::uint32_t doneLabel = asm_.newLabel();
            for (const auto& variant : def->variants) {
                const std::uint32_t nextVariant = asm_.newLabel();
                loadSlot(R10, leftPtrSlot, Type::U64);
                loadField(RAX, R10, 0, Type::I32);
                asm_.cmpImm(RAX, variant.value, false);
                asm_.jccLabel(x64::Cond::NE, nextVariant);
                for (std::size_t i = 0; i < variant.payloadTypes.size(); ++i) {
                    const Type& payloadType = variant.payloadTypes[i];
                    const std::uint32_t relative =
                        i < variant.payloadOffsets.size() ? variant.payloadOffsets[i] : 0u;
                    const std::uint32_t offset = def->payloadOffset + relative;
                    loadSlot(R10, leftPtrSlot, Type::U64);
                    if (offset != 0) {
                        asm_.addImm(R10, static_cast<std::int32_t>(offset), true);
                    }
                    storeSlot(R10, fieldLeft);
                    loadSlot(R10, rightPtrSlot, Type::U64);
                    if (offset != 0) {
                        asm_.addImm(R10, static_cast<std::int32_t>(offset), true);
                    }
                    storeSlot(R10, fieldRight);
                    emitValueCompare(root, payloadType, fieldLeft, fieldRight,
                                     mismatchLabel);
                }
                asm_.jmpLabel(doneLabel);
                asm_.bind(nextVariant);
            }
            asm_.jmpLabel(mismatchLabel);
            asm_.bind(doneLabel);
            nextSlot_ = savedNext;
            return;
        }
        throw std::logic_error("unsupported structural equality type in codegen");
    }

    void emitAggregateEquality(Expr& e) {
        using enum x64::Reg;
        const int savedNext = nextSlot_;
        const Type& type = e.a->type;
        const std::uint32_t size = sizeOf(type);
        const int leftTemp = nextSlot_;
        reserveSlots(std::max(1, static_cast<int>((size + 7u) / 8u)));
        emitStructValue(*e.a);
        asm_.movRr(R11, RAX, true);
        asm_.lea(R10, RBP, structBaseDisp(leftTemp, type));
        emitCopyBytes(R10, R11, size);
        const int rightPtrSlot = nextSlot_;
        reserveSlots(1);
        emitStructValue(*e.b);
        storeSlot(RAX, rightPtrSlot);
        const int leftPtrSlot = nextSlot_;
        reserveSlots(1);
        asm_.lea(RAX, RBP, structBaseDisp(leftTemp, type));
        storeSlot(RAX, leftPtrSlot);
        const std::uint32_t mismatch = asm_.newLabel();
        const std::uint32_t equalLabel = asm_.newLabel();
        const std::uint32_t endLabel = asm_.newLabel();
        emitValueCompare(e, type, leftPtrSlot, rightPtrSlot, mismatch);
        asm_.jmpLabel(equalLabel);
        asm_.bind(mismatch);
        asm_.movRi(RAX, e.op == TokenKind::EqEq ? 0 : 1, false);
        asm_.jmpLabel(endLabel);
        asm_.bind(equalLabel);
        asm_.movRi(RAX, e.op == TokenKind::EqEq ? 1 : 0, false);
        asm_.bind(endLabel);
        nextSlot_ = savedNext;
        invalidateForCall();
    }

    static bool indexedPlace(const Expr& e) {
        const Expr* base = &e;
        while (base->kind == Expr::Kind::Member) base = base->a.get();
        return base->kind == Expr::Kind::Index;
    }

    void emitPlaceCompound(Expr& e) {
        using enum x64::Reg;
        const Type t = e.a->type;
        if (!isNumeric(t)) {
            throw std::logic_error("compound assignment requires a numeric place");
        }
        emitLvalueAddress(*e.a, RAX);
        const int dest = spill();
        loadSlot(R10, dest, Type::U64);
        loadField(RAX, R10, 0, t);
        const int old = nextSlot_++;
        maxSlots_ = std::max(maxSlots_, nextSlot_);
        storeSlotTyped(RAX, old, t);
        genExpr(*e.b);
        asm_.movRr(RCX, RAX, is64Bit(t));
        loadSlot(RAX, old, t);
        emitBinaryOp(compoundOp(e.op), t);
        loadSlot(R10, dest, Type::U64);
        storeField(RAX, R10, 0, t);
        nextSlot_ = dest;
        invalidateForCall();
    }

    void emitIndexedAssignment(Expr& e) {
        using enum x64::Reg;
        emitLvalueAddress(*e.a, RAX);
        const int dest = spill();
        if (e.a->type.isAggregate()) {
            if (program_.isMove(e.a->type)) {
                const Type type = e.a->type;
                const int temp = stageValue(*e.b, type);
                loadSlot(R10, dest, Type::U64);
                emitDropAtAddress(type, R10);
                loadSlot(R10, dest, Type::U64);
                asm_.lea(R11, RBP, structBaseDisp(temp, type));
                emitCopyBytes(R10, R11, sizeOf(type));
            } else {
                emitStructValue(*e.b);
                asm_.movRr(R11, RAX, true);
                loadSlot(R10, dest, Type::U64);
                emitCopyBytes(R10, R11, sizeOf(e.a->type));
            }
            asm_.movRr(RAX, R10, true);
        } else if (program_.isMove(e.a->type)) {
            genExpr(*e.b);
            const int value = nextSlot_++;
            maxSlots_ = std::max(maxSlots_, nextSlot_);
            asm_.movStore(RAX, RBP, slotDisp(value), true);
            loadSlot(R10, dest, Type::U64);
            emitDropAtAddress(e.a->type, R10);
            loadSlot(R10, dest, Type::U64);
            loadSlot(RAX, value, e.a->type);
            storeField(RAX, R10, 0, e.a->type);
        } else {
            genExpr(*e.b);
            loadSlot(R10, dest, Type::U64);
            storeField(RAX, R10, 0, e.a->type);
        }
        nextSlot_ = dest;
        invalidateForCall();
    }

    void emitConstruct(Expr& e) {
        if (e.symbol < 0 || static_cast<std::size_t>(e.symbol) >= program_.structs.size()) {
            throw std::logic_error("invalid constructor struct");
        }
        const StructDef& def = *program_.structs[static_cast<std::size_t>(e.symbol)];
        const std::uint32_t size = def.size;
        const int slots = std::max(1, static_cast<int>((size + 7u) / 8u));
        const int tempSlot = nextSlot_;
        reserveSlots(slots);
        const int tempEnd = nextSlot_;
        const std::int32_t tempDisp = slotDisp(tempSlot + slots - 1);
        if (size != 0) {
            asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
            emitZeroBytes(x64::Reg::R10, size);
        }
        if (program_.isMove(e.type)) addOwner(tempSlot, e.type);
        for (std::size_t i = 0; i < def.fields.size() && i < e.args.size(); ++i) {
            if (!e.args[i]) continue;
            const StructField& field = def.fields[i];
            Expr& arg = *e.args[i];
            if (field.type.isAggregate()) {
                emitStructValue(arg);
                asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
                if (field.offset != 0) {
                    asm_.lea(x64::Reg::R10, x64::Reg::R10, static_cast<std::int32_t>(field.offset));
                }
                emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(field.type));
                nextSlot_ = tempEnd;
            } else {
                genExpr(arg);
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
                storeField(x64::Reg::RAX, x64::Reg::R10, static_cast<std::int32_t>(field.offset), field.type);
                nextSlot_ = tempEnd;
            }
        }
        asm_.lea(x64::Reg::RAX, x64::Reg::RBP, tempDisp);
        nextSlot_ = tempEnd;
        removeOwner(tempSlot);
        invalidateForCall();
    }

    void emitEnumConstruct(Expr& e) {
        const EnumDef* def = enumDefOf(e.type);
        if (!def) throw std::logic_error("invalid payload enum constructor");
        if (e.variant < 0 || static_cast<std::size_t>(e.variant) >= def->variants.size()) {
            throw std::logic_error("invalid payload enum variant");
        }
        const EnumVariant& variant = def->variants[static_cast<std::size_t>(e.variant)];
        const std::uint32_t size = def->size;
        const int slots = std::max(1, static_cast<int>((size + 7u) / 8u));
        const int tempSlot = nextSlot_;
        reserveSlots(slots);
        const int tempEnd = nextSlot_;
        const std::int32_t tempDisp = slotDisp(tempSlot + slots - 1);
        if (size != 0) {
            asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
            emitZeroBytes(x64::Reg::R10, size);
        }
        // Store the i32 tag at offset 0.
        asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
        asm_.movRi(x64::Reg::RAX, static_cast<std::uint32_t>(variant.value), false);
        asm_.movStore(x64::Reg::RAX, x64::Reg::R10, 0, false);
        for (std::size_t i = 0; i < e.args.size() && i < variant.payloadTypes.size(); ++i) {
            const Expr* arg = e.args[i].get();
            if (!arg) continue;
            nextSlot_ = tempEnd;
            const Type& payloadType = variant.payloadTypes[i];
            const std::uint32_t relative =
                i < variant.payloadOffsets.size() ? variant.payloadOffsets[i] : 0u;
            const std::uint32_t offset = def->payloadOffset + relative;
            if (payloadType.isAggregate()) {
                emitStructValue(*e.args[i]);
                asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
                if (offset != 0) {
                    asm_.lea(x64::Reg::R10, x64::Reg::R10, static_cast<std::int32_t>(offset));
                }
                emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(payloadType));
            } else {
                genExpr(*e.args[i]);
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
                storeField(x64::Reg::RAX, x64::Reg::R10, static_cast<std::int32_t>(offset),
                           payloadType);
            }
            nextSlot_ = tempEnd;
        }
        asm_.lea(x64::Reg::RAX, x64::Reg::RBP, tempDisp);
        nextSlot_ = tempEnd;
        invalidateForCall();
    }

    template <typename Arm>
    void emitMatchArmTests(const std::vector<Arm>& arms,
                           const std::vector<std::uint32_t>& armLabels,
                           int& elseIndex) {
        for (std::size_t i = 0; i < arms.size(); ++i) {
            const Arm& arm = arms[i];
            if (arm.isElse) {
                elseIndex = static_cast<int>(i);
                continue;
            }
            if (arm.patterns.empty()) throw std::logic_error("match arm without pattern");
            for (const Pattern& pattern : arm.patterns) {
                if (pattern.malformed || pattern.enumId < 0 || pattern.variant < 0) {
                    throw std::logic_error("unlowered match pattern");
                }
                asm_.cmpImm(x64::Reg::RAX, pattern.discriminant, false);
                asm_.jccLabel(x64::Cond::E, armLabels[i]);
            }
        }
    }

    template <typename Arm>
    static bool useTagDispatch(const Type& type, const std::vector<Arm>& arms) {
        if (type.kind != Type::Kind::Enum) return false;
        for (const auto& arm : arms) {
            if (arm.guard) return false;
            for (const auto& pattern : arm.patterns) {
                if (pattern.kind != Pattern::Kind::Path || !pattern.subpatterns.empty()) {
                    return false;
                }
            }
        }
        return true;
    }

    int stageValue(Expr& value, const Type& type) {
        const int slot = nextSlot_;
        if (type.isAggregate()) {
            const std::uint32_t size = sizeOf(type);
            reserveSlots(std::max(1, static_cast<int>((size + 7u) / 8u)));
            const int end = nextSlot_;
            emitStructValue(value);
            asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
            asm_.lea(x64::Reg::R10, x64::Reg::RBP, structBaseDisp(slot, type));
            if (size != 0) emitCopyBytes(x64::Reg::R10, x64::Reg::R11, size);
            nextSlot_ = end;
        } else {
            reserveSlots(1);
            genExpr(value);
            asm_.movStore(x64::Reg::RAX, x64::Reg::RBP, slotDisp(slot), is64Bit(type));
        }
        return slot;
    }

    void loadMatchTag(const Type& type, int slot) {
        const std::int32_t disp =
            type.isAggregate() ? structBaseDisp(slot, type) : slotDisp(slot);
        asm_.movLoad(x64::Reg::RAX, x64::Reg::RBP, disp, false);
    }

    template <typename PatternAt>
    void emitAlternatives(std::size_t count, PatternAt patternAt, std::int32_t disp,
                          std::uint32_t failure) {
        if (count == 0) throw std::logic_error("empty pattern alternatives");
        const auto matched = count > 1 ? asm_.newLabel() : 0;
        for (std::size_t i = 0; i + 1 < count; ++i) {
            const auto next = asm_.newLabel();
            emitPattern(patternAt(i), disp, next);
            asm_.jmpLabel(matched);
            asm_.bind(next);
        }
        emitPattern(patternAt(count - 1), disp, failure);
        if (count > 1) asm_.bind(matched);
    }

    void emitPattern(const Pattern& pattern, std::int64_t address, std::uint32_t failure) {
        if (pattern.malformed || !std::in_range<std::int32_t>(address)) {
            throw std::logic_error("invalid match pattern or offset");
        }
        const auto disp = static_cast<std::int32_t>(address);
        const Type& type = pattern.resolvedType;
        switch (pattern.kind) {
            case Pattern::Kind::Wildcard:
                return;
            case Pattern::Kind::Binding: {
                const int slot = pattern.bindingSlot;
                if (slot < 0 || type == Type::Error || type == Type::Void || type == Type::Buffer) {
                    throw std::logic_error("invalid pattern binding");
                }
                if (type.isAggregate()) {
                    asm_.lea(x64::Reg::R10, x64::Reg::RBP, disp);
                    asm_.lea(x64::Reg::R11, x64::Reg::RBP, structBaseDisp(slot, type));
                    emitCopyBytes(x64::Reg::R11, x64::Reg::R10, sizeOf(type));
                } else {
                    loadField(x64::Reg::RAX, x64::Reg::RBP, disp, type);
                    storeSlotTyped(x64::Reg::RAX, slot, type);
                }
                invalidateSlot(slot);
                return;
            }
            case Pattern::Kind::Path: {
                if (pattern.enumId < 0 || pattern.variant < 0) {
                    throw std::logic_error("unlowered match pattern");
                }
                asm_.movLoad(x64::Reg::RAX, x64::Reg::RBP, disp, false);
                asm_.cmpImm(x64::Reg::RAX, pattern.discriminant, false);
                asm_.jccLabel(x64::Cond::NE, failure);
                if (pattern.subpatterns.empty()) return;
                const auto& def = *program_.enums.at(static_cast<std::size_t>(pattern.enumId));
                const auto& variant = def.variants.at(static_cast<std::size_t>(pattern.variant));
                for (std::size_t i = 0; i < pattern.subpatterns.size(); ++i) {
                    emitPattern(*pattern.subpatterns[i],
                                address + def.payloadOffset + variant.payloadOffsets.at(i), failure);
                }
                return;
            }
            case Pattern::Kind::Struct: {
                const auto& def = *program_.structs.at(static_cast<std::size_t>(pattern.structId));
                for (const auto& field : pattern.fields) {
                    const auto& layout = def.fields.at(static_cast<std::size_t>(field.fieldIndex));
                    emitPattern(*field.pattern, address + layout.offset, failure);
                }
                return;
            }
            case Pattern::Kind::Literal: {
                if (type == Type::Str) {
                    loadField(x64::Reg::RAX, x64::Reg::RBP, disp, Type::Str);
                    asm_.movRr(argReg(target_, 0), x64::Reg::RAX, true);
                    asm_.leaString(argReg(target_, 1), pattern.literalText);
                    asm_.callSymbol("$Str.Equal");
                    asm_.cmpImm(x64::Reg::RAX, 0, false);
                    asm_.jccLabel(x64::Cond::E, failure);
                    return;
                }
                if (!isInteger(type) && type != Type::Bool) {
                    throw std::logic_error("invalid literal match pattern");
                }
                loadField(x64::Reg::RAX, x64::Reg::RBP, disp, type);
                if (pattern.literalIsRange) {
                    if (!isInteger(type)) throw std::logic_error("invalid range match pattern");
                    const bool wide = is64Bit(type);
                    const bool sgn = isSigned(type);
                    const auto compareBound = [&](std::uint64_t bits) {
                        if (wide) {
                            asm_.movRi(x64::Reg::R10, bits, true);
                            asm_.cmpRr(x64::Reg::RAX, x64::Reg::R10, true);
                        } else {
                            asm_.cmpImm(x64::Reg::RAX, static_cast<std::int32_t>(bits), false);
                        }
                    };
                    if (!pattern.rangeOpenStart) {
                        compareBound(pattern.literalBits);
                        asm_.jccLabel(sgn ? x64::Cond::L : x64::Cond::B, failure);
                    }
                    if (!pattern.rangeOpenEnd) {
                        compareBound(pattern.rangeEndBits);
                        asm_.jccLabel(pattern.rangeInclusive
                                          ? (sgn ? x64::Cond::G : x64::Cond::A)
                                          : (sgn ? x64::Cond::GE : x64::Cond::AE),
                                      failure);
                    }
                    return;
                }
                if (is64Bit(type)) {
                    asm_.movRi(x64::Reg::R10, pattern.literalBits, true);
                    asm_.cmpRr(x64::Reg::RAX, x64::Reg::R10, true);
                } else {
                    asm_.cmpImm(x64::Reg::RAX, static_cast<std::int32_t>(pattern.literalBits), false);
                }
                asm_.jccLabel(x64::Cond::NE, failure);
                return;
            }
            case Pattern::Kind::Or:
                emitAlternatives(pattern.alternatives.size(),
                    [&](std::size_t i) -> const Pattern& { return *pattern.alternatives[i]; },
                    disp, failure);
                return;
        }
    }

    template <typename Arm>
    void emitArmCondition(const Arm& arm, const Type& type, int slot, std::uint32_t failure) {
        if (arm.isElse) {
            if (arm.guard) throw std::logic_error("match else arm cannot have a guard");
            return;
        }
        const auto disp = type.isAggregate() ? structBaseDisp(slot, type) : slotDisp(slot);
        emitAlternatives(arm.patterns.size(),
            [&](std::size_t i) -> const Pattern& { return arm.patterns[i]; }, disp, failure);
        clearCodegenState();
        if (arm.guard) {
            const int base = nextSlot_;
            emitConditionJumpFalse(*arm.guard, failure);
            clearCodegenState();
            nextSlot_ = base;
        }
    }

    template <typename Arm, typename EmitBody>
    void emitMatchArms(const std::vector<Arm>& arms, const Type& type, int slot, EmitBody emitBody) {
        const int armBase = nextSlot_;
        clearCodegenState();
        std::vector<std::uint32_t> labels(arms.size());
        for (auto& label : labels) label = asm_.newLabel();
        const auto endLabel = asm_.newLabel();
        const bool dispatch = useTagDispatch(type, arms);
        if (dispatch) {
            loadMatchTag(type, slot);
            int elseIndex = -1;
            emitMatchArmTests(arms, labels, elseIndex);
            asm_.jmpLabel(elseIndex >= 0 ? labels[static_cast<std::size_t>(elseIndex)] : endLabel);
        }
        for (std::size_t i = 0; i < arms.size(); ++i) {
            asm_.bind(labels[i]);
            if (!dispatch) {
                emitArmCondition(arms[i], type, slot, i + 1 < arms.size() ? labels[i + 1] : endLabel);
            }
            emitBody(arms[i]);
            clearCodegenState();
            nextSlot_ = armBase;
            asm_.jmpLabel(endLabel);
        }
        asm_.bind(endLabel);
    }

    void emitMatchExpression(Expr& e) {
        if (!e.a) throw std::logic_error("match expression without scrutinee");
        const Type resultType = e.type;
        if (resultType == Type::Error || resultType == Type::Void ||
            resultType == Type::Buffer) {
            throw std::logic_error("invalid match expression result type");
        }
        const bool aggregateResult = resultType.isAggregate();
        const int base = nextSlot_;
        const int resultSlots =
            aggregateResult ? std::max(1, static_cast<int>((sizeOf(resultType) + 7u) / 8u)) : 1;
        const int resultSlot = nextSlot_;
        reserveSlots(resultSlots);
        const int resultEnd = nextSlot_;
        const Type scrutineeType = e.a->type;
        const int scrutineeSlot = stageValue(*e.a, scrutineeType);
        emitMatchArms(e.matchArms, scrutineeType, scrutineeSlot, [&](const MatchExprArm& arm) {
            if (!arm.body) throw std::logic_error("match expression arm without body");
            if (aggregateResult) {
                emitStructValue(*arm.body);
                asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
                asm_.lea(x64::Reg::R10, x64::Reg::RBP,
                         structBaseDisp(resultSlot, resultType));
                emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(resultType));
            } else {
                genExpr(*arm.body);
                storeSlotTyped(x64::Reg::RAX, resultSlot, resultType);
            }
        });
        if (aggregateResult) {
            asm_.lea(x64::Reg::RAX, x64::Reg::RBP, structBaseDisp(resultSlot, resultType));
            nextSlot_ = resultEnd;
        } else {
            loadSlot(x64::Reg::RAX, resultSlot, resultType);
            nextSlot_ = base;
        }
    }

    void emitAggregateTernary(Expr& e) {
        if (!e.a || !e.b || !e.c) {
            throw std::logic_error("incomplete conditional expression");
        }
        const Type& type = e.type;
        const std::uint32_t size = sizeOf(type);
        const int resultSlot = nextSlot_;
        reserveSlots(std::max(1, static_cast<int>((size + 7u) / 8u)));
        const int resultEnd = nextSlot_;
        const std::uint32_t elseLabel = asm_.newLabel();
        const std::uint32_t endLabel = asm_.newLabel();
        clearChecks();
        emitConditionJumpFalse(*e.a, elseLabel);
        clearChecks();
        const FlowState start = saveFlow();
        emitStructValue(*e.b);
        asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
        asm_.lea(x64::Reg::R10, x64::Reg::RBP, structBaseDisp(resultSlot, type));
        emitCopyBytes(x64::Reg::R10, x64::Reg::R11, size);
        clearChecks();
        const FlowState thenState = saveFlow();
        nextSlot_ = resultEnd;
        asm_.jmpLabel(endLabel);
        asm_.bind(elseLabel);
        restoreFlow(start);
        clearChecks();
        emitStructValue(*e.c);
        asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
        asm_.lea(x64::Reg::R10, x64::Reg::RBP, structBaseDisp(resultSlot, type));
        emitCopyBytes(x64::Reg::R10, x64::Reg::R11, size);
        clearChecks();
        const FlowState elseState = saveFlow();
        nextSlot_ = resultEnd;
        asm_.bind(endLabel);
        joinFlow(thenState, elseState);
        clearChecks();
        asm_.lea(x64::Reg::RAX, x64::Reg::RBP, structBaseDisp(resultSlot, type));
        nextSlot_ = resultEnd;
    }

    void finishReturn(bool hasValue, int aggregateSlot = -1) {
        clearChecks();
        const bool spillScalar = hasValue && aggregateSlot < 0 && !owners_.empty();
        if (spillScalar) spill();
        dropOwners(0);
        if (spillScalar) loadSlot(x64::Reg::RAX, --nextSlot_, fn_.returnType);
        if (aggregateSlot >= 0) placeAggregateReturn(fn_.returnType, aggregateSlot);
        if (isFloat(fn_.returnType)) toXmm(asm_, 0, x64::Reg::RAX, fn_.returnType);
        if (registers_.empty()) leaveFrame(asm_);
        else asm_.jmpLabel(epilogue_);
        clearChecks();
    }

    void emitTry(Expr& e) {
        using enum x64::Reg;
        const Type& type = e.a->type;
        const auto& input = *enumDefOf(type);
        const auto& output = *enumDefOf(fn_.returnType);
        const auto& success = input.variants.at(e.tryIsResult ? 0 : 1);
        const auto& failure = output.variants.at(e.tryIsResult ? 1 : 0);
        const int slot = stageValue(*e.a, type);
        const auto base = structBaseDisp(slot, type);
        const auto payload = base + static_cast<std::int32_t>(input.payloadOffset);
        const auto ok = asm_.newLabel();
        loadMatchTag(type, slot);
        asm_.cmpImm(RAX, success.value, false);
        asm_.jccLabel(x64::Cond::E, ok);

        const int result = nextSlot_;
        reserveSlots(static_cast<int>((output.size + 7u) / 8u));
        asm_.lea(R10, RBP, structBaseDisp(result, fn_.returnType));
        emitZeroBytes(R10, output.size);
        asm_.movRi(RAX, static_cast<std::uint32_t>(failure.value), false);
        asm_.movStore(RAX, R10, 0, false);
        if (e.tryIsResult) {
            asm_.lea(R11, RBP, payload);
            asm_.lea(R10, R10, static_cast<std::int32_t>(output.payloadOffset));
            emitCopyBytes(R10, R11, sizeOf(failure.payloadTypes.at(0)));
        }
        finishReturn(true, result);

        asm_.bind(ok);
        clearCodegenState();
        if (e.type.isAggregate()) {
            asm_.lea(RAX, RBP, payload);
            nextSlot_ = result;
        } else {
            loadField(RAX, RBP, payload, e.type);
            nextSlot_ = slot;
        }
    }

    void emitDelegateValue(Expr& e) {
        if (e.symbol < 0 || static_cast<std::size_t>(e.symbol) >= program_.functions.size()) {
            throw std::logic_error("invalid delegate target function");
        }
        const Function& target = *program_.functions[static_cast<std::size_t>(e.symbol)];
        const int tempSlot = nextSlot_;
        reserveSlots(2);
        const int tempEnd = nextSlot_;
        const std::int32_t tempDisp = slotDisp(tempSlot + 1);
        std::int32_t envBaseDisp = 0;
        if (!e.captures.empty()) {
            if (e.envSlot < 0) throw std::logic_error("capturing delegate has no environment slot");
            const int envSlots = std::max(1, static_cast<int>((e.envSize + 7u) / 8u));
            envBaseDisp = slotDisp(e.envSlot + envSlots - 1);
            for (const auto& capture : e.captures) {
                const std::int32_t sourceDisp = structBaseDisp(capture.sourceSlot, capture.type);
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, sourceDisp);
                asm_.lea(x64::Reg::R11, x64::Reg::RBP,
                         envBaseDisp + static_cast<std::int32_t>(capture.envOffset));
                if (capture.indirect) {
                    asm_.movStore(x64::Reg::R10, x64::Reg::R11, 0, true);
                    continue;
                }
                const std::uint32_t size = sizeOf(capture.type);
                if (size == 0) continue;
                emitCopyBytes(x64::Reg::R11, x64::Reg::R10, size);
            }
        }
        asm_.lea(x64::Reg::R10, x64::Reg::RBP, tempDisp);
        asm_.leaSymbol(x64::Reg::R11, target.linkName());
        asm_.movStore(x64::Reg::R11, x64::Reg::R10, 0, true);
        if (!e.captures.empty()) {
            asm_.lea(x64::Reg::R11, x64::Reg::RBP, envBaseDisp);
        } else {
            asm_.xorRr(x64::Reg::R11, x64::Reg::R11, true);
        }
        asm_.movStore(x64::Reg::R11, x64::Reg::R10, 8, true);
        asm_.lea(x64::Reg::RAX, x64::Reg::RBP, tempDisp);
        nextSlot_ = tempEnd;
        invalidateForCall();
    }

    void emitEnvLoad(const Expr& e, x64::Reg dst) {
        if (fn_.params.empty() || fn_.params.front().slot < 0) {
            throw std::logic_error("environment load outside closure function");
        }
        const x64::Reg base = dst == x64::Reg::R10 ? x64::Reg::R11 : x64::Reg::R10;
        loadSlot(base, fn_.params.front().slot, Type::U64);
        const std::int32_t offset = static_cast<std::int32_t>(e.envOffset);
        if (e.envIndirect) {
            asm_.movLoad(dst, base, offset, true);
        } else if (e.type.isAggregate()) {
            asm_.lea(dst, base, offset);
        } else if (e.type == Type::Bool) {
            asm_.movLoad8(dst, base, offset);
        } else {
            asm_.movLoad(dst, base, offset, is64Bit(e.type));
        }
    }

    void emitStructValue(Expr& e) {
        switch (e.kind) {
            case Expr::Kind::DelegateValue:
                emitDelegateValue(e);
                break;
            case Expr::Kind::DelegateCall:
                emitAggregateCall(e);
                break;
            case Expr::Kind::EnvLoad:
                emitEnvLoad(e, x64::Reg::RAX);
                break;
            case Expr::Kind::Try:
                emitTry(e);
                break;
            case Expr::Kind::ArrayLit:
            case Expr::Kind::ArrayRepeat:
                emitArrayLiteral(e);
                break;
            case Expr::Kind::Index:
            case Expr::Kind::Var:
            case Expr::Kind::Member:
                if (e.kind == Expr::Kind::Var && e.take && e.type.isAggregate()) {
                    using enum x64::Reg;
                    const int temp = nextSlot_;
                    reserveSlots(std::max(1, static_cast<int>((sizeOf(e.type) + 7u) / 8u)));
                    const int end = nextSlot_;
                    emitLvalueAddress(e, R11);
                    asm_.lea(R10, RBP, structBaseDisp(temp, e.type));
                    emitCopyBytes(R10, R11, sizeOf(e.type));
                    emitZeroBytes(R11, sizeOf(e.type));
                    asm_.lea(RAX, RBP, structBaseDisp(temp, e.type));
                    nextSlot_ = end;
                } else {
                    emitLvalueAddress(e, x64::Reg::RAX);
                }
                break;
            case Expr::Kind::Construct:
                emitConstruct(e);
                break;
            case Expr::Kind::EnumConstruct:
                if (!e.type.isAggregate()) {
                    throw std::logic_error("scalar enum construct is not an aggregate value");
                }
                emitEnumConstruct(e);
                break;
            case Expr::Kind::Match:
                if (!e.type.isAggregate()) {
                    throw std::logic_error("scalar match expression is not an aggregate value");
                }
                emitMatchExpression(e);
                break;
            case Expr::Kind::Ternary:
                if (!e.type.isAggregate()) {
                    throw std::logic_error("scalar conditional expression is not an aggregate value");
                }
                emitAggregateTernary(e);
                break;
            case Expr::Kind::Call:
                if (!e.type.isAggregate()) throw std::logic_error("call is not a struct value");
                if (e.builtin == "$Buffer.Load") emitTypedAccess(e);
                else emitAggregateCall(e);
                break;
            case Expr::Kind::Assign: {
                if (!e.a || !e.b) throw std::logic_error("incomplete struct assignment");
                if (indexedPlace(*e.a)) {
                    emitIndexedAssignment(e);
                    break;
                }
                emitStructValue(*e.b);
                const int srcSlot = nextSlot_++;
                maxSlots_ = std::max(maxSlots_, nextSlot_);
                storeSlot(x64::Reg::RAX, srcSlot);
                emitLvalueAddress(*e.a, x64::Reg::R10);
                loadSlot(x64::Reg::R11, srcSlot, Type::U64);
                emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(e.a->type));
                asm_.movRr(x64::Reg::RAX, x64::Reg::R10, true);
                invalidateForCall();
                break;
            }
            default:
                throw std::logic_error("expression is not a struct value");
        }
    }

    static void collectBindingSlots(const Pattern& pattern, std::unordered_set<int>& out) {
        if (pattern.bindingSlot >= 0) out.insert(pattern.bindingSlot);
        for (const auto& child : pattern.subpatterns) collectBindingSlots(*child, out);
        for (const auto& field : pattern.fields) collectBindingSlots(*field.pattern, out);
        for (const auto& alt : pattern.alternatives) collectBindingSlots(*alt, out);
    }

    static void collectBindingSlots(const Expr& e, std::unordered_set<int>& out) {
        if (e.kind == Expr::Kind::Match) {
            for (const auto& arm : e.matchArms) {
                for (const auto& pattern : arm.patterns) collectBindingSlots(pattern, out);
                if (arm.guard) collectBindingSlots(*arm.guard, out);
                if (arm.body) collectBindingSlots(*arm.body, out);
            }
        }
        if (e.a) collectBindingSlots(*e.a, out);
        if (e.b) collectBindingSlots(*e.b, out);
        if (e.c) collectBindingSlots(*e.c, out);
        for (const auto& arg : e.args) {
            if (arg) collectBindingSlots(*arg, out);
        }
    }

    static void collectBindingSlots(const Stmt& s, std::unordered_set<int>& out) {
        if (s.kind == Stmt::Kind::ViewDecl && s.localSlot >= 0) out.insert(s.localSlot);
        if (s.expr) collectBindingSlots(*s.expr, out);
        if (s.thenBranch) collectBindingSlots(*s.thenBranch, out);
        if (s.elseBranch) collectBindingSlots(*s.elseBranch, out);
        if (s.forInit) collectBindingSlots(*s.forInit, out);
        if (s.forStep) collectBindingSlots(*s.forStep, out);
        for (const auto& child : s.stmts) {
            if (child) collectBindingSlots(*child, out);
        }
        for (const auto& arm : s.arms) {
            for (const auto& pattern : arm.patterns) collectBindingSlots(pattern, out);
            if (arm.guard) collectBindingSlots(*arm.guard, out);
            if (arm.body) collectBindingSlots(*arm.body, out);
        }
    }

    static void countLoopUses(const Expr& e, bool inLoop, std::vector<int>& uses,
                              bool countAll, const std::unordered_set<int>& excluded) {
        if (e.kind == Expr::Kind::Var && e.symbol >= 0 &&
            static_cast<std::size_t>(e.symbol) < uses.size() &&
            !excluded.contains(e.symbol)) {
            auto& count = uses[static_cast<std::size_t>(e.symbol)];
            if (e.type.isAggregate() || (e.type != Type::Buffer && (e.indirect || e.mode != Mode::Value))) count = -1;
            else if ((countAll || inLoop) && count >= 0) ++count;
        }
        if (e.a) countLoopUses(*e.a, inLoop, uses, countAll, excluded);
        if (e.b) countLoopUses(*e.b, inLoop, uses, countAll, excluded);
        if (e.c) countLoopUses(*e.c, inLoop, uses, countAll, excluded);
        for (const auto& arg : e.args) {
            if (arg) countLoopUses(*arg, inLoop, uses, countAll, excluded);
        }
        for (const auto& arm : e.matchArms) {
            if (arm.guard) countLoopUses(*arm.guard, inLoop, uses, countAll, excluded);
            if (arm.body) countLoopUses(*arm.body, inLoop, uses, countAll, excluded);
        }
    }

    static void countLoopUses(const Stmt& s, bool inLoop, std::vector<int>& uses,
                              bool countAll, const std::unordered_set<int>& excluded) {
        if (s.kind == Stmt::Kind::For) {
            if (s.forInit) countLoopUses(*s.forInit, inLoop, uses, countAll, excluded);
            const bool loop = true;
            if (s.expr) countLoopUses(*s.expr, loop, uses, countAll, excluded);
            if (s.thenBranch) countLoopUses(*s.thenBranch, loop, uses, countAll, excluded);
            if (s.forStep) countLoopUses(*s.forStep, loop, uses, countAll, excluded);
            return;
        }
        inLoop = inLoop || s.kind == Stmt::Kind::While || s.kind == Stmt::Kind::DoWhile;
        if (s.expr) countLoopUses(*s.expr, inLoop, uses, countAll, excluded);
        if (s.thenBranch) countLoopUses(*s.thenBranch, inLoop, uses, countAll, excluded);
        if (s.elseBranch) countLoopUses(*s.elseBranch, inLoop, uses, countAll, excluded);
        for (const auto& child : s.stmts) {
            if (child) countLoopUses(*child, inLoop, uses, countAll, excluded);
        }
        for (const auto& arm : s.arms) {
            if (arm.guard) countLoopUses(*arm.guard, inLoop, uses, countAll, excluded);
            if (arm.body) countLoopUses(*arm.body, inLoop, uses, countAll, excluded);
        }
    }

    void allocateLoopSlots() {
        const std::array<x64::Reg, 5> pool = {
            x64::Reg::RBX, x64::Reg::R12, x64::Reg::R13, x64::Reg::R14, x64::Reg::R15};
        if (fn_.localCount && fn_.localCount <= 65536) {
            std::vector<int> uses(fn_.localCount);
            countLoopUses(*fn_.body, false, uses, false, bindingSlots_);
            for (const int slot : fn_.pinnedSlots) {
                if (slot >= 0 && static_cast<std::size_t>(slot) < uses.size()) uses[slot] = 0;
            }
            for (auto reg : pool) {
                const auto hottest = std::max_element(uses.begin(), uses.end());
                if (*hottest <= 0) break;
                registers_.emplace_back(static_cast<int>(hottest - uses.begin()), reg);
                *hottest = 0;
            }
            // Fill remaining callee-saved registers with direct non-loop uses;
            // two uses amortize the prologue/epilogue save pair.
            std::vector<int> nonLoopUses(fn_.localCount);
            countLoopUses(*fn_.body, false, nonLoopUses, true, bindingSlots_);
            for (const int slot : fn_.pinnedSlots) {
                if (slot >= 0 && static_cast<std::size_t>(slot) < nonLoopUses.size()) {
                    nonLoopUses[slot] = 0;
                }
            }
            for (const auto& entry : registers_) nonLoopUses[static_cast<std::size_t>(entry.first)] = 0;
            for (auto reg : pool) {
                bool taken = false;
                for (const auto& entry : registers_) {
                    if (entry.second == reg) {
                        taken = true;
                        break;
                    }
                }
                if (taken) continue;
                const auto hottest = std::max_element(nonLoopUses.begin(), nonLoopUses.end());
                if (*hottest < 2) break;
                const int slot = static_cast<int>(hottest - nonLoopUses.begin());
                registers_.emplace_back(slot, reg);
                nonLoopUses[static_cast<std::size_t>(slot)] = 0;
            }
        }
    }

    const x64::Reg* slotRegister(int slot) const {
        for (const auto& [local, reg] : registers_) {
            if (slot == local) return &reg;
        }
        return nullptr;
    }

    const x64::Reg* integerRegister(const Expr& e) const {
        if (inlineCall_ || e.kind != Expr::Kind::Var || e.indirect || e.take || !isInteger(e.type)) return nullptr;
        return slotRegister(e.symbol);
    }

    static constexpr std::int64_t maxTrackedBound = 2147483647;

    static bool negativeIntLiteral(const Expr& e, std::uint64_t& bits) {
        if (e.kind != Expr::Kind::Unary || e.op != TokenKind::Minus || !e.a ||
            e.a->kind != Expr::Kind::IntLit || e.intOverflow || e.a->intOverflow ||
            !isInteger(e.type) || e.a->type != e.type) {
            return false;
        }
        const std::uint64_t magnitude = e.a->intValue;
        if (is64Bit(e.type)) {
            bits = 0ULL - magnitude;
            return true;
        }
        if (magnitude > 0xFFFFFFFFULL) return false;
        bits = (0ULL - magnitude) & 0xFFFFFFFFULL;
        return true;
    }

    static bool negativeFloatLiteral(const Expr& e, std::uint64_t& bits) {
        if (e.kind != Expr::Kind::Unary || e.op != TokenKind::Minus || !e.a ||
            !isFloat(e.type) || e.a->kind != Expr::Kind::FloatLit || e.a->type != e.type) {
            return false;
        }
        const auto sign = std::uint64_t{1} << (bitWidth(e.type) - 1);
        bits = e.a->intValue ^ sign;
        if (e.type == Type::F32) bits &= 0xFFFFFFFFULL;
        return true;
    }

    static bool floatLiteralBits(const Expr& e, Type type, std::uint64_t& bits) {
        if (!isFloat(type) || e.type != type) return false;
        if (e.kind == Expr::Kind::FloatLit) {
            bits = e.intValue;
            if (type == Type::F32) bits &= 0xFFFFFFFFULL;
            return true;
        }
        return negativeFloatLiteral(e, bits);
    }

    static std::uint64_t maskInteger(std::uint64_t bits, Type t) {
        return is64Bit(t) ? bits : (bits & 0xFFFFFFFFULL);
    }

    static std::int64_t signedIntegerBits(std::uint64_t bits, Type t) {
        if (is64Bit(t)) return static_cast<std::int64_t>(bits);
        return static_cast<std::int64_t>(static_cast<std::int32_t>(static_cast<std::uint32_t>(bits)));
    }

    static bool nonNegativeBoundBits(std::uint64_t bits, Type t, std::int64_t& value) {
        if (!isInteger(t)) return false;
        if (isSigned(t)) {
            const std::int64_t v = signedIntegerBits(bits, t);
            if (v < 0 || v > maxTrackedBound) return false;
            value = v;
            return true;
        }
        const std::uint64_t v = maskInteger(bits, t);
        if (v > static_cast<std::uint64_t>(maxTrackedBound)) return false;
        value = static_cast<std::int64_t>(v);
        return true;
    }

    static bool applyExactBinary(TokenKind op, Type t, std::uint64_t l, std::uint64_t r,
                                 std::uint64_t& out) {
        l = maskInteger(l, t);
        r = maskInteger(r, t);
        const bool w64 = is64Bit(t);
        const bool sgn = isSigned(t);
        switch (op) {
            case TokenKind::Plus: out = maskInteger(l + r, t); return true;
            case TokenKind::Minus: out = maskInteger(l - r, t); return true;
            case TokenKind::Star: out = maskInteger(l * r, t); return true;
            case TokenKind::Amp: out = maskInteger(l & r, t); return true;
            case TokenKind::Pipe: out = maskInteger(l | r, t); return true;
            case TokenKind::Caret: out = maskInteger(l ^ r, t); return true;
            case TokenKind::LtLt: {
                const unsigned shift = static_cast<unsigned>(r & (w64 ? 63u : 31u));
                out = maskInteger(l << shift, t);
                return true;
            }
            case TokenKind::GtGt: {
                const unsigned shift = static_cast<unsigned>(r & (w64 ? 63u : 31u));
                if (!sgn) {
                    out = maskInteger(l >> shift, t);
                } else if (w64) {
                    out = static_cast<std::uint64_t>(static_cast<std::int64_t>(l) >> shift);
                } else {
                    out = static_cast<std::uint32_t>(
                        static_cast<std::int32_t>(static_cast<std::uint32_t>(l)) >> shift);
                }
                return true;
            }
            case TokenKind::Slash:
            case TokenKind::Percent: {
                if (r == 0) return false;
                if (sgn) {
                    if (w64) {
                        const auto a = static_cast<std::int64_t>(l);
                        const auto b = static_cast<std::int64_t>(r);
                        if (a == std::numeric_limits<std::int64_t>::min() && b == -1) return false;
                        out = maskInteger(static_cast<std::uint64_t>(op == TokenKind::Slash ? a / b : a % b), t);
                    } else {
                        const auto a = static_cast<std::int32_t>(static_cast<std::uint32_t>(l));
                        const auto b = static_cast<std::int32_t>(static_cast<std::uint32_t>(r));
                        if (a == std::numeric_limits<std::int32_t>::min() && b == -1) return false;
                        out = static_cast<std::uint32_t>(static_cast<std::uint32_t>(op == TokenKind::Slash ? a / b : a % b));
                    }
                } else {
                    out = maskInteger(op == TokenKind::Slash ? l / r : l % r, t);
                }
                return true;
            }
            default:
                return false;
        }
    }

    bool exactInteger(const Expr& e, std::uint64_t& bits, bool allowVars = true) const {
        if (!isInteger(e.type)) return false;
        switch (e.kind) {
            case Expr::Kind::IntLit:
                if (e.intOverflow) return false;
                bits = maskInteger(e.intValue, e.type);
                return true;
            case Expr::Kind::Var: {
                if (!allowVars || !stateEnabled() || e.indirect || e.take ||
                    e.mode != Mode::Value || e.symbol < 0 ||
                    bindingSlots_.contains(e.symbol)) {
                    return false;
                }
                const auto it = constantValues_.find(e.symbol);
                if (it == constantValues_.end()) return false;
                bits = maskInteger(it->second, e.type);
                return true;
            }
            case Expr::Kind::Unary: {
                std::uint64_t literal = 0;
                if (negativeIntLiteral(e, literal)) {
                    bits = maskInteger(literal, e.type);
                    return true;
                }
                if (!e.a || e.a->type != e.type) return false;
                std::uint64_t value = 0;
                if (!exactInteger(*e.a, value, allowVars)) return false;
                if (e.op == TokenKind::Minus) bits = maskInteger(0ULL - value, e.type);
                else if (e.op == TokenKind::Tilde) bits = maskInteger(~value, e.type);
                else return false;
                return true;
            }
            case Expr::Kind::Cast: {
                if (!e.a || !isInteger(e.a->type)) return false;
                std::uint64_t value = 0;
                if (!exactInteger(*e.a, value, allowVars)) return false;
                const Type source = e.a->type;
                value = maskInteger(value, source);
                if (is64Bit(e.type)) {
                    if (source == Type::I32) value = static_cast<std::uint64_t>(signedIntegerBits(value, Type::I32));
                    else if (!is64Bit(source)) value &= 0xFFFFFFFFULL;
                    bits = value;
                } else {
                    bits = value & 0xFFFFFFFFULL;
                }
                return true;
            }
            case Expr::Kind::Binary: {
                if (!e.a || !e.b || e.a->type != e.type || e.b->type != e.type) return false;
                std::uint64_t lhs = 0;
                std::uint64_t rhs = 0;
                if (!exactInteger(*e.a, lhs, allowVars) || !exactInteger(*e.b, rhs, allowVars)) {
                    return false;
                }
                return applyExactBinary(e.op, e.type, lhs, rhs, bits);
            }
            case Expr::Kind::Call: {
                if (e.builtin == "$Str.Length" && e.args.size() == 1 && e.args[0]) {
                    const Expr& arg = *e.args[0];
                    if (arg.kind == Expr::Kind::StringLit) {
                        bits = maskInteger(arg.name.size(), e.type);
                        return true;
                    }
                    if (allowVars) {
                        if (const std::string* bytes = trackedString(arg)) {
                            bits = maskInteger(bytes->size(), e.type);
                            return true;
                        }
                    }
                    return false;
                }
                if (e.builtin == "$Str.ByteAt" && e.args.size() == 2 && e.args[0] && e.args[1]) {
                    const Expr& arg = *e.args[0];
                    const Expr& index = *e.args[1];
                    const std::string* bytes = nullptr;
                    if (arg.kind == Expr::Kind::StringLit) bytes = &arg.name;
                    else if (allowVars) bytes = trackedString(arg);
                    std::uint64_t indexBits = 0;
                    if (!bytes || !isInteger(index.type) ||
                        !exactInteger(index, indexBits, allowVars)) {
                        return false;
                    }
                    const std::int64_t signedIndex = signedIntegerBits(indexBits, index.type);
                    if (isSigned(index.type) && signedIndex < 0) return false;
                    const std::uint64_t pos = isSigned(index.type)
                        ? static_cast<std::uint64_t>(signedIndex)
                        : maskInteger(indexBits, index.type);
                    if (pos >= bytes->size()) return false;
                    bits = maskInteger(static_cast<unsigned char>((*bytes)[static_cast<std::size_t>(pos)]), e.type);
                    return true;
                }
                return false;
            }
            default:
                return false;
        }
    }

    bool constantBound(const Expr& e, std::int64_t& value, bool allowVars = true) const {
        std::uint64_t bits = 0;
        if (!exactInteger(e, bits, allowVars)) return false;
        return nonNegativeBoundBits(bits, e.type, value);
    }

    static bool floatReciprocalBits(const Expr& divisor, Type type, std::uint64_t& reciprocal) {
        std::uint64_t bits = 0;
        if (!floatLiteralBits(divisor, type, bits)) return false;
        if (type == Type::F64) {
            if ((bits & 0x000FFFFFFFFFFFFFULL) != 0) return false;
            const unsigned exponent = static_cast<unsigned>((bits >> 52) & 0x7FFu);
            if (exponent < 1 || exponent > 2045) return false;
            reciprocal = (bits & 0x8000000000000000ULL) | (std::uint64_t{2046u - exponent} << 52);
            return true;
        }
        if ((bits & 0x7FFFFFULL) != 0) return false;
        const unsigned exponent = static_cast<unsigned>((bits >> 23) & 0xFFu);
        if (exponent < 1 || exponent > 253) return false;
        reciprocal = (bits & 0x80000000ULL) | (std::uint64_t{254u - exponent} << 23);
        return true;
    }

    static bool literalMask(const Expr& e, std::int64_t& mask) {
        if (e.kind != Expr::Kind::IntLit || e.intOverflow || !isInteger(e.type)) return false;
        if (e.intValue > static_cast<std::uint64_t>(maxTrackedBound)) return false;
        mask = static_cast<std::int64_t>(e.intValue);
        return true;
    }

    static bool readOnlyBuiltin(const std::string& builtin) {
        return builtin == "$Buffer.ReadByte" || builtin == "$Buffer.Read32" ||
               builtin == "$Buffer.Length" || builtin == "$Buffer.Pointer" ||
               builtin == "$Str.Length" || builtin == "$Str.ByteAt" ||
               builtin == "$F64.Abs" || builtin == "$F64.Bits" ||
               builtin == "$F64.FromBits" || builtin == "$F64.Sqrt" ||
               builtin == "$F32.Bits" || builtin == "$F32.FromBits" ||
               builtin == "$U32.Bswap" || builtin == "$U64.Bswap";
    }

    static bool mayMutateState(const Expr& e) {
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::StringLit:
            case Expr::Kind::EnumValue:
                return false;
            case Expr::Kind::Var:
                return e.take;
            case Expr::Kind::Unary:
            case Expr::Kind::Cast:
                return e.a && mayMutateState(*e.a);
            case Expr::Kind::Binary:
                return (e.a && mayMutateState(*e.a)) || (e.b && mayMutateState(*e.b));
            case Expr::Kind::Ternary:
                return (e.a && mayMutateState(*e.a)) || (e.b && mayMutateState(*e.b)) ||
                       (e.c && mayMutateState(*e.c));
            case Expr::Kind::Call:
                if (readOnlyBuiltin(e.builtin)) {
                    for (const auto& arg : e.args) {
                        if (arg && mayMutateState(*arg)) return true;
                    }
                    return false;
                }
                return true;
            case Expr::Kind::DelegateCall:
                return true;
            case Expr::Kind::FunctionLit:
            case Expr::Kind::DelegateValue:
            case Expr::Kind::EnvLoad:
                return false;
            case Expr::Kind::Member:
            case Expr::Kind::Construct:
            case Expr::Kind::EnumConstruct:
            case Expr::Kind::Try:
            case Expr::Kind::Match:
                return true;
            case Expr::Kind::Assign:
            case Expr::Kind::MethodCall:
            case Expr::Kind::ArrayLit:
            case Expr::Kind::ArrayRepeat:
            case Expr::Kind::Index:
                return true;
        }
        return true;
    }

    std::optional<std::int64_t> boundOf(const Expr& e, bool allowVarBounds = true) const {
        if (!isInteger(e.type)) return std::nullopt;
        if (allowVarBounds) {
            std::int64_t exact = 0;
            if (constantBound(e, exact)) return exact;
        }
        switch (e.kind) {
            case Expr::Kind::IntLit:
                if (e.intOverflow || e.intValue > static_cast<std::uint64_t>(maxTrackedBound)) return std::nullopt;
                return static_cast<std::int64_t>(e.intValue);
            case Expr::Kind::Var: {
                if (!allowVarBounds || e.indirect || e.take || e.symbol < 0 ||
                    bindingSlots_.contains(e.symbol)) {
                    return std::nullopt;
                }
                const auto it = valueBounds_.find(e.symbol);
                if (it == valueBounds_.end()) return std::nullopt;
                return it->second;
            }
            case Expr::Kind::Cast: {
                if (!e.a || !isInteger(e.a->type)) return std::nullopt;
                return boundOf(*e.a, allowVarBounds);
            }
            case Expr::Kind::Call:
                if (e.builtin == "$Buffer.ReadByte" && e.args.size() == 2) return 255;
                return std::nullopt;
            case Expr::Kind::Binary: {
                if (!e.a || !e.b) return std::nullopt;
                if (e.op == TokenKind::Amp) {
                    std::int64_t mask = 0;
                    if (literalMask(*e.a, mask) && isInteger(e.b->type)) return mask;
                    if (literalMask(*e.b, mask) && isInteger(e.a->type)) return mask;
                    return std::nullopt;
                }
                if (e.op == TokenKind::GtGt) {
                    if (e.b->kind != Expr::Kind::IntLit || e.b->intOverflow ||
                        !isInteger(e.b->type) || e.b->intValue > 31) {
                        return std::nullopt;
                    }
                    const auto lhs = boundOf(*e.a, allowVarBounds);
                    if (!lhs) return std::nullopt;
                    return *lhs >> e.b->intValue;
                }
                if (e.op == TokenKind::LtLt) {
                    if (e.b->kind != Expr::Kind::IntLit || e.b->intOverflow ||
                        !isInteger(e.b->type) || e.b->intValue > 31) {
                        return std::nullopt;
                    }
                    const auto lhs = boundOf(*e.a, allowVarBounds);
                    if (!lhs) return std::nullopt;
                    const std::uint64_t result = static_cast<std::uint64_t>(*lhs) << e.b->intValue;
                    if (result > static_cast<std::uint64_t>(maxTrackedBound)) return std::nullopt;
                    return static_cast<std::int64_t>(result);
                }
                if (e.op == TokenKind::Plus || e.op == TokenKind::Pipe) {
                    const auto left = boundOf(*e.a, allowVarBounds);
                    const bool rightVars = allowVarBounds && !mayMutateState(*e.a);
                    const auto right = boundOf(*e.b, rightVars);
                    if (!left || !right || *left > maxTrackedBound - *right) return std::nullopt;
                    return *left + *right;
                }
                return std::nullopt;
            }
            default:
                return std::nullopt;
        }
    }

    static std::optional<std::int64_t> constantBufferLength(const Stmt& s) {
        if (s.declaredType != Type::Buffer || s.localSlot < 0 || !s.expr) return std::nullopt;
        const Expr& init = *s.expr;
        if (init.kind != Expr::Kind::Call || init.builtin != "$Buffer.New" || init.args.size() != 1) {
            return std::nullopt;
        }
        const Expr& arg = *init.args[0];
        if (arg.kind != Expr::Kind::IntLit || arg.intOverflow || !isInteger(arg.type) ||
            arg.intValue > static_cast<std::uint64_t>(maxTrackedBound)) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(arg.intValue);
    }

    bool safeLoopCall(const Expr& e) const {
        if (e.builtin == "$Buffer.ReadByte" || e.builtin == "$Buffer.WriteByte" ||
            e.builtin == "$Buffer.Read32" || e.builtin == "$Buffer.Write32" ||
            e.builtin == "$Buffer.Length" || e.builtin == "$Str.Length" ||
            e.builtin == "$Str.ByteAt") {
            return true;
        }
        return e.builtin.empty() && vecInlineCallCandidate(e) != nullptr;
    }

    bool exprHasLoopEffect(const Expr& e) const {
        if (e.kind == Expr::Kind::Try) return true;
        if (e.type.isArray() || e.kind == Expr::Kind::Index) return true;
        if (e.take || (e.kind == Expr::Kind::Assign && e.a && e.a->type == Type::Buffer)) return true;
        if (e.kind == Expr::Kind::Member || e.kind == Expr::Kind::Construct ||
            e.kind == Expr::Kind::EnumConstruct || e.kind == Expr::Kind::Match) {
            return true;
        }
        if (e.kind == Expr::Kind::Call && !safeLoopCall(e)) return true;
        if (e.a && exprHasLoopEffect(*e.a)) return true;
        if (e.b && exprHasLoopEffect(*e.b)) return true;
        if (e.c && exprHasLoopEffect(*e.c)) return true;
        for (const auto& arg : e.args) {
            if (arg && exprHasLoopEffect(*arg)) return true;
        }
        return false;
    }

    bool stmtHasLoopEffect(const Stmt& s) const {
        if (s.unsafeBlock) return true;
        if (s.kind == Stmt::Kind::Match || s.kind == Stmt::Kind::For) return true;
        if (s.expr && exprHasLoopEffect(*s.expr)) return true;
        if (s.thenBranch && stmtHasLoopEffect(*s.thenBranch)) return true;
        if (s.elseBranch && stmtHasLoopEffect(*s.elseBranch)) return true;
        if (s.forInit && stmtHasLoopEffect(*s.forInit)) return true;
        if (s.forStep && stmtHasLoopEffect(*s.forStep)) return true;
        for (const auto& child : s.stmts) {
            if (child && stmtHasLoopEffect(*child)) return true;
        }
        return false;
    }

    struct LoopBoundFact {
        int slot = -1;
        std::int64_t upper = -1;
        std::int64_t overflowOffset = 0;
        int relativeBuffer = -1;
        std::int64_t relativeSlack = 0;
        std::int64_t step = 1;
    };

    struct LoopMutationScan {
        std::unordered_set<int> assigned;
        bool invalid = false;
    };

    static void scanExprMutations(const Expr& e, LoopMutationScan& scan, bool inCondition) {
        if (scan.invalid) return;
        if (e.kind == Expr::Kind::Try || e.kind == Expr::Kind::Member || e.kind == Expr::Kind::Construct ||
            e.kind == Expr::Kind::EnumConstruct || e.kind == Expr::Kind::Match) {
            scan.invalid = true;
            return;
        }
        if (e.kind == Expr::Kind::Var) {
            if (e.take) scan.invalid = true;
            return;
        }
        if (e.kind == Expr::Kind::Assign) {
            if (inCondition || !e.a || e.a->kind != Expr::Kind::Var || e.a->indirect ||
                e.a->take || e.a->symbol < 0) {
                scan.invalid = true;
                return;
            }
            scan.assigned.insert(e.a->symbol);
            if (e.b) scanExprMutations(*e.b, scan, false);
            return;
        }
        if (e.a) scanExprMutations(*e.a, scan, inCondition);
        if (e.b) scanExprMutations(*e.b, scan, inCondition);
        if (e.c) scanExprMutations(*e.c, scan, inCondition);
        for (const auto& arg : e.args) {
            if (arg) scanExprMutations(*arg, scan, inCondition);
        }
    }

    static void scanStmtMutations(const Stmt& s, LoopMutationScan& scan) {
        if (scan.invalid) return;
        if (s.unsafeBlock || s.kind == Stmt::Kind::Match || s.kind == Stmt::Kind::For) {
            scan.invalid = true;
            return;
        }
        if (s.expr) scanExprMutations(*s.expr, scan, false);
        if (s.thenBranch) scanStmtMutations(*s.thenBranch, scan);
        if (s.elseBranch) scanStmtMutations(*s.elseBranch, scan);
        if (s.forInit) scanStmtMutations(*s.forInit, scan);
        if (s.forStep) scanStmtMutations(*s.forStep, scan);
        for (const auto& child : s.stmts) {
            if (child) scanStmtMutations(*child, scan);
        }
    }

    static bool directI32Var(const Expr& e, int& slot) {
        if (e.kind != Expr::Kind::Var || e.indirect || e.take || e.type != Type::I32 ||
            e.symbol < 0) {
            return false;
        }
        slot = e.symbol;
        return true;
    }

    static bool literalBound(const Expr& e, std::int64_t& value) {
        if (e.kind != Expr::Kind::IntLit || e.intOverflow || !isInteger(e.type) ||
            e.intValue > static_cast<std::uint64_t>(maxTrackedBound)) {
            return false;
        }
        value = static_cast<std::int64_t>(e.intValue);
        return true;
    }

    static bool upperOfInvariant(const Expr& e,
                                 const std::unordered_map<int, std::int64_t>& bounds,
                                 const std::unordered_set<int>& mutated,
                                 std::int64_t& upper) {
        if (literalBound(e, upper)) return true;
        int slot = -1;
        if (!directI32Var(e, slot) || mutated.contains(slot)) return false;
        const auto it = bounds.find(slot);
        if (it == bounds.end() || it->second < 0 || it->second > maxTrackedBound) return false;
        upper = it->second;
        return true;
    }

    static bool extractGuardFact(const Expr& e,
                                 const std::unordered_map<int, std::int64_t>& bounds,
                                 const std::unordered_set<int>& mutated,
                                 LoopBoundFact& fact) {
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) return false;
        const auto apply = [&](int slot, std::int64_t upper) {
            if (slot < 0 || upper < 0 || upper > maxTrackedBound) return false;
            fact.slot = slot;
            fact.upper = upper;
            return true;
        };
        int lhsSlot = -1, rhsSlot = -1;
        const bool lhsVar = directI32Var(*e.a, lhsSlot);
        const bool rhsVar = directI32Var(*e.b, rhsSlot);
        std::int64_t upper = 0;
        if (e.op == TokenKind::Lt && lhsVar &&
            upperOfInvariant(*e.b, bounds, mutated, upper) && upper >= 1) {
            return apply(lhsSlot, upper - 1);
        }
        if (e.op == TokenKind::Le && lhsVar &&
            upperOfInvariant(*e.b, bounds, mutated, upper)) {
            return apply(lhsSlot, upper);
        }
        if (e.op == TokenKind::Gt && rhsVar &&
            upperOfInvariant(*e.a, bounds, mutated, upper) && upper >= 1) {
            return apply(rhsSlot, upper - 1);
        }
        if (e.op == TokenKind::Ge && rhsVar &&
            upperOfInvariant(*e.a, bounds, mutated, upper)) {
            return apply(rhsSlot, upper);
        }
        const auto plusGuard = [&](const Expr& lhs, const Expr& rhs, bool strict) {
            if (lhs.kind != Expr::Kind::Binary || lhs.op != TokenKind::Plus || !lhs.a || !lhs.b) {
                return false;
            }
            int slot = -1;
            std::int64_t offset = 0;
            if (directI32Var(*lhs.a, slot) && literalBound(*lhs.b, offset)) {
                // matched below
            } else if (directI32Var(*lhs.b, slot) && literalBound(*lhs.a, offset)) {
                // matched below
            } else {
                return false;
            }
            std::int64_t limit = 0;
            if (!upperOfInvariant(rhs, bounds, mutated, limit)) return false;
            if (strict) {
                if (limit < offset + 1) return false;
                if (!apply(slot, limit - offset - 1)) return false;
            } else {
                if (limit < offset) return false;
                if (!apply(slot, limit - offset)) return false;
            }
            fact.overflowOffset = offset;
            return true;
        };
        if (e.op == TokenKind::Lt && plusGuard(*e.a, *e.b, true)) return true;
        if (e.op == TokenKind::Le && plusGuard(*e.a, *e.b, false)) return true;
        if (e.op == TokenKind::Gt && plusGuard(*e.b, *e.a, true)) return true;
        if (e.op == TokenKind::Ge && plusGuard(*e.b, *e.a, false)) return true;
        if (e.op == TokenKind::Ge || e.op == TokenKind::Le) {
            const Expr* minus = nullptr;
            std::int64_t offset = 0;
            if (e.op == TokenKind::Ge && e.a->kind == Expr::Kind::Binary &&
                e.a->op == TokenKind::Minus && e.a->a && e.a->b && literalBound(*e.b, offset)) {
                minus = e.a.get();
            } else if (e.op == TokenKind::Le && e.b->kind == Expr::Kind::Binary &&
                       e.b->op == TokenKind::Minus && e.b->a && e.b->b &&
                       literalBound(*e.a, offset)) {
                minus = e.b.get();
            }
            if (minus) {
                int slot = -1;
                std::int64_t limit = 0;
                if (directI32Var(*minus->b, slot) &&
                    upperOfInvariant(*minus->a, bounds, mutated, limit) && limit >= offset) {
                    return apply(slot, limit - offset);
                }
            }
        }
        return false;
    }

    static void collectConjuncts(const Expr& e, std::vector<const Expr*>& out) {
        if (e.kind == Expr::Kind::Binary && e.op == TokenKind::AmpAmp && e.a && e.b) {
            collectConjuncts(*e.a, out);
            collectConjuncts(*e.b, out);
        } else {
            out.push_back(&e);
        }
    }

    static bool canonicalIncrement(const Expr& e, int& slot, std::int64_t& step) {
        if (e.kind != Expr::Kind::Assign || !e.a || !e.b || e.a->indirect || e.a->take) {
            return false;
        }
        int target = -1;
        if (!directI32Var(*e.a, target)) return false;
        std::int64_t amount = 0;
        if (e.op == TokenKind::PlusEq) {
            if (!literalBound(*e.b, amount) || amount < 1) return false;
            slot = target;
            step = amount;
            return true;
        }
        if (e.op != TokenKind::Eq || e.b->kind != Expr::Kind::Binary ||
            e.b->op != TokenKind::Plus || !e.b->a || !e.b->b) {
            return false;
        }
        int lhsSlot = -1, rhsSlot = -1;
        if (directI32Var(*e.b->a, lhsSlot) && lhsSlot == target &&
            literalBound(*e.b->b, amount) && amount >= 1) {
            slot = target;
            step = amount;
            return true;
        }
        if (directI32Var(*e.b->b, rhsSlot) && rhsSlot == target &&
            literalBound(*e.b->a, amount) && amount >= 1) {
            slot = target;
            step = amount;
            return true;
        }
        return false;
    }

    static bool extractRelativeGuardFact(const Expr& e,
                                         const std::unordered_map<int, int>& aliases,
                                         const std::unordered_set<int>& mutated,
                                         int inductionSlot,
                                         int& bufferSlot,
                                         std::int64_t& slack) {
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) return false;
        const auto lengthAlias = [&](const Expr& x, int& buffer) {
            int slot = -1;
            if (!directI32Var(x, slot) || mutated.contains(slot)) return false;
            const auto it = aliases.find(slot);
            if (it == aliases.end() || mutated.contains(it->second)) return false;
            buffer = it->second;
            return true;
        };
        int lhsSlot = -1, rhsSlot = -1;
        const bool lhsVar = directI32Var(*e.a, lhsSlot);
        const bool rhsVar = directI32Var(*e.b, rhsSlot);
        if (e.op == TokenKind::Lt && lhsVar && lhsSlot == inductionSlot) {
            int buffer = -1;
            if (lengthAlias(*e.b, buffer)) {
                bufferSlot = buffer;
                slack = 1;
                return true;
            }
        }
        if (e.op == TokenKind::Gt && rhsVar && rhsSlot == inductionSlot) {
            int buffer = -1;
            if (lengthAlias(*e.a, buffer)) {
                bufferSlot = buffer;
                slack = 1;
                return true;
            }
        }
        if (e.op == TokenKind::Ge || e.op == TokenKind::Le) {
            const Expr* minus = nullptr;
            std::int64_t offset = 0;
            if (e.op == TokenKind::Ge && e.a->kind == Expr::Kind::Binary &&
                e.a->op == TokenKind::Minus && e.a->a && e.a->b && literalBound(*e.b, offset)) {
                minus = e.a.get();
            } else if (e.op == TokenKind::Le && e.b->kind == Expr::Kind::Binary &&
                       e.b->op == TokenKind::Minus && e.b->a && e.b->b &&
                       literalBound(*e.a, offset)) {
                minus = e.b.get();
            }
            if (minus && offset >= 1 && offset <= maxTrackedBound) {
                int varSlot = -1;
                int buffer = -1;
                if (directI32Var(*minus->b, varSlot) && varSlot == inductionSlot &&
                    lengthAlias(*minus->a, buffer)) {
                    bufferSlot = buffer;
                    slack = offset;
                    return true;
                }
            }
        }
        return false;
    }

    std::optional<LoopBoundFact> analyzeLoopProof(const Stmt& s) const {
        if (!s.expr || !s.thenBranch || s.thenBranch->kind != Stmt::Kind::Block ||
            s.thenBranch->stmts.empty()) {
            return std::nullopt;
        }
        LoopMutationScan condScan;
        scanExprMutations(*s.expr, condScan, true);
        if (condScan.invalid) return std::nullopt;
        LoopMutationScan bodyScan;
        const auto& stmts = s.thenBranch->stmts;
        for (std::size_t i = 0; i + 1 < stmts.size(); ++i) {
            if (!stmts[i]) return std::nullopt;
            scanStmtMutations(*stmts[i], bodyScan);
            if (bodyScan.invalid) return std::nullopt;
        }
        if (!stmts.back()) return std::nullopt;
        const Stmt& last = *stmts.back();
        if (last.kind != Stmt::Kind::ExprStmt || !last.expr) return std::nullopt;
        int updateSlot = -1;
        std::int64_t step = 0;
        if (!canonicalIncrement(*last.expr, updateSlot, step) ||
            bodyScan.assigned.contains(updateSlot)) {
            return std::nullopt;
        }
        const auto start = valueBounds_.find(updateSlot);
        if (start == valueBounds_.end() || start->second < 0) return std::nullopt;
        auto mutated = bodyScan.assigned;
        mutated.insert(updateSlot);
        std::vector<const Expr*> conjuncts;
        collectConjuncts(*s.expr, conjuncts);
        LoopBoundFact result;
        result.slot = updateSlot;
        result.step = step;
        bool any = false;
        int absoluteSlot = -1;
        std::int64_t absoluteUpper = -1;
        std::int64_t absoluteOffset = 0;
        for (const Expr* conjunct : conjuncts) {
            if (!conjunct) continue;
            LoopBoundFact fact;
            if (!extractGuardFact(*conjunct, valueBounds_, mutated, fact)) continue;
            if (fact.slot != updateSlot) continue;
            if (absoluteSlot < 0 || fact.upper < absoluteUpper) {
                absoluteSlot = fact.slot;
                absoluteUpper = fact.upper;
                absoluteOffset = fact.overflowOffset;
            } else if (fact.upper == absoluteUpper && fact.overflowOffset > absoluteOffset) {
                absoluteOffset = fact.overflowOffset;
            }
        }
        if (absoluteSlot >= 0 && absoluteUpper >= 0 && absoluteOffset >= 0 &&
            step <= maxTrackedBound &&
            absoluteUpper + absoluteOffset <= maxTrackedBound - step &&
            start->second <= absoluteUpper) {
            result.upper = absoluteUpper;
            any = true;
        }
        int relativeBuffer = -1;
        std::int64_t relativeSlack = 0;
        for (const Expr* conjunct : conjuncts) {
            if (!conjunct) continue;
            int buffer = -1;
            std::int64_t slack = 0;
            if (!extractRelativeGuardFact(*conjunct, lengthAliases_, mutated, updateSlot,
                                          buffer, slack)) {
                continue;
            }
            if (slack < step) continue;
            if (relativeBuffer < 0) {
                relativeBuffer = buffer;
                relativeSlack = slack;
            } else if (relativeBuffer == buffer && slack > relativeSlack) {
                relativeSlack = slack;
            }
        }
        if (relativeBuffer >= 0) {
            result.relativeBuffer = relativeBuffer;
            result.relativeSlack = relativeSlack;
            any = true;
        }
        if (!any) return std::nullopt;
        return result;
    }

    static bool inductionOffset(const Expr& e, int& slot, std::int64_t& offset) {
        if (e.kind == Expr::Kind::Var) {
            if (!directI32Var(e, slot)) return false;
            offset = 0;
            return true;
        }
        if (e.kind == Expr::Kind::Binary && e.op == TokenKind::Plus && e.a && e.b) {
            int candidate = -1;
            std::int64_t constant = 0;
            if (directI32Var(*e.a, candidate) && literalBound(*e.b, constant)) {
                slot = candidate;
                offset = constant;
                return true;
            }
            if (directI32Var(*e.b, candidate) && literalBound(*e.a, constant)) {
                slot = candidate;
                offset = constant;
                return true;
            }
        }
        return false;
    }

    bool relativeAccessSafe(const Expr& index, int baseSlot, int width) const {
        int slot = -1;
        std::int64_t offset = 0;
        if (!inductionOffset(index, slot, offset)) return false;
        const auto it = relativeBounds_.find(slot);
        if (it == relativeBounds_.end() || it->second.bufferSlot != baseSlot) return false;
        return offset + width <= it->second.slack;
    }

    bool stateEnabled() const {
        return !fn_.isUnsafe && unsafeDepth_ == 0 && inlineCall_ == nullptr && proofSuspend_ == 0;
    }

    const std::string* trackedString(const Expr& e) const {
        if (!stateEnabled() || e.kind != Expr::Kind::Var || e.type != Type::Str ||
            e.indirect || e.take || e.symbol < 0 || bindingSlots_.contains(e.symbol)) {
            return nullptr;
        }
        const auto it = stringLiterals_.find(e.symbol);
        if (it == stringLiterals_.end()) return nullptr;
        return &it->second;
    }

    bool foldStringConstant(const Expr& e, std::uint64_t& value) const {
        if (e.builtin == "$Str.Length" && e.args.size() == 1 && e.args[0]) {
            const Expr& arg = *e.args[0];
            if (arg.kind == Expr::Kind::StringLit) {
                value = arg.name.size();
                return true;
            }
            if (const std::string* bytes = trackedString(arg)) {
                value = bytes->size();
                return true;
            }
        }
        if (e.builtin == "$Str.ByteAt" && e.args.size() == 2 && e.args[0] && e.args[1]) {
            const Expr& arg = *e.args[0];
            const Expr& index = *e.args[1];
            if (arg.kind == Expr::Kind::StringLit && index.kind == Expr::Kind::IntLit &&
                index.intValue < arg.name.size()) {
                value = static_cast<std::uint8_t>(
                    arg.name[static_cast<std::size_t>(index.intValue)]);
                return true;
            }
            if (const std::string* bytes = trackedString(arg);
                bytes && index.kind == Expr::Kind::IntLit && !index.intOverflow &&
                isInteger(index.type) && index.intValue < bytes->size()) {
                value = static_cast<std::uint8_t>(
                    (*bytes)[static_cast<std::size_t>(index.intValue)]);
                return true;
            }
        }
        return false;
    }

    struct RelativeBound {
        int bufferSlot = -1;
        std::int64_t slack = 0;
    };

    struct QuotientEntry {
        int operandSlot = -1;
        Type type = Type::Error;
        std::uint64_t divisor = 0;
        int quotientSlot = -1;
    };

    static bool sameQuotient(const QuotientEntry& a, const QuotientEntry& b) {
        return a.operandSlot == b.operandSlot && a.type == b.type &&
               a.divisor == b.divisor && a.quotientSlot == b.quotientSlot;
    }

    void eraseQuotientReferences(int slot) {
        quotientCache_.erase(
            std::remove_if(quotientCache_.begin(), quotientCache_.end(),
                           [slot](const QuotientEntry& entry) {
                               return entry.operandSlot == slot || entry.quotientSlot == slot;
                           }),
            quotientCache_.end());
    }

    void clearQuotientCache() { quotientCache_.clear(); }

    struct FlowState {
        std::unordered_map<int, std::int64_t> known;
        std::unordered_map<int, std::int64_t> bounds;
        std::unordered_map<int, int> aliases;
        std::unordered_map<int, RelativeBound> relative;
        std::unordered_map<int, std::string> strings;
        std::unordered_map<int, std::uint64_t> constants;
        std::vector<QuotientEntry> quotients;
    };

    FlowState saveFlow() const {
        return {knownLength_, valueBounds_, lengthAliases_, relativeBounds_, stringLiterals_,
                constantValues_, quotientCache_};
    }

    void restoreFlow(FlowState state) {
        knownLength_ = std::move(state.known);
        valueBounds_ = std::move(state.bounds);
        lengthAliases_ = std::move(state.aliases);
        relativeBounds_ = std::move(state.relative);
        stringLiterals_ = std::move(state.strings);
        constantValues_ = std::move(state.constants);
        quotientCache_ = std::move(state.quotients);
    }

    void joinFlow(const FlowState& left, const FlowState& right) {
        knownLength_.clear();
        for (const auto& [slot, length] : left.known) {
            const auto it = right.known.find(slot);
            if (it != right.known.end() && it->second == length) knownLength_.emplace(slot, length);
        }
        valueBounds_.clear();
        for (const auto& [slot, bound] : left.bounds) {
            const auto it = right.bounds.find(slot);
            if (it != right.bounds.end()) valueBounds_.emplace(slot, std::max(bound, it->second));
        }
        lengthAliases_.clear();
        for (const auto& [slot, buffer] : left.aliases) {
            const auto it = right.aliases.find(slot);
            if (it != right.aliases.end() && it->second == buffer) {
                lengthAliases_.emplace(slot, buffer);
            }
        }
        relativeBounds_.clear();
        for (const auto& [slot, rel] : left.relative) {
            const auto it = right.relative.find(slot);
            if (it != right.relative.end() && it->second.bufferSlot == rel.bufferSlot) {
                relativeBounds_.emplace(slot, RelativeBound{rel.bufferSlot,
                                                            std::min(rel.slack, it->second.slack)});
            }
        }
        stringLiterals_.clear();
        for (const auto& [slot, bytes] : left.strings) {
            const auto it = right.strings.find(slot);
            if (it != right.strings.end() && it->second == bytes) {
                stringLiterals_.emplace(slot, bytes);
            }
        }
        constantValues_.clear();
        for (const auto& [slot, value] : left.constants) {
            const auto it = right.constants.find(slot);
            if (it != right.constants.end() && it->second == value) {
                constantValues_.emplace(slot, value);
            }
        }
        quotientCache_.clear();
        for (const auto& entry : left.quotients) {
            if (std::any_of(right.quotients.begin(), right.quotients.end(),
                            [&](const QuotientEntry& other) { return sameQuotient(entry, other); })) {
                quotientCache_.push_back(entry);
            }
        }
    }

    void clearValueBounds() {
        valueBounds_.clear();
        constantValues_.clear();
    }

    void clearAuxBounds() {
        lengthAliases_.clear();
        relativeBounds_.clear();
        quotientCache_.clear();
    }

    void clearChecks() {
        checked_.clear();
        ++checkEpoch_;
    }

    void clearCodegenState() {
        knownLength_.clear();
        valueBounds_.clear();
        lengthAliases_.clear();
        relativeBounds_.clear();
        stringLiterals_.clear();
        constantValues_.clear();
        quotientCache_.clear();
        clearChecks();
    }

    void invalidateAuxSlot(int slot) {
        lengthAliases_.erase(slot);
        for (auto it = lengthAliases_.begin(); it != lengthAliases_.end();) {
            if (it->second == slot) it = lengthAliases_.erase(it);
            else ++it;
        }
        relativeBounds_.erase(slot);
        for (auto it = relativeBounds_.begin(); it != relativeBounds_.end();) {
            if (it->second.bufferSlot == slot) it = relativeBounds_.erase(it);
            else ++it;
        }
        eraseQuotientReferences(slot);
    }

    struct CheckedEntry {
        int baseSlot;
        int indexSlot;
        int maxWidth;
    };

    CheckedEntry* findChecked(int baseSlot, int indexSlot) {
        for (auto& entry : checked_) {
            if (entry.baseSlot == baseSlot && entry.indexSlot == indexSlot) return &entry;
        }
        return nullptr;
    }

    void recordChecked(int baseSlot, int indexSlot, int width) {
        if (auto* entry = findChecked(baseSlot, indexSlot)) {
            if (width > entry->maxWidth) entry->maxWidth = width;
            return;
        }
        checked_.push_back({baseSlot, indexSlot, width});
    }

    void invalidateSlot(int slot) {
        knownLength_.erase(slot);
        valueBounds_.erase(slot);
        constantValues_.erase(slot);
        stringLiterals_.erase(slot);
        invalidateAuxSlot(slot);
        checked_.erase(std::remove_if(checked_.begin(), checked_.end(),
                                      [slot](const CheckedEntry& entry) {
                                          return entry.baseSlot == slot || entry.indexSlot == slot;
                                      }),
                       checked_.end());
        ++checkEpoch_;
    }

    void setSlotConstant(int slot, Type type, std::uint64_t bits) {
        if (!stateEnabled() || slot < 0 || !isInteger(type)) return;
        const std::uint64_t masked = maskInteger(bits, type);
        constantValues_[slot] = masked;
        std::int64_t bound = 0;
        if (nonNegativeBoundBits(masked, type, bound)) valueBounds_[slot] = bound;
        else valueBounds_.erase(slot);
    }

    void setSlotBound(int slot, std::int64_t bound) {
        if (!stateEnabled() || slot < 0 || bound < 0 || bound > maxTrackedBound) return;
        valueBounds_[slot] = bound;
    }

    void invalidateIndirectAssignment() {
        clearValueBounds();
        clearAuxBounds();
        stringLiterals_.clear();
        clearChecks();
    }

    void invalidateForCall() {
        clearCodegenState();
    }

    void loadSlot(x64::Reg dst, int slot, Type t) {
        if (auto reg = slotRegister(slot)) return asm_.movRr(dst, *reg, is64Bit(t));
        asm_.movLoad(dst, x64::Reg::RBP, slotDisp(slot), is64Bit(t));
    }

    void storeSlot(x64::Reg src, int slot) {
        asm_.movStore(src, x64::Reg::RBP, slotDisp(slot), true);
    }

    void storeSlotTyped(x64::Reg src, int slot, Type t) {
        if (auto reg = slotRegister(slot)) return asm_.movRr(*reg, src, is64Bit(t));
        asm_.movStore(src, x64::Reg::RBP, slotDisp(slot), is64Bit(t));
    }

    int spill() {
        const int slot = nextSlot_++;
        maxSlots_ = std::max(maxSlots_, nextSlot_);
        storeSlot(x64::Reg::RAX, slot);
        return slot;
    }

    void emitAggregateParamSetup(const Param& p, const ArgLocation& loc) {
        const std::uint32_t size = sizeOf(p.type);
        const std::int32_t baseDisp = structBaseDisp(p.slot, p.type);
        switch (loc.kind) {
            case ArgKind::SysVRegAggregate:
                for (unsigned j = 0; j < loc.chunkCount && j < 2; ++j) {
                    if (loc.chunkClass[j] == abi::SysVClass::NoClass) continue;
                    const std::uint32_t bytes =
                        std::min<std::uint32_t>(8u, size - static_cast<std::uint32_t>(8u * j));
                    const std::int32_t disp = baseDisp + static_cast<std::int32_t>(8 * j);
                    if (loc.chunkClass[j] == abi::SysVClass::Integer) {
                        const x64::Reg src = argReg(target_, loc.chunkReg[j]);
                        emitStoreExact(src, x64::Reg::RBP, disp, bytes, x64::Reg::R10);
                    } else if (loc.chunkClass[j] == abi::SysVClass::Sse) {
                        fromXmm(asm_, x64::Reg::RAX, loc.chunkReg[j], Type::F64);
                        emitStoreExact(x64::Reg::RAX, x64::Reg::RBP, disp, bytes, x64::Reg::R10);
                    }
                }
                break;
            case ArgKind::SysVStackAggregate:
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, baseDisp);
                asm_.lea(x64::Reg::R11, x64::Reg::RBP, 16 + loc.stackOffset);
                emitCopyBytes(x64::Reg::R10, x64::Reg::R11, size);
                break;
            case ArgKind::WindowsDirectAggregate:
                if (loc.stackOffset >= 0) {
                    asm_.lea(x64::Reg::R10, x64::Reg::RBP, baseDisp);
                    asm_.lea(x64::Reg::R11, x64::Reg::RBP, 16 + loc.stackOffset);
                    emitCopyBytes(x64::Reg::R10, x64::Reg::R11, size);
                } else {
                    emitStoreExact(argReg(target_, loc.reg), x64::Reg::RBP, baseDisp, size,
                                   x64::Reg::R10);
                }
                break;
            case ArgKind::WindowsByRefAggregate:
                if (loc.stackOffset >= 0) {
                    asm_.movLoad(x64::Reg::R11, x64::Reg::RBP, 16 + loc.stackOffset, true);
                } else {
                    asm_.movRr(x64::Reg::R11, argReg(target_, loc.reg), true);
                }
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, baseDisp);
                emitCopyBytes(x64::Reg::R10, x64::Reg::R11, size);
                break;
            case ArgKind::Scalar:
                break;
        }
    }

    void emitParamSetup() {
        ArgLayout layout(target_, shadowSpace(), sretSlot_ >= 0);
        if (sretSlot_ >= 0) {
            asm_.movRr(x64::Reg::RAX, argReg(target_, 0), true);
            storeSlot(x64::Reg::RAX, sretSlot_);
        }
        for (const auto& p : fn_.params) {
            if (p.mode == Mode::Value && program_.isMove(p.type)) addOwner(p.slot, p.type);
            const bool byValueAggregate = p.mode == Mode::Value && p.type.isAggregate();
            const auto loc = byValueAggregate ? layout.nextAggregate(p.type, program_)
                                              : layout.next(p.type, p.mode);
            if (byValueAggregate) {
                emitAggregateParamSetup(p, loc);
                continue;
            }
            const Type slotType = p.mode == Mode::Value ? p.type : Type::U64;
            if (const auto reg = slotRegister(p.slot); reg && !isFloat(loc.type)) {
                if (loc.stackOffset >= 0) {
                    asm_.movLoad(*reg, x64::Reg::RBP, 16 + loc.stackOffset, is64Bit(loc.type));
                } else {
                    asm_.movRr(*reg, argReg(target_, loc.reg), is64Bit(loc.type));
                }
                continue;
            }
            if (loc.stackOffset >= 0) {
                asm_.movLoad(x64::Reg::RAX, x64::Reg::RBP, 16 + loc.stackOffset, is64Bit(loc.type));
            } else if (isFloat(loc.type)) {
                fromXmm(asm_, x64::Reg::RAX, loc.reg, loc.type);
            } else {
                asm_.movRr(x64::Reg::RAX, argReg(target_, loc.reg), is64Bit(loc.type));
            }
            storeSlotTyped(x64::Reg::RAX, p.slot, slotType);
        }
    }

    static TokenKind compoundOp(TokenKind k) {
        switch (k) {
            case TokenKind::PlusEq: return TokenKind::Plus;
            case TokenKind::MinusEq: return TokenKind::Minus;
            case TokenKind::StarEq: return TokenKind::Star;
            case TokenKind::SlashEq: return TokenKind::Slash;
            case TokenKind::PercentEq: return TokenKind::Percent;
            case TokenKind::AmpEq: return TokenKind::Amp;
            case TokenKind::PipeEq: return TokenKind::Pipe;
            case TokenKind::CaretEq: return TokenKind::Caret;
            case TokenKind::LtLtEq: return TokenKind::LtLt;
            case TokenKind::GtGtEq: return TokenKind::GtGt;
            default: return k;
        }
    }

    bool isLeaf(const Expr& e) const {
        if (e.type.isAggregate()) return false;
        std::uint64_t bits = 0;
        if (negativeIntLiteral(e, bits) || negativeFloatLiteral(e, bits)) return true;
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::StringLit:
            case Expr::Kind::EnumValue:
                return true;
            case Expr::Kind::Var:
                return !e.take;
            case Expr::Kind::EnumConstruct:
            case Expr::Kind::Match:
                return false;
            default:
                return false;
        }
    }

    bool isPure(const Expr& e, int* budget = nullptr) const {
        if (budget && (--*budget < 0 || e.type == Type::Buffer || e.take)) return false;
        if (e.type.isAggregate()) return false;
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::StringLit:
            case Expr::Kind::EnumValue:
                return true;
            case Expr::Kind::EnumConstruct:
            case Expr::Kind::Try:
            case Expr::Kind::Match:
                return false;
            case Expr::Kind::Var:
                return !e.take;
            case Expr::Kind::Unary:
            case Expr::Kind::Cast:
                return e.a && isPure(*e.a, budget);
            case Expr::Kind::Binary:
                return e.a && e.b && isPure(*e.a, budget) && isPure(*e.b, budget);
            case Expr::Kind::Ternary:
                return e.a && e.b && e.c && isPure(*e.a, budget) && isPure(*e.b, budget) && isPure(*e.c, budget);
            case Expr::Kind::Call:
                if (e.builtin != "$F64.Abs" && e.builtin != "$F64.Bits" &&
                    e.builtin != "$F64.FromBits" && e.builtin != "$F64.Sqrt" &&
                    e.builtin != "$F32.Bits" && e.builtin != "$F32.FromBits" &&
                    e.builtin != "$U32.Bswap" && e.builtin != "$U64.Bswap") {
                    return false;
                }
                for (const auto& arg : e.args) {
                    if (!arg || !isPure(*arg, budget)) return false;
                }
                return true;
            default:
                return false;
        }
    }

    void emitLeaf(x64::Reg dst, const Expr& e) {
        if (e.kind == Expr::Kind::Var && inlineCall_) {
            if (inlineBase_ >= 0) return loadSlot(dst, inlineBase_ + e.symbol, e.type);
            return emitRawLeaf(dst, *inlineCall_->args[e.symbol]);
        }
        emitRawLeaf(dst, e);
    }

    void emitRawLeaf(x64::Reg dst, const Expr& e) {
        std::uint64_t literalBits = 0;
        if (negativeIntLiteral(e, literalBits) || negativeFloatLiteral(e, literalBits)) {
            asm_.movRi(dst, literalBits, is64Bit(e.type));
            return;
        }
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
                if (is64Bit(e.type)) asm_.movRi(dst, e.intValue, true);
                else asm_.movRi(dst, e.intValue & 0xFFFFFFFFULL, false);
                break;
            case Expr::Kind::BoolLit:
                asm_.movRi(dst, e.boolValue ? 1 : 0, false);
                break;
            case Expr::Kind::EnumValue:
                asm_.movRi(dst, static_cast<std::uint32_t>(e.discriminant), false);
                break;
            case Expr::Kind::EnumConstruct:
                if (e.type.isAggregate()) {
                    throw std::logic_error("aggregate enum construct requires emitStructValue");
                }
                asm_.movRi(dst, static_cast<std::uint32_t>(e.discriminant), false);
                break;
            case Expr::Kind::Match:
                throw std::logic_error("match expression is not a leaf");
            case Expr::Kind::StringLit:
                asm_.leaString(dst, e.name);
                break;
            case Expr::Kind::Var:
                if (e.indirect && e.type != Type::Buffer) {
                    loadSlot(dst, e.symbol, Type::U64);
                    asm_.movLoad(dst, dst, 0, is64Bit(e.type));
                } else {
                    loadSlot(dst, e.symbol, e.type);
                }
                break;
            default:
                throw std::logic_error("non-leaf operand");
        }
    }

    bool canEmitScratch(const Expr& e, int depth = 0) const {
        if (depth > 16 || !isInteger(e.type)) return false;
        std::uint64_t literal = 0;
        if (negativeIntLiteral(e, literal)) return true;
        switch (e.kind) {
            case Expr::Kind::IntLit:
                return true;
            case Expr::Kind::Var:
                return !e.take;
            case Expr::Kind::Unary:
                return (e.op == TokenKind::Minus || e.op == TokenKind::Tilde) && e.a &&
                       canEmitScratch(*e.a, depth + 1);
            case Expr::Kind::Cast:
                return e.a && isInteger(e.a->type) && !isFloat(e.a->type) &&
                       canEmitScratch(*e.a, depth + 1);
            case Expr::Kind::Binary: {
                if (!e.a || !e.b) return false;
                switch (e.op) {
                    case TokenKind::Plus:
                    case TokenKind::Minus:
                    case TokenKind::Star:
                    case TokenKind::Amp:
                    case TokenKind::Pipe:
                    case TokenKind::Caret:
                    case TokenKind::LtLt:
                    case TokenKind::GtGt:
                        break;
                    default:
                        return false;
                }
                std::uint32_t bits = 0;
                if (!immediate32(*e.b, e.type, bits)) return false;
                return canEmitScratch(*e.a, depth + 1);
            }
            default:
                return false;
        }
    }

    void emitScratch(x64::Reg dst, const Expr& e) {
        std::uint64_t literal = 0;
        if (negativeIntLiteral(e, literal)) {
            asm_.movRi(dst, literal, is64Bit(e.type));
            return;
        }
        const bool w = is64Bit(e.type);
        switch (e.kind) {
            case Expr::Kind::IntLit:
                if (w) asm_.movRi(dst, e.intValue, true);
                else asm_.movRi(dst, e.intValue & 0xFFFFFFFFULL, false);
                return;
            case Expr::Kind::Var:
                emitLeaf(dst, e);
                return;
            case Expr::Kind::Unary:
                emitScratch(dst, *e.a);
                if (e.op == TokenKind::Minus) asm_.negR(dst, w);
                else asm_.notR(dst, w);
                return;
            case Expr::Kind::Cast:
                if (!inlineCall_ && !w && is64Bit(e.a->type) && e.a->type != e.type &&
                    e.a->kind == Expr::Kind::Var && !e.a->indirect && !e.a->take &&
                    e.a->symbol >= 0) {
                    loadSlot(dst, e.a->symbol, e.type);
                    return;
                }
                emitScratch(dst, *e.a);
                if (w && e.a->type == Type::I32) asm_.movsxd(dst, dst);
                else if (!w && e.a->type != e.type) asm_.movRr(dst, dst, false);
                return;
            case Expr::Kind::Binary: {
                std::uint32_t bits = 0;
                immediate32(*e.b, e.type, bits);
                emitScratch(dst, *e.a);
                emitBinaryImmediateTo(dst, e.op, e.type, bits);
                return;
            }
            default:
                throw std::logic_error("non-scratch operand");
        }
    }

    void placeArg(const ArgLocation& loc, int slot, bool inRax) {
        if (loc.stackOffset >= 0) {
            if (!inRax) loadSlot(x64::Reg::RAX, slot, Type::U64);
            asm_.movStore(x64::Reg::RAX, x64::Reg::RSP, loc.stackOffset, true);
        } else if (isFloat(loc.type)) {
            if (!inRax) loadSlot(x64::Reg::RAX, slot, loc.type);
            toXmm(asm_, loc.reg, x64::Reg::RAX, loc.type);
        } else if (inRax) {
            asm_.movRr(argReg(target_, loc.reg), x64::Reg::RAX, is64Bit(loc.type));
        } else {
            loadSlot(argReg(target_, loc.reg), slot, loc.type);
        }
    }

    bool needsAggregateCall(const Expr& e) const {
        if (e.type.isAggregate()) return true;
        for (const auto& arg : e.args) {
            if (arg && arg->mode == Mode::Value && arg->type.isAggregate()) return true;
        }
        return false;
    }

    void emitCallInstruction(const Expr& e) {
        if (!e.builtin.empty()) {
            asm_.callSymbol(e.builtin);
            return;
        }
        const auto& fn = *program_.functions.at(static_cast<std::size_t>(e.symbol));
        if (fn.isExternal()) {
            const auto& library = target_ == Target::LinuxX64 ? fn.linuxLibrary : fn.windowsLibrary;
            asm_.callIat(library + '!' + fn.name);
        } else {
            asm_.callSymbol(fn.linkName());
        }
    }

    void placeAggregateArg(const ArgLocation& loc, int stagedSlot, const Type& type) {
        const std::uint32_t size = sizeOf(type);
        const std::int32_t stagedDisp = structBaseDisp(stagedSlot, type);
        switch (loc.kind) {
            case ArgKind::SysVRegAggregate:
                for (unsigned j = 0; j < loc.chunkCount && j < 2; ++j) {
                    if (loc.chunkClass[j] == abi::SysVClass::NoClass) continue;
                    const std::uint32_t bytes =
                        std::min<std::uint32_t>(8u, size - static_cast<std::uint32_t>(8u * j));
                    const std::int32_t disp = stagedDisp + static_cast<std::int32_t>(8 * j);
                    if (loc.chunkClass[j] == abi::SysVClass::Integer) {
                        emitLoadExact(argReg(target_, loc.chunkReg[j]), x64::Reg::RBP, disp,
                                      bytes, x64::Reg::R11);
                    } else if (loc.chunkClass[j] == abi::SysVClass::Sse) {
                        emitLoadExact(x64::Reg::R10, x64::Reg::RBP, disp, bytes,
                                      x64::Reg::R11);
                        toXmm(asm_, loc.chunkReg[j], x64::Reg::R10, Type::F64);
                    }
                }
                break;
            case ArgKind::SysVStackAggregate:
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, stagedDisp);
                asm_.lea(x64::Reg::R11, x64::Reg::RSP, loc.stackOffset);
                emitCopyBytes(x64::Reg::R11, x64::Reg::R10, size);
                break;
            case ArgKind::WindowsDirectAggregate:
                emitLoadExact(x64::Reg::RAX, x64::Reg::RBP, stagedDisp, size, x64::Reg::R11);
                if (loc.stackOffset >= 0) {
                    emitStoreExact(x64::Reg::RAX, x64::Reg::RSP, loc.stackOffset, size,
                                   x64::Reg::R11);
                } else {
                    asm_.movRr(argReg(target_, loc.reg), x64::Reg::RAX, true);
                }
                break;
            case ArgKind::WindowsByRefAggregate:
                asm_.lea(x64::Reg::R10, x64::Reg::RBP, stagedDisp);
                asm_.lea(x64::Reg::R11, x64::Reg::RSP, loc.byRefOffset);
                emitCopyBytes(x64::Reg::R11, x64::Reg::R10, size);
                if (loc.stackOffset >= 0) {
                    asm_.lea(x64::Reg::RAX, x64::Reg::RSP, loc.byRefOffset);
                    asm_.movStore(x64::Reg::RAX, x64::Reg::RSP, loc.stackOffset, true);
                } else {
                    asm_.lea(argReg(target_, loc.reg), x64::Reg::RSP, loc.byRefOffset);
                }
                break;
            case ArgKind::Scalar:
                break;
        }
    }

    void emitCaptureAggregateResult(const Type& retType, int resultSlot) {
        const std::uint32_t size = sizeOf(retType);
        const std::int32_t baseDisp = structBaseDisp(resultSlot, retType);
        if (needsHiddenSret(retType)) return;
        if (target_ == Target::WindowsX64) {
            emitStoreExact(x64::Reg::RAX, x64::Reg::RBP, baseDisp, size, x64::Reg::R10);
            return;
        }
        const auto cls = abi::classifySysVAggregate(retType, program_);
        unsigned integerIndex = 0;
        unsigned sseIndex = 0;
        for (std::size_t j = 0; j < cls.chunks.size(); ++j) {
            const std::uint32_t bytes =
                std::min<std::uint32_t>(8u, size - static_cast<std::uint32_t>(8u * j));
            const std::int32_t disp = baseDisp + static_cast<std::int32_t>(8 * j);
            if (cls.chunks[j] == abi::SysVClass::Integer) {
                const x64::Reg src = integerIndex++ == 0 ? x64::Reg::RAX : x64::Reg::RDX;
                emitStoreExact(src, x64::Reg::RBP, disp, bytes, x64::Reg::R10);
            } else if (cls.chunks[j] == abi::SysVClass::Sse) {
                const unsigned xmmReg = sseIndex++ == 0 ? 0u : 1u;
                fromXmm(asm_, x64::Reg::R10, xmmReg, Type::F64);
                emitStoreExact(x64::Reg::R10, x64::Reg::RBP, disp, bytes, x64::Reg::R11);
            }
        }
    }

    void placeAggregateReturn(const Type& retType, int tempSlot) {
        const std::uint32_t size = sizeOf(retType);
        const std::int32_t baseDisp = structBaseDisp(tempSlot, retType);
        if (needsHiddenSret(retType)) {
            loadSlot(x64::Reg::R11, sretSlot_, Type::U64);
            asm_.lea(x64::Reg::R10, x64::Reg::RBP, baseDisp);
            if (size != 0) emitCopyBytes(x64::Reg::R11, x64::Reg::R10, size);
            asm_.movRr(x64::Reg::RAX, x64::Reg::R11, true);
            return;
        }
        if (target_ == Target::WindowsX64) {
            emitLoadExact(x64::Reg::RAX, x64::Reg::RBP, baseDisp, size, x64::Reg::R11);
            return;
        }
        const auto cls = abi::classifySysVAggregate(retType, program_);
        unsigned integerIndex = 0;
        unsigned sseIndex = 0;
        for (std::size_t j = 0; j < cls.chunks.size(); ++j) {
            const std::uint32_t bytes =
                std::min<std::uint32_t>(8u, size - static_cast<std::uint32_t>(8u * j));
            const std::int32_t disp = baseDisp + static_cast<std::int32_t>(8 * j);
            if (cls.chunks[j] == abi::SysVClass::Integer) {
                const x64::Reg dst = integerIndex++ == 0 ? x64::Reg::RAX : x64::Reg::RDX;
                emitLoadExact(dst, x64::Reg::RBP, disp, bytes, x64::Reg::R11);
            } else if (cls.chunks[j] == abi::SysVClass::Sse) {
                const unsigned xmmReg = sseIndex++ == 0 ? 0u : 1u;
                emitLoadExact(x64::Reg::R10, x64::Reg::RBP, disp, bytes, x64::Reg::R11);
                toXmm(asm_, xmmReg, x64::Reg::R10, Type::F64);
            }
        }
    }

    void emitTypedAccess(Expr& e) {
        using x64::Reg;
        const Type& type = e.typeArgs.front();
        const auto width = sizeOf(type);
        const bool write = e.builtin == "$Buffer.Store";
        const int base = nextSlot_;
        if (!write && type.isAggregate()) reserveSlots((width + 7u) / 8u);
        const int keep = nextSlot_;
        genExpr(*e.args[0]);
        const int data = spill();
        genExpr(*e.args[1]);
        const int offset = spill();
        if (write) {
            if (type.isAggregate()) emitStructValue(*e.args[2]);
            else genExpr(*e.args[2]);
            asm_.movRr(Reg::R11, Reg::RAX, true);
        }
        loadSlot(Reg::R10, data, Type::Buffer);
        // Zero-extension makes negative i32 offsets exceed every valid length.
        loadSlot(Reg::RCX, offset, Type::I32);
        asm_.lea(Reg::RAX, Reg::RCX, static_cast<std::int32_t>(width));
        asm_.cmpRrMem(Reg::RAX, Reg::R10, -8, true);
        if (!boundsFail_) boundsFail_ = asm_.newLabel();
        maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
        asm_.jccLabel(x64::Cond::A, *boundsFail_);
        asm_.addRr(Reg::R10, Reg::RCX, true);
        if (write) {
            if (type.isAggregate()) emitCopyBytes(Reg::R10, Reg::R11, width);
            else storeField(Reg::R11, Reg::R10, 0, type);
            invalidateForCall();
        } else if (type.isAggregate()) {
            asm_.movRr(Reg::R11, Reg::R10, true);
            asm_.lea(Reg::R10, Reg::RBP, structBaseDisp(base, type));
            emitCopyBytes(Reg::R10, Reg::R11, width);
            asm_.lea(Reg::RAX, Reg::RBP, structBaseDisp(base, type));
        } else {
            loadField(Reg::RAX, Reg::R10, 0, type);
        }
        nextSlot_ = keep;
    }

    void emitAggregateCall(Expr& e) {
        const int callBase = nextSlot_;
        int delegateCodeSlot = -1;
        int delegateEnvSlot = -1;
        if (e.kind == Expr::Kind::DelegateCall) {
            emitLvalueAddress(*e.a, x64::Reg::R11);
            asm_.movLoad(x64::Reg::RAX, x64::Reg::R11, 0, true);
            delegateCodeSlot = nextSlot_;
            reserveSlots(1);
            storeSlot(x64::Reg::RAX, delegateCodeSlot);
            asm_.movLoad(x64::Reg::RAX, x64::Reg::R11, 8, true);
            delegateEnvSlot = nextSlot_;
            reserveSlots(1);
            storeSlot(x64::Reg::RAX, delegateEnvSlot);
        }
        const int base = nextSlot_;
        const Type retType = e.type;
        const bool returnsAggregate = retType.isAggregate();
        const std::uint32_t retSize = returnsAggregate ? sizeOf(retType) : 0;
        const bool hiddenSret = returnsAggregate && needsHiddenSret(retType);

        ArgLayout layout(target_, shadowSpace(), hiddenSret);
        std::vector<ArgLocation> locations;
        locations.reserve(e.args.size());
        for (const auto& arg : e.args) {
            if (arg->mode == Mode::Value && arg->type.isAggregate()) {
                locations.push_back(layout.nextAggregate(arg->type, program_));
            } else {
                locations.push_back(layout.next(arg->type, arg->mode));
            }
        }
        if (target_ == Target::WindowsX64) {
            // Windows by-reference caller copies live after all outgoing
            // positional stack slots and are created only after argument evaluation.
            for (auto& loc : locations) {
                if (loc.kind == ArgKind::WindowsByRefAggregate) {
                    loc.byRefOffset = layout.reserve(roundUpSize8(sizeOf(loc.type)));
                }
            }
        }
        maxOutgoing_ = std::max(maxOutgoing_, layout.outgoing);

        int resultSlot = -1;
        int resultSlots = 0;
        if (returnsAggregate) {
            resultSlots = std::max(1, static_cast<int>((retSize + 7u) / 8u));
            resultSlot = nextSlot_;
            reserveSlots(resultSlots);
        }
        int receiverTempSlot = -1;
        if (e.rvalueReceiver && !e.args.empty() && e.args[0]) {
            const Type& recvType = e.args[0]->type;
            const std::uint32_t recvBytes = recvType.isAggregate() ? sizeOf(recvType) : 4u;
            receiverTempSlot = nextSlot_;
            reserveSlots(std::max(1, static_cast<int>((recvBytes + 7u) / 8u)));
        }

        struct StagedArg {
            int slot = -1;
        };
        std::vector<StagedArg> staged(e.args.size());
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Expr& arg = *e.args[i];
            int slots = 1;
            if (arg.mode == Mode::Value && arg.type.isAggregate()) {
                slots = std::max(1, static_cast<int>((sizeOf(arg.type) + 7u) / 8u));
            }
            staged[i] = {nextSlot_};
            reserveSlots(slots);
        }
        const int argBlockEnd = nextSlot_;
        const auto ownerBase = owners_.size();

        for (std::size_t i = 0; i < e.args.size(); ++i) {
            Expr& arg = *e.args[i];
            nextSlot_ = argBlockEnd;
            if (i == 0 && e.rvalueReceiver && receiverTempSlot >= 0) {
                const Type& recvType = arg.type;
                if (recvType.isAggregate()) {
                    emitStructValue(arg);
                    asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
                    asm_.lea(x64::Reg::R10, x64::Reg::RBP, structBaseDisp(receiverTempSlot, recvType));
                    emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(recvType));
                    asm_.lea(x64::Reg::RAX, x64::Reg::RBP, structBaseDisp(receiverTempSlot, recvType));
                } else {
                    genExpr(arg);
                    storeSlotTyped(x64::Reg::RAX, receiverTempSlot, recvType);
                    asm_.lea(x64::Reg::RAX, x64::Reg::RBP, slotDisp(receiverTempSlot));
                }
                storeSlot(x64::Reg::RAX, staged[i].slot);
                nextSlot_ = argBlockEnd;
                maxSlots_ = std::max(maxSlots_, nextSlot_);
                continue;
            }
            if (e.kind == Expr::Kind::DelegateCall && i == 0) {
                loadSlot(x64::Reg::RAX, delegateEnvSlot, Type::U64);
                storeSlot(x64::Reg::RAX, staged[i].slot);
                maxSlots_ = std::max(maxSlots_, nextSlot_);
                continue;
            }
            if (arg.mode == Mode::Value && arg.type.isAggregate()) {
                emitStructValue(arg);
                asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
                asm_.lea(x64::Reg::R10, x64::Reg::RBP,
                         structBaseDisp(staged[i].slot, arg.type));
                emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(arg.type));
                if (arg.mode == Mode::Value && program_.isMove(arg.type)) {
                    addOwner(staged[i].slot, arg.type);
                }
            } else {
                if (arg.mode != Mode::Value && arg.type != Type::Buffer) {
                    emitLvalueAddress(arg, x64::Reg::RAX);
                } else {
                    genExpr(arg);
                }
                storeSlot(x64::Reg::RAX, staged[i].slot);
                if (arg.mode == Mode::Value && program_.isMove(arg.type)) {
                    addOwner(staged[i].slot, arg.type);
                }
            }
            maxSlots_ = std::max(maxSlots_, nextSlot_);
        }
        nextSlot_ = argBlockEnd;

        if (hiddenSret) {
            asm_.lea(argReg(target_, 0), x64::Reg::RBP, structBaseDisp(resultSlot, retType));
        }
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            if (e.args[i]->mode == Mode::Value && e.args[i]->type.isAggregate()) {
                placeAggregateArg(locations[i], staged[i].slot, e.args[i]->type);
            } else {
                placeArg(locations[i], staged[i].slot, false);
            }
        }
        if (e.kind == Expr::Kind::DelegateCall) {
            loadSlot(x64::Reg::R10, delegateCodeSlot, Type::U64);
            asm_.callReg(x64::Reg::R10);
        } else {
            emitCallInstruction(e);
        }
        owners_.resize(ownerBase);

        if (returnsAggregate) {
            emitCaptureAggregateResult(retType, resultSlot);
            nextSlot_ = resultSlot + resultSlots;
            maxSlots_ = std::max(maxSlots_, nextSlot_);
            asm_.lea(x64::Reg::RAX, x64::Reg::RBP, structBaseDisp(resultSlot, retType));
        } else {
            if (isFloat(e.type)) fromXmm(asm_, x64::Reg::RAX, 0, e.type);
            nextSlot_ = e.kind == Expr::Kind::DelegateCall ? callBase : base;
        }
        if (e.builtin != "$Buffer.New" && e.builtin != "$Buffer.NewUninitialized") {
            invalidateForCall();
        }
    }

    static bool isImmediateBinary(TokenKind op) {
        switch (op) {
            case TokenKind::Plus:
            case TokenKind::Minus:
            case TokenKind::Star:
            case TokenKind::Amp:
            case TokenKind::Pipe:
            case TokenKind::Caret:
            case TokenKind::LtLt:
            case TokenKind::GtGt:
            case TokenKind::EqEq:
            case TokenKind::BangEq:
            case TokenKind::Lt:
            case TokenKind::Le:
            case TokenKind::Gt:
            case TokenKind::Ge:
                return true;
            default:
                return false;
        }
    }

    static bool immediate32(const Expr& e, Type t, std::uint32_t& bits) {
        if (!isInteger(t)) return false;
        if (e.kind == Expr::Kind::IntLit) {
            if (e.intOverflow) return false;
            if (is64Bit(t)) {
                if (e.intValue > 0x7FFFFFFFULL) return false;
            } else if (e.intValue > 0xFFFFFFFFULL) {
                return false;
            }
            bits = static_cast<std::uint32_t>(e.intValue);
            return true;
        }
        std::uint64_t full = 0;
        if (e.type != t || !negativeIntLiteral(e, full)) return false;
        const auto low = static_cast<std::uint32_t>(full);
        if (is64Bit(t)) {
            const std::uint64_t extended =
                static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(low)));
            if (extended != full) return false;
        }
        bits = low;
        return true;
    }

    bool immediate32Value(const Expr& e, Type t, std::uint32_t& bits, bool varsSafe = true) const {
        if (immediate32(e, t, bits)) return true;
        if (!isInteger(t) || e.type != t) return false;
        std::uint64_t exact = 0;
        if (!exactInteger(e, exact, varsSafe)) return false;
        if (is64Bit(t)) {
            const auto signedValue = static_cast<std::int64_t>(exact);
            if (signedValue < std::numeric_limits<std::int32_t>::min() ||
                signedValue > std::numeric_limits<std::int32_t>::max()) {
                return false;
            }
        }
        bits = static_cast<std::uint32_t>(exact);
        return true;
    }

    static bool directIntegerLocal(const Expr& e, int& slot) {
        if (e.kind != Expr::Kind::Var || e.indirect || e.take || e.symbol < 0 ||
            e.mode != Mode::Value || !isInteger(e.type)) {
            return false;
        }
        slot = e.symbol;
        return true;
    }

    static bool exprAssignsSlot(const Expr& e, int slot) {
        if (e.kind == Expr::Kind::Assign && e.a &&
            ((e.a->kind == Expr::Kind::Var && e.a->symbol == slot) || e.a->indirect)) {
            return true;
        }
        if (e.a && exprAssignsSlot(*e.a, slot)) return true;
        if (e.b && exprAssignsSlot(*e.b, slot)) return true;
        if (e.c && exprAssignsSlot(*e.c, slot)) return true;
        for (const auto& arg : e.args) {
            if (arg && exprAssignsSlot(*arg, slot)) return true;
        }
        for (const auto& arm : e.matchArms) {
            if (arm.guard && exprAssignsSlot(*arm.guard, slot)) return true;
            if (arm.body && exprAssignsSlot(*arm.body, slot)) return true;
        }
        return false;
    }

    bool exprClobbersRcx(const Expr& e) const {
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::StringLit:
            case Expr::Kind::EnumValue:
                return false;
            case Expr::Kind::Var:
                return e.type.isAggregate() || e.take;
            case Expr::Kind::EnumConstruct:
            case Expr::Kind::Try:
            case Expr::Kind::Match:
                return true;
            case Expr::Kind::Unary:
                return !e.a || exprClobbersRcx(*e.a);
            case Expr::Kind::Cast:
                if (isFloat(e.type) || isFloat(e.a->type)) return true;
                return exprClobbersRcx(*e.a);
            case Expr::Kind::Binary: {
                if (e.type == Type::Bool || e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe ||
                    !e.a || !e.b) {
                    return true;
                }
                const Type operandType = e.a->type != Type::Error ? e.a->type : e.b->type;
                if (!isInteger(operandType)) return true;
                if (isImmediateBinary(e.op)) {
                    std::uint32_t bits = 0;
                    if (immediate32Value(*e.b, operandType, bits, !mayMutateState(*e.a))) {
                        return exprClobbersRcx(*e.a);
                    }
                }
                return true;
            }
            default:
                return true;
        }
    }

    static x64::Cond comparisonCond(TokenKind op, bool sgn) {
        switch (op) {
            case TokenKind::EqEq: return x64::Cond::E;
            case TokenKind::BangEq: return x64::Cond::NE;
            case TokenKind::Lt: return sgn ? x64::Cond::L : x64::Cond::B;
            case TokenKind::Le: return sgn ? x64::Cond::LE : x64::Cond::BE;
            case TokenKind::Gt: return sgn ? x64::Cond::G : x64::Cond::A;
            case TokenKind::Ge: return sgn ? x64::Cond::GE : x64::Cond::AE;
            default: return x64::Cond::E;
        }
    }

    static x64::Cond inverseCond(x64::Cond c) {
        switch (c) {
            case x64::Cond::E: return x64::Cond::NE;
            case x64::Cond::NE: return x64::Cond::E;
            case x64::Cond::L: return x64::Cond::GE;
            case x64::Cond::LE: return x64::Cond::G;
            case x64::Cond::G: return x64::Cond::LE;
            case x64::Cond::GE: return x64::Cond::L;
            case x64::Cond::B: return x64::Cond::AE;
            case x64::Cond::BE: return x64::Cond::A;
            case x64::Cond::A: return x64::Cond::BE;
            case x64::Cond::AE: return x64::Cond::B;
        }
        return x64::Cond::NE;
    }

    void emitBinaryImmediateTo(x64::Reg dst, TokenKind op, Type operandType, std::uint32_t bits) {
        const bool w = is64Bit(operandType);
        const bool sgn = isSigned(operandType);
        const auto imm = static_cast<std::int32_t>(bits);
        switch (op) {
            case TokenKind::Plus: asm_.addImm(dst, imm, w); return;
            case TokenKind::Minus: asm_.subImm(dst, imm, w); return;
            case TokenKind::Star: {
                if (bits == 0) {
                    asm_.xorRr(dst, dst, w);
                    return;
                }
                if (imm == 1) return;
                if (imm == -1) {
                    asm_.negR(dst, w);
                    return;
                }
                const bool power = w ? (imm > 0 && (bits & (bits - 1)) == 0)
                                     : ((bits & (bits - 1)) == 0);
                if (power) {
                    asm_.shiftImm(x64::ShiftOp::Shl, dst,
                                  static_cast<std::uint8_t>(std::countr_zero(bits)), w);
                    return;
                }
                asm_.imulImm(dst, dst, imm, w);
                return;
            }
            case TokenKind::Amp: asm_.andImm(dst, imm, w); return;
            case TokenKind::Pipe: asm_.orImm(dst, imm, w); return;
            case TokenKind::Caret: asm_.xorImm(dst, imm, w); return;
            case TokenKind::LtLt: asm_.shiftImm(x64::ShiftOp::Shl, dst, bits & 0xFF, w); return;
            case TokenKind::GtGt:
                asm_.shiftImm(sgn ? x64::ShiftOp::Sar : x64::ShiftOp::Shr, dst, bits & 0xFF, w);
                return;
            default:
                break;
        }
        if (dst != x64::Reg::RAX) return;
        asm_.cmpImm(x64::Reg::RAX, imm, w);
        asm_.setccAl(comparisonCond(op, sgn));
    }

    void emitBinaryImmediate(TokenKind op, Type operandType, std::uint32_t bits) {
        emitBinaryImmediateTo(x64::Reg::RAX, op, operandType, bits);
    }

    void emitBinaryOpReg(TokenKind op, Type operandType, x64::Reg dst, x64::Reg rhs) {
        const bool w = is64Bit(operandType);
        const bool sgn = isSigned(operandType);
        switch (op) {
            case TokenKind::Plus: asm_.addRr(dst, rhs, w); return;
            case TokenKind::Minus: asm_.subRr(dst, rhs, w); return;
            case TokenKind::Star: asm_.imulRr(dst, rhs, w); return;
            case TokenKind::Amp: asm_.andRr(dst, rhs, w); return;
            case TokenKind::Pipe: asm_.orRr(dst, rhs, w); return;
            case TokenKind::Caret: asm_.xorRr(dst, rhs, w); return;
            case TokenKind::LtLt:
                if (rhs == x64::Reg::RCX) asm_.shiftCl(x64::ShiftOp::Shl, dst, w);
                return;
            case TokenKind::GtGt:
                if (rhs == x64::Reg::RCX) {
                    asm_.shiftCl(sgn ? x64::ShiftOp::Sar : x64::ShiftOp::Shr, dst, w);
                }
                return;
            default: return;
        }
    }

    static bool powerOfTwo(std::uint64_t value, Type t, int& shift) {
        if (value == 0) return false;
        if (t == Type::I32 || t == Type::U32) {
            if (value > 0x80000000ULL) return false;
        }
        if ((value & (value - 1)) != 0) return false;
        shift = std::countr_zero(value);
        return true;
    }

    void emitDivModPowerOfTwo(TokenKind op, Type t, int shift) {
        const bool w = is64Bit(t);
        const bool sgn = isSigned(t);
        if (shift == 0) {
            if (op == TokenKind::Percent) asm_.movRi(x64::Reg::RAX, 0, false);
            return;
        }
        if (!sgn) {
            if (op == TokenKind::Slash) {
                asm_.shiftImm(x64::ShiftOp::Shr, x64::Reg::RAX, static_cast<std::uint8_t>(shift), w);
            } else {
                const std::uint64_t mask = (std::uint64_t{1} << shift) - 1;
                if (w && mask > 0x7FFFFFFFULL) {
                    asm_.movRi(x64::Reg::R10, mask, true);
                    asm_.andRr(x64::Reg::RAX, x64::Reg::R10, true);
                } else {
                    asm_.andImm(x64::Reg::RAX, static_cast<std::int32_t>(mask), w);
                }
            }
            return;
        }
        if (op == TokenKind::Percent) asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
        if (w) asm_.cqo(); else asm_.cdq();
        const std::uint64_t mask = (std::uint64_t{1} << shift) - 1;
        if (w) {
            if (mask > 0x7FFFFFFFULL) {
                asm_.movRi(x64::Reg::R10, mask, true);
                asm_.andRr(x64::Reg::RDX, x64::Reg::R10, true);
            } else {
                asm_.andImm(x64::Reg::RDX, static_cast<std::int32_t>(mask), true);
            }
        } else {
            asm_.andImm(x64::Reg::RDX, static_cast<std::int32_t>(mask), false);
        }
        asm_.addRr(x64::Reg::RAX, x64::Reg::RDX, w);
        asm_.shiftImm(x64::ShiftOp::Sar, x64::Reg::RAX, static_cast<std::uint8_t>(shift), w);
        if (op == TokenKind::Percent) {
            asm_.shiftImm(x64::ShiftOp::Shl, x64::Reg::RAX, static_cast<std::uint8_t>(shift), w);
            asm_.subRr(x64::Reg::RCX, x64::Reg::RAX, w);
            asm_.movRr(x64::Reg::RAX, x64::Reg::RCX, w);
        }
    }

    static bool magic32Divisor(std::uint64_t value, Type t, std::uint32_t& magic,
                               int& shift) {
        if (t != Type::I32 && t != Type::U32) return false;
        if (value < 2 || value > 0x7FFFFFFFULL) return false;
        const auto divisor = static_cast<std::uint32_t>(value);
        if ((divisor & (divisor - 1)) == 0) return false;
        shift = std::bit_width(divisor - 1);
        const std::uint64_t m = (std::uint64_t{1} << (32 + shift)) / divisor + 1;
        const std::uint64_t reduced = m - (std::uint64_t{1} << 32);
        if (reduced > 0xFFFFFFFFULL) return false;
        magic = static_cast<std::uint32_t>(reduced);
        return true;
    }

    struct Magic64Info {
        enum class Kind { Signed, UnsignedAdd, UnsignedMul };
        Kind kind = Kind::UnsignedAdd;
        std::uint64_t magic = 0;
        int shift = 0;
        int preShift = 0;
    };

    static bool magic64Signed(std::uint64_t d, std::uint64_t& magic, int& shift) {
        for (int s = 0; s < 63; ++s) {
            if ((std::uint64_t{1} << s) >= d) break;
            std::uint64_t rem = std::uint64_t{1} << s;
            std::uint64_t q = 0;
            for (int i = 0; i < 64; ++i) {
                rem <<= 1;
                q <<= 1;
                if (rem >= d) {
                    rem -= d;
                    q |= 1;
                }
            }
            if (rem == 0 || q == UINT64_MAX) continue;
            const std::uint64_t err = d - rem;
            if (err <= (std::uint64_t{1} << (s + 1))) {
                magic = q + 1;
                shift = s;
                return true;
            }
        }
        return false;
    }

    static bool magic64UnsignedMul(std::uint64_t odd, int preShift,
                                   std::uint64_t& magic, int& shift) {
        for (int s = 0; s < 63; ++s) {
            if ((std::uint64_t{1} << s) >= odd) break;
            std::uint64_t rem = std::uint64_t{1} << s;
            std::uint64_t q = 0;
            for (int i = 0; i < 64; ++i) {
                rem <<= 1;
                q <<= 1;
                if (rem >= odd) {
                    rem -= odd;
                    q |= 1;
                }
            }
            if (rem == 0 || q == UINT64_MAX) continue;
            const std::uint64_t err = odd - rem;
            if (static_cast<int>(std::bit_width(err)) <= s + preShift) {
                magic = q + 1;
                shift = s;
                return true;
            }
        }
        return false;
    }

    static bool magic64Divisor(std::uint64_t value, Type t, Magic64Info& info) {
        if (t != Type::I64 && t != Type::U64) return false;
        if (value < 2 || value > 0x7FFFFFFFFFFFFFFFULL) return false;
        if ((value & (value - 1)) == 0) return false;
        if (t == Type::I64) {
            Magic64Info result;
            result.kind = Magic64Info::Kind::Signed;
            if (!magic64Signed(value, result.magic, result.shift)) return false;
            info = result;
            return true;
        }
        const int preShift = static_cast<int>(std::countr_zero(value));
        const std::uint64_t odd = value >> preShift;
        Magic64Info result;
        if (magic64UnsignedMul(odd, preShift, result.magic, result.shift)) {
            result.kind = Magic64Info::Kind::UnsignedMul;
            result.preShift = preShift;
            info = result;
            return true;
        }
        result = Magic64Info{};
        result.kind = Magic64Info::Kind::UnsignedAdd;
        result.shift = static_cast<int>(std::bit_width(value - 1));
        const std::uint64_t a = std::uint64_t{1} << result.shift;
        std::uint64_t rem = a - value;
        if (rem >= value) return false;
        std::uint64_t q = 0;
        for (int i = 0; i < 64; ++i) {
            rem <<= 1;
            q <<= 1;
            if (rem >= value) {
                rem -= value;
                q |= 1;
            }
        }
        if (q == UINT64_MAX) return false;
        result.magic = q + 1;
        info = result;
        return true;
    }

    void emitDivModMagic64(TokenKind op, Type t, const Magic64Info& info,
                           std::uint64_t divisor) {
        const bool percent = op == TokenKind::Percent;
        if (info.kind == Magic64Info::Kind::Signed) {
            asm_.movRr(x64::Reg::R8, x64::Reg::RAX, true);
            asm_.shiftImm(x64::ShiftOp::Sar, x64::Reg::R8, 63, true);
            if (percent) asm_.movRr(x64::Reg::R9, x64::Reg::RAX, true);
            asm_.movRi(x64::Reg::R11, info.magic, true);
            asm_.mulR(x64::Reg::R11, true);
            asm_.andRr(x64::Reg::R11, x64::Reg::R8, true);
            asm_.subRr(x64::Reg::RDX, x64::Reg::R11, true);
            if (info.shift > 0) {
                asm_.shiftImm(x64::ShiftOp::Sar, x64::Reg::RDX,
                              static_cast<std::uint8_t>(info.shift), true);
            }
            if (percent) {
                asm_.subRr(x64::Reg::RDX, x64::Reg::R8, true);
                emitConstantMultiply(x64::Reg::RDX, t, divisor);
                asm_.subRr(x64::Reg::R9, x64::Reg::RDX, true);
                asm_.movRr(x64::Reg::RAX, x64::Reg::R9, true);
            } else {
                asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, true);
                asm_.subRr(x64::Reg::RAX, x64::Reg::R8, true);
            }
            return;
        }
        if (info.kind == Magic64Info::Kind::UnsignedMul) {
            if (percent) asm_.movRr(x64::Reg::R9, x64::Reg::RAX, true);
            if (info.preShift > 0) {
                asm_.shiftImm(x64::ShiftOp::Shr, x64::Reg::RAX,
                              static_cast<std::uint8_t>(info.preShift), true);
            }
            asm_.movRi(x64::Reg::R11, info.magic, true);
            asm_.mulR(x64::Reg::R11, true);
            if (info.shift > 0) {
                asm_.shiftImm(x64::ShiftOp::Shr, x64::Reg::RDX,
                              static_cast<std::uint8_t>(info.shift), true);
            }
            if (percent) {
                emitConstantMultiply(x64::Reg::RDX, t, divisor);
                asm_.subRr(x64::Reg::R9, x64::Reg::RDX, true);
                asm_.movRr(x64::Reg::RAX, x64::Reg::R9, true);
            } else {
                asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, true);
            }
            return;
        }
        asm_.movRr(x64::Reg::R8, x64::Reg::RAX, true);
        asm_.movRi(x64::Reg::R11, info.magic, true);
        asm_.mulR(x64::Reg::R11, true);
        asm_.xorRr(x64::Reg::RCX, x64::Reg::RCX, true);
        asm_.addRr(x64::Reg::RDX, x64::Reg::R8, true);
        asm_.adcRr(x64::Reg::RCX, x64::Reg::RCX, true);
        asm_.shrdImm(x64::Reg::RDX, x64::Reg::RCX, static_cast<std::uint8_t>(info.shift));
        if (percent) {
            asm_.movRr(x64::Reg::RCX, x64::Reg::RDX, true);
            emitConstantMultiply(x64::Reg::RCX, t, divisor);
            asm_.subRr(x64::Reg::R8, x64::Reg::RCX, true);
            asm_.movRr(x64::Reg::RAX, x64::Reg::R8, true);
        } else {
            asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, true);
        }
    }

    void emitDivModMagic(TokenKind op, Type t, std::uint32_t magic, int shift,
                         std::uint32_t divisor) {
        if (t == Type::U32) {
            asm_.movRr(x64::Reg::R10, x64::Reg::RAX, false);
            asm_.movRi(x64::Reg::R11, magic, false);
            asm_.mulR(x64::Reg::R11, false);
            asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, true);
            asm_.addRr(x64::Reg::RAX, x64::Reg::R10, true);
            asm_.shiftImm(x64::ShiftOp::Shr, x64::Reg::RAX, static_cast<std::uint8_t>(shift), true);
            if (op == TokenKind::Percent) {
                asm_.imulImm(x64::Reg::RAX, x64::Reg::RAX, static_cast<std::int32_t>(divisor), false);
                asm_.subRr(x64::Reg::R10, x64::Reg::RAX, false);
                asm_.movRr(x64::Reg::RAX, x64::Reg::R10, false);
            }
            return;
        }
        asm_.movRr(x64::Reg::R9, x64::Reg::RAX, false);
        asm_.shiftImm(x64::ShiftOp::Sar, x64::Reg::R9, 31, false);
        asm_.xorRr(x64::Reg::RAX, x64::Reg::R9, false);
        asm_.subRr(x64::Reg::RAX, x64::Reg::R9, false);
        asm_.movRr(x64::Reg::R8, x64::Reg::RAX, false);
        asm_.movRi(x64::Reg::R11, magic, false);
        asm_.mulR(x64::Reg::R11, false);
        asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, true);
        asm_.addRr(x64::Reg::RAX, x64::Reg::R8, true);
        asm_.shiftImm(x64::ShiftOp::Shr, x64::Reg::RAX, static_cast<std::uint8_t>(shift), true);
        if (op == TokenKind::Percent) {
            asm_.imulImm(x64::Reg::RAX, x64::Reg::RAX, static_cast<std::int32_t>(divisor), false);
            asm_.subRr(x64::Reg::R8, x64::Reg::RAX, false);
            asm_.movRr(x64::Reg::RAX, x64::Reg::R8, false);
        }
        asm_.xorRr(x64::Reg::RAX, x64::Reg::R9, false);
        asm_.subRr(x64::Reg::RAX, x64::Reg::R9, false);
    }

    void emitConstantMultiply(x64::Reg reg, Type t, std::uint64_t bits) {
        const bool w = is64Bit(t);
        bits = maskInteger(bits, t);
        if (bits != 0 && (bits & (bits - 1)) == 0) {
            const unsigned shift = static_cast<unsigned>(std::countr_zero(bits));
            if (shift < (w ? 64u : 32u)) {
                if (shift != 0) asm_.shiftImm(x64::ShiftOp::Shl, reg, static_cast<std::uint8_t>(shift), w);
                return;
            }
        }
        if (!w) {
            asm_.imulImm(reg, reg, static_cast<std::int32_t>(bits), false);
            return;
        }
        const auto signedBits = static_cast<std::int64_t>(bits);
        if (signedBits >= std::numeric_limits<std::int32_t>::min() &&
            signedBits <= std::numeric_limits<std::int32_t>::max()) {
            asm_.imulImm(reg, reg, static_cast<std::int32_t>(bits), true);
        } else {
            asm_.movRi(x64::Reg::R10, bits, true);
            asm_.imulRr(reg, x64::Reg::R10, true);
        }
    }

    bool directDivisorBits(const Expr& divisor, Type t, std::uint64_t& bits) const {
        if (!isInteger(divisor.type) || divisor.type != t) return false;
        std::uint64_t exact = 0;
        if (!exactInteger(divisor, exact, false)) return false;
        bits = maskInteger(exact, t);
        return bits != 0;
    }

    bool directDivModInfo(const Expr& e, TokenKind op, int& operandSlot,
                          std::uint64_t& divisor) const {
        if (e.kind != Expr::Kind::Binary || e.op != op || !e.a || !e.b) return false;
        if (!isInteger(e.type) || !directIntegerLocal(*e.a, operandSlot) ||
            e.a->type != e.type) {
            return false;
        }
        return directDivisorBits(*e.b, e.type, divisor);
    }

    bool lookupQuotient(int operandSlot, Type t, std::uint64_t divisor,
                        QuotientEntry& entry) const {
        if (!stateEnabled() || inlineCall_) return false;
        for (const auto& candidate : quotientCache_) {
            if (candidate.operandSlot == operandSlot && candidate.type == t &&
                candidate.divisor == divisor) {
                entry = candidate;
                return true;
            }
        }
        return false;
    }

    void recordQuotient(int quotientSlot, int operandSlot, Type t, std::uint64_t divisor) {
        if (!stateEnabled() || inlineCall_ || quotientSlot < 0 || operandSlot < 0 ||
            quotientSlot == operandSlot || !isInteger(t) ||
            bindingSlots_.contains(quotientSlot) || bindingSlots_.contains(operandSlot)) {
            return;
        }
        divisor = maskInteger(divisor, t);
        quotientCache_.erase(
            std::remove_if(quotientCache_.begin(), quotientCache_.end(),
                           [&](const QuotientEntry& entry) {
                               return entry.operandSlot == operandSlot && entry.type == t &&
                                      entry.divisor == divisor;
                           }),
            quotientCache_.end());
        quotientCache_.push_back({operandSlot, t, divisor, quotientSlot});
    }

    void emitCachedRemainder(int quotientSlot, int operandSlot, Type t,
                             std::uint64_t divisor) {
        loadSlot(x64::Reg::RAX, operandSlot, t);
        loadSlot(x64::Reg::RCX, quotientSlot, t);
        emitConstantMultiply(x64::Reg::RCX, t, divisor);
        asm_.subRr(x64::Reg::RAX, x64::Reg::RCX, is64Bit(t));
    }

    static bool samePureExpr(const Expr& a, const Expr& b) {
        if (a.kind != b.kind || a.type != b.type || a.op != b.op) return false;
        switch (a.kind) {
            case Expr::Kind::IntLit:
                return !a.intOverflow && !b.intOverflow && a.intValue == b.intValue;
            case Expr::Kind::EnumValue:
                return a.enumId == b.enumId && a.discriminant == b.discriminant;
            case Expr::Kind::EnumConstruct:
            case Expr::Kind::Match:
                return false;
            case Expr::Kind::Var:
                return !a.indirect && !b.indirect && !a.take && !b.take &&
                       a.mode == Mode::Value && b.mode == Mode::Value &&
                       a.symbol >= 0 && a.symbol == b.symbol;
            case Expr::Kind::Unary:
            case Expr::Kind::Cast:
                return a.a && b.a && samePureExpr(*a.a, *b.a);
            case Expr::Kind::Binary:
                return a.a && a.b && b.a && b.b &&
                       samePureExpr(*a.a, *b.a) && samePureExpr(*a.b, *b.b);
            default:
                return false;
        }
    }

    bool tryEmitFusedDivMod(Expr& e, TokenKind& operation, Type operandType) {
        if (inlineCall_ || !isInteger(operandType) || !e.a || !e.b) return false;
        const TokenKind outer = e.op;
        if (outer != TokenKind::Plus && outer != TokenKind::Minus &&
            outer != TokenKind::Star && outer != TokenKind::Amp &&
            outer != TokenKind::Pipe && outer != TokenKind::Caret &&
            outer != TokenKind::LtLt && outer != TokenKind::GtGt) {
            return false;
        }
        const auto isDiv = [](const Expr& x) {
            return x.kind == Expr::Kind::Binary && (x.op == TokenKind::Slash || x.op == TokenKind::Percent) &&
                   x.a && x.b;
        };
        if (!isDiv(*e.a) || !isDiv(*e.b) || e.a->op == e.b->op || e.a->type != operandType ||
            e.b->type != operandType) {
            return false;
        }
        Expr* slash = e.a->op == TokenKind::Slash ? e.a.get() : e.b.get();
        Expr* mod = e.a->op == TokenKind::Percent ? e.a.get() : e.b.get();
        if (slash->type != operandType || mod->type != operandType ||
            slash->a->type != operandType || mod->a->type != operandType) {
            return false;
        }
        if (!isPure(*slash->a) || !samePureExpr(*slash->a, *mod->a)) return false;
        std::uint64_t slashDiv = 0;
        std::uint64_t modDiv = 0;
        if (!directDivisorBits(*slash->b, operandType, slashDiv) ||
            !directDivisorBits(*mod->b, operandType, modDiv) || slashDiv != modDiv) {
            return false;
        }
        const bool qOnLeft = e.a.get() == slash;
        int operandSlot = -1;
        int reloadSlot = -1;
        if (directIntegerLocal(*slash->a, operandSlot)) {
            loadSlot(x64::Reg::RAX, operandSlot, operandType);
            reloadSlot = operandSlot;
        } else {
            genExpr(*slash->a);
            reloadSlot = spill();
        }
        int shift = 0;
        std::uint32_t magic = 0;
        int magicShift = 0;
        Magic64Info magic64;
        const bool w = is64Bit(operandType);
        const bool optimizable = !isSigned(operandType) ||
                                 signedIntegerBits(slashDiv, operandType) > 0;
        if (optimizable && powerOfTwo(slashDiv, operandType, shift)) {
            emitDivModPowerOfTwo(TokenKind::Slash, operandType, shift);
        } else if (optimizable && magic32Divisor(slashDiv, operandType, magic, magicShift)) {
            emitDivModMagic(TokenKind::Slash, operandType, magic, magicShift,
                            static_cast<std::uint32_t>(slashDiv));
        } else if (optimizable && magic64Divisor(slashDiv, operandType, magic64)) {
            emitDivModMagic64(TokenKind::Slash, operandType, magic64, slashDiv);
        } else {
            asm_.movRi(x64::Reg::RCX, slashDiv, w);
            if (isSigned(operandType)) {
                if (w) asm_.cqo(); else asm_.cdq();
                asm_.idivR(x64::Reg::RCX, w);
            } else {
                asm_.xorRr(x64::Reg::RDX, x64::Reg::RDX, w);
                asm_.divR(x64::Reg::RCX, w);
            }
        }
        if (qOnLeft) {
            asm_.movRr(x64::Reg::RDX, x64::Reg::RAX, w);
            emitConstantMultiply(x64::Reg::RDX, operandType, slashDiv);
            loadSlot(x64::Reg::RCX, reloadSlot, operandType);
            asm_.subRr(x64::Reg::RCX, x64::Reg::RDX, w);
        } else {
            asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
            asm_.movRr(x64::Reg::RDX, x64::Reg::RCX, w);
            emitConstantMultiply(x64::Reg::RDX, operandType, slashDiv);
            loadSlot(x64::Reg::RAX, reloadSlot, operandType);
            asm_.subRr(x64::Reg::RAX, x64::Reg::RDX, w);
        }
        operation = outer;
        return true;
    }

    bool emitInlineBufferAccess(Expr& e, bool write, bool word) {
        if (e.args.size() != (write ? 3u : 2u)) return false;
        const Expr& base = *e.args[0];
        if (base.kind != Expr::Kind::Var || base.type != Type::Buffer || base.take) return false;
        Expr& index = *e.args[1];
        const bool optimize = stateEnabled();
        std::optional<std::int64_t> indexMax;
        std::optional<std::int64_t> knownLen;
        if (optimize) {
            indexMax = boundOf(index);
            if (const auto it = knownLength_.find(base.symbol); it != knownLength_.end()) {
                knownLen = it->second;
            }
        }
        const bool cacheableIndex = optimize && index.kind == Expr::Kind::Var && !index.indirect &&
                                    !index.take && isInteger(index.type) && index.symbol >= 0;
        const int indexKey = cacheableIndex ? index.symbol : -1;
        const auto epoch = checkEpoch_;
        if (write && !isLeaf(*e.args[2])) {
            Expr& indexExpr = index;
            int indexSlot = -1;
            if (directIntegerLocal(indexExpr, indexSlot) && !inlineCall_ &&
                !mayMutateState(*e.args[2])) {
                genExpr(*e.args[2]);
                asm_.movRr(x64::Reg::RDX, x64::Reg::RAX, false);
                loadSlot(x64::Reg::R11, indexSlot, Type::I32);
            } else {
                genExpr(index);
                const int spillSlot = spill();
                genExpr(*e.args[2]);
                asm_.movRr(x64::Reg::RDX, x64::Reg::RAX, false);
                loadSlot(x64::Reg::R11, spillSlot, Type::I32);
            }
        } else {
            if (isLeaf(index) && !is64Bit(index.type)) {
                emitLeaf(x64::Reg::R11, index);
            } else {
                genExpr(index);
                asm_.movRr(x64::Reg::R11, x64::Reg::RAX, false);
            }
            if (write) emitLeaf(x64::Reg::RDX, *e.args[2]);
        }
        const auto reg = slotRegister(base.symbol);
        const auto buffer = reg ? *reg : x64::Reg::R10;
        if (!reg) loadSlot(buffer, base.symbol, Type::Buffer);
        const int width = word ? 4 : 1;
        const bool proofValid = optimize && epoch == checkEpoch_;
        bool skipCheck = false;
        if (proofValid && cacheableIndex) {
            if (const auto* entry = findChecked(base.symbol, indexKey); entry && entry->maxWidth >= width) {
                skipCheck = true;
            }
        }
        if (proofValid && knownLen && *knownLen >= width && indexMax && *indexMax <= *knownLen - width) {
            skipCheck = true;
        }
        if (proofValid && relativeAccessSafe(index, base.symbol, width)) {
            skipCheck = true;
        }
        if (!skipCheck) {
            if (proofValid && knownLen && *knownLen >= width) {
                const auto limit = static_cast<std::int32_t>(*knownLen - width);
                asm_.cmpImm(x64::Reg::R11, limit, false);
            } else {
                asm_.lea(x64::Reg::RAX, x64::Reg::R11, width);
                asm_.cmpRrMem(x64::Reg::RAX, buffer, -8, true);
            }
            if (!boundsFail_) boundsFail_ = asm_.newLabel();
            asm_.jccLabel(x64::Cond::A, *boundsFail_);
            if (proofValid && cacheableIndex) {
                recordChecked(base.symbol, indexKey, width);
            }
        }
        if (write) {
            if (word) asm_.movStoreIndexed(x64::Reg::RDX, buffer, x64::Reg::R11, 0, false);
            else asm_.movStore8Indexed(x64::Reg::RDX, buffer, x64::Reg::R11, 0);
        } else {
            if (word) asm_.movLoadIndexed(x64::Reg::RAX, buffer, x64::Reg::R11, 0, false);
            else asm_.movLoad8Indexed(x64::Reg::RAX, buffer, x64::Reg::R11, 0);
        }
        maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
        return true;
    }

    static std::uint64_t immediateExactBits(std::uint32_t bits, Type t) {
        if (is64Bit(t)) return static_cast<std::uint64_t>(
            static_cast<std::int64_t>(static_cast<std::int32_t>(bits)));
        return static_cast<std::uint64_t>(bits);
    }

    void finishRegisterUpdate(int slot, Type t, std::optional<std::uint64_t> exact,
                              std::optional<std::int64_t> bound) {
        invalidateSlot(slot);
        if (!stateEnabled()) return;
        if (exact) setSlotConstant(slot, t, *exact);
        else if (bound) setSlotBound(slot, *bound);
    }

    bool emitRegisterUpdate(Expr& e) {
        if (e.kind != Expr::Kind::Assign || !e.a || !e.b) return false;
        const auto reg = integerRegister(*e.a);
        if (!reg) return false;
        const int slot = e.a->symbol;
        const Type t = e.a->type;
        const bool w = is64Bit(t);
        std::uint32_t bits = 0;
        std::optional<std::uint64_t> oldExact;
        if (const auto it = constantValues_.find(slot); it != constantValues_.end()) {
            oldExact = maskInteger(it->second, t);
        }
        std::optional<std::int64_t> oldBound;
        if (const auto it = valueBounds_.find(slot); it != valueBounds_.end()) {
            oldBound = it->second;
        }
        std::optional<std::int64_t> rhsBound;
        if (e.op != TokenKind::Eq && (e.op == TokenKind::PlusEq || e.op == TokenKind::StarEq)) {
            rhsBound = boundOf(*e.b);
        }
        if (e.op == TokenKind::PlusEq || e.op == TokenKind::MinusEq || e.op == TokenKind::StarEq) {
            if (immediate32Value(*e.b, t, bits, true)) {
                const TokenKind op = compoundOp(e.op);
                std::optional<std::uint64_t> newExact;
                if (oldExact) {
                    std::uint64_t result = 0;
                    if (applyExactBinary(op, t, *oldExact, immediateExactBits(bits, t), result)) {
                        newExact = result;
                    }
                }
                emitBinaryImmediateTo(*reg, op, t, bits);
                std::optional<std::int64_t> newBound;
                if (!newExact && oldBound && rhsBound && e.op == TokenKind::PlusEq &&
                    *oldBound <= maxTrackedBound - *rhsBound) {
                    newBound = *oldBound + *rhsBound;
                }
                finishRegisterUpdate(slot, t, newExact, newBound);
                return true;
            }
            const TokenKind op = compoundOp(e.op);
            if (exprAssignsSlot(*e.b, slot)) return false;
            const bool simpleDirect = op == TokenKind::Plus || op == TokenKind::Minus ||
                                      op == TokenKind::Star;
            if (!simpleDirect) return false;
            std::uint64_t rhsExact = 0;
            const bool hasRhsExact = exactInteger(*e.b, rhsExact);
            genExpr(*e.b);
            emitBinaryOpReg(op, t, *reg, x64::Reg::RAX);
            std::optional<std::uint64_t> newExact;
            if (oldExact && hasRhsExact) {
                std::uint64_t result = 0;
                if (applyExactBinary(op, t, *oldExact, rhsExact, result)) newExact = result;
            }
            std::optional<std::int64_t> newBound;
            if (!newExact && oldBound && rhsBound && op == TokenKind::Plus &&
                *oldBound <= maxTrackedBound - *rhsBound) {
                newBound = *oldBound + *rhsBound;
            }
            finishRegisterUpdate(slot, t, newExact, newBound);
            return true;
        }
        if (e.op != TokenKind::Eq) return false;
        Expr& rhs = *e.b;
        if (rhs.kind != Expr::Kind::Binary || !rhs.a || !rhs.b || !isInteger(t)) return false;
        if (rhs.op != TokenKind::Plus && rhs.op != TokenKind::Minus &&
            rhs.op != TokenKind::Star && rhs.op != TokenKind::Amp &&
            rhs.op != TokenKind::Pipe && rhs.op != TokenKind::Caret &&
            rhs.op != TokenKind::LtLt && rhs.op != TokenKind::GtGt) {
            return false;
        }
        const bool commutative = rhs.op == TokenKind::Plus || rhs.op == TokenKind::Star ||
                                 rhs.op == TokenKind::Amp || rhs.op == TokenKind::Pipe ||
                                 rhs.op == TokenKind::Caret;
        int lhsSlot = -1;
        Expr* other = nullptr;
        if (directIntegerLocal(*rhs.a, lhsSlot) && lhsSlot == slot) {
            other = rhs.b.get();
        } else if (commutative && directIntegerLocal(*rhs.b, lhsSlot) && lhsSlot == slot) {
            other = rhs.a.get();
        } else {
            return false;
        }
        if (!other || other->type != t) return false;
        if (e.op == TokenKind::Eq && (rhs.op == TokenKind::Plus || rhs.op == TokenKind::Star)) {
            rhsBound = boundOf(*other);
        }
        if (immediate32Value(*other, t, bits, true)) {
            const TokenKind op = rhs.op;
            std::optional<std::uint64_t> newExact;
            if (oldExact) {
                std::uint64_t result = 0;
                if (applyExactBinary(op, t, *oldExact, immediateExactBits(bits, t), result)) {
                    newExact = result;
                }
            }
            emitBinaryImmediateTo(*reg, op, t, bits);
            std::optional<std::int64_t> newBound;
            if (!newExact && oldBound && rhsBound && op == TokenKind::Plus &&
                *oldBound <= maxTrackedBound - *rhsBound) {
                newBound = *oldBound + *rhsBound;
            }
            finishRegisterUpdate(slot, t, newExact, newBound);
            return true;
        }
        if (exprAssignsSlot(*other, slot)) return false;
        std::uint64_t rhsExact = 0;
        const bool hasRhsExact = exactInteger(*other, rhsExact);
        genExpr(*other);
        if (rhs.op == TokenKind::LtLt || rhs.op == TokenKind::GtGt) {
            asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
            emitBinaryOpReg(rhs.op, t, *reg, x64::Reg::RCX);
        } else {
            emitBinaryOpReg(rhs.op, t, *reg, x64::Reg::RAX);
        }
        std::optional<std::uint64_t> newExact;
        if (oldExact && hasRhsExact) {
            std::uint64_t result = 0;
            if (applyExactBinary(rhs.op, t, *oldExact, rhsExact, result)) newExact = result;
        }
        std::optional<std::int64_t> newBound;
        if (!newExact && oldBound && rhsBound && rhs.op == TokenKind::Plus &&
            *oldBound <= maxTrackedBound - *rhsBound) {
            newBound = *oldBound + *rhsBound;
        }
        finishRegisterUpdate(slot, t, newExact, newBound);
        return true;
    }

    bool emitIntComparison(Expr& e, x64::Cond& condition) {
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) return false;
        if (e.op != TokenKind::EqEq && e.op != TokenKind::BangEq && e.op != TokenKind::Lt &&
            e.op != TokenKind::Le && e.op != TokenKind::Gt && e.op != TokenKind::Ge) return false;
        const Type operandType = e.a->type != Type::Error ? e.a->type : e.b->type;
        if (operandType.kind == Type::Kind::Enum) {
            if (e.op != TokenKind::EqEq && e.op != TokenKind::BangEq) return false;
            if (e.a->type != e.b->type) return false;
        } else if (!isInteger(operandType)) {
            return false;
        }
        const bool w = is64Bit(operandType);
        condition = comparisonCond(e.op, isSigned(operandType));
        if (e.op == TokenKind::EqEq || e.op == TokenKind::BangEq) {
            const auto tryMaskedZero = [&](Expr& masked, Expr& other) -> bool {
                std::uint64_t zeroBits = 0;
                if (!isInteger(other.type) || !exactInteger(other, zeroBits, false) ||
                    maskInteger(zeroBits, operandType) != 0) {
                    return false;
                }
                if (masked.kind != Expr::Kind::Binary || masked.op != TokenKind::Amp ||
                    !masked.a || !masked.b || masked.type != operandType) {
                    return false;
                }
                std::uint32_t maskBits = 0;
                Expr* value = nullptr;
                if (immediate32Value(*masked.b, operandType, maskBits, false)) {
                    value = masked.a.get();
                } else if (immediate32Value(*masked.a, operandType, maskBits, false)) {
                    value = masked.b.get();
                } else {
                    return false;
                }
                const auto reg = integerRegister(*value);
                if (reg) {
                    asm_.testImm(*reg, static_cast<std::int32_t>(maskBits), w);
                } else {
                    genExpr(*value);
                    asm_.testImm(x64::Reg::RAX, static_cast<std::int32_t>(maskBits), w);
                }
                condition = e.op == TokenKind::EqEq ? x64::Cond::E : x64::Cond::NE;
                return true;
            };
            if (tryMaskedZero(*e.a, *e.b) || tryMaskedZero(*e.b, *e.a)) return true;
        }
        const auto lhs = integerRegister(*e.a);
        const auto rhs = integerRegister(*e.b);
        std::uint32_t bits = 0;
        if (immediate32Value(*e.b, operandType, bits, !mayMutateState(*e.a))) {
            if (!lhs) genExpr(*e.a);
            asm_.cmpImm(lhs ? *lhs : x64::Reg::RAX, static_cast<std::int32_t>(bits), w);
            return true;
        }
        if (lhs && rhs) {
            asm_.cmpRr(*lhs, *rhs, w);
            return true;
        }
        if (isLeaf(*e.b)) {
            genExpr(*e.a);
            emitLeaf(x64::Reg::RCX, *e.b);
        } else if (isLeaf(*e.a) && isPure(*e.b)) {
            genExpr(*e.b);
            asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
            emitLeaf(x64::Reg::RAX, *e.a);
        } else if (conjunctiveOrderOk(e)) {
            genExpr(*e.b);
            asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
            genExpr(*e.a);
        } else if (isInteger(operandType) && canEmitScratch(*e.b)) {
            genExpr(*e.a);
            emitScratch(x64::Reg::RCX, *e.b);
        } else {
            genExpr(*e.a);
            const int temp = spill();
            genExpr(*e.b);
            asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
            loadSlot(x64::Reg::RAX, temp, operandType);
        }
        asm_.cmpRr(x64::Reg::RAX, x64::Reg::RCX, w);
        return true;
    }

    bool conjunctiveOrderOk(const Expr& e) const {
        return isPure(*e.b) && !mayMutateState(*e.a) && !exprClobbersRcx(*e.a);
    }

    struct MaskComparisonFact {
        TokenKind op = TokenKind::End;
        int slot = -1;
        Type type = Type::Error;
        std::uint64_t mask = 0;
        std::uint64_t value = 0;
    };

    bool extractMaskComparison(const Expr& e, MaskComparisonFact& fact) const {
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) return false;
        if (e.op != TokenKind::EqEq && e.op != TokenKind::BangEq) return false;
        const auto tryOrder = [&](const Expr& masked, const Expr& constant) -> bool {
            if (masked.kind != Expr::Kind::Binary || masked.op != TokenKind::Amp ||
                !masked.a || !masked.b) {
                return false;
            }
            if (!isInteger(constant.type)) return false;
            std::uint64_t value = 0;
            if (!exactInteger(constant, value, false)) return false;
            std::uint64_t mask = 0;
            const Expr* varSide = nullptr;
            if (exactInteger(*masked.a, mask, false) && isInteger(masked.b->type)) {
                varSide = masked.b.get();
            } else if (exactInteger(*masked.b, mask, false) && isInteger(masked.a->type)) {
                varSide = masked.a.get();
            } else {
                return false;
            }
            int slot = -1;
            if (!directIntegerLocal(*varSide, slot)) return false;
            const Type t = varSide->type;
            if (masked.type != t || constant.type != t) return false;
            fact.op = e.op;
            fact.slot = slot;
            fact.type = t;
            fact.mask = maskInteger(mask, t);
            fact.value = maskInteger(value, t);
            return true;
        };
        if (tryOrder(*e.a, *e.b) || tryOrder(*e.b, *e.a)) return true;
        fact = MaskComparisonFact{};
        return false;
    }

    bool conjunctImpliedBy(const Expr& a, const Expr& b) const {
        if (inlineCall_) return false;
        MaskComparisonFact left;
        MaskComparisonFact right;
        if (!extractMaskComparison(a, left) || !extractMaskComparison(b, right)) return false;
        if (left.op != TokenKind::EqEq || left.value != 0) return false;
        if (left.slot != right.slot || left.type != right.type) return false;
        const std::uint64_t widthMask = is64Bit(left.type) ? ~0ULL : 0xFFFFFFFFULL;
        const std::uint64_t possible = right.mask & ~left.mask & widthMask;
        if (right.op == TokenKind::BangEq) return (right.value & ~possible & widthMask) != 0;
        if (right.op == TokenKind::EqEq) return possible == 0 && right.value == 0;
        return false;
    }

    void emitConditionJumpFalse(Expr& e, std::uint32_t label) {
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::AmpAmp) {
            if (conjunctImpliedBy(*e.a, *e.b)) {
                clearChecks();
                emitConditionJumpFalse(*e.a, label);
                clearChecks();
                return;
            }
            clearChecks();
            emitConditionJumpFalse(*e.a, label);
            clearChecks();
            const FlowState beforeRight = saveFlow();
            emitConditionJumpFalse(*e.b, label);
            clearChecks();
            const FlowState afterRight = saveFlow();
            joinFlow(beforeRight, afterRight);
            clearChecks();
            return;
        }
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::PipePipe) {
            const auto pass = asm_.newLabel();
            clearChecks();
            emitConditionJumpTrue(*e.a, pass);
            clearChecks();
            const FlowState beforeRight = saveFlow();
            emitConditionJumpFalse(*e.b, label);
            clearChecks();
            const FlowState afterRight = saveFlow();
            asm_.bind(pass);
            joinFlow(beforeRight, afterRight);
            clearChecks();
            return;
        }
        if (e.kind == Expr::Kind::Unary && e.a && e.op == TokenKind::Bang) {
            emitConditionJumpTrue(*e.a, label);
            return;
        }
        const int base = nextSlot_;
        x64::Cond condition = x64::Cond::NE;
        if (emitIntComparison(e, condition)) {
            nextSlot_ = base;
            asm_.jccLabel(inverseCond(condition), label);
            return;
        }
        nextSlot_ = base;
        genExpr(e);
        asm_.testRr(x64::Reg::RAX, false);
        asm_.jzLabel(label);
    }

    void emitConditionJumpTrue(Expr& e, std::uint32_t label) {
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::PipePipe) {
            clearChecks();
            emitConditionJumpTrue(*e.a, label);
            clearChecks();
            const FlowState beforeRight = saveFlow();
            emitConditionJumpTrue(*e.b, label);
            clearChecks();
            const FlowState afterRight = saveFlow();
            joinFlow(beforeRight, afterRight);
            clearChecks();
            return;
        }
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::AmpAmp) {
            if (conjunctImpliedBy(*e.a, *e.b)) {
                clearChecks();
                emitConditionJumpTrue(*e.a, label);
                clearChecks();
                return;
            }
            const auto fail = asm_.newLabel();
            clearChecks();
            emitConditionJumpFalse(*e.a, fail);
            clearChecks();
            const FlowState beforeRight = saveFlow();
            emitConditionJumpTrue(*e.b, label);
            clearChecks();
            const FlowState afterRight = saveFlow();
            asm_.bind(fail);
            joinFlow(beforeRight, afterRight);
            clearChecks();
            return;
        }
        if (e.kind == Expr::Kind::Unary && e.a && e.op == TokenKind::Bang) {
            emitConditionJumpFalse(*e.a, label);
            return;
        }
        const int base = nextSlot_;
        x64::Cond condition = x64::Cond::NE;
        if (emitIntComparison(e, condition)) {
            nextSlot_ = base;
            asm_.jccLabel(condition, label);
            return;
        }
        nextSlot_ = base;
        genExpr(e);
        asm_.testRr(x64::Reg::RAX, false);
        asm_.jnzLabel(label);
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
                asm_.setccAl(comparisonCond(op, sgn));
                break;
            }
            default: break;
        }
    }

    bool emitInlineCall(const Expr& call) {
        const auto& fn = *program_.functions.at(static_cast<std::size_t>(call.symbol));
        if (fn.isExternal() || fn.isUnsafe || fn.isExport || fn.isMethod ||
            fn.returnType == Type::Buffer ||
            fn.returnType == Type::Void || fn.returnType.isAggregate() ||
            !fn.body || fn.body->unsafeBlock || fn.body->stmts.size() != 1 ||
            fn.params.size() > 4 || fn.params.size() != call.args.size()) return false;
        const auto& stmt = fn.body->stmts.front();
        int budget = 16;
        if (!stmt || stmt->kind != Stmt::Kind::Return || !stmt->expr || !isPure(*stmt->expr, &budget)) return false;

        bool allLeaves = true;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            const auto& p = fn.params[i];
            const auto& arg = *call.args[i];
            if (p.mode != Mode::Value || p.type == Type::Buffer || p.type.isAggregate() ||
                p.slot != static_cast<int>(i) ||
                arg.mode != Mode::Value || arg.type != p.type || arg.take) return false;
            if (!isLeaf(arg) || arg.indirect) allLeaves = false;
        }
        const int base = nextSlot_;
        if (!allLeaves || inlineCall_) {
            for (const auto& arg : call.args) {
                genExpr(*arg);
                spill();
            }
            allLeaves = false;
        }
        const Expr* savedCall = inlineCall_;
        const int savedBase = inlineBase_;
        inlineCall_ = &call;
        inlineBase_ = allLeaves ? -1 : base;
        genExpr(*stmt->expr);
        inlineCall_ = savedCall;
        inlineBase_ = savedBase;
        return true;
    }

    void genExpr(Expr& e) {
        const int base = nextSlot_;
        switch (e.kind) {
            case Expr::Kind::DelegateCall:
                emitAggregateCall(e);
                break;
            case Expr::Kind::DelegateValue:
                emitDelegateValue(e);
                break;
            case Expr::Kind::EnvLoad:
                emitEnvLoad(e, x64::Reg::RAX);
                break;
            case Expr::Kind::FunctionLit:
                throw std::logic_error("unlowered function literal");
            case Expr::Kind::Try:
                emitTry(e);
                break;
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::StringLit:
            case Expr::Kind::EnumValue:
                emitLeaf(x64::Reg::RAX, e);
                break;
            case Expr::Kind::ArrayLit:
            case Expr::Kind::ArrayRepeat:
                emitArrayLiteral(e);
                break;
            case Expr::Kind::MethodCall:
                throw std::logic_error("unlowered method call expression");
            case Expr::Kind::Index:
            case Expr::Kind::Member:
                if (e.type.isAggregate()) {
                    emitLvalueAddress(e, x64::Reg::RAX);
                    break;
                }
                emitLvalueAddress(e, x64::Reg::RCX);
                loadField(x64::Reg::RAX, x64::Reg::RCX, 0, e.type);
                break;
            case Expr::Kind::Construct:
                emitConstruct(e);
                break;
            case Expr::Kind::EnumConstruct:
                if (e.type.isAggregate()) {
                    throw std::logic_error("aggregate enum construct requires emitStructValue");
                }
                asm_.movRi(x64::Reg::RAX, static_cast<std::uint32_t>(e.discriminant), false);
                break;
            case Expr::Kind::Match:
                if (e.type.isAggregate()) {
                    throw std::logic_error("aggregate match expression requires emitStructValue");
                }
                emitMatchExpression(e);
                break;
            case Expr::Kind::Cast:
                genExpr(*e.a);
                if (isFloat(e.type) || isFloat(e.a->type)) emitFloatCast(asm_, e.a->type, e.type);
                else if (is64Bit(e.type) && e.a->type == Type::I32) asm_.movsxd(x64::Reg::RAX, x64::Reg::RAX);
                else if (!is64Bit(e.type) && e.a->type != e.type) asm_.movRr(x64::Reg::RAX, x64::Reg::RAX, false);
                break;
            case Expr::Kind::Var:
                if (e.type.isAggregate()) {
                    emitLvalueAddress(e, x64::Reg::RAX);
                    break;
                }
                emitLeaf(x64::Reg::RAX, e);
                if (e.take) {
                    asm_.xorRr(x64::Reg::RCX, x64::Reg::RCX, false);
                    storeSlotTyped(x64::Reg::RCX, e.symbol, e.type);
                    knownLength_.erase(e.symbol);
                    valueBounds_.erase(e.symbol);
                    constantValues_.erase(e.symbol);
                    stringLiterals_.erase(e.symbol);
                    invalidateAuxSlot(e.symbol);
                    clearChecks();
                }
                break;
            case Expr::Kind::Unary: {
                std::uint64_t literalBits = 0;
                if (negativeIntLiteral(e, literalBits) || negativeFloatLiteral(e, literalBits)) {
                    asm_.movRi(x64::Reg::RAX, literalBits, is64Bit(e.type));
                    break;
                }
                genExpr(*e.a);
                if (e.op == TokenKind::Minus && isFloat(e.type)) {
                    asm_.btcImm(x64::Reg::RAX, static_cast<std::uint8_t>(bitWidth(e.type) - 1),
                                is64Bit(e.type));
                } else if (e.op == TokenKind::Minus) asm_.negR(x64::Reg::RAX, is64Bit(e.type));
                else if (e.op == TokenKind::Tilde) asm_.notR(x64::Reg::RAX, is64Bit(e.type));
                else if (e.op == TokenKind::Bang) asm_.xorImm(x64::Reg::RAX, 1, false);
                break;
            }
            case Expr::Kind::Binary: {
                if ((e.op == TokenKind::EqEq || e.op == TokenKind::BangEq) && e.a && e.b &&
                    e.a->type == e.b->type &&
                    (e.a->type.kind == Type::Kind::Struct || e.a->type.isPayloadEnum() ||
                     e.a->type.isArray())) {
                    emitAggregateEquality(e);
                    break;
                }
                x64::Cond condition;
                if (e.type == Type::Bool && emitIntComparison(e, condition)) {
                    asm_.setccAl(condition);
                    break;
                }
                if (e.op == TokenKind::AmpAmp) {
                    const std::uint32_t falseLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    clearChecks();
                    genExpr(*e.a);
                    clearChecks();
                    const FlowState beforeRight = saveFlow();
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jzLabel(falseLabel);
                    genExpr(*e.b);
                    clearChecks();
                    const FlowState afterRight = saveFlow();
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jzLabel(falseLabel);
                    asm_.movRi(x64::Reg::RAX, 1, false);
                    asm_.jmpLabel(endLabel);
                    asm_.bind(falseLabel);
                    asm_.movRi(x64::Reg::RAX, 0, false);
                    asm_.bind(endLabel);
                    joinFlow(beforeRight, afterRight);
                    clearChecks();
                    break;
                }
                if (e.op == TokenKind::PipePipe) {
                    const std::uint32_t trueLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    clearChecks();
                    genExpr(*e.a);
                    clearChecks();
                    const FlowState beforeRight = saveFlow();
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jnzLabel(trueLabel);
                    genExpr(*e.b);
                    clearChecks();
                    const FlowState afterRight = saveFlow();
                    asm_.testRr(x64::Reg::RAX, false);
                    asm_.jnzLabel(trueLabel);
                    asm_.movRi(x64::Reg::RAX, 0, false);
                    asm_.jmpLabel(endLabel);
                    asm_.bind(trueLabel);
                    asm_.movRi(x64::Reg::RAX, 1, false);
                    asm_.bind(endLabel);
                    joinFlow(beforeRight, afterRight);
                    clearChecks();
                    break;
                }
                Type operandType = e.a->type != Type::Error ? e.a->type : e.b->type;
                if (operandType == Type::Error || operandType == Type::Void) operandType = Type::I32;
                const bool w = is64Bit(operandType);
                std::uint32_t bits = 0;
                bool emittedImmediate = false;
                int shift = 0;
                std::uint32_t magic = 0;
                int magicShift = 0;
                Magic64Info magic64;
                std::uint64_t reciprocal = 0;
                TokenKind fusedOp = TokenKind::End;
                if (tryEmitFusedDivMod(e, fusedOp, operandType)) {
                    emitBinaryOp(fusedOp, operandType);
                    break;
                }
                if (isInteger(operandType) && e.op == TokenKind::Percent) {
                    int operandSlot = -1;
                    std::uint64_t divisor = 0;
                    if (directDivModInfo(e, TokenKind::Percent, operandSlot, divisor)) {
                        QuotientEntry entry;
                        if (lookupQuotient(operandSlot, operandType, divisor, entry)) {
                            emitCachedRemainder(entry.quotientSlot, operandSlot, operandType,
                                                divisor);
                            emittedImmediate = true;
                        }
                    }
                }
                if (!emittedImmediate) {
                if (isInteger(operandType) && (e.op == TokenKind::Slash || e.op == TokenKind::Percent) &&
                    e.b->kind == Expr::Kind::IntLit && powerOfTwo(e.b->intValue, operandType, shift)) {
                    genExpr(*e.a);
                    emitDivModPowerOfTwo(e.op, operandType, shift);
                    emittedImmediate = true;
                } else if (isInteger(operandType) && (e.op == TokenKind::Slash || e.op == TokenKind::Percent) &&
                           e.b->kind == Expr::Kind::IntLit &&
                           magic32Divisor(e.b->intValue, operandType, magic, magicShift)) {
                    genExpr(*e.a);
                    emitDivModMagic(e.op, operandType, magic, magicShift,
                                    static_cast<std::uint32_t>(e.b->intValue));
                    emittedImmediate = true;
                } else if (isInteger(operandType) && (e.op == TokenKind::Slash || e.op == TokenKind::Percent) &&
                           e.b->kind == Expr::Kind::IntLit &&
                           magic64Divisor(e.b->intValue, operandType, magic64)) {
                    genExpr(*e.a);
                    emitDivModMagic64(e.op, operandType, magic64, e.b->intValue);
                    emittedImmediate = true;
                } else if (isFloat(operandType) && e.op == TokenKind::Slash &&
                           floatReciprocalBits(*e.b, operandType, reciprocal)) {
                    genExpr(*e.a);
                    asm_.movRi(x64::Reg::RCX, reciprocal, is64Bit(operandType));
                    emitBinaryOp(TokenKind::Star, operandType);
                    emittedImmediate = true;
                } else if (isInteger(operandType) && isImmediateBinary(e.op) &&
                           immediate32Value(*e.b, operandType, bits, !mayMutateState(*e.a))) {
                    const auto lhsReg = integerRegister(*e.a);
                    if (lhsReg && (e.op == TokenKind::Plus || e.op == TokenKind::Minus)) {
                        const auto imm = static_cast<std::int32_t>(bits);
                        const bool negate = e.op == TokenKind::Minus;
                        if (!negate || imm != std::numeric_limits<std::int32_t>::min()) {
                            asm_.lea(x64::Reg::RAX, *lhsReg, negate ? -imm : imm);
                            emittedImmediate = true;
                        }
                    }
                    if (!emittedImmediate) {
                        genExpr(*e.a);
                        emitBinaryImmediate(e.op, operandType, bits);
                        emittedImmediate = true;
                    }
                } else if (isLeaf(*e.b)) {
                    genExpr(*e.a);
                    emitLeaf(x64::Reg::RCX, *e.b);
                } else if (isLeaf(*e.a) && isPure(*e.b)) {
                    genExpr(*e.b);
                    asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
                    emitLeaf(x64::Reg::RAX, *e.a);
                } else if (isInteger(operandType) && isPure(*e.b) &&
                           !mayMutateState(*e.a) && !exprClobbersRcx(*e.a)) {
                    genExpr(*e.b);
                    asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
                    genExpr(*e.a);
                } else if (isInteger(operandType) && canEmitScratch(*e.b)) {
                    genExpr(*e.a);
                    emitScratch(x64::Reg::RCX, *e.b);
                } else {
                    genExpr(*e.a);
                    const int temp = spill();
                    genExpr(*e.b);
                    asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
                    loadSlot(x64::Reg::RAX, temp, operandType);
                }
                }
                if (!emittedImmediate) emitBinaryOp(e.op, operandType);
                break;
            }
            case Expr::Kind::Assign: {
                if (e.op != TokenKind::Eq && e.a && e.b &&
                    (e.a->kind == Expr::Kind::Index || e.a->kind == Expr::Kind::Member) &&
                    !e.a->type.isAggregate()) {
                    emitPlaceCompound(e);
                    break;
                }
                if (e.a && indexedPlace(*e.a)) {
                    emitIndexedAssignment(e);
                    break;
                }
                if (e.a && e.a->type.isAggregate()) {
                    if (e.op != TokenKind::Eq || !e.b) {
                        throw std::logic_error("aggregate compound assignment was not rejected by sema");
                    }
                    if (program_.isMove(e.a->type)) {
                        const Type type = e.a->type;
                        emitLvalueAddress(*e.a, x64::Reg::RAX);
                        const int dest = nextSlot_++;
                        maxSlots_ = std::max(maxSlots_, nextSlot_);
                        asm_.movStore(x64::Reg::RAX, x64::Reg::RBP, slotDisp(dest), true);
                        const int temp = stageValue(*e.b, type);
                        addOwner(temp, type);
                        loadSlot(x64::Reg::R10, dest, Type::U64);
                        emitDropAtAddress(type, x64::Reg::R10);
                        loadSlot(x64::Reg::R10, dest, Type::U64);
                        asm_.lea(x64::Reg::R11, x64::Reg::RBP, structBaseDisp(temp, type));
                        emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(type));
                        nextSlot_ = dest;
                        removeOwner(temp);
                    } else {
                        const std::uint32_t size = sizeOf(e.a->type);
                        emitStructValue(*e.b);
                        asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
                        emitLvalueAddress(*e.a, x64::Reg::R10);
                        emitCopyBytes(x64::Reg::R10, x64::Reg::R11, size);
                    }
                    asm_.movRr(x64::Reg::RAX, x64::Reg::R10, true);
                    invalidateForCall();
                    break;
                }
                if (e.a && e.a->kind == Expr::Kind::Member) {
                    if (e.op != TokenKind::Eq || !e.b) {
                        if (e.b) genExpr(*e.b);
                        break;
                    }
                    if (program_.isMove(e.a->type)) {
                        const Type type = e.a->type;
                        emitLvalueAddress(*e.a, x64::Reg::RAX);
                        const int dest = nextSlot_++;
                        maxSlots_ = std::max(maxSlots_, nextSlot_);
                        asm_.movStore(x64::Reg::RAX, x64::Reg::RBP, slotDisp(dest), true);
                        genExpr(*e.b);
                        const int value = nextSlot_++;
                        maxSlots_ = std::max(maxSlots_, nextSlot_);
                        asm_.movStore(x64::Reg::RAX, x64::Reg::RBP, slotDisp(value), true);
                        addOwner(value, type);
                        loadSlot(x64::Reg::R10, dest, Type::U64);
                        emitDropAtAddress(type, x64::Reg::R10);
                        loadSlot(x64::Reg::R10, dest, Type::U64);
                        loadSlot(x64::Reg::RAX, value, type);
                        storeField(x64::Reg::RAX, x64::Reg::R10, 0, type);
                        removeOwner(value);
                        nextSlot_ = dest;
                        invalidateForCall();
                        break;
                    }
                    genExpr(*e.b);
                    emitLvalueAddress(*e.a, x64::Reg::RCX);
                    storeField(x64::Reg::RAX, x64::Reg::RCX, 0, e.a->type);
                    invalidateForCall();
                    break;
                }
                const int slot = e.a->symbol;
                if (program_.isMove(e.a->type) && !e.a->indirect) {
                    genExpr(*e.b);
                    const int replacement = spill();
                    if (e.a->type == Type::Buffer) {
                        loadSlot(x64::Reg::RCX, slot, Type::Buffer);
                        asm_.xorRr(x64::Reg::RAX, x64::Reg::RAX, false);
                        storeSlotTyped(x64::Reg::RAX, slot, Type::Buffer);
                        asm_.movRr(argReg(target_, 0), x64::Reg::RCX, true);
                        emitBufferDrop();
                    } else {
                        asm_.lea(argReg(target_, 0), x64::Reg::RBP, structBaseDisp(slot, e.a->type));
                        requestDrop(e.a->type);
                        maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
                        asm_.callSymbol(dropSymbolFor(e.a->type));
                    }
                    invalidateForCall();
                    loadSlot(x64::Reg::RAX, replacement, e.a->type);
                    storeSlotTyped(x64::Reg::RAX, slot, e.a->type);
                    break;
                }
                std::optional<std::uint64_t> assignedConstant;
                std::optional<std::int64_t> assignedBound;
                const bool seedAssignment = e.op == TokenKind::Eq && e.a->kind == Expr::Kind::Var &&
                    !e.a->indirect && !e.a->take && slot >= 0 && isInteger(e.a->type) &&
                    stateEnabled();
                if (seedAssignment) {
                    std::uint64_t exact = 0;
                    if (exactInteger(*e.b, exact)) assignedConstant = exact;
                    assignedBound = boundOf(*e.b);
                }
                if (e.op == TokenKind::Eq) {
                    genExpr(*e.b);
                } else {
                    const Type t = e.a->type;
                    std::uint32_t bits = 0;
                    const TokenKind op = compoundOp(e.op);
                    bool emittedImmediate = false;
                    int shift = 0;
                    std::uint32_t magic = 0;
                    int magicShift = 0;
                    Magic64Info magic64;
                    std::uint64_t reciprocal = 0;
                    if (isInteger(t) && (op == TokenKind::Slash || op == TokenKind::Percent) &&
                        e.b->kind == Expr::Kind::IntLit && powerOfTwo(e.b->intValue, t, shift)) {
                        genExpr(*e.a);
                        emitDivModPowerOfTwo(op, t, shift);
                        emittedImmediate = true;
                    } else if (isInteger(t) && (op == TokenKind::Slash || op == TokenKind::Percent) &&
                               e.b->kind == Expr::Kind::IntLit &&
                               magic32Divisor(e.b->intValue, t, magic, magicShift)) {
                        genExpr(*e.a);
                        emitDivModMagic(op, t, magic, magicShift,
                                        static_cast<std::uint32_t>(e.b->intValue));
                        emittedImmediate = true;
                    } else if (isInteger(t) && (op == TokenKind::Slash || op == TokenKind::Percent) &&
                               e.b->kind == Expr::Kind::IntLit &&
                               magic64Divisor(e.b->intValue, t, magic64)) {
                        genExpr(*e.a);
                        emitDivModMagic64(op, t, magic64, e.b->intValue);
                        emittedImmediate = true;
                    } else if (isFloat(t) && op == TokenKind::Slash &&
                               floatReciprocalBits(*e.b, t, reciprocal)) {
                        genExpr(*e.a);
                        asm_.movRi(x64::Reg::RCX, reciprocal, is64Bit(t));
                        emitBinaryOp(TokenKind::Star, t);
                        emittedImmediate = true;
                    } else if (isInteger(t) && (op == TokenKind::Plus || op == TokenKind::Minus ||
                                         op == TokenKind::Star) &&
                        immediate32Value(*e.b, t, bits, true)) {
                        genExpr(*e.a);
                        emitBinaryImmediate(op, t, bits);
                        emittedImmediate = true;
                    } else if (isLeaf(*e.b)) {
                        genExpr(*e.a);
                        emitLeaf(x64::Reg::RCX, *e.b);
                    } else if (isLeaf(*e.a) && isPure(*e.b)) {
                        genExpr(*e.b);
                        asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, is64Bit(t));
                        emitLeaf(x64::Reg::RAX, *e.a);
                    } else if (integerRegister(*e.a) && isInteger(t) &&
                               !exprAssignsSlot(*e.b, slot)) {
                        genExpr(*e.b);
                        asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, is64Bit(t));
                        loadSlot(x64::Reg::RAX, slot, t);
                    } else if (isInteger(t) && canEmitScratch(*e.b)) {
                        genExpr(*e.a);
                        emitScratch(x64::Reg::RCX, *e.b);
                    } else {
                        genExpr(*e.a);
                        const int temp = spill();
                        genExpr(*e.b);
                        asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, is64Bit(t));
                        loadSlot(x64::Reg::RAX, temp, t);
                    }
                    if (!emittedImmediate) emitBinaryOp(op, t);
                }
                if (e.a->indirect) {
                    loadSlot(x64::Reg::RCX, slot, Type::U64);
                    asm_.movStore(x64::Reg::RAX, x64::Reg::RCX, 0, is64Bit(e.a->type));
                    invalidateIndirectAssignment();
                } else {
                    storeSlotTyped(x64::Reg::RAX, slot, e.a->type);
                    invalidateSlot(slot);
                }
                if (seedAssignment && stateEnabled()) {
                    if (assignedConstant) setSlotConstant(slot, e.a->type, *assignedConstant);
                    if (assignedBound) setSlotBound(slot, *assignedBound);
                }
                if (e.op == TokenKind::Eq && stateEnabled() && e.a->kind == Expr::Kind::Var &&
                    !e.a->indirect && !e.a->take && slot >= 0 && isInteger(e.a->type) &&
                    e.b && e.b->kind == Expr::Kind::Binary &&
                    e.b->op == TokenKind::Slash && e.b->type == e.a->type) {
                    int operandSlot = -1;
                    std::uint64_t divisor = 0;
                    if (directDivModInfo(*e.b, TokenKind::Slash, operandSlot, divisor) &&
                        operandSlot != slot) {
                        recordQuotient(slot, operandSlot, e.a->type, divisor);
                    }
                }
                break;
            }
            case Expr::Kind::Call: {
                if (e.builtin == "$Buffer.Load" || e.builtin == "$Buffer.Store") {
                    emitTypedAccess(e);
                    break;
                }
                if (e.builtin.empty() && emitInlineCall(e)) break;
                std::uint64_t folded = 0;
                if (foldStringConstant(e, folded)) {
                    asm_.movRi(x64::Reg::RAX, folded, false);
                    break;
                }
                if (e.builtin == "$Buffer.Length" && e.args.size() == 1 &&
                    e.args[0]->kind == Expr::Kind::Var && e.args[0]->type == Type::Buffer &&
                    !e.args[0]->take) {
                    loadSlot(x64::Reg::RAX, e.args[0]->symbol, Type::Buffer);
                    asm_.movLoad(x64::Reg::RAX, x64::Reg::RAX, -8, false);
                    break;
                }
                if (e.builtin == "$Buffer.Pointer" && e.args.size() == 1 &&
                    e.args[0]->kind == Expr::Kind::Var && e.args[0]->type == Type::Buffer &&
                    !e.args[0]->take) {
                    loadSlot(x64::Reg::RAX, e.args[0]->symbol, Type::Buffer);
                    break;
                }
                if (e.builtin == "$Buffer.ReadByte" && emitInlineBufferAccess(e, false, false)) break;
                if (e.builtin == "$Buffer.WriteByte" && emitInlineBufferAccess(e, true, false)) break;
                if (e.builtin == "$Buffer.Read32" && emitInlineBufferAccess(e, false, true)) break;
                if (e.builtin == "$Buffer.Write32" && emitInlineBufferAccess(e, true, true)) break;
                if (e.builtin == "$F64.Bits" && e.args.size() == 1 &&
                    e.args[0]->type == Type::F64) {
                    genExpr(*e.args[0]);
                    break;
                }
                if (e.builtin == "$F64.FromBits" && e.args.size() == 1 &&
                    e.args[0]->type == Type::U64) {
                    genExpr(*e.args[0]);
                    break;
                }
                if ((e.builtin == "$F32.Bits" || e.builtin == "$F32.FromBits") &&
                    e.args.size() == 1) {
                    genExpr(*e.args[0]);
                    asm_.movRr(x64::Reg::RAX, x64::Reg::RAX, false);
                    break;
                }
                if (e.builtin == "$U32.Bswap" && e.args.size() == 1 &&
                    e.args[0]->type == Type::U32) {
                    genExpr(*e.args[0]);
                    asm_.bswap(x64::Reg::RAX, false);
                    break;
                }
                if (e.builtin == "$U64.Bswap" && e.args.size() == 1 &&
                    e.args[0]->type == Type::U64) {
                    genExpr(*e.args[0]);
                    asm_.bswap(x64::Reg::RAX, true);
                    break;
                }
                if (e.builtin == "$F64.Abs" && e.args.size() == 1 &&
                    e.args[0]->type == Type::F64) {
                    genExpr(*e.args[0]);
                    asm_.btrImm(x64::Reg::RAX, 63, true);
                    break;
                }
                if (e.builtin == "$F64.Sqrt" && e.args.size() == 1 &&
                    e.args[0]->type == Type::F64) {
                    genExpr(*e.args[0]);
                    toXmm(asm_, 0, x64::Reg::RAX, Type::F64);
                    asm_.code.insert(asm_.code.end(), {0xF2, 0x0F, 0x51, 0xC0});
                    fromXmm(asm_, x64::Reg::RAX, 0, Type::F64);
                    break;
                }
                if (needsAggregateCall(e) || e.rvalueReceiver) {
                    emitAggregateCall(e);
                    break;
                }
                ArgLayout layout(target_, shadowSpace());
                std::vector<ArgLocation> locations;
                locations.reserve(e.args.size());
                for (const auto& arg : e.args) locations.push_back(layout.next(arg->type, arg->mode));
                maxOutgoing_ = std::max(maxOutgoing_, layout.outgoing);
                bool allLeaves = true;
                for (const auto& arg : e.args) {
                    if (arg->mode != Mode::Value && arg->type != Type::Buffer) {
                        if (arg->kind != Expr::Kind::Var || arg->symbol < 0) { allLeaves = false; break; }
                    } else if (!isLeaf(*arg)) {
                        allLeaves = false;
                        break;
                    }
                }
                const auto ownerBase = owners_.size();
                if (allLeaves && !e.args.empty()) {
                    for (std::size_t i = 0; i < e.args.size(); ++i) {
                        const Expr& arg = *e.args[i];
                        if (arg.mode != Mode::Value && arg.type != Type::Buffer) {
                            emitLvalueAddress(arg, x64::Reg::RAX);
                        } else {
                            emitLeaf(x64::Reg::RAX, arg);
                        }
                        placeArg(locations[i], 0, true);
                    }
                } else {
                    for (std::size_t i = 0; i < e.args.size(); ++i) {
                        auto& arg = *e.args[i];
                        if (arg.mode != Mode::Value && arg.type != Type::Buffer) {
                            emitLvalueAddress(arg, x64::Reg::RAX);
                        } else {
                            genExpr(arg);
                        }
                        if (i + 1 < e.args.size()) {
                            const int slot = spill();
                            if (arg.mode == Mode::Value && program_.isMove(arg.type)) {
                                addOwner(slot, arg.type);
                            }
                        }
                    }
                    for (std::size_t i = e.args.size(); i-- > 0;) {
                        const int slot = base + static_cast<int>(i);
                        placeArg(locations[i], slot, i + 1 == e.args.size());
                    }
                }
                emitCallInstruction(e);
                owners_.resize(ownerBase);
                if (isFloat(e.type)) fromXmm(asm_, x64::Reg::RAX, 0, e.type);
                if (e.builtin != "$Buffer.New" && e.builtin != "$Buffer.NewUninitialized") {
                    invalidateForCall();
                }
                break;
            }
            case Expr::Kind::Ternary: {
                if (e.type.isAggregate()) {
                    throw std::logic_error("aggregate conditional expression requires emitStructValue");
                }
                const std::uint32_t elseLabel = asm_.newLabel();
                const std::uint32_t endLabel = asm_.newLabel();
                clearChecks();
                emitConditionJumpFalse(*e.a, elseLabel);
                clearChecks();
                const FlowState start = saveFlow();
                genExpr(*e.b);
                clearChecks();
                const FlowState thenState = saveFlow();
                asm_.jmpLabel(endLabel);
                asm_.bind(elseLabel);
                restoreFlow(start);
                clearChecks();
                genExpr(*e.c);
                clearChecks();
                const FlowState elseState = saveFlow();
                asm_.bind(endLabel);
                joinFlow(thenState, elseState);
                clearChecks();
                break;
            }
        }
        nextSlot_ = base;
    }

    void emitBufferDrop() {
        maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
        asm_.callSymbol("$Buffer.Drop");
    }

    struct Owner {
        int slot = -1;
        Type type = Type::Buffer;
    };

    void addOwner(int slot, const Type& type) {
        owners_.push_back({slot, type});
    }

    void removeOwner(int slot) {
        for (auto i = owners_.size(); i > 0; --i) {
            if (owners_[i - 1].slot == slot) {
                owners_.erase(owners_.begin() + static_cast<std::ptrdiff_t>(i - 1));
                return;
            }
        }
    }

    std::string dropSymbolFor(const Type& type) const {
        return "$Drop:" + encodeConcreteTypeMangle(type, program_);
    }

    void requestDrop(const Type& type) {
        if (dropTypes_) (*dropTypes_)[dropSymbolFor(type)] = type;
    }

    void emitDropAtAddress(const Type& type, x64::Reg base) {
        using enum x64::Reg;
        const auto first = argReg(target_, 0);
        if (type == Type::Buffer) {
            const auto scratch = base == R11 ? R10 : R11;
            asm_.movLoad(first, base, 0, true);
            asm_.xorRr(scratch, scratch, false);
            asm_.movStore(scratch, base, 0, true);
            emitBufferDrop();
        } else if (program_.isMove(type)) {
            asm_.movRr(first, base, true);
            requestDrop(type);
            maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
            asm_.callSymbol(dropSymbolFor(type));
        }
    }

    void dropOwner(const Owner& owner) {
        using enum x64::Reg;
        invalidateSlot(owner.slot);
        if (owner.type == Type::Buffer) {
            loadSlot(argReg(target_, 0), owner.slot, Type::Buffer);
            asm_.xorRr(RAX, RAX, false);
            storeSlotTyped(RAX, owner.slot, Type::Buffer);
            emitBufferDrop();
        } else if (program_.isMove(owner.type)) {
            asm_.lea(argReg(target_, 0), RBP, structBaseDisp(owner.slot, owner.type));
            requestDrop(owner.type);
            maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
            asm_.callSymbol(dropSymbolFor(owner.type));
        }
    }

    void dropOwners(std::size_t keep) {
        for (auto i = owners_.size(); i > keep; --i) dropOwner(owners_[i - 1]);
    }

    struct VecLaneConst {
        std::array<std::uint32_t, 4> lanes{};
    };

    struct VecLoopPlan {
        enum class Kind { Loop, Fill, Sum };
        Kind kind = Kind::Loop;
        int iSlot = -1;
        int accSlot = -1;
        int bufferSlot = -1;
        bool le = false;
        bool limitLiteral = false;
        std::uint32_t limitBits = 0;
        int limitSlot = -1;
        bool accSubtract = false;
        bool conditional = false;
        const Expr* accExpr = nullptr;
        std::unique_ptr<Expr> resolvedExpr;
        const Expr* condExpr = nullptr;
        std::uint32_t condDelta = 0;
        std::uint32_t fillA = 0;
        std::uint32_t fillB = 0;
        int constOffset0 = -1;
        int constBcast4 = -1;
        int constBcast8 = -1;
        int fillOffset = -1;
        int fillStep16 = -1;
        int fillStep32 = -1;
        bool hoistCondAtom = false;
        std::uint32_t hoistCondMask = 0;
        std::uint32_t hoistCondValue = 0;
        int hoistCondMaskReg = -1;
        int hoistCondValueReg = -1;
        int hoistStep8Reg = -1;
        int hoistPow2ClearReg = -1;
        int hoistPow2Shift = 0;
        int scratchCount = 2;
        std::vector<VecLaneConst> constants;
        std::vector<std::int32_t> constantDisps;

        int addConst(const std::array<std::uint32_t, 4>& lanes) {
            for (std::size_t i = 0; i < constants.size(); ++i) {
                if (constants[i].lanes == lanes) return static_cast<int>(i);
            }
            constants.push_back({lanes});
            return static_cast<int>(constants.size() - 1);
        }

        int addBroadcast(std::uint32_t bits) {
            return addConst({bits, bits, bits, bits});
        }
    };

    bool vecI32Literal(const Expr& e, std::uint32_t& bits) const {
        if (e.type != Type::I32) return false;
        if (e.kind == Expr::Kind::IntLit) {
            if (e.intOverflow || e.intValue > 0xFFFFFFFFULL) return false;
            bits = static_cast<std::uint32_t>(e.intValue);
            return true;
        }
        std::uint64_t literal = 0;
        if (!negativeIntLiteral(e, literal)) return false;
        bits = static_cast<std::uint32_t>(literal);
        return true;
    }

    bool vecI32VarSlot(const Expr& e, int& slot) const {
        if (e.kind != Expr::Kind::Var || e.indirect || e.take || e.type != Type::I32 ||
            e.symbol < 0 || e.mode != Mode::Value) {
            return false;
        }
        slot = e.symbol;
        return true;
    }

    bool vecBufferVarSlot(const Expr& e, int& slot) const {
        if (e.kind != Expr::Kind::Var || e.indirect || e.take || e.type != Type::Buffer ||
            e.symbol < 0) {
            return false;
        }
        slot = e.symbol;
        return true;
    }

    bool vecParseBound(const Expr& cond, bool allowLe, int& iSlot, bool& le,
                       bool& literal, std::uint32_t& literalBits, int& limitSlot) const {
        if (cond.kind != Expr::Kind::Binary || !cond.a || !cond.b) return false;
        if (cond.op != TokenKind::Lt && cond.op != TokenKind::Le) return false;
        if (cond.op == TokenKind::Le && !allowLe) return false;
        if (!vecI32VarSlot(*cond.a, iSlot)) return false;
        if (vecI32Literal(*cond.b, literalBits)) {
            literal = true;
            limitSlot = -1;
            le = cond.op == TokenKind::Le;
            return true;
        }
        int slot = -1;
        if (!vecI32VarSlot(*cond.b, slot) || slot == iSlot) return false;
        literal = false;
        literalBits = 0;
        limitSlot = slot;
        le = cond.op == TokenKind::Le;
        return true;
    }

    bool vecCanonicalIncrement(const Expr& e, int iSlot) const {
        if (e.kind != Expr::Kind::Assign || !e.a || !e.b) return false;
        int target = -1;
        if (!vecI32VarSlot(*e.a, target) || target != iSlot) return false;
        std::uint32_t bits = 0;
        if (e.op == TokenKind::PlusEq) {
            return vecI32Literal(*e.b, bits) && bits == 1;
        }
        if (e.op != TokenKind::Eq) return false;
        const Expr& rhs = *e.b;
        if (rhs.kind != Expr::Kind::Binary || rhs.op != TokenKind::Plus ||
            !rhs.a || !rhs.b || rhs.type != Type::I32) {
            return false;
        }
        int slot = -1;
        if (vecI32VarSlot(*rhs.a, slot) && slot == iSlot &&
            vecI32Literal(*rhs.b, bits) && bits == 1) {
            return true;
        }
        if (vecI32VarSlot(*rhs.b, slot) && slot == iSlot &&
            vecI32Literal(*rhs.a, bits) && bits == 1) {
            return true;
        }
        return false;
    }

    bool vecParseAccUpdate(const Expr& e, int iSlot, int& accSlot, bool& subtract,
                           const Expr*& rhsExpr) const {
        if (e.kind != Expr::Kind::Assign || !e.a || !e.b) return false;
        int target = -1;
        if (!vecI32VarSlot(*e.a, target) || target == iSlot) return false;
        if (e.op == TokenKind::PlusEq) {
            subtract = false;
            rhsExpr = e.b.get();
        } else if (e.op == TokenKind::MinusEq) {
            subtract = true;
            rhsExpr = e.b.get();
        } else if (e.op == TokenKind::Eq) {
            const Expr& rhs = *e.b;
            if (rhs.kind != Expr::Kind::Binary || rhs.op != TokenKind::Plus ||
                !rhs.a || !rhs.b || rhs.type != Type::I32) {
                return false;
            }
            int slot = -1;
            if (vecI32VarSlot(*rhs.a, slot) && slot == target) {
                rhsExpr = rhs.b.get();
            } else if (vecI32VarSlot(*rhs.b, slot) && slot == target) {
                rhsExpr = rhs.a.get();
            } else {
                return false;
            }
            subtract = false;
        } else {
            return false;
        }
        accSlot = target;
        return rhsExpr != nullptr;
    }

    bool vecParseConstDelta(const Expr& e, int iSlot, int& accSlot,
                            std::uint32_t& delta) const {
        if (e.kind != Expr::Kind::Assign || !e.a || !e.b) return false;
        int target = -1;
        if (!vecI32VarSlot(*e.a, target) || target == iSlot) return false;
        std::uint32_t c = 0;
        if (e.op == TokenKind::PlusEq) {
            if (!vecI32Literal(*e.b, c)) return false;
            delta = c;
        } else if (e.op == TokenKind::MinusEq) {
            if (!vecI32Literal(*e.b, c)) return false;
            delta = 0u - c;
        } else if (e.op == TokenKind::Eq) {
            const Expr& rhs = *e.b;
            if (rhs.kind != Expr::Kind::Binary || !rhs.a || !rhs.b ||
                rhs.type != Type::I32) {
                return false;
            }
            int slot = -1;
            if (rhs.op == TokenKind::Plus) {
                if (vecI32VarSlot(*rhs.a, slot) && slot == target &&
                    vecI32Literal(*rhs.b, c)) {
                    delta = c;
                } else if (vecI32VarSlot(*rhs.b, slot) && slot == target &&
                           vecI32Literal(*rhs.a, c)) {
                    delta = c;
                } else {
                    return false;
                }
            } else if (rhs.op == TokenKind::Minus) {
                if (!vecI32VarSlot(*rhs.a, slot) || slot != target ||
                    !vecI32Literal(*rhs.b, c)) {
                    return false;
                }
                delta = 0u - c;
            } else {
                return false;
            }
        } else {
            return false;
        }
        accSlot = target;
        return true;
    }

    bool vecExtractMaskComparison(const Expr& e, int iSlot, std::uint32_t& mask,
                                  std::uint32_t& value) const {
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) return false;
        if (e.op != TokenKind::EqEq && e.op != TokenKind::BangEq) return false;
        const auto tryOrder = [&](const Expr& masked, const Expr& constant) {
            if (masked.kind != Expr::Kind::Binary || masked.op != TokenKind::Amp ||
                !masked.a || !masked.b || masked.type != Type::I32) {
                return false;
            }
            std::uint32_t maskBits = 0;
            const Expr* varSide = nullptr;
            if (vecI32Literal(*masked.b, maskBits) && masked.a->type == Type::I32) {
                varSide = masked.a.get();
            } else if (vecI32Literal(*masked.a, maskBits) && masked.b->type == Type::I32) {
                varSide = masked.b.get();
            } else {
                return false;
            }
            int slot = -1;
            if (!vecI32VarSlot(*varSide, slot) || slot != iSlot) return false;
            std::uint32_t valueBits = 0;
            if (!vecI32Literal(constant, valueBits)) return false;
            mask = maskBits;
            value = valueBits;
            return true;
        };
        return tryOrder(*e.a, *e.b) || tryOrder(*e.b, *e.a);
    }

    bool vecValidateCond(const Expr& e, int iSlot, VecLoopPlan& plan) const {
        if (e.type != Type::Bool) return false;
        if (e.kind == Expr::Kind::Binary && e.a && e.b &&
            (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe)) {
            std::vector<const Expr*> raw;
            vecCollectCondOps(e, e.op, raw);
            std::vector<const Expr*> kept;
            kept.reserve(raw.size());
            for (const Expr* op : raw) {
                if (e.op == TokenKind::AmpAmp) {
                    bool implied = false;
                    for (const Expr* prior : kept) {
                        if (conjunctImpliedBy(*prior, *op)) {
                            implied = true;
                            break;
                        }
                    }
                    if (implied) continue;
                }
                kept.push_back(op);
            }
            for (const Expr* op : kept) {
                if (!vecValidateCond(*op, iSlot, plan)) return false;
            }
            return true;
        }
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang) {
            return e.a && vecValidateCond(*e.a, iSlot, plan);
        }
        std::uint32_t mask = 0;
        std::uint32_t value = 0;
        if (!vecExtractMaskComparison(e, iSlot, mask, value)) return false;
        plan.addBroadcast(mask);
        if (value != 0) plan.addBroadcast(value);
        return true;
    }

    bool vecValidateExpr(const Expr& e, int iSlot, VecLoopPlan& plan) const {
        if (e.type != Type::I32) return false;
        std::uint32_t literalBits = 0;
        if (vecI32Literal(e, literalBits)) {
            plan.addBroadcast(literalBits);
            return true;
        }
        switch (e.kind) {
            case Expr::Kind::Var: {
                int slot = -1;
                return vecI32VarSlot(e, slot) && slot == iSlot;
            }
            case Expr::Kind::Unary: {
                if (!e.a || (e.op != TokenKind::Minus && e.op != TokenKind::Tilde)) return false;
                return vecValidateExpr(*e.a, iSlot, plan);
            }
            case Expr::Kind::Binary: {
                if (!e.a || !e.b) return false;
                if (e.op == TokenKind::Plus || e.op == TokenKind::Minus ||
                    e.op == TokenKind::Amp || e.op == TokenKind::Pipe ||
                    e.op == TokenKind::Caret) {
                    return vecValidateExpr(*e.a, iSlot, plan) &&
                           vecValidateExpr(*e.b, iSlot, plan);
                }
                if (e.op == TokenKind::LtLt || e.op == TokenKind::GtGt) {
                    if (!vecI32Literal(*e.b, literalBits)) return false;
                    return vecValidateExpr(*e.a, iSlot, plan);
                }
                if (e.op == TokenKind::Star) {
                    if (vecI32Literal(*e.b, literalBits)) {
                        return vecValidateExpr(*e.a, iSlot, plan);
                    }
                    if (vecI32Literal(*e.a, literalBits)) {
                        return vecValidateExpr(*e.b, iSlot, plan);
                    }
                    return false;
                }
                if (e.op == TokenKind::Slash || e.op == TokenKind::Percent) {
                    if (!vecI32Literal(*e.b, literalBits)) return false;
                    if (literalBits == 0 || (literalBits & (literalBits - 1)) != 0 ||
                        literalBits >= 0x80000000u) {
                        return false;
                    }
                    return vecValidateExpr(*e.a, iSlot, plan);
                }
                return false;
            }
            default:
                return false;
        }
    }

    int vecExprNeed(const Expr& e) const {
        std::uint32_t literalBits = 0;
        if (vecI32Literal(e, literalBits)) return 1;
        switch (e.kind) {
            case Expr::Kind::Var:
                return 1;
            case Expr::Kind::Unary:
                return std::max(2, e.a ? vecExprNeed(*e.a) : 1);
            case Expr::Kind::Binary: {
                if (e.op == TokenKind::LtLt || e.op == TokenKind::GtGt) {
                    return e.a ? vecExprNeed(*e.a) : 1;
                }
                if (e.op == TokenKind::Slash || e.op == TokenKind::Percent) {
                    return std::max(2, e.a ? vecExprNeed(*e.a) : 1);
                }
                if (e.op == TokenKind::Star) {
                    if (e.a && vecI32Literal(*e.a, literalBits)) {
                        return std::max(2, vecExprNeed(*e.b));
                    }
                    if (e.b && vecI32Literal(*e.b, literalBits)) {
                        return std::max(2, vecExprNeed(*e.a));
                    }
                    return 4;
                }
                if (e.a && e.b) {
                    return std::max(vecExprNeed(*e.a), 1 + vecExprNeed(*e.b));
                }
                return 4;
            }
            default:
                return 4;
        }
    }

    void vecCollectCondOps(const Expr& e, TokenKind op,
                           std::vector<const Expr*>& out) const {
        if (e.kind == Expr::Kind::Binary && e.op == op && e.a && e.b) {
            vecCollectCondOps(*e.a, op, out);
            vecCollectCondOps(*e.b, op, out);
        } else {
            out.push_back(&e);
        }
    }

    int vecCondNeed(const Expr& e) const {
        if (e.kind == Expr::Kind::Binary && e.a && e.b &&
            (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe)) {
            std::vector<const Expr*> ops;
            vecCollectCondOps(e, e.op, ops);
            std::vector<int> needs;
            needs.reserve(ops.size());
            for (const Expr* op : ops) needs.push_back(vecCondNeed(*op));
            std::sort(needs.begin(), needs.end(),
                      [](int left, int right) { return left > right; });
            if (needs.size() <= 1) return needs.empty() ? 4 : needs[0];
            return std::max(needs[0], 1 + needs[1]);
        }
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang) {
            return std::max(2, e.a ? vecCondNeed(*e.a) : 2);
        }
        return 2;
    }

    bool vecParseFillMul(const Expr& e, int iSlot, std::uint32_t& a) const {
        if (e.type != Type::I32 || e.kind != Expr::Kind::Binary || e.op != TokenKind::Star ||
            !e.a || !e.b) {
            return false;
        }
        int slot = -1;
        if (vecI32VarSlot(*e.a, slot) && slot == iSlot && vecI32Literal(*e.b, a)) {
            return true;
        }
        if (vecI32VarSlot(*e.b, slot) && slot == iSlot && vecI32Literal(*e.a, a)) {
            return true;
        }
        return false;
    }

    bool vecParseFillValue(const Expr& e, int iSlot, std::uint32_t& a,
                           std::uint32_t& b) const {
        if (e.type != Type::I32 || e.kind != Expr::Kind::Binary || e.op != TokenKind::Amp ||
            !e.a || !e.b) {
            return false;
        }
        std::uint32_t maskBits = 0;
        const Expr* inner = nullptr;
        if (vecI32Literal(*e.b, maskBits) && maskBits == 255) {
            inner = e.a.get();
        } else if (vecI32Literal(*e.a, maskBits) && maskBits == 255) {
            inner = e.b.get();
        } else {
            return false;
        }
        if (inner->type != Type::I32 || inner->kind != Expr::Kind::Binary ||
            inner->op != TokenKind::Plus || !inner->a || !inner->b) {
            return false;
        }
        if (vecI32Literal(*inner->b, b) && vecParseFillMul(*inner->a, iSlot, a)) return true;
        if (vecI32Literal(*inner->a, b) && vecParseFillMul(*inner->b, iSlot, a)) return true;
        return false;
    }

    bool vecParseFillCall(const Expr& e, int iSlot, int& bufferSlot,
                          std::uint32_t& a, std::uint32_t& b) const {
        if (e.kind != Expr::Kind::Call || e.builtin != "$Buffer.WriteByte" ||
            e.args.size() != 3 || e.type != Type::Void) {
            return false;
        }
        if (!e.args[0] || !e.args[1] || !e.args[2]) return false;
        int base = -1;
        if (!vecBufferVarSlot(*e.args[0], base)) return false;
        int index = -1;
        if (!vecI32VarSlot(*e.args[1], index) || index != iSlot) return false;
        if (!vecParseFillValue(*e.args[2], iSlot, a, b)) return false;
        bufferSlot = base;
        return true;
    }

    bool vecParseByteRead(const Expr& e, int iSlot, int& bufferSlot) const {
        if (e.kind != Expr::Kind::Call || e.builtin != "$Buffer.ReadByte" ||
            e.args.size() != 2 || e.type != Type::I32) {
            return false;
        }
        if (!e.args[0] || !e.args[1]) return false;
        int base = -1;
        if (!vecBufferVarSlot(*e.args[0], base)) return false;
        int index = -1;
        if (!vecI32VarSlot(*e.args[1], index) || index != iSlot) return false;
        bufferSlot = base;
        return true;
    }

    bool vecParseSumUpdate(const Expr& e, int iSlot, int& accSlot,
                           int& bufferSlot) const {
        if (e.kind != Expr::Kind::Assign || !e.a || !e.b) return false;
        int target = -1;
        if (!vecI32VarSlot(*e.a, target) || target == iSlot) return false;
        if (e.op == TokenKind::PlusEq) {
            if (!vecParseByteRead(*e.b, iSlot, bufferSlot)) return false;
        } else if (e.op == TokenKind::Eq) {
            const Expr& rhs = *e.b;
            if (rhs.kind != Expr::Kind::Binary || rhs.op != TokenKind::Plus ||
                !rhs.a || !rhs.b || rhs.type != Type::I32) {
                return false;
            }
            int slot = -1;
            if (vecI32VarSlot(*rhs.a, slot) && slot == target) {
                if (!vecParseByteRead(*rhs.b, iSlot, bufferSlot)) return false;
            } else if (vecI32VarSlot(*rhs.b, slot) && slot == target) {
                if (!vecParseByteRead(*rhs.a, iSlot, bufferSlot)) return false;
            } else {
                return false;
            }
        } else {
            return false;
        }
        accSlot = target;
        return true;
    }

    static constexpr int kVecResolveMaxDepth = 8;
    static constexpr int kVecResolveMaxNodes = 256;

    struct VecResolveState {
        int depth = 0;
        int nodes = 0;
        std::vector<int> active;
    };

    static std::unique_ptr<Expr> vecCloneExprShape(const Expr& e) {
        auto out = std::make_unique<Expr>();
        out->kind = e.kind;
        out->loc = e.loc;
        out->type = e.type;
        out->castType = e.castType;
        out->mode = e.mode;
        out->indirect = e.indirect;
        out->take = e.take;
        out->constant = e.constant;
        out->builtin = e.builtin;
        out->intValue = e.intValue;
        out->intOverflow = e.intOverflow;
        out->boolValue = e.boolValue;
        out->op = e.op;
        out->name = e.name;
        out->symbol = e.symbol;
        out->field = e.field;
        out->enumId = e.enumId;
        out->variant = e.variant;
        out->discriminant = e.discriminant;
        out->exhaustive = e.exhaustive;
        return out;
    }

    static bool vecResolveAccount(VecResolveState& st) {
        if (st.nodes >= kVecResolveMaxNodes) return false;
        ++st.nodes;
        return true;
    }

    std::unique_ptr<Expr> vecCloneResolvedExpr(const Expr& e, VecResolveState& st) const {
        if (!vecResolveAccount(st)) return nullptr;
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::Var:
                return vecCloneExprShape(e);
            case Expr::Kind::Unary: {
                if (!e.a) return nullptr;
                auto out = vecCloneExprShape(e);
                out->a = vecCloneResolvedExpr(*e.a, st);
                return out->a ? std::move(out) : nullptr;
            }
            case Expr::Kind::Binary: {
                if (!e.a || !e.b) return nullptr;
                auto out = vecCloneExprShape(e);
                out->a = vecCloneResolvedExpr(*e.a, st);
                if (!out->a) return nullptr;
                out->b = vecCloneResolvedExpr(*e.b, st);
                return out->b ? std::move(out) : nullptr;
            }
            default:
                return nullptr;
        }
    }

    std::unique_ptr<Expr> vecResolveIntLiteral(const Expr& proto, std::uint64_t value,
                                               VecResolveState& st) const {
        if (!vecResolveAccount(st)) return nullptr;
        auto out = vecCloneExprShape(proto);
        out->kind = Expr::Kind::IntLit;
        out->type = Type::I32;
        out->mode = Mode::Value;
        out->indirect = false;
        out->take = false;
        out->builtin.clear();
        out->name.clear();
        out->op = TokenKind::End;
        out->intValue = value & 0xFFFFFFFFULL;
        out->intOverflow = false;
        out->symbol = -1;
        return out;
    }

    const Function* vecInlineCallCandidate(const Expr& call) const {
        if (!call.builtin.empty() || call.symbol < 0 || call.type != Type::I32 ||
            static_cast<std::size_t>(call.symbol) >= program_.functions.size()) {
            return nullptr;
        }
        const Function& fn = *program_.functions[static_cast<std::size_t>(call.symbol)];
        if (fn.isExternal() || fn.isUnsafe || fn.isExport || fn.isMethod ||
            fn.returnType != Type::I32 || !fn.body || fn.body->unsafeBlock ||
            fn.body->stmts.size() != 1 || fn.params.size() > 4 ||
            fn.params.size() != call.args.size()) {
            return nullptr;
        }
        const Stmt* stmt = fn.body->stmts.front().get();
        if (!stmt || stmt->kind != Stmt::Kind::Return || !stmt->expr) return nullptr;
        int purityBudget = 16;
        if (!isPure(*stmt->expr, &purityBudget)) return nullptr;
        if (stmt->expr->type != Type::I32) return nullptr;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            const Param& p = fn.params[i];
            const Expr* arg = call.args[i].get();
            if (!arg || p.mode != Mode::Value || p.type != Type::I32 ||
                p.slot != static_cast<int>(i) ||
                arg->mode != Mode::Value || arg->type != Type::I32 ||
                arg->take || arg->indirect) {
                return nullptr;
            }
        }
        return &fn;
    }

    std::unique_ptr<Expr> vecResolveInlineCall(const Expr& call, VecResolveState& st) const {
        const Function* fn = vecInlineCallCandidate(call);
        if (!fn || st.depth >= kVecResolveMaxDepth) return nullptr;
        ++st.depth;
        std::vector<std::unique_ptr<Expr>> args;
        args.reserve(call.args.size());
        bool ok = true;
        for (const auto& arg : call.args) {
            auto resolved = vecResolveExpr(*arg, st, nullptr);
            if (!resolved) {
                ok = false;
                break;
            }
            args.push_back(std::move(resolved));
        }
        std::unique_ptr<Expr> out;
        if (ok) {
            if (std::find(st.active.begin(), st.active.end(), call.symbol) != st.active.end()) {
                ok = false;
            } else {
                const Stmt& stmt = *fn->body->stmts.front();
                std::vector<const Expr*> subst;
                subst.reserve(args.size());
                for (const auto& arg : args) subst.push_back(arg.get());
                std::vector<bool> used(args.size(), false);
                st.active.push_back(call.symbol);
                out = vecResolveExpr(*stmt.expr, st, &subst, &used);
                st.active.pop_back();
                if (out) {
                    for (std::size_t i = 0; i < used.size(); ++i) {
                        if (used[i]) continue;
                        const Expr& arg = *call.args[i];
                        if (!isLeaf(arg) || arg.indirect || arg.take) {
                            out.reset();
                            break;
                        }
                    }
                }
            }
        }
        --st.depth;
        return out;
    }

    std::unique_ptr<Expr> vecResolveExpr(const Expr& e, VecResolveState& st,
                                         const std::vector<const Expr*>* params,
                                         std::vector<bool>* usedParams = nullptr) const {
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::StringLit:
                if (!vecResolveAccount(st)) return nullptr;
                return vecCloneExprShape(e);
            case Expr::Kind::Var: {
                if (params) {
                    if (e.symbol < 0 || static_cast<std::size_t>(e.symbol) >= params->size() ||
                        !(*params)[static_cast<std::size_t>(e.symbol)] ||
                        e.mode != Mode::Value || e.indirect || e.take || e.type != Type::I32) {
                        return nullptr;
                    }
                    if (usedParams) {
                        (*usedParams)[static_cast<std::size_t>(e.symbol)] = true;
                    }
                    return vecCloneResolvedExpr(*(*params)[static_cast<std::size_t>(e.symbol)], st);
                }
                if (!vecResolveAccount(st)) return nullptr;
                return vecCloneExprShape(e);
            }
            case Expr::Kind::Unary: {
                if (!e.a || !vecResolveAccount(st)) return nullptr;
                auto out = vecCloneExprShape(e);
                out->a = vecResolveExpr(*e.a, st, params, usedParams);
                return out->a ? std::move(out) : nullptr;
            }
            case Expr::Kind::Binary: {
                if (!e.a || !e.b || !vecResolveAccount(st)) return nullptr;
                auto out = vecCloneExprShape(e);
                out->a = vecResolveExpr(*e.a, st, params, usedParams);
                if (!out->a) return nullptr;
                out->b = vecResolveExpr(*e.b, st, params, usedParams);
                return out->b ? std::move(out) : nullptr;
            }
            case Expr::Kind::Call: {
                std::uint64_t folded = 0;
                if (e.type == Type::I32 && !e.take && foldStringConstant(e, folded)) {
                    return vecResolveIntLiteral(e, folded, st);
                }
                return vecResolveInlineCall(e, st);
            }
            default:
                return nullptr;
        }
    }

    std::unique_ptr<Expr> vecResolveLoopUpdate(const Expr& expr) const {
        if (!stateEnabled() || expr.kind != Expr::Kind::Assign || !expr.a || !expr.b ||
            expr.take || expr.indirect || expr.type != Type::I32) {
            return nullptr;
        }
        VecResolveState st;
        if (!vecResolveAccount(st)) return nullptr;
        auto out = vecCloneExprShape(expr);
        out->a = vecCloneResolvedExpr(*expr.a, st);
        if (!out->a) return nullptr;
        out->b = vecResolveExpr(*expr.b, st, nullptr);
        if (!out->b) return nullptr;
        return out;
    }

    bool analyzeVectorLoop(Stmt& s, VecLoopPlan& plan) const {
        if (!s.expr || !s.thenBranch || s.unsafeBlock) return false;
        if (s.thenBranch->kind != Stmt::Kind::Block || s.thenBranch->unsafeBlock) return false;
        auto& stmts = s.thenBranch->stmts;
        if (stmts.size() != 2 || !stmts[0] || !stmts[1]) return false;
        if (stmts[0]->unsafeBlock || stmts[1]->unsafeBlock) return false;
        if (stmts[1]->kind != Stmt::Kind::ExprStmt || !stmts[1]->expr) return false;
        int iSlot = -1;
        bool le = false;
        bool limitLiteral = false;
        std::uint32_t limitBits = 0;
        int limitSlot = -1;
        if (!vecParseBound(*s.expr, true, iSlot, le, limitLiteral, limitBits, limitSlot)) {
            return false;
        }
        if (!vecCanonicalIncrement(*stmts[1]->expr, iSlot)) return false;

        if (stmts[0]->kind == Stmt::Kind::ExprStmt && stmts[0]->expr) {
            const Expr& rawExpr = *stmts[0]->expr;
            std::unique_ptr<Expr> resolvedExpr;
            if (rawExpr.kind == Expr::Kind::Assign) {
                resolvedExpr = vecResolveLoopUpdate(rawExpr);
            }
            const Expr& expr = resolvedExpr ? *resolvedExpr : rawExpr;
            if (expr.kind == Expr::Kind::Assign) {
                int parsedAcc = -1;
                int parsedBuffer = -1;
                if (vecParseSumUpdate(expr, iSlot, parsedAcc, parsedBuffer)) {
                    if (le) return false;
                    if (limitSlot >= 0 && (limitSlot == parsedAcc || limitSlot == iSlot)) {
                        return false;
                    }
                    plan.kind = VecLoopPlan::Kind::Sum;
                    plan.iSlot = iSlot;
                    plan.le = false;
                    plan.limitLiteral = limitLiteral;
                    plan.limitBits = limitBits;
                    plan.limitSlot = limitSlot;
                    plan.accSlot = parsedAcc;
                    plan.bufferSlot = parsedBuffer;
                    return true;
                }
                bool parsedSubtract = false;
                const Expr* parsedRhs = nullptr;
                if (!vecParseAccUpdate(expr, iSlot, parsedAcc, parsedSubtract, parsedRhs)) {
                    return false;
                }
                if (parsedAcc == iSlot) return false;
                if (limitSlot >= 0 && (limitSlot == parsedAcc || limitSlot == iSlot)) {
                    return false;
                }
                if (!vecValidateExpr(*parsedRhs, iSlot, plan)) return false;
                if (vecExprNeed(*parsedRhs) > 3) return false;
                plan.kind = VecLoopPlan::Kind::Loop;
                plan.iSlot = iSlot;
                plan.le = le;
                plan.limitLiteral = limitLiteral;
                plan.limitBits = limitBits;
                plan.limitSlot = limitSlot;
                plan.accSlot = parsedAcc;
                plan.accSubtract = parsedSubtract;
                plan.accExpr = parsedRhs;
                if (resolvedExpr) plan.resolvedExpr = std::move(resolvedExpr);
                plan.constOffset0 = plan.addConst({0, 1, 2, 3});
                plan.constBcast4 = plan.addBroadcast(4);
                plan.constBcast8 = plan.addBroadcast(8);
                return true;
            }
            if (expr.kind == Expr::Kind::Call) {
                if (le) return false;
                int parsedBuffer = -1;
                std::uint32_t a = 0;
                std::uint32_t b = 0;
                if (!vecParseFillCall(expr, iSlot, parsedBuffer, a, b)) return false;
                if (limitSlot >= 0 && limitSlot == iSlot) return false;
                plan.kind = VecLoopPlan::Kind::Fill;
                plan.iSlot = iSlot;
                plan.le = false;
                plan.limitLiteral = limitLiteral;
                plan.limitBits = limitBits;
                plan.limitSlot = limitSlot;
                plan.bufferSlot = parsedBuffer;
                plan.fillA = a;
                plan.fillB = b;
                std::array<std::uint32_t, 4> lanes{};
                for (std::uint32_t j = 0; j < 4; ++j) {
                    std::uint32_t word = 0;
                    for (std::uint32_t k = 0; k < 4; ++k) {
                        const std::uint32_t value = ((4 * j + k) * a) & 255u;
                        word |= value << (8 * k);
                    }
                    lanes[j] = word;
                }
                plan.fillOffset = plan.addConst(lanes);
                const std::uint32_t step16 = (16u * a) & 255u;
                const std::uint32_t step32 = (32u * a) & 255u;
                plan.fillStep16 = plan.addBroadcast(step16 * 0x01010101u);
                plan.fillStep32 = plan.addBroadcast(step32 * 0x01010101u);
                return true;
            }
            return false;
        }

        if (stmts[0]->kind != Stmt::Kind::If || !stmts[0]->expr) return false;
        const Stmt& ifStmt = *stmts[0];
        if (ifStmt.elseBranch) return false;
        if (!ifStmt.thenBranch || ifStmt.thenBranch->unsafeBlock) return false;
        const Stmt* inner = nullptr;
        if (ifStmt.thenBranch->kind == Stmt::Kind::Block) {
            if (ifStmt.thenBranch->stmts.size() != 1 || !ifStmt.thenBranch->stmts[0] ||
                ifStmt.thenBranch->stmts[0]->unsafeBlock) {
                return false;
            }
            inner = ifStmt.thenBranch->stmts[0].get();
        } else {
            inner = ifStmt.thenBranch.get();
        }
        if (!inner || inner->kind != Stmt::Kind::ExprStmt || !inner->expr) return false;
        int parsedAcc = -1;
        std::uint32_t delta = 0;
        if (!vecParseConstDelta(*inner->expr, iSlot, parsedAcc, delta)) return false;
        if (parsedAcc == iSlot) return false;
        if (limitSlot >= 0 && (limitSlot == parsedAcc || limitSlot == iSlot)) return false;
        if (!vecValidateCond(*ifStmt.expr, iSlot, plan)) return false;
        if (vecCondNeed(*ifStmt.expr) > 3) return false;
        if (delta != 0 && delta != 1 && delta != 0xFFFFFFFFu) plan.addBroadcast(delta);
        plan.kind = VecLoopPlan::Kind::Loop;
        plan.iSlot = iSlot;
        plan.le = le;
        plan.limitLiteral = limitLiteral;
        plan.limitBits = limitBits;
        plan.limitSlot = limitSlot;
        plan.accSlot = parsedAcc;
        plan.conditional = true;
        plan.condExpr = ifStmt.expr.get();
        plan.condDelta = delta;
        plan.constOffset0 = plan.addConst({0, 1, 2, 3});
        plan.constBcast4 = plan.addBroadcast(4);
        plan.constBcast8 = plan.addBroadcast(8);
        return true;
    }

    int vecPopFree(std::vector<int>& free) const {
        if (free.empty()) throw std::logic_error("vector register exhaustion");
        const int reg = free.back();
        free.pop_back();
        return reg;
    }

    void vecLoadConst(unsigned xmm, const VecLoopPlan& plan,
                      const std::array<std::uint32_t, 4>& lanes) {
        for (std::size_t i = 0; i < plan.constants.size(); ++i) {
            if (plan.constants[i].lanes == lanes) {
                asm_.movdquXmmLoad(xmm, x64::Reg::RBP, plan.constantDisps[i]);
                return;
            }
        }
        throw std::logic_error("missing vector constant");
    }

    void vecLoadConstIndex(unsigned xmm, const VecLoopPlan& plan, int index) {
        if (index < 0 || static_cast<std::size_t>(index) >= plan.constantDisps.size()) {
            throw std::logic_error("invalid vector constant");
        }
        asm_.movdquXmmLoad(xmm, x64::Reg::RBP, plan.constantDisps[static_cast<std::size_t>(index)]);
    }

    void vecLoadBroadcast(unsigned xmm, const VecLoopPlan& plan, std::uint32_t bits) {
        vecLoadConst(xmm, plan, {bits, bits, bits, bits});
    }

    void vecNegate(int reg, std::vector<int>& free) {
        const int t = vecPopFree(free);
        asm_.pxorXmm(t, t);
        asm_.psubdXmm(t, static_cast<unsigned>(reg));
        asm_.movdqaXmm(static_cast<unsigned>(reg), static_cast<unsigned>(t));
        free.push_back(t);
    }

    void emitVecMulConst(int dst, std::uint32_t bits, std::vector<int>& free) {
        bits &= 0xFFFFFFFFu;
        if (bits == 0) {
            asm_.pxorXmm(static_cast<unsigned>(dst), static_cast<unsigned>(dst));
            return;
        }
        if ((bits & (bits - 1)) == 0) {
            asm_.pslldXmmImm(static_cast<unsigned>(dst),
                             static_cast<std::uint8_t>(std::countr_zero(bits)));
            return;
        }
        bool neg = false;
        std::uint32_t mag = bits;
        if ((bits & 0x80000000u) != 0) {
            neg = true;
            mag = 0u - bits;
        }
        if ((mag & (mag - 1)) == 0) {
            asm_.pslldXmmImm(static_cast<unsigned>(dst),
                             static_cast<std::uint8_t>(std::countr_zero(mag)));
        } else if (((mag + 1) & mag) == 0) {
            const int k = static_cast<int>(std::countr_zero(mag + 1));
            const int t = vecPopFree(free);
            asm_.movdqaXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
            asm_.pslldXmmImm(static_cast<unsigned>(dst), static_cast<std::uint8_t>(k));
            asm_.psubdXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
            free.push_back(t);
        } else if (((mag - 1) & (mag - 2)) == 0) {
            const int k = static_cast<int>(std::countr_zero(mag - 1));
            const int t = vecPopFree(free);
            asm_.movdqaXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
            asm_.pslldXmmImm(static_cast<unsigned>(dst), static_cast<std::uint8_t>(k));
            asm_.padddXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
            free.push_back(t);
        } else {
            const int h = 31 - static_cast<int>(std::countl_zero(mag));
            const int acc = vecPopFree(free);
            asm_.movdqaXmm(static_cast<unsigned>(acc), static_cast<unsigned>(dst));
            for (int k = h - 1; k >= 0; --k) {
                asm_.padddXmm(static_cast<unsigned>(acc), static_cast<unsigned>(acc));
                if ((mag & (1u << k)) != 0) {
                    asm_.padddXmm(static_cast<unsigned>(acc), static_cast<unsigned>(dst));
                }
            }
            asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(acc));
            free.push_back(acc);
        }
        if (neg) vecNegate(dst, free);
    }

    void emitVecDivModPow2(int dst, TokenKind op, int shift, std::vector<int>& free) {
        if (shift == 0) {
            if (op == TokenKind::Percent) {
                asm_.pxorXmm(static_cast<unsigned>(dst), static_cast<unsigned>(dst));
            }
            return;
        }
        const int t = vecPopFree(free);
        if (op == TokenKind::Slash) {
            asm_.movdqaXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
            asm_.psradXmmImm(static_cast<unsigned>(t), 31);
            asm_.psrldXmmImm(static_cast<unsigned>(t), static_cast<std::uint8_t>(32 - shift));
            asm_.padddXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
            asm_.psradXmmImm(static_cast<unsigned>(dst), static_cast<std::uint8_t>(shift));
        } else {
            asm_.movdqaXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
            asm_.psradXmmImm(static_cast<unsigned>(dst), 31);
            asm_.psrldXmmImm(static_cast<unsigned>(dst), static_cast<std::uint8_t>(32 - shift));
            asm_.padddXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
            asm_.psradXmmImm(static_cast<unsigned>(dst), static_cast<std::uint8_t>(shift));
            asm_.pslldXmmImm(static_cast<unsigned>(dst), static_cast<std::uint8_t>(shift));
            asm_.psubdXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
            asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
        }
        free.push_back(t);
    }

    bool vecFusedPow2Pair(const Expr& e, int iSlot, const Expr*& slash, const Expr*& mod,
                          std::uint32_t* divisor = nullptr) const {
        slash = nullptr;
        mod = nullptr;
        if (e.kind != Expr::Kind::Binary || e.op != TokenKind::Plus || !e.a || !e.b) {
            return false;
        }
        if (e.a->kind == Expr::Kind::Binary && e.a->op == TokenKind::Slash &&
            e.b->kind == Expr::Kind::Binary && e.b->op == TokenKind::Percent) {
            slash = e.a.get();
            mod = e.b.get();
        } else if (e.a->kind == Expr::Kind::Binary && e.a->op == TokenKind::Percent &&
                   e.b->kind == Expr::Kind::Binary && e.b->op == TokenKind::Slash) {
            slash = e.b.get();
            mod = e.a.get();
        } else {
            return false;
        }
        if (!slash->a || !slash->b || !mod->a || !mod->b) return false;
        int slashSlot = -1;
        int modSlot = -1;
        std::uint32_t slashDiv = 0;
        std::uint32_t modDiv = 0;
        if (!vecI32VarSlot(*slash->a, slashSlot) || slashSlot != iSlot ||
            !vecI32VarSlot(*mod->a, modSlot) || modSlot != iSlot ||
            !vecI32Literal(*slash->b, slashDiv) || !vecI32Literal(*mod->b, modDiv)) {
            return false;
        }
        if (slashDiv != modDiv || slashDiv == 0 || (slashDiv & (slashDiv - 1)) != 0 ||
            slashDiv >= 0x80000000u) {
            return false;
        }
        if (divisor) *divisor = slashDiv;
        return true;
    }

    void emitVecExprInto(const Expr& e, int lane, int dst, std::vector<int>& free,
                         const VecLoopPlan& plan) {
        std::uint32_t literalBits = 0;
        if (vecI32Literal(e, literalBits)) {
            vecLoadBroadcast(static_cast<unsigned>(dst), plan, literalBits);
            return;
        }
        if (e.kind == Expr::Kind::Var) {
            asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
            return;
        }
        if (e.kind == Expr::Kind::Unary) {
            emitVecExprInto(*e.a, lane, dst, free, plan);
            if (e.op == TokenKind::Minus) {
                vecNegate(dst, free);
            } else {
                const int t = vecPopFree(free);
                asm_.pcmpeqdXmm(static_cast<unsigned>(t), static_cast<unsigned>(t));
                asm_.pxorXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                free.push_back(t);
            }
            return;
        }
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) {
            throw std::logic_error("invalid vector expression");
        }
        if (e.op == TokenKind::LtLt || e.op == TokenKind::GtGt) {
            if (!vecI32Literal(*e.b, literalBits)) throw std::logic_error("invalid vector shift");
            emitVecExprInto(*e.a, lane, dst, free, plan);
            const std::uint8_t count = static_cast<std::uint8_t>(literalBits & 31u);
            if (count != 0) {
                if (e.op == TokenKind::LtLt) {
                    asm_.pslldXmmImm(static_cast<unsigned>(dst), count);
                } else {
                    asm_.psradXmmImm(static_cast<unsigned>(dst), count);
                }
            }
            return;
        }
        if (e.op == TokenKind::Star) {
            if (vecI32Literal(*e.b, literalBits)) {
                emitVecExprInto(*e.a, lane, dst, free, plan);
            } else if (vecI32Literal(*e.a, literalBits)) {
                emitVecExprInto(*e.b, lane, dst, free, plan);
            } else {
                throw std::logic_error("invalid vector multiply");
            }
            emitVecMulConst(dst, literalBits, free);
            return;
        }
        if (e.op == TokenKind::Slash || e.op == TokenKind::Percent) {
            if (!vecI32Literal(*e.b, literalBits) || literalBits == 0) {
                throw std::logic_error("invalid vector divide");
            }
            emitVecExprInto(*e.a, lane, dst, free, plan);
            emitVecDivModPow2(dst, e.op, static_cast<int>(std::countr_zero(literalBits)), free);
            return;
        }
        if (e.op == TokenKind::Plus) {
            const Expr* slash = nullptr;
            const Expr* mod = nullptr;
            std::uint32_t slashDiv = 0;
            if (vecFusedPow2Pair(e, plan.iSlot, slash, mod, &slashDiv)) {
                const int shift = static_cast<int>(std::countr_zero(slashDiv));
                if (slashDiv == 1) {
                    asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
                    return;
                }
                if (plan.hoistPow2ClearReg >= 0 && shift == plan.hoistPow2Shift) {
                    const int t = vecPopFree(free);
                    asm_.movdqaXmm(static_cast<unsigned>(t), static_cast<unsigned>(lane));
                    asm_.psradXmmImm(static_cast<unsigned>(t), 31);
                    asm_.psrldXmmImm(static_cast<unsigned>(t),
                                     static_cast<std::uint8_t>(32 - shift));
                    asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
                    asm_.padddXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                    asm_.movdqaXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
                    asm_.psradXmmImm(static_cast<unsigned>(dst),
                                     static_cast<std::uint8_t>(shift));
                    asm_.pandXmm(static_cast<unsigned>(t),
                                 static_cast<unsigned>(plan.hoistPow2ClearReg));
                    asm_.psubdXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
                    asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
                    asm_.psubdXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                    free.push_back(t);
                    return;
                }
                asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
                emitVecDivModPow2(dst, TokenKind::Slash, shift, free);
                const int t = vecPopFree(free);
                asm_.movdqaXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
                asm_.pslldXmmImm(static_cast<unsigned>(dst),
                                 static_cast<std::uint8_t>(shift));
                asm_.psubdXmm(static_cast<unsigned>(t), static_cast<unsigned>(dst));
                asm_.movdqaXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
                asm_.padddXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                free.push_back(t);
                return;
            }
        }
        emitVecExprInto(*e.a, lane, dst, free, plan);
        const int t = vecPopFree(free);
        emitVecExprInto(*e.b, lane, t, free, plan);
        switch (e.op) {
            case TokenKind::Plus:
                asm_.padddXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                break;
            case TokenKind::Minus:
                asm_.psubdXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                break;
            case TokenKind::Amp:
                asm_.pandXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                break;
            case TokenKind::Pipe:
                asm_.porXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                break;
            case TokenKind::Caret:
                asm_.pxorXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
                break;
            default:
                throw std::logic_error("invalid vector binary");
        }
        free.push_back(t);
    }

    void emitVecCondInto(const Expr& e, int lane, int dst, std::vector<int>& free,
                         const VecLoopPlan& plan) {
        if (e.kind == Expr::Kind::Binary && e.a && e.b &&
            (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe)) {
            std::vector<const Expr*> raw;
            vecCollectCondOps(e, e.op, raw);
            std::vector<const Expr*> ops;
            ops.reserve(raw.size());
            for (const Expr* op : raw) {
                if (e.op == TokenKind::AmpAmp) {
                    bool implied = false;
                    for (const Expr* prior : ops) {
                        if (conjunctImpliedBy(*prior, *op)) {
                            implied = true;
                            break;
                        }
                    }
                    if (implied) continue;
                }
                ops.push_back(op);
            }
            std::stable_sort(ops.begin(), ops.end(), [&](const Expr* x, const Expr* y) {
                return vecCondNeed(*x) > vecCondNeed(*y);
            });
            if (ops.empty()) throw std::logic_error("empty vector condition");
            emitVecCondInto(*ops[0], lane, dst, free, plan);
            for (std::size_t i = 1; i < ops.size(); ++i) {
                const int rhs = vecPopFree(free);
                emitVecCondInto(*ops[i], lane, rhs, free, plan);
                if (e.op == TokenKind::AmpAmp) {
                    asm_.pandXmm(static_cast<unsigned>(dst), static_cast<unsigned>(rhs));
                } else {
                    asm_.porXmm(static_cast<unsigned>(dst), static_cast<unsigned>(rhs));
                }
                free.push_back(rhs);
            }
            return;
        }
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang) {
            emitVecCondInto(*e.a, lane, dst, free, plan);
            const int t = vecPopFree(free);
            asm_.pcmpeqdXmm(static_cast<unsigned>(t), static_cast<unsigned>(t));
            asm_.pxorXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
            free.push_back(t);
            return;
        }
        std::uint32_t mask = 0;
        std::uint32_t value = 0;
        if (!vecExtractMaskComparison(e, plan.iSlot, mask, value)) {
            throw std::logic_error("invalid vector condition");
        }
        if (plan.hoistCondAtom) {
            asm_.movdqaXmm(static_cast<unsigned>(dst),
                           static_cast<unsigned>(plan.hoistCondMaskReg));
            asm_.pandXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
            asm_.pcmpeqdXmm(static_cast<unsigned>(dst),
                            static_cast<unsigned>(plan.hoistCondValueReg));
            return;
        }
        vecLoadBroadcast(static_cast<unsigned>(dst), plan, mask);
        asm_.pandXmm(static_cast<unsigned>(dst), static_cast<unsigned>(lane));
        const int t = vecPopFree(free);
        if (value == 0) asm_.pxorXmm(static_cast<unsigned>(t), static_cast<unsigned>(t));
        else vecLoadBroadcast(static_cast<unsigned>(t), plan, value);
        asm_.pcmpeqdXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
        if (e.op == TokenKind::BangEq) {
            asm_.pcmpeqdXmm(static_cast<unsigned>(t), static_cast<unsigned>(t));
            asm_.pxorXmm(static_cast<unsigned>(dst), static_cast<unsigned>(t));
        }
        free.push_back(t);
    }

    int vecExprScratch(const Expr& e, int iSlot) const {
        if (e.type != Type::I32) return 4;
        std::uint32_t bits = 0;
        if (vecI32Literal(e, bits)) return 0;
        switch (e.kind) {
            case Expr::Kind::Var:
                return 0;
            case Expr::Kind::Unary:
                return e.a ? std::max(vecExprScratch(*e.a, iSlot), 1) : 4;
            case Expr::Kind::Binary: {
                if (!e.a || !e.b) return 4;
                if (e.op == TokenKind::LtLt || e.op == TokenKind::GtGt) {
                    return vecExprScratch(*e.a, iSlot);
                }
                if (e.op == TokenKind::Star) {
                    if (vecI32Literal(*e.b, bits)) {
                        return std::max(vecExprScratch(*e.a, iSlot), 1);
                    }
                    if (vecI32Literal(*e.a, bits)) {
                        return std::max(vecExprScratch(*e.b, iSlot), 1);
                    }
                    return 4;
                }
                if (e.op == TokenKind::Slash || e.op == TokenKind::Percent) {
                    return std::max(vecExprScratch(*e.a, iSlot), 1);
                }
                const Expr* slash = nullptr;
                const Expr* mod = nullptr;
                if (e.op == TokenKind::Plus && vecFusedPow2Pair(e, iSlot, slash, mod)) {
                    return 1;
                }
                if (e.op == TokenKind::Plus || e.op == TokenKind::Minus ||
                    e.op == TokenKind::Amp || e.op == TokenKind::Pipe ||
                    e.op == TokenKind::Caret) {
                    return std::max(vecExprScratch(*e.a, iSlot),
                                    1 + vecExprScratch(*e.b, iSlot));
                }
                return 4;
            }
            default:
                return 4;
        }
    }

    int vecCondScratch(const Expr& e) const {
        if (e.kind == Expr::Kind::Binary && e.a && e.b &&
            (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe)) {
            std::vector<const Expr*> raw;
            vecCollectCondOps(e, e.op, raw);
            std::vector<const Expr*> ops;
            ops.reserve(raw.size());
            for (const Expr* op : raw) {
                if (e.op == TokenKind::AmpAmp) {
                    bool implied = false;
                    for (const Expr* prior : ops) {
                        if (conjunctImpliedBy(*prior, *op)) {
                            implied = true;
                            break;
                        }
                    }
                    if (implied) continue;
                }
                ops.push_back(op);
            }
            if (ops.empty()) return 0;
            std::stable_sort(ops.begin(), ops.end(), [&](const Expr* x, const Expr* y) {
                return vecCondNeed(*x) > vecCondNeed(*y);
            });
            int need = vecCondScratch(*ops[0]);
            for (std::size_t i = 1; i < ops.size(); ++i) {
                need = std::max(need, 1 + vecCondScratch(*ops[i]));
            }
            return need;
        }
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang && e.a) {
            return std::max(vecCondScratch(*e.a), 1);
        }
        return 1;
    }

    bool vecHoistableCondAtom(const Expr& e, int iSlot, std::uint32_t& mask,
                              std::uint32_t& value) const {
        const Expr* atom = nullptr;
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::AmpAmp) {
            std::vector<const Expr*> raw;
            vecCollectCondOps(e, e.op, raw);
            std::vector<const Expr*> ops;
            ops.reserve(raw.size());
            for (const Expr* op : raw) {
                bool implied = false;
                for (const Expr* prior : ops) {
                    if (conjunctImpliedBy(*prior, *op)) {
                        implied = true;
                        break;
                    }
                }
                if (!implied) ops.push_back(op);
            }
            if (ops.size() != 1) return false;
            atom = ops[0];
        } else if (e.kind == Expr::Kind::Binary && e.a && e.b &&
                   e.op != TokenKind::AmpAmp && e.op != TokenKind::PipePipe) {
            atom = &e;
        } else {
            return false;
        }
        if (!atom || atom->kind != Expr::Kind::Binary || !atom->a || !atom->b ||
            atom->op != TokenKind::EqEq) {
            return false;
        }
        return vecExtractMaskComparison(*atom, iSlot, mask, value);
    }

    bool vecFusedPow2Shift(const Expr& e, int iSlot, int& shift, bool& found) const {
        std::uint32_t literalBits = 0;
        if (vecI32Literal(e, literalBits)) return true;
        if (e.kind == Expr::Kind::Var) return true;
        if (e.kind == Expr::Kind::Unary) {
            return e.a && vecFusedPow2Shift(*e.a, iSlot, shift, found);
        }
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) return false;
        const Expr* slash = nullptr;
        const Expr* mod = nullptr;
        std::uint32_t divisor = 0;
        if (vecFusedPow2Pair(e, iSlot, slash, mod, &divisor)) {
            const int s = static_cast<int>(std::countr_zero(divisor));
            if (s != 0) {
                if (found && s != shift) return false;
                shift = s;
                found = true;
            }
            return true;
        }
        return vecFusedPow2Shift(*e.a, iSlot, shift, found) &&
               vecFusedPow2Shift(*e.b, iSlot, shift, found);
    }

    bool prepareVectorLoop(VecLoopPlan& plan) const {
        plan.hoistCondAtom = false;
        plan.hoistCondMask = 0;
        plan.hoistCondValue = 0;
        plan.hoistCondMaskReg = -1;
        plan.hoistCondValueReg = -1;
        plan.hoistStep8Reg = -1;
        plan.hoistPow2ClearReg = -1;
        plan.hoistPow2Shift = 0;
        plan.scratchCount = 2;
        if (plan.kind != VecLoopPlan::Kind::Loop) return true;

        const bool deltaSpecial = plan.condDelta == 0 || plan.condDelta == 1 ||
                                  plan.condDelta == 0xFFFFFFFFu;
        int scratch = 0;
        if (plan.conditional) {
            std::uint32_t mask = 0;
            std::uint32_t value = 0;
            if (plan.condExpr && deltaSpecial &&
                vecHoistableCondAtom(*plan.condExpr, plan.iSlot, mask, value)) {
                plan.hoistCondAtom = true;
                plan.hoistCondMask = mask;
                plan.hoistCondValue = value;
                scratch = 0;
            } else {
                scratch = plan.condExpr ? vecCondScratch(*plan.condExpr) : 2;
                if (!deltaSpecial) scratch = std::max(scratch, 1);
            }
        } else {
            scratch = plan.accExpr ? vecExprScratch(*plan.accExpr, plan.iSlot) : 2;
        }
        if (scratch > 2) return false;
        plan.scratchCount = scratch;
        if (plan.hoistCondAtom) {
            plan.hoistCondMaskReg = 4;
            plan.hoistCondValueReg = 5;
        } else if (2 - scratch >= 1) {
            int pow2Shift = 0;
            bool hasPow2 = false;
            const bool uniformPow2 = !plan.conditional && plan.accExpr &&
                vecFusedPow2Shift(*plan.accExpr, plan.iSlot, pow2Shift, hasPow2) && hasPow2;
            if (uniformPow2) {
                plan.hoistPow2ClearReg = 4;
                plan.hoistPow2Shift = pow2Shift;
            } else {
                plan.hoistStep8Reg = 4;
            }
        }
        return true;
    }

    void emitVectorLoop(VecLoopPlan& plan, std::uint32_t condLabel) {
        const int savedNext = nextSlot_;
        plan.constantDisps.assign(plan.constants.size(), 0);
        for (std::size_t i = 0; i < plan.constants.size(); ++i) {
            const int base = nextSlot_;
            nextSlot_ += 2;
            maxSlots_ = std::max(maxSlots_, nextSlot_);
            plan.constantDisps[i] = slotDisp(base + 1);
        }
        for (std::size_t i = 0; i < plan.constants.size(); ++i) {
            for (int j = 0; j < 4; ++j) {
                asm_.movRi(x64::Reg::RAX, plan.constants[i].lanes[static_cast<std::size_t>(j)], false);
                asm_.movStore(x64::Reg::RAX, x64::Reg::RBP,
                              plan.constantDisps[i] + 4 * j, false);
            }
        }

        loadSlot(x64::Reg::R8, plan.iSlot, Type::I32);
        asm_.movsxd(x64::Reg::R8, x64::Reg::R8);
        if (plan.limitLiteral) {
            const auto value = static_cast<std::int64_t>(static_cast<std::int32_t>(plan.limitBits));
            asm_.movRi(x64::Reg::R9, static_cast<std::uint64_t>(value), true);
        } else {
            loadSlot(x64::Reg::R9, plan.limitSlot, Type::I32);
            asm_.movsxd(x64::Reg::R9, x64::Reg::R9);
        }

        if (plan.kind == VecLoopPlan::Kind::Loop) {
            if (plan.le) {
                asm_.movRr(x64::Reg::RAX, x64::Reg::R9, true);
                asm_.subRr(x64::Reg::RAX, x64::Reg::R8, true);
                asm_.cmpImm(x64::Reg::RAX, 7, true);
                asm_.jccLabel(x64::Cond::L, condLabel);
                asm_.cmpImm(x64::Reg::R8, 2147483640, true);
                asm_.jccLabel(x64::Cond::G, condLabel);
                asm_.addImm(x64::Reg::RAX, 1, true);
            } else {
                asm_.movRr(x64::Reg::RAX, x64::Reg::R9, true);
                asm_.subRr(x64::Reg::RAX, x64::Reg::R8, true);
                asm_.cmpImm(x64::Reg::RAX, 8, true);
                asm_.jccLabel(x64::Cond::L, condLabel);
            }
            asm_.shiftImm(x64::ShiftOp::Shr, x64::Reg::RAX, 3, true);
            asm_.movdXmm(x64::Reg::R8, 0);
            asm_.pshufdXmm(0, 0, 0);
            vecLoadConstIndex(3, plan, plan.constOffset0);
            asm_.padddXmm(0, 3);
            asm_.movdqaXmm(1, 0);
            vecLoadConstIndex(3, plan, plan.constBcast4);
            asm_.padddXmm(1, 3);
            asm_.pxorXmm(2, 2);
            if (plan.hoistCondAtom) {
                vecLoadBroadcast(static_cast<unsigned>(plan.hoistCondMaskReg), plan,
                                 plan.hoistCondMask);
                if (plan.hoistCondValue == 0) {
                    asm_.pxorXmm(static_cast<unsigned>(plan.hoistCondValueReg),
                                 static_cast<unsigned>(plan.hoistCondValueReg));
                } else {
                    vecLoadBroadcast(static_cast<unsigned>(plan.hoistCondValueReg), plan,
                                     plan.hoistCondValue);
                }
            } else if (plan.hoistPow2ClearReg >= 0) {
                asm_.pcmpeqdXmm(static_cast<unsigned>(plan.hoistPow2ClearReg),
                                static_cast<unsigned>(plan.hoistPow2ClearReg));
                asm_.pslldXmmImm(static_cast<unsigned>(plan.hoistPow2ClearReg),
                                 static_cast<std::uint8_t>(plan.hoistPow2Shift));
            } else if (plan.hoistStep8Reg >= 0) {
                vecLoadConstIndex(static_cast<unsigned>(plan.hoistStep8Reg), plan,
                                  plan.constBcast8);
            }
            const std::uint32_t loopLabel = asm_.newLabel();
            asm_.bind(loopLabel);
            const auto scratchFree = [&]() {
                if (plan.scratchCount >= 2) return std::vector<int>{4, 5};
                if (plan.scratchCount == 1) return std::vector<int>{5};
                return std::vector<int>{};
            };
            for (int lane = 0; lane < 2; ++lane) {
                std::vector<int> free = scratchFree();
                if (plan.conditional) {
                    emitVecCondInto(*plan.condExpr, lane, 3, free, plan);
                    if (plan.condDelta == 1) {
                        asm_.psubdXmm(2, 3);
                    } else if (plan.condDelta == 0xFFFFFFFFu) {
                        asm_.padddXmm(2, 3);
                    } else if (plan.condDelta != 0) {
                        const int deltaReg = vecPopFree(free);
                        vecLoadBroadcast(static_cast<unsigned>(deltaReg), plan, plan.condDelta);
                        asm_.pandXmm(3, static_cast<unsigned>(deltaReg));
                        asm_.padddXmm(2, 3);
                        free.push_back(deltaReg);
                    }
                } else {
                    emitVecExprInto(*plan.accExpr, lane, 3, free, plan);
                    asm_.padddXmm(2, 3);
                }
            }
            asm_.addImm(x64::Reg::R8, 8, true);
            if (plan.hoistStep8Reg >= 0) {
                asm_.padddXmm(0, static_cast<unsigned>(plan.hoistStep8Reg));
                asm_.padddXmm(1, static_cast<unsigned>(plan.hoistStep8Reg));
            } else {
                vecLoadConstIndex(3, plan, plan.constBcast8);
                asm_.padddXmm(0, 3);
                asm_.padddXmm(1, 3);
            }
            asm_.subImm(x64::Reg::RAX, 1, true);
            asm_.jnzLabel(loopLabel);
            asm_.movdqaXmm(0, 2);
            asm_.pshufdXmm(0, 0, 0x4E);
            asm_.padddXmm(2, 0);
            asm_.pshufdXmm(0, 2, 0xB1);
            asm_.padddXmm(2, 0);
            asm_.movdFromXmm(x64::Reg::RAX, 2);
            loadSlot(x64::Reg::RCX, plan.accSlot, Type::I32);
            if (plan.accSubtract) asm_.subRr(x64::Reg::RCX, x64::Reg::RAX, false);
            else asm_.addRr(x64::Reg::RCX, x64::Reg::RAX, false);
            storeSlotTyped(x64::Reg::RCX, plan.accSlot, Type::I32);
            storeSlotTyped(x64::Reg::R8, plan.iSlot, Type::I32);
            nextSlot_ = savedNext;
            return;
        }

        asm_.testRr(x64::Reg::R8, true);
        asm_.jccLabel(x64::Cond::L, condLabel);
        loadSlot(x64::Reg::R10, plan.bufferSlot, Type::Buffer);
        asm_.movLoad(x64::Reg::R11, x64::Reg::R10, -8, true);
        asm_.testRr(x64::Reg::R11, true);
        asm_.jccLabel(x64::Cond::L, condLabel);
        asm_.cmpRr(x64::Reg::R9, x64::Reg::R11, true);
        const std::uint32_t keepCap = asm_.newLabel();
        asm_.jccLabel(x64::Cond::LE, keepCap);
        asm_.movRr(x64::Reg::R9, x64::Reg::R11, true);
        asm_.bind(keepCap);
        asm_.movRr(x64::Reg::RAX, x64::Reg::R9, true);
        asm_.subRr(x64::Reg::RAX, x64::Reg::R8, true);
        asm_.cmpImm(x64::Reg::RAX, 32, true);
        asm_.jccLabel(x64::Cond::L, condLabel);
        asm_.shiftImm(x64::ShiftOp::Shr, x64::Reg::RAX, 5, true);
        if (plan.kind == VecLoopPlan::Kind::Fill) {
            asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
        }
        asm_.addRr(x64::Reg::R10, x64::Reg::R8, true);
        const std::uint32_t loopLabel = asm_.newLabel();

        if (plan.kind == VecLoopPlan::Kind::Fill) {
            asm_.movRr(x64::Reg::RAX, x64::Reg::R8, false);
            if (plan.fillA == 0) {
                asm_.xorRr(x64::Reg::RAX, x64::Reg::RAX, false);
            } else if (plan.fillA != 1) {
                asm_.imulImm(x64::Reg::RAX, x64::Reg::RAX,
                             static_cast<std::int32_t>(plan.fillA), false);
            }
            if (plan.fillB != 0) {
                asm_.addImm(x64::Reg::RAX, static_cast<std::int32_t>(plan.fillB), false);
            }
            asm_.andImm(x64::Reg::RAX, 255, false);
            asm_.imulImm(x64::Reg::RAX, x64::Reg::RAX, 0x01010101, false);
            asm_.movdXmm(x64::Reg::RAX, 0);
            asm_.pshufdXmm(0, 0, 0);
            vecLoadConstIndex(3, plan, plan.fillOffset);
            asm_.paddbXmm(0, 3);
            asm_.movdqaXmm(1, 0);
            vecLoadConstIndex(3, plan, plan.fillStep16);
            asm_.paddbXmm(1, 3);
            vecLoadConstIndex(2, plan, plan.fillStep32);
            asm_.bind(loopLabel);
            asm_.movdquXmmStore(0, x64::Reg::R10, 0);
            asm_.movdquXmmStore(1, x64::Reg::R10, 16);
            asm_.paddbXmm(0, 2);
            asm_.paddbXmm(1, 2);
            asm_.addImm(x64::Reg::R10, 32, true);
            asm_.addImm(x64::Reg::R8, 32, true);
            asm_.subImm(x64::Reg::R11, 1, true);
            asm_.jnzLabel(loopLabel);
            storeSlotTyped(x64::Reg::R8, plan.iSlot, Type::I32);
            nextSlot_ = savedNext;
            return;
        }

        asm_.pxorXmm(2, 2);
        asm_.pxorXmm(3, 3);
        asm_.pxorXmm(4, 4);
        asm_.bind(loopLabel);
        asm_.movdquXmmLoad(0, x64::Reg::R10, 0);
        asm_.movdquXmmLoad(1, x64::Reg::R10, 16);
        asm_.psadbwXmm(0, 4);
        asm_.psadbwXmm(1, 4);
        asm_.paddqXmm(2, 0);
        asm_.paddqXmm(3, 1);
        asm_.addImm(x64::Reg::R10, 32, true);
        asm_.addImm(x64::Reg::R8, 32, true);
        asm_.subImm(x64::Reg::RAX, 1, true);
        asm_.jnzLabel(loopLabel);
        asm_.paddqXmm(2, 3);
        asm_.movdqaXmm(0, 2);
        asm_.pshufdXmm(0, 0, 0x4E);
        asm_.paddqXmm(2, 0);
        asm_.movdFromXmm(x64::Reg::RAX, 2);
        loadSlot(x64::Reg::RCX, plan.accSlot, Type::I32);
        asm_.addRr(x64::Reg::RCX, x64::Reg::RAX, false);
        storeSlotTyped(x64::Reg::RCX, plan.accSlot, Type::I32);
        storeSlotTyped(x64::Reg::R8, plan.iSlot, Type::I32);
        nextSlot_ = savedNext;
    }

    bool tryEmitVectorLoop(Stmt& s, std::uint32_t condLabel) {
        if (!stateEnabled()) return false;
        VecLoopPlan plan;
        if (!analyzeVectorLoop(s, plan)) return false;
        if (!prepareVectorLoop(plan)) return false;
        emitVectorLoop(plan, condLabel);
        return true;
    }

    void genScope(Stmt& s) {
        const auto keep = owners_.size();
        const bool unsafeBlock = s.unsafeBlock;
        if (unsafeBlock) {
            ++unsafeDepth_;
            clearCodegenState();
        }
        if (s.kind == Stmt::Kind::Block) {
            for (auto& child : s.stmts) {
                if (child) genStmt(*child);
            }
        } else {
            genStmt(s);
        }
        clearChecks();
        if (unsafeBlock) {
            clearCodegenState();
            --unsafeDepth_;
        }
        dropOwners(keep);
        owners_.resize(keep);
        clearChecks();
    }

    void genStmt(Stmt& s) {
        switch (s.kind) {
            case Stmt::Kind::Block:
                genScope(s);
                break;
            case Stmt::Kind::ConstDecl:
                break;
            case Stmt::Kind::VarDecl: {
                if (s.declaredType.isAggregate()) {
                    const int savedNext = nextSlot_;
                    emitStructValue(*s.expr);
                    asm_.movRr(x64::Reg::R11, x64::Reg::RAX, true);
                    asm_.lea(x64::Reg::R10, x64::Reg::RBP,
                             structBaseDisp(s.localSlot, s.declaredType));
                    emitCopyBytes(x64::Reg::R10, x64::Reg::R11, sizeOf(s.declaredType));
                    nextSlot_ = savedNext;
                    if (program_.isMove(s.declaredType)) addOwner(s.localSlot, s.declaredType);
                    invalidateForCall();
                    clearChecks();
                    break;
                }
                std::optional<std::int64_t> valueBound;
                std::optional<std::uint64_t> constantValue;
                std::optional<std::int64_t> bufferLength;
                std::optional<int> lengthAlias;
                std::optional<int> newBufferAlias;
                std::optional<std::string> stringLiteral;
                if (stateEnabled()) {
                    if (s.declaredType == Type::Buffer) {
                        bufferLength = constantBufferLength(s);
                        if (s.localSlot >= 0 && s.expr && s.expr->kind == Expr::Kind::Call &&
                            s.expr->builtin == "$Buffer.New" && s.expr->args.size() == 1 &&
                            s.expr->args[0]) {
                            int aliasSlot = -1;
                            if (directIntegerLocal(*s.expr->args[0], aliasSlot) &&
                                aliasSlot != s.localSlot) {
                                newBufferAlias = aliasSlot;
                            }
                        }
                    } else if (isInteger(s.declaredType) && s.localSlot >= 0 &&
                               s.expr && isInteger(s.expr->type)) {
                        valueBound = boundOf(*s.expr);
                        std::uint64_t exact = 0;
                        if (exactInteger(*s.expr, exact)) constantValue = exact;
                    }
                    if (s.declaredType == Type::Str && !s.isMut && s.localSlot >= 0 && s.expr) {
                        const Expr& init = *s.expr;
                        if (init.kind == Expr::Kind::StringLit) {
                            stringLiteral = init.name;
                        } else if (init.kind == Expr::Kind::Var && init.type == Type::Str &&
                                   !init.indirect && !init.take && init.symbol >= 0) {
                            const auto it = stringLiterals_.find(init.symbol);
                            if (it != stringLiterals_.end()) stringLiteral = it->second;
                        }
                    }
                    if (s.declaredType == Type::I32 && s.localSlot >= 0 && s.expr &&
                        s.expr->kind == Expr::Kind::Call && s.expr->builtin == "$Buffer.Length" &&
                        s.expr->args.size() == 1) {
                        const Expr& arg = *s.expr->args[0];
                        if (arg.kind == Expr::Kind::Var && arg.type == Type::Buffer &&
                            !arg.indirect && !arg.take && arg.symbol >= 0) {
                            lengthAlias = arg.symbol;
                        }
                    }
                }
                genExpr(*s.expr);
                const Type declared = s.declaredType != Type::Error ? s.declaredType : s.expr->type;
                storeSlotTyped(x64::Reg::RAX, s.localSlot, declared);
                if (program_.isMove(declared)) addOwner(s.localSlot, declared);
                knownLength_.erase(s.localSlot);
                valueBounds_.erase(s.localSlot);
                constantValues_.erase(s.localSlot);
                stringLiterals_.erase(s.localSlot);
                invalidateAuxSlot(s.localSlot);
                if (stateEnabled()) {
                    if (bufferLength) knownLength_[s.localSlot] = *bufferLength;
                    if (constantValue) setSlotConstant(s.localSlot, s.declaredType, *constantValue);
                    if (valueBound) setSlotBound(s.localSlot, *valueBound);
                    if (lengthAlias) lengthAliases_[s.localSlot] = *lengthAlias;
                    if (newBufferAlias) lengthAliases_[*newBufferAlias] = s.localSlot;
                    if (stringLiteral) stringLiterals_[s.localSlot] = std::move(*stringLiteral);
                    if (s.localSlot >= 0 && isInteger(s.declaredType) && s.expr &&
                        s.expr->kind == Expr::Kind::Binary && s.expr->op == TokenKind::Slash &&
                        s.expr->type == s.declaredType) {
                        int operandSlot = -1;
                        std::uint64_t divisor = 0;
                        if (directDivModInfo(*s.expr, TokenKind::Slash, operandSlot, divisor) &&
                            operandSlot != s.localSlot) {
                            recordQuotient(s.localSlot, operandSlot, s.declaredType, divisor);
                        }
                    }
                }
                break;
            }
            case Stmt::Kind::ViewDecl: {
                if (s.declaredType == Type::Buffer && s.expr->kind != Expr::Kind::Var) {
                    emitLvalueAddress(*s.expr, x64::Reg::RAX);
                    loadField(x64::Reg::RAX, x64::Reg::RAX, 0, Type::Buffer);
                } else if (s.declaredType == Type::Buffer) {
                    loadSlot(x64::Reg::RAX, s.expr->symbol, Type::Buffer);
                } else {
                    emitLvalueAddress(*s.expr, x64::Reg::RAX);
                }
                storeSlot(x64::Reg::RAX, s.localSlot);
                invalidateSlot(s.localSlot);
                break;
            }
            case Stmt::Kind::ExprStmt:
                if (!emitRegisterUpdate(*s.expr)) genExpr(*s.expr);
                break;
            case Stmt::Kind::Drop:
                if (s.expr->type.isAggregate()) {
                    emitLvalueAddress(*s.expr, x64::Reg::RAX);
                    emitDropAtAddress(s.expr->type, x64::Reg::RAX);
                } else {
                    genExpr(*s.expr);
                    asm_.movRr(argReg(target_, 0), x64::Reg::RAX, true);
                    emitBufferDrop();
                }
                invalidateForCall();
                break;
            case Stmt::Kind::Return: {
                const int savedNext = nextSlot_;
                int tempSlot = -1;
                if (s.expr && fn_.returnType.isAggregate()) {
                    tempSlot = stageValue(*s.expr, fn_.returnType);
                } else if (s.expr) {
                    genExpr(*s.expr);
                }
                finishReturn(s.expr != nullptr, tempSlot);
                nextSlot_ = savedNext;
                break;
            }
            case Stmt::Kind::If: {
                clearChecks();
                if (s.elseBranch) {
                    const std::uint32_t elseLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    emitConditionJumpFalse(*s.expr, elseLabel);
                    clearChecks();
                    const FlowState start = saveFlow();
                    genScope(*s.thenBranch);
                    clearChecks();
                    const FlowState thenState = saveFlow();
                    asm_.jmpLabel(endLabel);
                    asm_.bind(elseLabel);
                    restoreFlow(start);
                    clearChecks();
                    genScope(*s.elseBranch);
                    clearChecks();
                    const FlowState elseState = saveFlow();
                    asm_.bind(endLabel);
                    joinFlow(thenState, elseState);
                    clearChecks();
                } else {
                    const std::uint32_t endLabel = asm_.newLabel();
                    emitConditionJumpFalse(*s.expr, endLabel);
                    clearChecks();
                    const FlowState start = saveFlow();
                    genScope(*s.thenBranch);
                    clearChecks();
                    const FlowState thenState = saveFlow();
                    asm_.bind(endLabel);
                    joinFlow(thenState, start);
                    clearChecks();
                }
                break;
            }
            case Stmt::Kind::While: {
                const std::uint32_t condLabel = asm_.newLabel();
                const std::uint32_t endLabel = asm_.newLabel();
                const bool disableProofs = (s.expr && exprHasLoopEffect(*s.expr)) ||
                                           (s.thenBranch && stmtHasLoopEffect(*s.thenBranch));
                std::optional<LoopBoundFact> loopProof;
                bool selectiveBounds = false;
                LoopMutationScan loopScan;
                if (!disableProofs && stateEnabled()) {
                    if (s.expr) scanExprMutations(*s.expr, loopScan, true);
                    if (!loopScan.invalid && s.thenBranch) scanStmtMutations(*s.thenBranch, loopScan);
                    selectiveBounds = !loopScan.invalid;
                    loopProof = analyzeLoopProof(s);
                }
                if (!disableProofs && stateEnabled()) {
                    tryEmitVectorLoop(s, condLabel);
                }
                std::unordered_map<int, std::int64_t> savedBounds;
                std::unordered_map<int, std::uint64_t> savedConstants;
                std::unordered_map<int, int> savedAliases;
                std::unordered_map<int, RelativeBound> savedRelative;
                std::unordered_map<int, std::string> savedStrings;
                std::vector<QuotientEntry> savedQuotients;
                if (selectiveBounds) {
                    savedBounds = valueBounds_;
                    savedConstants = constantValues_;
                    savedAliases = lengthAliases_;
                    savedRelative = relativeBounds_;
                    savedStrings = stringLiterals_;
                    savedQuotients = quotientCache_;
                }
                const auto eraseAssignedBounds = [&]() {
                    for (int slot : loopScan.assigned) {
                        valueBounds_.erase(slot);
                        constantValues_.erase(slot);
                        lengthAliases_.erase(slot);
                        relativeBounds_.erase(slot);
                        stringLiterals_.erase(slot);
                        eraseQuotientReferences(slot);
                    }
                    for (auto it = lengthAliases_.begin(); it != lengthAliases_.end();) {
                        if (loopScan.assigned.contains(it->second)) it = lengthAliases_.erase(it);
                        else ++it;
                    }
                    for (auto it = relativeBounds_.begin(); it != relativeBounds_.end();) {
                        if (loopScan.assigned.contains(it->second.bufferSlot)) {
                            it = relativeBounds_.erase(it);
                        } else {
                            ++it;
                        }
                    }
                };
                const auto restoreUnassignedBounds = [&]() {
                    valueBounds_.clear();
                    constantValues_.clear();
                    lengthAliases_.clear();
                    relativeBounds_.clear();
                    stringLiterals_.clear();
                    quotientCache_.clear();
                    for (const auto& [slot, bound] : savedBounds) {
                        if (!loopScan.assigned.contains(slot)) valueBounds_[slot] = bound;
                    }
                    for (const auto& [slot, value] : savedConstants) {
                        if (!loopScan.assigned.contains(slot)) constantValues_[slot] = value;
                    }
                    for (const auto& [slot, bytes] : savedStrings) {
                        if (!loopScan.assigned.contains(slot)) stringLiterals_[slot] = bytes;
                    }
                    for (const auto& [slot, buffer] : savedAliases) {
                        if (!loopScan.assigned.contains(slot) &&
                            !loopScan.assigned.contains(buffer)) {
                            lengthAliases_[slot] = buffer;
                        }
                    }
                    for (const auto& [slot, rel] : savedRelative) {
                        if (!loopScan.assigned.contains(slot) &&
                            !loopScan.assigned.contains(rel.bufferSlot)) {
                            relativeBounds_[slot] = rel;
                        }
                    }
                    for (const auto& entry : savedQuotients) {
                        if (!loopScan.assigned.contains(entry.operandSlot) &&
                            !loopScan.assigned.contains(entry.quotientSlot)) {
                            quotientCache_.push_back(entry);
                        }
                    }
                };
                if (disableProofs) {
                    ++proofSuspend_;
                    clearCodegenState();
                } else if (selectiveBounds) {
                    clearChecks();
                    eraseAssignedBounds();
                    clearQuotientCache();
                } else {
                    clearChecks();
                    clearValueBounds();
                    clearAuxBounds();
                    stringLiterals_.clear();
                }
                asm_.bind(condLabel);
                emitConditionJumpFalse(*s.expr, endLabel);
                clearChecks();
                if (selectiveBounds) {
                    eraseAssignedBounds();
                    clearQuotientCache();
                } else {
                    clearValueBounds();
                    clearAuxBounds();
                    stringLiterals_.clear();
                }
                if (loopProof) {
                    if (loopProof->upper >= 0) valueBounds_[loopProof->slot] = loopProof->upper;
                    if (loopProof->relativeBuffer >= 0) {
                        relativeBounds_[loopProof->slot] = RelativeBound{
                            loopProof->relativeBuffer, loopProof->relativeSlack};
                    }
                }
                loops_.push_back({endLabel, condLabel, owners_.size()});
                genScope(*s.thenBranch);
                loops_.pop_back();
                clearChecks();
                if (selectiveBounds) {
                    eraseAssignedBounds();
                    clearQuotientCache();
                } else {
                    clearValueBounds();
                    clearAuxBounds();
                    stringLiterals_.clear();
                }
                asm_.jmpLabel(condLabel);
                asm_.bind(endLabel);
                clearChecks();
                if (selectiveBounds) restoreUnassignedBounds();
                else {
                    clearValueBounds();
                    clearAuxBounds();
                    stringLiterals_.clear();
                }
                if (disableProofs) {
                    clearCodegenState();
                    --proofSuspend_;
                }
                break;
            }
            case Stmt::Kind::For: {
                ++proofSuspend_;
                clearCodegenState();
                const std::size_t ownerBase = owners_.size();
                const int savedNext = nextSlot_;
                if (s.forInit) genStmt(*s.forInit);
                const std::uint32_t condLabel = asm_.newLabel();
                const std::uint32_t stepLabel = asm_.newLabel();
                const std::uint32_t endLabel = asm_.newLabel();
                asm_.bind(condLabel);
                clearChecks();
                if (s.expr) emitConditionJumpFalse(*s.expr, endLabel);
                clearChecks();
                loops_.push_back({endLabel, stepLabel, owners_.size()});
                if (s.thenBranch) genScope(*s.thenBranch);
                loops_.pop_back();
                clearChecks();
                asm_.bind(stepLabel);
                if (s.forStep) genStmt(*s.forStep);
                clearChecks();
                asm_.jmpLabel(condLabel);
                asm_.bind(endLabel);
                clearChecks();
                dropOwners(ownerBase);
                owners_.resize(ownerBase);
                nextSlot_ = savedNext;
                clearCodegenState();
                --proofSuspend_;
                break;
            }
            case Stmt::Kind::DoWhile: {
                ++proofSuspend_;
                clearCodegenState();
                const int savedNext = nextSlot_;
                const std::uint32_t bodyLabel = asm_.newLabel();
                const std::uint32_t condLabel = asm_.newLabel();
                const std::uint32_t endLabel = asm_.newLabel();
                asm_.bind(bodyLabel);
                clearChecks();
                loops_.push_back({endLabel, condLabel, owners_.size()});
                if (s.thenBranch) genScope(*s.thenBranch);
                loops_.pop_back();
                clearChecks();
                asm_.bind(condLabel);
                if (s.expr) emitConditionJumpFalse(*s.expr, endLabel);
                clearChecks();
                asm_.jmpLabel(bodyLabel);
                asm_.bind(endLabel);
                clearChecks();
                nextSlot_ = savedNext;
                clearCodegenState();
                --proofSuspend_;
                break;
            }
            case Stmt::Kind::Break:
            case Stmt::Kind::Continue: {
                const auto& loop = loops_.back();
                dropOwners(loop.ownerCount);
                asm_.jmpLabel(s.kind == Stmt::Kind::Break ? loop.breakLabel : loop.continueLabel);
                clearChecks();
                break;
            }
            case Stmt::Kind::Match: {
                if (!s.expr) throw std::logic_error("match without scrutinee");
                const int base = nextSlot_;
                const Type scrutineeType = s.expr->type;
                const int scrutineeSlot = stageValue(*s.expr, scrutineeType);
                emitMatchArms(s.arms, scrutineeType, scrutineeSlot, [&](const MatchArm& arm) {
                    if (arm.body) genScope(*arm.body);
                });
                nextSlot_ = base;
                break;
            }
        }
    }

    const Program& program_;
    const Function& fn_;
    Target target_;
    x64::Assembler asm_;
    int nextSlot_ = fn_.localCount;
    int sretSlot_ = -1;
    const Expr* inlineCall_ = nullptr;
    int inlineBase_ = -1;
    int maxSlots_;
    int maxOutgoing_ = 0;
    std::vector<std::pair<int, x64::Reg>> registers_;
    std::unordered_set<int> bindingSlots_;
    std::uint32_t epilogue_ = 0;
    std::vector<Owner> owners_;
    std::unordered_map<std::string, Type>* dropTypes_ = nullptr;
    std::vector<LoopLabels> loops_;
    std::unordered_map<int, std::int64_t> knownLength_;
    std::unordered_map<int, std::int64_t> valueBounds_;
    std::unordered_map<int, int> lengthAliases_;
    std::unordered_map<int, RelativeBound> relativeBounds_;
    std::unordered_map<int, std::string> stringLiterals_;
    std::unordered_map<int, std::uint64_t> constantValues_;
    std::vector<QuotientEntry> quotientCache_;
    std::vector<CheckedEntry> checked_;
    std::uint64_t checkEpoch_ = 0;
    int unsafeDepth_ = 0;
    int proofSuspend_ = 0;
    std::optional<std::uint32_t> boundsFail_;
    std::optional<std::uint32_t> arrayBoundsFail_;
};

}

Codegen::Codegen(const Program& program, Diagnostics& diagnostics, Target target, bool shared)
    : program_(program), diags_(diagnostics), target_(target), shared_(shared) {}

std::string Codegen::dropSymbol(const Type& type) const {
    return "$Drop:" + encodeConcreteTypeMangle(type, program_);
}

void Codegen::emitDropAtAddress(x64::Assembler& a, const Type& type, x64::Reg base) {
    using enum x64::Reg;
    const auto first = argReg(target_, 0);
    if (type == Type::Buffer) {
        const auto scratch = base == R11 ? R10 : R11;
        a.movLoad(first, base, 0, true);
        a.xorRr(scratch, scratch, false);
        a.movStore(scratch, base, 0, true);
        a.callSymbol("$Buffer.Drop");
    } else if (program_.isMove(type)) {
        a.movRr(first, base, true);
        dropTypes_[dropSymbol(type)] = type;
        a.callSymbol(dropSymbol(type));
    }
}

void Codegen::emitDropHelper(x64::Assembler& a, const Type& type) {
    using enum x64::Reg;
    enterFrame(a, target_ == Target::WindowsX64 ? 64 : 32);
    a.movStore(argReg(target_, 0), RBP, -8, true);
    if (type.isArray()) {
        const Type& element = type.arrayElement();
        if (!program_.isMove(element)) {
            leaveFrame(a);
            return;
        }
        const auto stride = abi::detail::valueSize(element, program_);
        if (type.arrayLength > 0) {
            a.movRi(RAX, static_cast<std::uint64_t>(type.arrayLength - 1), true);
            a.movStore(RAX, RBP, -16, true);
            const auto loop = a.newLabel();
            a.bind(loop);
            a.movLoad(RAX, RBP, -16, true);
            if (stride != 1) a.imulImm(RAX, RAX, static_cast<std::int32_t>(stride), true);
            a.movLoad(R11, RBP, -8, true);
            a.addRr(RAX, R11, true);
            emitDropAtAddress(a, element, RAX);
            a.movLoad(RAX, RBP, -16, true);
            a.subImm(RAX, 1, true);
            a.movStore(RAX, RBP, -16, true);
            a.cmpImm(RAX, 0, true);
            a.jccLabel(x64::Cond::GE, loop);
        }
    } else if (type.kind == Type::Kind::Struct && type.structId >= 0 &&
               static_cast<std::size_t>(type.structId) < program_.structs.size()) {
        const auto& def = *program_.structs[static_cast<std::size_t>(type.structId)];
        for (std::size_t i = def.fields.size(); i-- > 0;) {
            const auto& field = def.fields[i];
            if (!program_.isMove(field.type)) continue;
            a.movLoad(R11, RBP, -8, true);
            if (field.offset != 0) a.lea(R11, R11, static_cast<std::int32_t>(field.offset));
            emitDropAtAddress(a, field.type, R11);
        }
    }
    leaveFrame(a);
}

MachineModule Codegen::generate() {
    MachineModule module;
    module.shared = shared_;
    const Function* mainFn = nullptr;
    std::vector<const Function*> exportFns;
    std::unordered_map<std::string, const Function*> functions;
    for (const auto& fn : program_.functions) {
        if (fn->isExternal()) continue;
        functions.emplace(fn->linkName(), fn.get());
        if (fn->isExport && !fn->isMethod) exportFns.push_back(fn.get());
        if (fn->name == "Main" && fn->isPublic && !fn->isMethod && fn->templateOrigin < 0) {
            mainFn = fn.get();
        }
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
            try {
                a = FunctionEmitter(program_, *it->second, target_, &dropTypes_).emit();
            } catch (const FrameTooLarge&) {
                diags_.error(it->second->loc, "E0700", "stack frame exceeds the supported layout range");
                return module;
            }
        } else if (const auto drop = dropTypes_.find(name); drop != dropTypes_.end()) {
            const Type dropType = drop->second;
            emitDropHelper(a, dropType);
            a.finalizeLabels();
        } else {
            if (!emitIo(a, target_, name) && !emitArgs(a, target_, name) && !emitMath(a, target_, name) && !emitMemory(a, target_, name, shared_)) {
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
                crtMain.leaData(x64::Reg::R10, kArgsDataOffset);
                crtMain.movStore(x64::Reg::R15, x64::Reg::R10, 0, true);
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
            if (usesArgs && !linuxDynamic) {
                stub.leaData(x64::Reg::R10, kArgsDataOffset);
                stub.movStore(x64::Reg::RSP, x64::Reg::R10, 0, true);
            }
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
                stub.leaData(x64::Reg::R10, kArgsDataOffset);
                stub.movStore(x64::Reg::RAX, x64::Reg::R10, 0, true);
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
        module.dataFixups = std::move(stub.dataFixups);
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
        for (const auto& f : a.dataFixups) {
            module.dataFixups.push_back({base + f.dispOffset, f.dataOffset});
        }
    }
    if (!module.dataFixups.empty()) {
        std::uint32_t dataSize = 16;
        for (const auto& f : module.dataFixups) {
            if (f.dataOffset > dataSize || dataSize - f.dataOffset < 8) dataSize = f.dataOffset + 8;
        }
        module.data.assign(dataSize, 0);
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
