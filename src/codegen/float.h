#pragma once

#include "codegen/x64.h"
#include "frontend/ast.h"

namespace nife {

void toXmm(x64::Assembler& a, unsigned xmm, x64::Reg src, Type type);
void fromXmm(x64::Assembler& a, x64::Reg dst, unsigned xmm, Type type);
void emitFloatBinary(x64::Assembler& a, TokenKind op, Type type);
void emitFloatCast(x64::Assembler& a, Type source, Type target);

}
