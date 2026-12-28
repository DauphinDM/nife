#pragma once

#include "machine/module.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nife::x64 {

enum class Reg : std::uint8_t {
    RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7,
    R8 = 8, R9 = 9, R10 = 10, R11 = 11, R12 = 12, R13 = 13, R14 = 14, R15 = 15
};

enum class Cond { E, NE, L, LE, G, GE, B, BE, A, AE };
enum class ShiftOp { Shl, Shr, Sar };

class Assembler {
public:
    std::vector<std::uint8_t> code;
    std::vector<CallFixup> calls;
    std::vector<IatFixup> iatFixups;
    std::vector<DataFixup> dataFixups;

    std::uint32_t newLabel();
    void bind(std::uint32_t label);
    void finalizeLabels();

    void jmpLabel(std::uint32_t label);
    void jmpShortLabel(std::uint32_t label);
    void jccShortLabel(Cond cond, std::uint32_t label);
    void jzLabel(std::uint32_t label);
    void jnzLabel(std::uint32_t label);
    void jccLabel(Cond cond, std::uint32_t label);
    void callSymbol(const std::string& target);
    void callReg(Reg target);
    void callIat(const std::string& symbol);
    void leaSymbol(Reg dst, const std::string& symbol);
    void leaString(Reg dst, const std::string& value);
    void leaData(Reg dst, std::uint32_t dataOffset);

    void pushRbp();
    void popRbp();
    void pushReg(Reg r);
    void popReg(Reg r);
    void movRbpRsp();
    void movRspRbp();
    void ret();
    void ud2();
    void syscall();
    void subRspImm8(std::uint8_t imm);
    void subRspImm32(std::uint32_t imm);

    void movRr(Reg dst, Reg src, bool is64);
    void xchgStore(Reg src, Reg base, std::int32_t disp, bool is64);
    void movRi(Reg dst, std::uint64_t imm, bool is64);
    void movLoad(Reg dst, Reg base, std::int32_t disp, bool is64);
    void movStore(Reg src, Reg base, std::int32_t disp, bool is64);
    void movLoad8(Reg dst, Reg base, std::int32_t disp);
    void movLoad16(Reg dst, Reg base, std::int32_t disp);
    void movLoadIndexed8(Reg dst, Reg base, std::int32_t disp, Reg index);
    void movLoadIndexed(Reg dst, Reg base, Reg index, std::int32_t disp, bool is64);
    void movStoreIndexed(Reg src, Reg base, Reg index, std::int32_t disp, bool is64);
    void movLoad8Indexed(Reg dst, Reg base, Reg index, std::int32_t disp);
    void movStore8Indexed(Reg src, Reg base, Reg index, std::int32_t disp);
    void movStore8(Reg src, Reg base, std::int32_t disp);
    void movStore16(Reg src, Reg base, std::int32_t disp);
    void cmpAlMem(Reg base, std::int32_t disp);
    void cmpClMem(Reg base, std::int32_t disp);
    void cmpRrMem(Reg lhs, Reg base, std::int32_t disp, bool is64);
    void incR(Reg dst, bool is64);
    void lea(Reg dst, Reg base, std::int32_t disp);
    void movsxd(Reg dst, Reg src);

    void andEaxImm32(std::uint32_t imm);
    void cmpEaxImm32(std::uint32_t imm);
    void addRr(Reg dst, Reg src, bool is64);
    void adcRr(Reg dst, Reg src, bool is64);
    void subRr(Reg dst, Reg src, bool is64);
    void andRr(Reg dst, Reg src, bool is64);
    void orRr(Reg dst, Reg src, bool is64);
    void xorRr(Reg dst, Reg src, bool is64);
    void cmpRr(Reg dst, Reg src, bool is64);
    void addImm(Reg dst, std::int32_t imm, bool is64);
    void subImm(Reg dst, std::int32_t imm, bool is64);
    void andImm(Reg dst, std::int32_t imm, bool is64);
    void orImm(Reg dst, std::int32_t imm, bool is64);
    void xorImm(Reg dst, std::int32_t imm, bool is64);
    void cmpImm(Reg dst, std::int32_t imm, bool is64);
    void testRr(Reg r, bool is64);
    void testImm(Reg dst, std::int32_t imm, bool is64);
    void imulRr(Reg dst, Reg src, bool is64);
    void imulImm(Reg dst, Reg src, std::int32_t imm, bool is64);
    void mulR(Reg src, bool is64);
    void cqo();
    void cdq();
    void idivR(Reg src, bool is64);
    void divR(Reg src, bool is64);
    void negR(Reg dst, bool is64);
    void notR(Reg dst, bool is64);
    void btcImm(Reg dst, std::uint8_t bit, bool is64);
    void btrImm(Reg dst, std::uint8_t bit, bool is64);
    void bswap(Reg dst, bool is64);
    void shiftCl(ShiftOp op, Reg dst, bool is64);
    void shiftImm(ShiftOp op, Reg dst, std::uint8_t count, bool is64);
    void shrdImm(Reg dst, Reg src, std::uint8_t count);
    void setccAl(Cond cond);
    void xorEaxImm32(std::uint32_t imm);
    void movdqaXmmLoad(unsigned xmm, Reg base);
    void movdquXmmLoad(unsigned xmm, Reg base, std::int32_t disp = 0);
    void movdquXmmStore(unsigned xmm, Reg base, std::int32_t disp = 0);
    void movdqaXmm(unsigned dst, unsigned src);
    void movdXmm(Reg src, unsigned xmm);
    void movdFromXmm(Reg dst, unsigned xmm);
    void punpcklbwXmm(unsigned dst, unsigned src);
    void punpckhbwXmm(unsigned dst, unsigned src);
    void paddwXmm(unsigned dst, unsigned src);
    void padddXmm(unsigned dst, unsigned src);
    void paddqXmm(unsigned dst, unsigned src);
    void psadbwXmm(unsigned dst, unsigned src);
    void pmaddwdXmm(unsigned dst, unsigned src);
    void pshufdXmm(unsigned dst, unsigned src, std::uint8_t imm);
    void pandXmm(unsigned dst, unsigned src);
    void porXmm(unsigned dst, unsigned src);
    void paddbXmm(unsigned dst, unsigned src);
    void pcmpgtbXmm(unsigned dst, unsigned src);
    void pcmpgtdXmm(unsigned dst, unsigned src);
    void punpckldqXmm(unsigned dst, unsigned src);
    void punpckhdqXmm(unsigned dst, unsigned src);
    void pxorXmm(unsigned dst, unsigned src);
    void pcmpeqbXmm(unsigned dst, unsigned src);
    void pcmpeqdXmm(unsigned dst, unsigned src);
    void psubdXmm(unsigned dst, unsigned src);
    void pandnXmm(unsigned dst, unsigned src);
    void pslldXmmImm(unsigned dst, std::uint8_t count);
    void psrldXmmImm(unsigned dst, std::uint8_t count);
    void psradXmmImm(unsigned dst, std::uint8_t count);
    void pmovmskb(Reg dst, unsigned xmm);
    void bsfRr(Reg dst, Reg src);
    void bsrRr(Reg dst, Reg src);

private:
    struct LabelFixup {
        std::uint32_t startOffset = 0;
        std::uint32_t dispOffset = 0;
        std::uint32_t label = 0;
        std::uint8_t shortOpcode = 0;
        bool shortJump = false;
        bool unconditional = false;
    };

    void u8(std::uint8_t v);
    void u32(std::uint32_t v);
    void rex(bool w, bool r, bool x, bool b, bool force = false);
    void modrmReg(int regField, int rmField);
    void modrmMem(int regField, Reg base, std::int32_t disp);
    void modrmSib(int regField, Reg base, Reg index, int scaleBits, std::int32_t disp);
    void patchU32(std::uint32_t offset, std::uint32_t v);
    void aluImm(Reg dst, int ext, std::int32_t imm, bool is64);
    void bitImm(Reg dst, int ext, std::uint8_t bit, bool is64);
    void packedReg(std::uint8_t opcode, unsigned dst, unsigned src);
    void packedImmShift(int ext, unsigned dst, std::uint8_t count);

    std::vector<std::uint32_t> labelOffsets_;
    std::vector<LabelFixup> labelFixups_;
};

}
