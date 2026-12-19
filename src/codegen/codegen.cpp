#include "codegen/codegen.h"

#include "codegen/float.h"
#include "codegen/runtime.h"

#include <algorithm>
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

class FunctionEmitter {
public:
    FunctionEmitter(const Program& program, const Function& fn, Target target)
        : program_(program), fn_(fn), target_(target), maxSlots_(fn.localCount) {}

    x64::Assembler emit() {
        allocateLoopSlots();
        if (!registers_.empty()) epilogue_ = asm_.newLabel();
        for (const auto& [slot, reg] : registers_) storeSlot(reg, slot);
        emitParamSetup();
        genScope(*fn_.body);
        if (!registers_.empty()) asm_.bind(epilogue_);
        for (const auto& [slot, reg] : registers_) {
            asm_.movLoad(reg, x64::Reg::RBP, slotDisp(slot), true);
        }
        leaveFrame(asm_);
        if (boundsFail_) {
            asm_.bind(*boundsFail_);
            asm_.callSymbol("$Buffer.BoundsFail");
        }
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
        for (auto& f : asm_.dataFixups) f.dispOffset += prefix;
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

    static void countLoopUses(const Expr& e, bool inLoop, std::vector<int>& uses) {
        if (e.kind == Expr::Kind::Var) {
            auto& count = uses[e.symbol];
            if (e.type != Type::Buffer && (e.indirect || e.mode != Mode::Value)) count = -1;
            else if (inLoop && count >= 0) ++count;
        }
        if (e.a) countLoopUses(*e.a, inLoop, uses);
        if (e.b) countLoopUses(*e.b, inLoop, uses);
        if (e.c) countLoopUses(*e.c, inLoop, uses);
        for (const auto& arg : e.args) countLoopUses(*arg, inLoop, uses);
    }

    static void countLoopUses(const Stmt& s, bool inLoop, std::vector<int>& uses) {
        inLoop = inLoop || s.kind == Stmt::Kind::While;
        if (s.expr) countLoopUses(*s.expr, inLoop, uses);
        if (s.thenBranch) countLoopUses(*s.thenBranch, inLoop, uses);
        if (s.elseBranch) countLoopUses(*s.elseBranch, inLoop, uses);
        for (const auto& child : s.stmts) {
            if (child) countLoopUses(*child, inLoop, uses);
        }
    }

    void allocateLoopSlots() {
        if (!fn_.localCount) return;
        std::vector<int> uses(fn_.localCount);
        countLoopUses(*fn_.body, false, uses);
        for (auto reg : {x64::Reg::RBX, x64::Reg::R12, x64::Reg::R13, x64::Reg::R14}) {
            const auto hottest = std::max_element(uses.begin(), uses.end());
            if (*hottest <= 0) break;
            registers_.emplace_back(static_cast<int>(hottest - uses.begin()), reg);
            *hottest = 0;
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
            storeSlotTyped(x64::Reg::RAX, p.slot, p.mode == Mode::Value ? p.type : Type::U64);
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

    bool isLeaf(const Expr& e) const {
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::StringLit:
                return true;
            case Expr::Kind::Var:
                return !e.take;
            default:
                return false;
        }
    }

    bool isPure(const Expr& e, int* budget = nullptr) const {
        if (budget && (--*budget < 0 || e.type == Type::Buffer || e.take)) return false;
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
            case Expr::Kind::BoolLit:
            case Expr::Kind::StringLit:
                return true;
            case Expr::Kind::Var:
                return !e.take;
            case Expr::Kind::Unary:
            case Expr::Kind::Cast:
                return e.a && isPure(*e.a, budget);
            case Expr::Kind::Binary:
                return e.a && e.b && isPure(*e.a, budget) && isPure(*e.b, budget);
            case Expr::Kind::Ternary:
                return e.a && e.b && e.c && isPure(*e.a, budget) && isPure(*e.b, budget) && isPure(*e.c, budget);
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
        switch (e.kind) {
            case Expr::Kind::IntLit:
            case Expr::Kind::FloatLit:
                if (is64Bit(e.type)) asm_.movRi(dst, e.intValue, true);
                else asm_.movRi(dst, e.intValue & 0xFFFFFFFFULL, false);
                break;
            case Expr::Kind::BoolLit:
                asm_.movRi(dst, e.boolValue ? 1 : 0, false);
                break;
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
        if (e.kind != Expr::Kind::IntLit) return false;
        if (is64Bit(t)) {
            if (e.intValue > 0x7FFFFFFFULL) return false;
        } else if (e.intValue > 0xFFFFFFFFULL) {
            return false;
        }
        bits = static_cast<std::uint32_t>(e.intValue);
        return true;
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

    void emitBinaryImmediate(TokenKind op, Type operandType, std::uint32_t bits) {
        const bool w = is64Bit(operandType);
        const bool sgn = isSigned(operandType);
        const auto imm = static_cast<std::int32_t>(bits);
        switch (op) {
            case TokenKind::Plus: asm_.addImm(x64::Reg::RAX, imm, w); return;
            case TokenKind::Minus: asm_.subImm(x64::Reg::RAX, imm, w); return;
            case TokenKind::Star: asm_.imulImm(x64::Reg::RAX, x64::Reg::RAX, imm, w); return;
            case TokenKind::Amp: asm_.andImm(x64::Reg::RAX, imm, w); return;
            case TokenKind::Pipe: asm_.orImm(x64::Reg::RAX, imm, w); return;
            case TokenKind::Caret: asm_.xorImm(x64::Reg::RAX, imm, w); return;
            case TokenKind::LtLt: asm_.shiftImm(x64::ShiftOp::Shl, x64::Reg::RAX, bits & 0xFF, w); return;
            case TokenKind::GtGt:
                asm_.shiftImm(sgn ? x64::ShiftOp::Sar : x64::ShiftOp::Shr, x64::Reg::RAX, bits & 0xFF, w);
                return;
            default:
                break;
        }
        asm_.cmpImm(x64::Reg::RAX, imm, w);
        asm_.setccAl(comparisonCond(op, sgn));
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

    static bool magic64Divisor(std::uint64_t value, Type t, std::uint64_t& magic,
                               int& shift) {
        if (t != Type::I64 && t != Type::U64) return false;
        if (value < 2 || value > 0x7FFFFFFFFFFFFFFFULL) return false;
        if ((value & (value - 1)) == 0) return false;
        shift = static_cast<int>(std::bit_width(value - 1));
        const std::uint64_t a = std::uint64_t{1} << shift;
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
        magic = q + 1;
        return true;
    }

    void emitDivModMagic64(TokenKind op, Type t, std::uint64_t magic, int shift,
                           std::uint64_t divisor) {
        const bool isSigned = t == Type::I64;
        if (!isSigned) {
            asm_.movRr(x64::Reg::R8, x64::Reg::RAX, true);
            asm_.movRi(x64::Reg::R11, magic, true);
            asm_.mulR(x64::Reg::R11, true);
            asm_.xorRr(x64::Reg::RCX, x64::Reg::RCX, true);
            asm_.addRr(x64::Reg::RDX, x64::Reg::R8, true);
            asm_.adcRr(x64::Reg::RCX, x64::Reg::RCX, true);
            asm_.shrdImm(x64::Reg::RDX, x64::Reg::RCX, static_cast<std::uint8_t>(shift));
            if (op == TokenKind::Percent) {
                asm_.movRr(x64::Reg::RCX, x64::Reg::RDX, true);
                asm_.movRi(x64::Reg::R10, divisor, true);
                asm_.imulRr(x64::Reg::RCX, x64::Reg::R10, true);
                asm_.subRr(x64::Reg::R8, x64::Reg::RCX, true);
                asm_.movRr(x64::Reg::RAX, x64::Reg::R8, true);
            } else {
                asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, true);
            }
            return;
        }
        asm_.movRr(x64::Reg::R9, x64::Reg::RAX, true);
        asm_.shiftImm(x64::ShiftOp::Sar, x64::Reg::R9, 63, true);
        asm_.xorRr(x64::Reg::RAX, x64::Reg::R9, true);
        asm_.subRr(x64::Reg::RAX, x64::Reg::R9, true);
        asm_.movRr(x64::Reg::R8, x64::Reg::RAX, true);
        asm_.movRi(x64::Reg::R11, magic, true);
        asm_.mulR(x64::Reg::R11, true);
        asm_.xorRr(x64::Reg::RCX, x64::Reg::RCX, true);
        asm_.addRr(x64::Reg::RDX, x64::Reg::R8, true);
        asm_.adcRr(x64::Reg::RCX, x64::Reg::RCX, true);
        asm_.shrdImm(x64::Reg::RDX, x64::Reg::RCX, static_cast<std::uint8_t>(shift));
        if (op == TokenKind::Percent) {
            asm_.movRr(x64::Reg::RCX, x64::Reg::RDX, true);
            asm_.movRi(x64::Reg::R10, divisor, true);
            asm_.imulRr(x64::Reg::RCX, x64::Reg::R10, true);
            asm_.subRr(x64::Reg::R8, x64::Reg::RCX, true);
            asm_.movRr(x64::Reg::RAX, x64::Reg::R8, true);
        } else {
            asm_.movRr(x64::Reg::RAX, x64::Reg::RDX, true);
        }
        asm_.xorRr(x64::Reg::RAX, x64::Reg::R9, true);
        asm_.subRr(x64::Reg::RAX, x64::Reg::R9, true);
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

    bool emitInlineBufferAccess(Expr& e, bool write, bool word) {
        if (e.args.size() != (write ? 3u : 2u)) return false;
        const Expr& base = *e.args[0];
        if (base.kind != Expr::Kind::Var || base.type != Type::Buffer || base.take) return false;
        Expr& index = *e.args[1];
        if (write && !isLeaf(*e.args[2])) {
            genExpr(index);
            const int indexSlot = spill();
            genExpr(*e.args[2]);
            asm_.movRr(x64::Reg::RDX, x64::Reg::RAX, false);
            loadSlot(x64::Reg::R11, indexSlot, Type::I32);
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
        asm_.lea(x64::Reg::RAX, x64::Reg::R11, word ? 4 : 1);
        asm_.cmpRrMem(x64::Reg::RAX, buffer, -8, true);
        if (!boundsFail_) boundsFail_ = asm_.newLabel();
        asm_.jccLabel(x64::Cond::A, *boundsFail_);
        asm_.addRr(x64::Reg::R11, buffer, true);
        if (write) {
            if (word) asm_.movStore(x64::Reg::RDX, x64::Reg::R11, 0, false);
            else asm_.movStore8(x64::Reg::RDX, x64::Reg::R11, 0);
        } else {
            if (word) asm_.movLoad(x64::Reg::RAX, x64::Reg::R11, 0, false);
            else asm_.movLoad8(x64::Reg::RAX, x64::Reg::R11, 0);
        }
        maxOutgoing_ = std::max(maxOutgoing_, shadowSpace());
        return true;
    }

    bool emitRegisterUpdate(const Expr& e) {
        if (e.kind != Expr::Kind::Assign || (e.op != TokenKind::PlusEq && e.op != TokenKind::MinusEq)) return false;
        const auto reg = integerRegister(*e.a);
        std::uint32_t bits = 0;
        if (!reg || !immediate32(*e.b, e.a->type, bits)) return false;
        const auto imm = static_cast<std::int32_t>(bits);
        const bool w = is64Bit(e.a->type);
        if (e.op == TokenKind::PlusEq) asm_.addImm(*reg, imm, w);
        else asm_.subImm(*reg, imm, w);
        return true;
    }

    bool emitIntComparison(Expr& e, x64::Cond& condition) {
        if (e.kind != Expr::Kind::Binary || !e.a || !e.b) return false;
        if (e.op != TokenKind::EqEq && e.op != TokenKind::BangEq && e.op != TokenKind::Lt &&
            e.op != TokenKind::Le && e.op != TokenKind::Gt && e.op != TokenKind::Ge) return false;
        const Type operandType = e.a->type != Type::Error ? e.a->type : e.b->type;
        if (!isInteger(operandType)) return false;
        const bool w = is64Bit(operandType);
        condition = comparisonCond(e.op, isSigned(operandType));
        const auto lhs = integerRegister(*e.a);
        const auto rhs = integerRegister(*e.b);
        std::uint32_t bits = 0;
        if (immediate32(*e.b, operandType, bits)) {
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

    void emitConditionJumpFalse(Expr& e, std::uint32_t label) {
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::AmpAmp) {
            emitConditionJumpFalse(*e.a, label);
            emitConditionJumpFalse(*e.b, label);
            return;
        }
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::PipePipe) {
            const auto pass = asm_.newLabel();
            emitConditionJumpTrue(*e.a, pass);
            emitConditionJumpFalse(*e.b, label);
            asm_.bind(pass);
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
            emitConditionJumpTrue(*e.a, label);
            emitConditionJumpTrue(*e.b, label);
            return;
        }
        if (e.kind == Expr::Kind::Binary && e.a && e.b && e.op == TokenKind::AmpAmp) {
            const auto fail = asm_.newLabel();
            emitConditionJumpFalse(*e.a, fail);
            emitConditionJumpTrue(*e.b, label);
            asm_.bind(fail);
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

    bool emitInlineCall(const Expr& call) {
        const auto& fn = *program_.functions.at(static_cast<std::size_t>(call.symbol));
        if (fn.isExternal() || fn.isUnsafe || fn.isExport || fn.returnType == Type::Buffer ||
            fn.returnType == Type::Void || !fn.body || fn.body->unsafeBlock || fn.body->stmts.size() != 1 ||
            fn.params.size() > 4 || fn.params.size() != call.args.size()) return false;
        const auto& stmt = fn.body->stmts.front();
        int budget = 16;
        if (!stmt || stmt->kind != Stmt::Kind::Return || !stmt->expr || !isPure(*stmt->expr, &budget)) return false;

        bool allLeaves = true;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            const auto& p = fn.params[i];
            const auto& arg = *call.args[i];
            if (p.mode != Mode::Value || p.type == Type::Buffer || p.slot != static_cast<int>(i) ||
                arg.mode != Mode::Value || arg.type != p.type || arg.take) return false;
            if (!isLeaf(arg) || arg.indirect) allLeaves = false;
        }
        const int base = nextSlot_;
        if (!allLeaves) {
            for (const auto& arg : call.args) {
                genExpr(*arg);
                spill();
            }
        }
        inlineCall_ = &call;
        inlineBase_ = allLeaves ? -1 : base;
        genExpr(*stmt->expr);
        inlineCall_ = nullptr;
        return true;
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
                else if (!is64Bit(e.type) && e.a->type != e.type) asm_.movRr(x64::Reg::RAX, x64::Reg::RAX, false);
                break;
            case Expr::Kind::Var:
                emitLeaf(x64::Reg::RAX, e);
                if (e.take) {
                    asm_.xorRr(x64::Reg::RCX, x64::Reg::RCX, false);
                    storeSlotTyped(x64::Reg::RCX, e.symbol, e.type);
                }
                break;
            case Expr::Kind::Unary: {
                genExpr(*e.a);
                if (e.op == TokenKind::Minus && isFloat(e.type)) {
                    asm_.movRi(x64::Reg::RCX, 1ULL << (bitWidth(e.type) - 1), is64Bit(e.type));
                    asm_.xorRr(x64::Reg::RAX, x64::Reg::RCX, is64Bit(e.type));
                } else if (e.op == TokenKind::Minus) asm_.negR(x64::Reg::RAX, is64Bit(e.type));
                else if (e.op == TokenKind::Tilde) asm_.notR(x64::Reg::RAX, is64Bit(e.type));
                else if (e.op == TokenKind::Bang) asm_.xorImm(x64::Reg::RAX, 1, false);
                break;
            }
            case Expr::Kind::Binary: {
                x64::Cond condition;
                if (e.type == Type::Bool && emitIntComparison(e, condition)) {
                    asm_.setccAl(condition);
                    break;
                }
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
                std::uint32_t bits = 0;
                bool emittedImmediate = false;
                int shift = 0;
                std::uint32_t magic = 0;
                int magicShift = 0;
                std::uint64_t magic64 = 0;
                int magicShift64 = 0;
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
                           magic64Divisor(e.b->intValue, operandType, magic64, magicShift64)) {
                    genExpr(*e.a);
                    emitDivModMagic64(e.op, operandType, magic64, magicShift64, e.b->intValue);
                    emittedImmediate = true;
                } else if (isInteger(operandType) && isImmediateBinary(e.op) &&
                    immediate32(*e.b, operandType, bits)) {
                    genExpr(*e.a);
                    emitBinaryImmediate(e.op, operandType, bits);
                    emittedImmediate = true;
                } else if (isLeaf(*e.b)) {
                    genExpr(*e.a);
                    emitLeaf(x64::Reg::RCX, *e.b);
                } else if (isLeaf(*e.a) && isPure(*e.b)) {
                    genExpr(*e.b);
                    asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
                    emitLeaf(x64::Reg::RAX, *e.a);
                } else {
                    genExpr(*e.a);
                    const int temp = spill();
                    genExpr(*e.b);
                    asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, w);
                    loadSlot(x64::Reg::RAX, temp, operandType);
                }
                if (!emittedImmediate) emitBinaryOp(e.op, operandType);
                break;
            }
            case Expr::Kind::Assign: {
                const int slot = e.a->symbol;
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
                    std::uint64_t magic64 = 0;
                    int magicShift64 = 0;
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
                               magic64Divisor(e.b->intValue, t, magic64, magicShift64)) {
                        genExpr(*e.a);
                        emitDivModMagic64(op, t, magic64, magicShift64, e.b->intValue);
                        emittedImmediate = true;
                    } else if (isInteger(t) && (op == TokenKind::Plus || op == TokenKind::Minus ||
                                         op == TokenKind::Star) &&
                        immediate32(*e.b, t, bits)) {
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
                    } else {
                        genExpr(*e.a);
                        const int temp = spill();
                        genExpr(*e.b);
                        asm_.movRr(x64::Reg::RCX, x64::Reg::RAX, is64Bit(t));
                        loadSlot(x64::Reg::RAX, temp, t);
                    }
                    if (!emittedImmediate) emitBinaryOp(op, t);
                }
                if (e.a->indirect && e.a->type != Type::Buffer) {
                    loadSlot(x64::Reg::RCX, slot, Type::U64);
                    asm_.movStore(x64::Reg::RAX, x64::Reg::RCX, 0, is64Bit(e.a->type));
                } else {
                    storeSlotTyped(x64::Reg::RAX, slot, e.a->type);
                }
                break;
            }
            case Expr::Kind::Call: {
                if (e.builtin.empty() && emitInlineCall(e)) break;
                if (e.builtin == "$Str.Length" && e.args.size() == 1 &&
                    e.args[0]->kind == Expr::Kind::StringLit) {
                    asm_.movRi(x64::Reg::RAX, e.args[0]->name.size(), false);
                    break;
                }
                if (e.builtin == "$Str.ByteAt" && e.args.size() == 2 &&
                    e.args[0]->kind == Expr::Kind::StringLit && e.args[1]->kind == Expr::Kind::IntLit &&
                    e.args[1]->intValue < e.args[0]->name.size()) {
                    asm_.movRi(x64::Reg::RAX, static_cast<std::uint8_t>(
                        e.args[0]->name[static_cast<std::size_t>(e.args[1]->intValue)]), false);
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
                ArgLayout layout{target_, shadowSpace()};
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
                if (allLeaves && !e.args.empty()) {
                    for (std::size_t i = 0; i < e.args.size(); ++i) {
                        const Expr& arg = *e.args[i];
                        if (arg.mode != Mode::Value && arg.type != Type::Buffer) {
                            if (arg.indirect) loadSlot(x64::Reg::RAX, arg.symbol, Type::U64);
                            else asm_.lea(x64::Reg::RAX, x64::Reg::RBP, slotDisp(arg.symbol));
                        } else {
                            emitLeaf(x64::Reg::RAX, arg);
                        }
                        placeArg(locations[i], 0, true);
                    }
                } else {
                    for (std::size_t i = 0; i < e.args.size(); ++i) {
                        auto& arg = *e.args[i];
                        if (arg.mode != Mode::Value && arg.type != Type::Buffer) {
                            if (arg.indirect) loadSlot(x64::Reg::RAX, arg.symbol, Type::U64);
                            else asm_.lea(x64::Reg::RAX, x64::Reg::RBP, slotDisp(arg.symbol));
                        } else {
                            genExpr(arg);
                        }
                        if (i + 1 < e.args.size()) spill();
                    }
                    for (std::size_t i = e.args.size(); i-- > 0;) {
                        const int slot = base + static_cast<int>(i);
                        placeArg(locations[i], slot, i + 1 == e.args.size());
                    }
                }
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
                emitConditionJumpFalse(*e.a, elseLabel);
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
                storeSlotTyped(x64::Reg::RAX, s.localSlot, s.declaredType != Type::Error ? s.declaredType : s.expr->type);
                if (s.expr->type == Type::Buffer) owners_.push_back(s.localSlot);
                break;
            case Stmt::Kind::ExprStmt:
                if (!emitRegisterUpdate(*s.expr)) genExpr(*s.expr);
                break;
            case Stmt::Kind::Return:
                if (s.expr) genExpr(*s.expr);
                if (!owners_.empty()) {
                    if (s.expr) spill();
                    dropOwners(0);
                    if (s.expr) loadSlot(x64::Reg::RAX, --nextSlot_, fn_.returnType);
                }
                if (isFloat(fn_.returnType)) toXmm(asm_, 0, x64::Reg::RAX, fn_.returnType);
                if (registers_.empty()) leaveFrame(asm_);
                else asm_.jmpLabel(epilogue_);
                break;
            case Stmt::Kind::If: {
                if (s.elseBranch) {
                    const std::uint32_t elseLabel = asm_.newLabel();
                    const std::uint32_t endLabel = asm_.newLabel();
                    emitConditionJumpFalse(*s.expr, elseLabel);
                    genScope(*s.thenBranch);
                    asm_.jmpLabel(endLabel);
                    asm_.bind(elseLabel);
                    genScope(*s.elseBranch);
                    asm_.bind(endLabel);
                } else {
                    const std::uint32_t endLabel = asm_.newLabel();
                    emitConditionJumpFalse(*s.expr, endLabel);
                    genScope(*s.thenBranch);
                    asm_.bind(endLabel);
                }
                break;
            }
            case Stmt::Kind::While: {
                const std::uint32_t condLabel = asm_.newLabel();
                const std::uint32_t endLabel = asm_.newLabel();
                asm_.bind(condLabel);
                emitConditionJumpFalse(*s.expr, endLabel);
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
    const Expr* inlineCall_ = nullptr;
    int inlineBase_ = -1;
    int maxSlots_;
    int maxOutgoing_ = 0;
    std::vector<std::pair<int, x64::Reg>> registers_;
    std::uint32_t epilogue_ = 0;
    std::vector<int> owners_;
    std::vector<LoopLabels> loops_;
    std::optional<std::uint32_t> boundsFail_;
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
