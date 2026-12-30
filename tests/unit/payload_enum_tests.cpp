#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace nife;

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

void checkEq(std::uint64_t actual, std::uint64_t expected, const std::string& what) {
    if (actual != expected) {
        std::cerr << "FAIL: " << what << " (got " << actual << ", expected " << expected << ")\n";
        ++failures;
    }
}

Program analyze(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    auto tokens = lexer.lex();
    Parser parser(std::move(tokens), diags);
    Program program = parser.parse();
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

Program analyzeFiles(std::initializer_list<std::string_view> sources, Diagnostics& diags) {
    Program program;
    for (const std::string_view source : sources) {
        const std::string text(source);
        Lexer lexer(text, diags);
        auto tokens = lexer.lex();
        if (diags.hasErrors()) break;
        Parser parser(std::move(tokens), diags);
        Program part = parser.parse();
        if (diags.hasErrors()) break;
        for (auto& def : part.structs) program.structs.push_back(std::move(def));
        for (auto& def : part.enums) program.enums.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

const Diagnostic* findDiagnostic(const Diagnostics& diags, std::string_view code) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return &d;
    }
    return nullptr;
}

bool hasCode(const Diagnostics& diags, std::string_view code) {
    return findDiagnostic(diags, code) != nullptr;
}

std::size_t countCode(const Diagnostics& diags, std::string_view code) {
    std::size_t count = 0;
    for (const auto& d : diags.items()) {
        if (d.code == code) ++count;
    }
    return count;
}

void printErrors(const Diagnostics& diags) {
    for (const auto& d : diags.items()) {
        std::cerr << "  " << d.code << ": " << d.message << '\n';
    }
}

void expectClean(const std::string& label, const std::string& source) {
    Diagnostics diags;
    analyze(source, diags);
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        std::cerr << "  in " << label << ":\n";
        printErrors(diags);
    }
}

void expectCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

void expectFileCode(const std::string& label, std::initializer_list<std::string_view> files,
                    std::string_view code) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

void expectFileClean(const std::string& label, std::initializer_list<std::string_view> files) {
    Diagnostics diags;
    analyzeFiles(files, diags);
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        std::cerr << "  in " << label << ":\n";
        printErrors(diags);
    }
}

int enumIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.enums.size(); ++i) {
        if (program.enums[i] && program.enums[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const EnumDef* enumNamed(const Program& program, std::string_view name) {
    const int index = enumIndex(program, name);
    return index < 0 ? nullptr : program.enums[static_cast<std::size_t>(index)].get();
}

const EnumVariant* variantNamed(const EnumDef& def, std::string_view name) {
    for (const auto& variant : def.variants) {
        if (variant.name == name) return &variant;
    }
    return nullptr;
}

int structIndex(const Program& program, std::string_view name) {
    for (std::size_t i = 0; i < program.structs.size(); ++i) {
        if (program.structs[i] && program.structs[i]->name == name) return static_cast<int>(i);
    }
    return -1;
}

const StructDef* structNamed(const Program& program, std::string_view name) {
    const int index = structIndex(program, name);
    return index < 0 ? nullptr : program.structs[static_cast<std::size_t>(index)].get();
}

const StructField* fieldNamed(const StructDef& def, std::string_view name) {
    for (const auto& field : def.fields) {
        if (field.name == name) return &field;
    }
    return nullptr;
}

const Function* findFree(const Program& program, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && !fn->isMethod && fn->name == name) return fn.get();
    }
    return nullptr;
}

const Expr* varInit(const Function& fn, std::string_view name) {
    if (!fn.body) return nullptr;
    for (const auto& stmt : fn.body->stmts) {
        if (stmt && stmt->kind == Stmt::Kind::VarDecl && stmt->name == name) return stmt->expr.get();
    }
    return nullptr;
}

void collectStmts(const Stmt& stmt, std::vector<const Stmt*>& out) {
    out.push_back(&stmt);
    for (const auto& child : stmt.stmts) {
        if (child) collectStmts(*child, out);
    }
    if (stmt.thenBranch) collectStmts(*stmt.thenBranch, out);
    if (stmt.elseBranch) collectStmts(*stmt.elseBranch, out);
    for (const auto& arm : stmt.arms) {
        if (arm.body) collectStmts(*arm.body, out);
    }
}

const Stmt* findStmt(const Function& fn, Stmt::Kind kind, std::size_t nth = 0) {
    if (!fn.body) return nullptr;
    std::vector<const Stmt*> stmts;
    collectStmts(*fn.body, stmts);
    std::size_t seen = 0;
    for (const Stmt* stmt : stmts) {
        if (stmt->kind != kind) continue;
        if (seen == nth) return stmt;
        ++seen;
    }
    return nullptr;
}

const Expr* findExprInit(const Program&, const Function& fn, std::string_view name) {
    return varInit(fn, name);
}

bool typeIsPayloadEnum(const Type& type, int enumId, std::string_view name) {
    return type.kind == Type::Kind::PayloadEnum && type.enumId == enumId &&
           type.name == name && type.isPayloadEnum() && type.isEnum() && type.isAggregate() &&
           isAggregate(type);
}

bool typeIsScalarEnum(const Type& type, int enumId, std::string_view name) {
    return type.kind == Type::Kind::Enum && type.enumId == enumId && type.name == name &&
           !type.isPayloadEnum() && type.isEnum() && !type.isAggregate() && !isAggregate(type);
}

void expectPattern(const Pattern& pattern, int enumId, int variant, std::int32_t discriminant,
                   std::string_view path, bool hasBindingList, std::size_t bindingCount,
                   const std::string& label) {
    check(!pattern.malformed, label + " is not malformed");
    checkEq(static_cast<std::uint64_t>(pattern.enumId), static_cast<std::uint64_t>(enumId),
            label + " enumId");
    checkEq(static_cast<std::uint64_t>(pattern.variant), static_cast<std::uint64_t>(variant),
            label + " variant");
    checkEq(static_cast<std::uint64_t>(static_cast<std::uint32_t>(pattern.discriminant)),
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(discriminant)),
            label + " discriminant");
    check(pattern.path == path, label + " path '" + pattern.path + "'");
    check(pattern.hasBindingList == hasBindingList, label + " hasBindingList");
    checkEq(pattern.bindings.size(), bindingCount, label + " binding count");
}

} // namespace

int main() {
    // ---------------------------------------------------------------------
    // Metadata, resolved payload types, and exact layout arithmetic.
    // ---------------------------------------------------------------------
    const std::string layoutSource = R"(
namespace Meta;
using std;

public enum Color { Red, Green, Blue }
public enum Result { Ok(i32, str), Err(i32), None }
public enum Small { A(bool), B(i32) }
public enum Wide { A(i64), B(f32, bool) }
public enum Single { A(f32) }
public enum Disc {
    First(i32) = 5,
    Second(bool) = -2,
    Third(str),
    Fourth,
    Fifth(u32) = 100,
    Sixth
}
public enum InnerEnum { A(i32), B(bool) }
public enum Outer { In(InnerEnum), Empty }
public enum AllTypes {
    Values(bool, i32, u32, i64, u64, f32, f64, str),
    ColorVal(Color),
    StructVal(StrPair),
    PayloadVal(Small),
    Unit
}
public struct StrPair { public str Text; public i32 N; }
public struct ColorBox { public Color C; public i32 N; }
public struct ResultBox { public Result R; public i32 N; public bool B; }
public struct SmallBox { public Small S; public bool Flag; }
public struct NestedBox { public Small S; public Result R; }
public enum Wrap { Pair(StrPair), Nested(Result), Unit }

public i32 Main() => 0;
)";

    Diagnostics layoutDiags;
    Program layoutProgram = analyze(layoutSource, layoutDiags);
    check(!layoutDiags.hasErrors(), "layout metadata source should analyze cleanly");
    if (layoutDiags.hasErrors()) {
        printErrors(layoutDiags);
        return 1;
    }

    const int colorId = enumIndex(layoutProgram, "Color");
    const int resultId = enumIndex(layoutProgram, "Result");
    const int smallId = enumIndex(layoutProgram, "Small");
    const int wideId = enumIndex(layoutProgram, "Wide");
    const int singleId = enumIndex(layoutProgram, "Single");
    const int discId = enumIndex(layoutProgram, "Disc");
    const int innerId = enumIndex(layoutProgram, "InnerEnum");
    const int outerId = enumIndex(layoutProgram, "Outer");
    const int allTypesId = enumIndex(layoutProgram, "AllTypes");
    const int wrapId = enumIndex(layoutProgram, "Wrap");
    check(colorId >= 0 && resultId >= 0 && smallId >= 0 && wideId >= 0 && singleId >= 0 &&
              discId >= 0 && innerId >= 0 && outerId >= 0 && allTypesId >= 0 && wrapId >= 0,
          "all enums present");

    // Payload-free enums retain M3.2 scalar 4-byte layout metadata.
    const EnumDef* color = enumNamed(layoutProgram, "Color");
    const EnumDef* result = enumNamed(layoutProgram, "Result");
    const EnumDef* small = enumNamed(layoutProgram, "Small");
    const EnumDef* wide = enumNamed(layoutProgram, "Wide");
    const EnumDef* single = enumNamed(layoutProgram, "Single");
    const EnumDef* disc = enumNamed(layoutProgram, "Disc");
    const EnumDef* innerEnum = enumNamed(layoutProgram, "InnerEnum");
    const EnumDef* outer = enumNamed(layoutProgram, "Outer");
    const EnumDef* allTypes = enumNamed(layoutProgram, "AllTypes");
    const EnumDef* wrap = enumNamed(layoutProgram, "Wrap");
    check(color && result && small && wide && single && disc && innerEnum && outer &&
              allTypes && wrap,
          "enum definitions present");

    const StructDef* strPair = structNamed(layoutProgram, "StrPair");
    const StructDef* colorBox = structNamed(layoutProgram, "ColorBox");
    const StructDef* resultBox = structNamed(layoutProgram, "ResultBox");
    const StructDef* smallBox = structNamed(layoutProgram, "SmallBox");
    const StructDef* nestedBox = structNamed(layoutProgram, "NestedBox");
    check(strPair && colorBox && resultBox && smallBox && nestedBox, "struct definitions present");

    if (color && result && small && wide && single && disc && innerEnum && outer &&
        allTypes && wrap && strPair && colorBox && resultBox && smallBox && nestedBox) {
        check(!color->hasPayload, "Color has no payload");
        checkEq(color->size, 4, "Color size");
        checkEq(color->align, 4, "Color align");
        checkEq(color->payloadOffset, 0, "Color payloadOffset");
        checkEq(color->payloadAlign, 1, "Color payloadAlign");
        checkEq(color->payloadSize, 0, "Color payloadSize");
        for (const auto& variant : color->variants) {
            check(variant.payloadTypes.empty(), "Color variant has no payload types");
            check(variant.payloadOffsets.empty(), "Color variant has no payload offsets");
            check(!variant.hasPayloadList, "Color variant has no payload list");
        }

        check(colorBox->size == 8 && colorBox->align == 4, "ColorBox layout 8/4");
        const StructField* colorField = fieldNamed(*colorBox, "C");
        check(colorField && colorField->offset == 0, "ColorBox.C offset 0");
        if (colorField) {
            check(typeIsScalarEnum(colorField->type, colorId, "Color"),
                  "ColorBox.C scalar enum type");
            check(colorField->type == Type::enumType(colorId, "Color"),
                  "ColorBox.C exact scalar enum type");
        }

        // Result: tag + union of {Ok(i32,str), Err(i32), None}.
        check(result->hasPayload, "Result has payload");
        checkEq(result->size, 24, "Result size");
        checkEq(result->align, 8, "Result align");
        checkEq(result->payloadOffset, 8, "Result payloadOffset");
        checkEq(result->payloadAlign, 8, "Result payloadAlign");
        checkEq(result->payloadSize, 16, "Result payloadSize");
        checkEq(result->variants.size(), 3, "Result variant count");
        const EnumVariant* ok = variantNamed(*result, "Ok");
        const EnumVariant* err = variantNamed(*result, "Err");
        const EnumVariant* none = variantNamed(*result, "None");
        check(ok && err && none, "Result variants present");
        if (ok && err && none) {
            check(ok->hasPayloadList && ok->payloadTypes.size() == 2,
                  "Result.Ok payload list");
            check(ok->payloadTypes[0] == Type::I32 && ok->payloadTypes[1] == Type::Str,
                  "Result.Ok payload field types");
            checkEq(ok->payloadOffsets.size(), 2, "Result.Ok offset count");
            if (ok->payloadOffsets.size() == 2) {
                checkEq(ok->payloadOffsets[0], 0, "Result.Ok field 0 relative offset");
                checkEq(ok->payloadOffsets[1], 8, "Result.Ok field 1 relative offset");
            }
            checkEq(ok->value, 0, "Result.Ok discriminant");
            check(!ok->hasExplicitValue, "Result.Ok implicit discriminant");

            check(err->hasPayloadList && err->payloadTypes.size() == 1,
                  "Result.Err payload list");
            check(err->payloadTypes[0] == Type::I32, "Result.Err payload field type");
            checkEq(err->payloadOffsets.size(), 1, "Result.Err offset count");
            if (!err->payloadOffsets.empty()) {
                checkEq(err->payloadOffsets[0], 0, "Result.Err field 0 relative offset");
            }
            checkEq(err->value, 1, "Result.Err discriminant");

            check(!none->hasPayloadList, "Result.None has no payload list");
            check(none->payloadTypes.empty(), "Result.None has no payload types");
            check(none->payloadOffsets.empty(), "Result.None has no payload offsets");
            checkEq(none->value, 2, "Result.None discriminant");
        }

        const StructField* resultField = fieldNamed(*resultBox, "R");
        check(resultField && resultField->offset == 0, "ResultBox.R offset 0");
        if (resultField) {
            check(typeIsPayloadEnum(resultField->type, resultId, "Result"),
                  "ResultBox.R payload enum type");
            check(resultField->type == Type::payloadEnumType(resultId, "Result"),
                  "ResultBox.R exact payload enum type");
            check(!typeIsScalarEnum(resultField->type, resultId, "Result"),
                  "ResultBox.R is not scalar enum");
        }
        checkEq(resultBox->size, 32, "ResultBox size");
        checkEq(resultBox->align, 8, "ResultBox align");
        const StructField* resultBoxN = fieldNamed(*resultBox, "N");
        const StructField* resultBoxB = fieldNamed(*resultBox, "B");
        check(resultBoxN && resultBoxN->offset == 24, "ResultBox.N offset 24");
        check(resultBoxB && resultBoxB->offset == 28, "ResultBox.B offset 28");

        // Small: payloadAlign 4, payloadOffset 4, unionEnd 4, size 8, align 4.
        check(small->hasPayload, "Small has payload");
        checkEq(small->size, 8, "Small size");
        checkEq(small->align, 4, "Small align");
        checkEq(small->payloadOffset, 4, "Small payloadOffset");
        checkEq(small->payloadAlign, 4, "Small payloadAlign");
        checkEq(small->payloadSize, 4, "Small payloadSize");
        const EnumVariant* smallA = variantNamed(*small, "A");
        const EnumVariant* smallB = variantNamed(*small, "B");
        check(smallA && smallB, "Small variants present");
        if (smallA && smallB) {
            check(smallA->payloadTypes.size() == 1 && smallA->payloadTypes[0] == Type::Bool,
                  "Small.A payload bool");
            check(smallA->payloadOffsets.size() == 1 && smallA->payloadOffsets[0] == 0,
                  "Small.A offset 0");
            check(smallB->payloadTypes.size() == 1 && smallB->payloadTypes[0] == Type::I32,
                  "Small.B payload i32");
            check(smallB->payloadOffsets.size() == 1 && smallB->payloadOffsets[0] == 0,
                  "Small.B offset 0");
        }

        // Wide: payloadAlign 8, payloadOffset 8, unionEnd 8, size 16, align 8.
        check(wide->hasPayload, "Wide has payload");
        checkEq(wide->size, 16, "Wide size");
        checkEq(wide->align, 8, "Wide align");
        checkEq(wide->payloadOffset, 8, "Wide payloadOffset");
        checkEq(wide->payloadAlign, 8, "Wide payloadAlign");
        checkEq(wide->payloadSize, 8, "Wide payloadSize");
        const EnumVariant* wideA = variantNamed(*wide, "A");
        const EnumVariant* wideB = variantNamed(*wide, "B");
        check(wideA && wideB, "Wide variants present");
        if (wideA && wideB) {
            check(wideA->payloadTypes.size() == 1 && wideA->payloadTypes[0] == Type::I64,
                  "Wide.A payload i64");
            check(wideA->payloadOffsets.size() == 1 && wideA->payloadOffsets[0] == 0,
                  "Wide.A offset 0");
            check(wideB->payloadTypes.size() == 2 && wideB->payloadTypes[0] == Type::F32 &&
                      wideB->payloadTypes[1] == Type::Bool,
                  "Wide.B payload f32/bool");
            checkEq(wideB->payloadOffsets.size(), 2, "Wide.B offset count");
            if (wideB->payloadOffsets.size() == 2) {
                checkEq(wideB->payloadOffsets[0], 0, "Wide.B f32 relative offset");
                checkEq(wideB->payloadOffsets[1], 4, "Wide.B bool relative offset after padding");
            }
        }

        // Single: payloadAlign 4, payloadOffset 4, unionEnd 4, size 8, align 4.
        check(single->hasPayload, "Single has payload");
        checkEq(single->size, 8, "Single size");
        checkEq(single->align, 4, "Single align");
        checkEq(single->payloadOffset, 4, "Single payloadOffset");
        checkEq(single->payloadAlign, 4, "Single payloadAlign");
        checkEq(single->payloadSize, 4, "Single payloadSize");
        const EnumVariant* singleA = variantNamed(*single, "A");
        if (singleA) {
            check(singleA->payloadTypes.size() == 1 && singleA->payloadTypes[0] == Type::F32,
                  "Single.A payload f32");
            check(singleA->payloadOffsets.size() == 1 && singleA->payloadOffsets[0] == 0,
                  "Single.A offset 0");
        }

        // Explicit, negative, and auto-incremented payload discriminants.
        checkEq(disc->variants.size(), 6, "Disc variant count");
        const EnumVariant* dFirst = variantNamed(*disc, "First");
        const EnumVariant* dSecond = variantNamed(*disc, "Second");
        const EnumVariant* dThird = variantNamed(*disc, "Third");
        const EnumVariant* dFourth = variantNamed(*disc, "Fourth");
        const EnumVariant* dFifth = variantNamed(*disc, "Fifth");
        const EnumVariant* dSixth = variantNamed(*disc, "Sixth");
        check(dFirst && dSecond && dThird && dFourth && dFifth && dSixth,
              "Disc variants present");
        if (dFirst && dSecond && dThird && dFourth && dFifth && dSixth) {
            checkEq(static_cast<std::uint32_t>(dFirst->value), 5, "Disc.First value");
            check(dFirst->hasExplicitValue && dFirst->payloadTypes[0] == Type::I32,
                  "Disc.First explicit i32 payload");
            checkEq(static_cast<std::uint32_t>(dSecond->value),
                    static_cast<std::uint32_t>(-2), "Disc.Second value");
            check(dSecond->hasExplicitValue && dSecond->payloadTypes[0] == Type::Bool,
                  "Disc.Second explicit bool payload");
            checkEq(static_cast<std::uint32_t>(dThird->value),
                    static_cast<std::uint32_t>(-1), "Disc.Third auto value after negative");
            check(!dThird->hasExplicitValue && dThird->payloadTypes[0] == Type::Str,
                  "Disc.Third auto str payload");
            checkEq(static_cast<std::uint32_t>(dFourth->value), 0, "Disc.Fourth auto value");
            check(!dFourth->hasExplicitValue && dFourth->payloadTypes.empty(),
                  "Disc.Fourth unit payload");
            checkEq(static_cast<std::uint32_t>(dFifth->value), 100, "Disc.Fifth explicit value");
            check(dFifth->hasExplicitValue && dFifth->payloadTypes[0] == Type::U32,
                  "Disc.Fifth explicit u32 payload");
            checkEq(static_cast<std::uint32_t>(dSixth->value), 101, "Disc.Sixth auto value");
            check(!dSixth->hasExplicitValue && dSixth->payloadTypes.empty(),
                  "Disc.Sixth unit payload");
        }

        // Nested payload enum layout: Outer.In(InnerEnum), Outer.Empty.
        checkEq(innerEnum->size, 8, "InnerEnum size");
        checkEq(innerEnum->align, 4, "InnerEnum align");
        checkEq(innerEnum->payloadOffset, 4, "InnerEnum payloadOffset");
        checkEq(innerEnum->payloadAlign, 4, "InnerEnum payloadAlign");
        checkEq(innerEnum->payloadSize, 4, "InnerEnum payloadSize");
        const EnumVariant* innerA = variantNamed(*innerEnum, "A");
        const EnumVariant* innerB = variantNamed(*innerEnum, "B");
        check(innerA && innerB, "InnerEnum variants present");
        if (innerA && innerB) {
            check(innerA->payloadTypes.size() == 1 && innerA->payloadTypes[0] == Type::I32,
                  "InnerEnum.A i32");
            check(innerB->payloadTypes.size() == 1 && innerB->payloadTypes[0] == Type::Bool,
                  "InnerEnum.B bool");
        }
        check(outer->hasPayload, "Outer has payload");
        checkEq(outer->size, 12, "Outer size");
        checkEq(outer->align, 4, "Outer align");
        checkEq(outer->payloadOffset, 4, "Outer payloadOffset");
        checkEq(outer->payloadAlign, 4, "Outer payloadAlign");
        checkEq(outer->payloadSize, 8, "Outer payloadSize");
        const EnumVariant* outerIn = variantNamed(*outer, "In");
        const EnumVariant* outerEmpty = variantNamed(*outer, "Empty");
        check(outerIn && outerEmpty, "Outer variants present");
        if (outerIn && outerEmpty) {
            check(outerIn->payloadTypes.size() == 1 &&
                      typeIsPayloadEnum(outerIn->payloadTypes[0], innerId, "InnerEnum"),
                  "Outer.In nested payload enum type");
            check(outerIn->payloadOffsets.size() == 1 && outerIn->payloadOffsets[0] == 0,
                  "Outer.In offset 0");
            check(outerEmpty->payloadTypes.empty() && outerEmpty->payloadOffsets.empty(),
                  "Outer.Empty unit variant");
        }

        // All allowed payload field kinds, including scalar enums, structs, and
        // nested payload enums, plus exact zero-padding gaps in the union.
        check(allTypes->hasPayload, "AllTypes has payload");
        checkEq(allTypes->size, 64, "AllTypes size");
        checkEq(allTypes->align, 8, "AllTypes align");
        checkEq(allTypes->payloadOffset, 8, "AllTypes payloadOffset");
        checkEq(allTypes->payloadAlign, 8, "AllTypes payloadAlign");
        checkEq(allTypes->payloadSize, 56, "AllTypes payloadSize");
        const EnumVariant* values = variantNamed(*allTypes, "Values");
        const EnumVariant* colorVal = variantNamed(*allTypes, "ColorVal");
        const EnumVariant* structVal = variantNamed(*allTypes, "StructVal");
        const EnumVariant* payloadVal = variantNamed(*allTypes, "PayloadVal");
        const EnumVariant* allUnit = variantNamed(*allTypes, "Unit");
        check(values && colorVal && structVal && payloadVal && allUnit,
              "AllTypes variants present");
        if (values && colorVal && structVal && payloadVal && allUnit) {
            checkEq(values->payloadTypes.size(), 8, "AllTypes.Values payload count");
            checkEq(values->payloadOffsets.size(), 8, "AllTypes.Values offsets count");
            if (values->payloadTypes.size() == 8 && values->payloadOffsets.size() == 8) {
                const Type expected[8] = {Type::Bool, Type::I32, Type::U32, Type::I64,
                                          Type::U64,  Type::F32, Type::F64, Type::Str};
                const std::uint32_t expectedOffsets[8] = {0, 4, 8, 16, 24, 32, 40, 48};
                for (std::size_t i = 0; i < 8; ++i) {
                    check(values->payloadTypes[i] == expected[i],
                          "AllTypes.Values payload type " + std::to_string(i));
                    checkEq(values->payloadOffsets[i], expectedOffsets[i],
                            "AllTypes.Values relative offset " + std::to_string(i));
                }
            }
            check(colorVal->payloadTypes.size() == 1 &&
                      typeIsScalarEnum(colorVal->payloadTypes[0], colorId, "Color"),
                  "AllTypes.ColorVal scalar enum payload");
            check(structVal->payloadTypes.size() == 1 &&
                      structVal->payloadTypes[0].kind == Type::Kind::Struct &&
                      structVal->payloadTypes[0].structId == structIndex(layoutProgram, "StrPair"),
                  "AllTypes.StructVal struct payload");
            check(payloadVal->payloadTypes.size() == 1 &&
                      typeIsPayloadEnum(payloadVal->payloadTypes[0], smallId, "Small"),
                  "AllTypes.PayloadVal nested payload enum");
            check(colorVal->payloadOffsets.size() == 1 && colorVal->payloadOffsets[0] == 0,
                  "AllTypes.ColorVal offset 0");
            check(structVal->payloadOffsets.size() == 1 && structVal->payloadOffsets[0] == 0,
                  "AllTypes.StructVal offset 0");
            check(payloadVal->payloadOffsets.size() == 1 && payloadVal->payloadOffsets[0] == 0,
                  "AllTypes.PayloadVal offset 0");
            check(allUnit->payloadTypes.empty() && allUnit->payloadOffsets.empty(),
                  "AllTypes.Unit empty payload");
        }

        // Struct layout containing payload enum fields and padding.
        checkEq(strPair->size, 16, "StrPair size");
        checkEq(strPair->align, 8, "StrPair align");
        const StructField* textField = fieldNamed(*strPair, "Text");
        const StructField* pairN = fieldNamed(*strPair, "N");
        check(textField && textField->offset == 0, "StrPair.Text offset 0");
        check(pairN && pairN->offset == 8, "StrPair.N offset 8");

        checkEq(wrap->size, 32, "Wrap size");
        checkEq(wrap->align, 8, "Wrap align");
        checkEq(wrap->payloadOffset, 8, "Wrap payloadOffset");
        checkEq(wrap->payloadAlign, 8, "Wrap payloadAlign");
        checkEq(wrap->payloadSize, 24, "Wrap payloadSize");
        const EnumVariant* wrapPair = variantNamed(*wrap, "Pair");
        const EnumVariant* wrapNested = variantNamed(*wrap, "Nested");
        const EnumVariant* wrapUnit = variantNamed(*wrap, "Unit");
        check(wrapPair && wrapNested && wrapUnit, "Wrap variants present");
        if (wrapPair && wrapNested && wrapUnit) {
            check(wrapPair->payloadTypes.size() == 1 &&
                      wrapPair->payloadTypes[0].kind == Type::Kind::Struct &&
                      wrapPair->payloadTypes[0].structId == structIndex(layoutProgram, "StrPair"),
                  "Wrap.Pair struct payload");
            check(wrapNested->payloadTypes.size() == 1 &&
                      typeIsPayloadEnum(wrapNested->payloadTypes[0], resultId, "Result"),
                  "Wrap.Nested payload enum");
            check(wrapPair->payloadOffsets.size() == 1 && wrapPair->payloadOffsets[0] == 0,
                  "Wrap.Pair offset 0");
            check(wrapNested->payloadOffsets.size() == 1 && wrapNested->payloadOffsets[0] == 0,
                  "Wrap.Nested offset 0");
            check(wrapUnit->payloadTypes.empty() && wrapUnit->payloadOffsets.empty(),
                  "Wrap.Unit empty payload");
        }

        checkEq(smallBox->size, 12, "SmallBox size");
        checkEq(smallBox->align, 4, "SmallBox align");
        const StructField* smallBoxS = fieldNamed(*smallBox, "S");
        const StructField* smallBoxFlag = fieldNamed(*smallBox, "Flag");
        check(smallBoxS && smallBoxS->offset == 0, "SmallBox.S offset 0");
        check(smallBoxFlag && smallBoxFlag->offset == 8, "SmallBox.Flag offset 8");
        if (smallBoxS) {
            check(typeIsPayloadEnum(smallBoxS->type, smallId, "Small"),
                  "SmallBox.S payload enum type");
        }

        checkEq(nestedBox->size, 32, "NestedBox size");
        checkEq(nestedBox->align, 8, "NestedBox align");
        const StructField* nestedS = fieldNamed(*nestedBox, "S");
        const StructField* nestedR = fieldNamed(*nestedBox, "R");
        check(nestedS && nestedS->offset == 0, "NestedBox.S offset 0");
        check(nestedR && nestedR->offset == 8, "NestedBox.R offset 8 after padding");
    }

    // Declaration-order-independent and multi-file payload enum layouts.
    {
        const char* aFile = "namespace Cross; public struct A { public E e; }";
        const char* eFile = "namespace Cross; public enum E { X(B), Y }";
        const char* bFile = "namespace Cross; public struct B { public i32 N; }";
        const char* mainFile = "namespace Cross; public i32 Main() => 0;";
        Diagnostics d1, d2;
        Program p1 = analyzeFiles({aFile, eFile, bFile, mainFile}, d1);
        Program p2 = analyzeFiles({mainFile, bFile, eFile, aFile}, d2);
        check(!d1.hasErrors(), "cross-declaration layout order 1 clean");
        check(!d2.hasErrors(), "cross-declaration layout order 2 clean");
        if (!d1.hasErrors() && !d2.hasErrors()) {
            const EnumDef* e1 = enumNamed(p1, "E");
            const EnumDef* e2 = enumNamed(p2, "E");
            const StructDef* a1 = structNamed(p1, "A");
            const StructDef* a2 = structNamed(p2, "A");
            check(e1 && e2 && e1->size == 8 && e2->size == 8 &&
                      e1->align == 4 && e2->align == 4,
                  "payload enum used by struct resolves in either declaration order");
            check(a1 && a2 && a1->size == 8 && a2->size == 8 &&
                      a1->align == 4 && a2->align == 4,
                  "struct containing payload enum resolves in either declaration order");
        }
        expectFileClean("used payload enum across files", {
            "namespace Lib; public enum Small { A(bool), B(i32) }",
            "namespace App; using Lib; public enum Wrap { P(Small), Empty } "
            "public i32 Main() => 0;",
        });
        Diagnostics usedDiags;
        Program usedProgram = analyzeFiles({
            "namespace Lib; public enum Small { A(bool), B(i32) }",
            "namespace App; using Lib; public enum Wrap { P(Small), Empty } "
            "public i32 Main() => 0;",
        }, usedDiags);
        const EnumDef* usedWrap = enumNamed(usedProgram, "Wrap");
        const EnumDef* usedSmall = enumNamed(usedProgram, "Small");
        check(usedWrap && usedSmall && !usedDiags.hasErrors(),
              "used payload enum program resolved");
        if (usedWrap && usedSmall) {
            checkEq(usedSmall->size, 8, "used Small size");
            checkEq(usedWrap->size, 12, "used Wrap size");
            checkEq(usedWrap->align, 4, "used Wrap align");
            checkEq(usedWrap->payloadOffset, 4, "used Wrap payloadOffset");
        }
        expectFileCode("private payload type across namespaces", {
            "namespace Lib; private enum Secret { A(i32), B }",
            "namespace App; using Lib; public enum Wrap { W(Secret), Empty } "
            "public i32 Main() => 0;",
        }, "E0413");
    }

    // ---------------------------------------------------------------------
    // Pattern and binding AST, slots, scopes, shadowing, and copy bindings.
    // ---------------------------------------------------------------------
    const std::string patternSource = R"(
namespace Pattern;
using std;

public enum Result { Ok(i32, str), Err(i32), None }
public struct StrPair { public str Text; public i32 N; }
public enum Wrap { W(StrPair), Empty }

private i32 Use(Result r, Wrap w, i32 p) {
    mut i32 x = 10;
    match (r) {
        Result.Ok(x, s) => {
            mut i32 n = x + Str.Length(s);
            return n;
        }
        Result.Err(e) => { x = e; }
        Result.None => { x = 0; }
    }
    match (w) {
        Wrap.W(pair) => {
            {
                i32 inner = pair.N + p;
                return inner;
            }
        }
        Wrap.Empty => { return 0; }
    }
    return x;
}

private i32 ShadowParam(i32 p, Result r) {
    match (r) {
        Result.Ok(p, s) => { return p + Str.Length(s); }
        Result.Err(p) => { return p; }
        Result.None => { return p; }
    }
}

public struct Holder {
    public i32 X;
    public i32 Base;
    public i32 Read(Result r) {
        match (r) {
            Result.Ok(X, s) => { return X + Str.Length(s) + Base; }
            Result.Err(X) => { return X + Base; }
            Result.None => { return Base; }
        }
    }
}

private i32 TakeIn(in i32 v) => v;
private i32 UseIn(Result r) {
    match (r) {
        Result.Ok(x, s) => { return TakeIn(in x) + Str.Length(s); }
        Result.Err(e) => { return TakeIn(in e); }
        Result.None => { return 0; }
    }
}

private Result Echo(Result r) => r;
private Result EchoIn(in Result r) => r;
public i32 Main() => 0;
)";
    Diagnostics patternDiags;
    Program patternProgram = analyze(patternSource, patternDiags);
    check(!patternDiags.hasErrors(), "pattern/binding source should analyze cleanly");
    if (patternDiags.hasErrors()) {
        printErrors(patternDiags);
    } else {
        const int resultId = enumIndex(patternProgram, "Result");
        const int wrapId = enumIndex(patternProgram, "Wrap");
        const int strPairId = structIndex(patternProgram, "StrPair");
        const Function* use = findFree(patternProgram, "Use");
        check(use != nullptr, "Use function present");
        if (use) {
            checkEq(static_cast<std::uint64_t>(use->localCount), 15, "Use localCount");
            const Stmt* match = findStmt(*use, Stmt::Kind::Match, 0);
            check(match != nullptr, "Use first match present");
            if (match) {
                check(match->exhaustive, "Use first match exhaustive");
                check(match->expr && typeIsPayloadEnum(match->expr->type, resultId, "Result"),
                      "first match scrutinee payload enum type");
                checkEq(match->arms.size(), 3, "first match arm count");
                if (match->arms.size() == 3) {
                    const MatchArm& okArm = match->arms[0];
                    check(!okArm.isElse, "Ok arm not else");
                    checkEq(okArm.patterns.size(), 1, "Ok arm pattern count");
                    if (okArm.patterns.size() == 1) {
                        const Pattern& pat = okArm.patterns[0];
                        expectPattern(pat, resultId, 0, 0, "Result.Ok", true, 2, "Ok pattern");
                        if (pat.bindings.size() == 2) {
                            check(pat.bindings[0].name == "x", "Ok binding 0 name");
                            check(pat.bindings[0].type == Type::I32, "Ok binding 0 type");
                            checkEq(static_cast<std::uint64_t>(pat.bindings[0].slot), 8,
                                    "Ok binding 0 slot");
                            check(pat.bindings[1].name == "s", "Ok binding 1 name");
                            check(pat.bindings[1].type == Type::Str, "Ok binding 1 type");
                            checkEq(static_cast<std::uint64_t>(pat.bindings[1].slot), 9,
                                    "Ok binding 1 slot");
                        }
                    }
                    check(okArm.body && okArm.body->kind == Stmt::Kind::Block,
                          "Ok arm block body");
                    if (okArm.body && okArm.body->kind == Stmt::Kind::Block &&
                        okArm.body->stmts.size() == 1) {
                        const Stmt* decl = okArm.body->stmts[0].get();
                        check(decl && decl->kind == Stmt::Kind::VarDecl && decl->name == "n",
                              "Ok arm declares n");
                        if (decl) {
                            checkEq(static_cast<std::uint64_t>(decl->localSlot), 10,
                                    "Ok arm n localSlot");
                            check(decl->expr && decl->expr->kind == Expr::Kind::Binary &&
                                      decl->expr->op == TokenKind::Plus,
                                  "Ok arm n initializer addition");
                            if (decl->expr && decl->expr->kind == Expr::Kind::Binary &&
                                decl->expr->a && decl->expr->b) {
                                check(decl->expr->a->kind == Expr::Kind::Var &&
                                          decl->expr->a->name == "x" &&
                                          decl->expr->a->symbol == 8,
                                      "n initializer x reads Ok binding slot");
                                check(decl->expr->b->kind == Expr::Kind::Call &&
                                          decl->expr->b->name == "Str.Length",
                                      "n initializer Str.Length call");
                                if (decl->expr->b->kind == Expr::Kind::Call &&
                                    decl->expr->b->args.size() == 1 &&
                                    decl->expr->b->args[0]) {
                                    const Expr* sArg = decl->expr->b->args[0].get();
                                    check(sArg->kind == Expr::Kind::Var && sArg->name == "s" &&
                                              sArg->symbol == 9,
                                          "Str.Length reads s binding slot");
                                }
                            }
                        }
                    }

                    const MatchArm& errArm = match->arms[1];
                    checkEq(errArm.patterns.size(), 1, "Err arm pattern count");
                    if (errArm.patterns.size() == 1) {
                        const Pattern& pat = errArm.patterns[0];
                        expectPattern(pat, resultId, 1, 1, "Result.Err", true, 1, "Err pattern");
                        if (pat.bindings.size() == 1) {
                            check(pat.bindings[0].name == "e", "Err binding name");
                            check(pat.bindings[0].type == Type::I32, "Err binding type");
                            checkEq(static_cast<std::uint64_t>(pat.bindings[0].slot), 11,
                                    "Err binding slot");
                        }
                    }

                    const MatchArm& noneArm = match->arms[2];
                    checkEq(noneArm.patterns.size(), 1, "None arm pattern count");
                    if (noneArm.patterns.size() == 1) {
                        expectPattern(noneArm.patterns[0], resultId, 2, 2, "Result.None",
                                      false, 0, "None pattern");
                    }
                }
            }

            const Stmt* secondMatch = findStmt(*use, Stmt::Kind::Match, 1);
            check(secondMatch != nullptr, "Use second match present");
            if (secondMatch) {
                check(secondMatch->expr && typeIsPayloadEnum(secondMatch->expr->type, wrapId, "Wrap"),
                      "second match scrutinee payload enum type");
                check(secondMatch->exhaustive, "second match exhaustive");
                checkEq(secondMatch->arms.size(), 2, "second match arm count");
                if (secondMatch->arms.size() == 2) {
                    const MatchArm& pairArm = secondMatch->arms[0];
                    checkEq(pairArm.patterns.size(), 1, "Wrap.W pattern count");
                    if (pairArm.patterns.size() == 1) {
                        const Pattern& pat = pairArm.patterns[0];
                        expectPattern(pat, wrapId, 0, 0, "Wrap.W", true, 1, "Wrap.W pattern");
                        if (pat.bindings.size() == 1) {
                            check(pat.bindings[0].name == "pair", "Wrap.W binding name");
                            check(pat.bindings[0].type.kind == Type::Kind::Struct &&
                                      pat.bindings[0].type.structId == strPairId,
                                  "Wrap.W aggregate binding type");
                            checkEq(static_cast<std::uint64_t>(pat.bindings[0].slot), 12,
                                    "Wrap.W aggregate binding slot");
                        }
                    }
                    checkEq(secondMatch->arms[1].patterns.size(), 1, "Wrap.Empty pattern count");
                    if (secondMatch->arms[1].patterns.size() == 1) {
                        expectPattern(secondMatch->arms[1].patterns[0], wrapId, 1, 1,
                                      "Wrap.Empty", false, 0, "Wrap.Empty pattern");
                    }
                    // Nested block access to the aggregate binding.
                    const Stmt* armBody = secondMatch->arms[0].body.get();
                    check(armBody && armBody->kind == Stmt::Kind::Block &&
                              armBody->stmts.size() == 1 &&
                              armBody->stmts[0]->kind == Stmt::Kind::Block,
                          "Wrap.W arm has nested block");
                    if (armBody && !armBody->stmts.empty() &&
                        armBody->stmts[0]->kind == Stmt::Kind::Block &&
                        armBody->stmts[0]->stmts.size() == 1) {
                        const Stmt* innerDecl = armBody->stmts[0]->stmts[0].get();
                        check(innerDecl && innerDecl->kind == Stmt::Kind::VarDecl &&
                                  innerDecl->name == "inner",
                              "nested block declares inner");
                        if (innerDecl) {
                            checkEq(static_cast<std::uint64_t>(innerDecl->localSlot), 14,
                                    "nested block inner localSlot after aggregate binding");
                        }
                    }
                }
            }
        }

        const Function* shadowParam = findFree(patternProgram, "ShadowParam");
        check(shadowParam != nullptr, "ShadowParam function present");
        if (shadowParam) {
            const Stmt* match = findStmt(*shadowParam, Stmt::Kind::Match);
            check(match && match->arms.size() == 3, "ShadowParam match shape");
            if (match && match->arms.size() == 3) {
                const MatchArm& okArm = match->arms[0];
                if (!okArm.patterns.empty() && okArm.patterns[0].bindings.size() == 2) {
                    check(okArm.patterns[0].bindings[0].name == "p" &&
                              okArm.patterns[0].bindings[0].slot == 4,
                          "Ok binding p shadows parameter p with fresh slot");
                    const Stmt* ret = okArm.body && okArm.body->kind == Stmt::Kind::Block &&
                                              okArm.body->stmts.size() == 1
                                          ? okArm.body->stmts[0].get()
                                          : nullptr;
                    check(ret && ret->kind == Stmt::Kind::Return && ret->expr &&
                              ret->expr->kind == Expr::Kind::Binary,
                          "ShadowParam Ok body returns expression");
                    if (ret && ret->expr && ret->expr->kind == Expr::Kind::Binary &&
                        ret->expr->a && ret->expr->a->kind == Expr::Kind::Var) {
                        check(ret->expr->a->symbol == 4,
                              "ShadowParam Ok body reads shadowing binding slot");
                    }
                }
                const MatchArm& errArm = match->arms[1];
                if (!errArm.patterns.empty() && errArm.patterns[0].bindings.size() == 1) {
                    check(errArm.patterns[0].bindings[0].name == "p" &&
                              errArm.patterns[0].bindings[0].slot == 6,
                          "Err binding p slot");
                }
                const MatchArm& noneArm = match->arms[2];
                const Stmt* noneRet =
                    noneArm.body && noneArm.body->kind == Stmt::Kind::Block &&
                            noneArm.body->stmts.size() == 1
                        ? noneArm.body->stmts[0].get()
                        : nullptr;
                if (noneRet && noneRet->kind == Stmt::Kind::Return && noneRet->expr &&
                    noneRet->expr->kind == Expr::Kind::Var) {
                    check(noneRet->expr->name == "p" && noneRet->expr->symbol == 0,
                          "None arm reads outer parameter p slot 0");
                }
            }
        }

        const Function* holderRead = nullptr;
        for (const auto& fn : patternProgram.functions) {
            if (fn && fn->isMethod && fn->ownerName == "Holder" && fn->name == "Read") {
                holderRead = fn.get();
            }
        }
        check(holderRead != nullptr, "Holder.Read method present");
        if (holderRead) {
            const Stmt* match = findStmt(*holderRead, Stmt::Kind::Match);
            check(match && match->arms.size() == 3, "Holder.Read match shape");
            if (match && match->arms.size() == 3) {
                const MatchArm& okArm = match->arms[0];
                if (!okArm.patterns.empty() && okArm.patterns[0].bindings.size() == 2) {
                    check(okArm.patterns[0].bindings[0].name == "X",
                          "Holder.Read Ok binding X shadows field");
                    const Stmt* ret = okArm.body && okArm.body->kind == Stmt::Kind::Block &&
                                              okArm.body->stmts.size() == 1
                                          ? okArm.body->stmts[0].get()
                                          : nullptr;
                    if (ret && ret->kind == Stmt::Kind::Return && ret->expr &&
                        ret->expr->kind == Expr::Kind::Binary && ret->expr->a &&
                        ret->expr->a->kind == Expr::Kind::Binary && ret->expr->a->a &&
                        ret->expr->a->a->kind == Expr::Kind::Var) {
                        check(ret->expr->a->a->name == "X" &&
                                  ret->expr->a->a->symbol ==
                                      okArm.patterns[0].bindings[0].slot,
                              "Holder.Read body reads binding X not field");
                    }
                }
                const MatchArm& noneArm = match->arms[2];
                const Stmt* noneRet =
                    noneArm.body && noneArm.body->kind == Stmt::Kind::Block &&
                            noneArm.body->stmts.size() == 1
                        ? noneArm.body->stmts[0].get()
                        : nullptr;
                if (noneRet && noneRet->kind == Stmt::Kind::Return && noneRet->expr &&
                    noneRet->expr->kind == Expr::Kind::Member) {
                    check(noneRet->expr->name == "Base",
                          "Holder.Read None arm reads implicit Base field");
                }
            }
        }

        const Function* useIn = findFree(patternProgram, "UseIn");
        check(useIn != nullptr, "UseIn function present");
    }

    // ---------------------------------------------------------------------
    // Match expression AST, result types, nesting, and alwaysReturns.
    // ---------------------------------------------------------------------
    const std::string matchExprSource = R"(
namespace MatchExpr;
using std;

public enum Color { Red, Green, Blue }
public enum Result { Ok(i32, str), Err(i32), None }
public struct Point { public i32 X; public i32 Y; public i32 Sum() => X + Y; }

private i32 Use(Result r, Color c) {
    i32 a = match (r) {
        Result.Ok(n, s) => n + Str.Length(s),
        Result.Err(e) => e,
        Result.None => -1,
    };
    str text = match (r) {
        Result.Ok(n, s) => s,
        Result.Err(e) => "err",
        Result.None => "none",
    };
    Point pt = match (c) {
        Color.Red => Point(1, 2),
        Color.Green => Point(3, 4),
        Color.Blue => Point(5, 6),
    };
    Result out = match (c) {
        Color.Red => Result.Ok(1, "a"),
        Color.Green => Result.Err(2),
        Color.Blue => Result.None,
    };
    i32 nested = match (r) {
        Result.Ok(n, s) => match (c) {
            Color.Red => n + Str.Length(s),
            else => n,
        },
        Result.Err(e) => e,
        Result.None => 0,
    };
    i32 chained = match (match (r) {
        Result.Ok(n, s) => Result.Err(n + Str.Length(s)),
        Result.Err(e) => Result.Ok(e, "e"),
        Result.None => Result.None,
    }) {
        Result.Ok(n, s) => n + Str.Length(s),
        Result.Err(e) => e,
        Result.None => 0,
    };
    return match (c) {
        Color.Red => a + Str.Length(text) + pt.Sum() + nested + chained,
        else => a + nested + chained,
    };
}

private i32 Direct(Result r) => match (r) {
    Result.Ok(n, s) => n,
    Result.Err(e) => e,
    Result.None => -1,
};

public i32 Main() => 0;
)";
    Diagnostics matchExprDiags;
    Program matchExprProgram = analyze(matchExprSource, matchExprDiags);
    check(!matchExprDiags.hasErrors(), "match expression source should analyze cleanly");
    if (matchExprDiags.hasErrors()) {
        printErrors(matchExprDiags);
    } else {
        const int resultId = enumIndex(matchExprProgram, "Result");
        const int pointId = structIndex(matchExprProgram, "Point");
        const Function* use = findFree(matchExprProgram, "Use");
        check(use != nullptr, "Use match-expression function present");
        if (use) {
            const Expr* a = findExprInit(matchExprProgram, *use, "a");
            check(a && a->kind == Expr::Kind::Match && a->type == Type::I32 &&
                      a->exhaustive && a->matchArms.size() == 3,
                  "match expression scalar result");
            if (a && a->matchArms.size() == 3) {
                const MatchExprArm& okArm = a->matchArms[0];
                check(okArm.patterns.size() == 1 && !okArm.isElse,
                      "match expression Ok arm pattern");
                if (!okArm.patterns.empty()) {
                    expectPattern(okArm.patterns[0], resultId, 0, 0, "Result.Ok", true, 2,
                                  "match expression Ok pattern");
                }
                check(okArm.body && okArm.body->kind == Expr::Kind::Binary,
                      "match expression arm body is value expression");
                check(a->matchArms[1].body &&
                          a->matchArms[1].body->kind == Expr::Kind::Var,
                      "match expression Err arm body Var");
                check(a->matchArms[2].body &&
                          a->matchArms[2].body->kind == Expr::Kind::Unary,
                      "match expression None arm body -1");
            }

            const Expr* text = findExprInit(matchExprProgram, *use, "text");
            check(text && text->kind == Expr::Kind::Match && text->type == Type::Str &&
                      text->exhaustive && text->matchArms.size() == 3,
                  "match expression str result");

            const Expr* pt = findExprInit(matchExprProgram, *use, "pt");
            check(pt && pt->kind == Expr::Kind::Match && pt->type.kind == Type::Kind::Struct &&
                      pt->type.structId == pointId && pt->exhaustive &&
                      pt->matchArms.size() == 3,
                  "match expression struct result");
            if (pt && !pt->matchArms.empty() && pt->matchArms[0].body) {
                check(pt->matchArms[0].body->kind == Expr::Kind::Construct &&
                          pt->matchArms[0].body->symbol == pointId,
                      "match expression struct arm constructs Point");
            }

            const Expr* out = findExprInit(matchExprProgram, *use, "out");
            check(out && out->kind == Expr::Kind::Match &&
                      typeIsPayloadEnum(out->type, resultId, "Result") && out->exhaustive &&
                      out->matchArms.size() == 3,
                  "match expression payload enum result");
            if (out && !out->matchArms.empty() && out->matchArms[0].body) {
                check(out->matchArms[0].body->kind == Expr::Kind::EnumConstruct &&
                          out->matchArms[0].body->enumId == resultId &&
                          out->matchArms[0].body->variant == 0,
                      "match expression payload enum arm constructs Ok");
            }

            const Expr* nested = findExprInit(matchExprProgram, *use, "nested");
            check(nested && nested->kind == Expr::Kind::Match && nested->type == Type::I32 &&
                      nested->matchArms.size() == 3,
                  "nested match expression outer");
            if (nested && !nested->matchArms.empty()) {
                const Expr* inner = nested->matchArms[0].body.get();
                check(inner && inner->kind == Expr::Kind::Match && inner->type == Type::I32 &&
                          inner->matchArms.size() == 2 && inner->exhaustive,
                      "nested match expression in arm body");
                if (inner && inner->matchArms.size() == 2) {
                    check(!inner->matchArms[0].isElse, "nested inner pattern arm");
                    check(inner->matchArms[1].isElse &&
                              inner->matchArms[1].patterns.empty(),
                          "nested inner else arm");
                }
            }

            const Expr* chained = findExprInit(matchExprProgram, *use, "chained");
            check(chained && chained->kind == Expr::Kind::Match && chained->type == Type::I32 &&
                      chained->a && chained->a->kind == Expr::Kind::Match,
                  "match expression as scrutinee");
            if (chained && chained->a) {
                check(typeIsPayloadEnum(chained->a->type, resultId, "Result") &&
                          chained->a->matchArms.size() == 3,
                      "inner match scrutinee expression type");
            }

            const Stmt* ret = findStmt(*use, Stmt::Kind::Return);
            check(ret && ret->expr && ret->expr->kind == Expr::Kind::Match &&
                      ret->expr->type == Type::I32,
                  "return match expression result");
        }

        const Function* direct = findFree(matchExprProgram, "Direct");
        check(direct != nullptr, "Direct function present");
        if (direct && direct->body && direct->body->stmts.size() == 1) {
            const Stmt* ret = direct->body->stmts[0].get();
            check(ret && ret->kind == Stmt::Kind::Return && ret->expr &&
                      ret->expr->kind == Expr::Kind::Match,
                  "Direct returns match expression");
        }
    }

    expectCode("expression match assigned value does not satisfy alwaysReturns",
               "namespace Bad; using std; public enum Color { Red, Green } "
               "private i32 Missing(Color c) { i32 x = match (c) { Color.Red => 1, else => 2 }; } "
               "public i32 Main() => 0;", "E0340");
    expectClean("exhaustive statement match alwaysReturns",
                "namespace Good; using std; public enum Color { Red, Green } "
                "private i32 ReturnAll(Color c) { match (c) { Color.Red => return 1; "
                "Color.Green => return 2; } } public i32 Main() => 0;");
    expectClean("private payload enum internal signatures",
                "namespace Good; using std; public enum Result { Ok(i32, str), Err(i32), None } "
                "public struct Box { public Result R; public Result Get() => R; "
                "public mut void Set(Result r) { R = r; } } "
                "private Result Echo(Result r) => r; private Result EchoIn(in Result r) => r; "
                "private Result Replace(ref Result r, Result next) { Result old = r; r = next; return old; } "
                "private i32 TakeIn(in Result r) => 1; "
                "public i32 Main() { mut Result r = Result.Ok(1, \"a\"); "
                "Result old = r; Result e = Echo(r); Result ei = EchoIn(in e); "
                "Result n = Replace(ref r, Result.None); mut Box b = Box(Result.None); "
                "b.Set(Result.Ok(2, \"ab\")); Result fromBox = b.Get(); "
                "return TakeIn(in n) + TakeIn(in ei) + TakeIn(in old) + TakeIn(in fromBox); }");

    // ---------------------------------------------------------------------
    // New diagnostics E0426-E0434.
    // ---------------------------------------------------------------------
    const std::string prelude = "namespace Bad; using std; ";
    const std::string colorResult =
        "public enum Color { Red, Green, Blue } "
        "public enum Result { Ok(i32, str), Err(i32), None } ";

    expectCode("empty payload list", prelude + "public enum R { Ok() } public i32 Main() => 0;",
               "E0426");
    expectCode("void payload field",
               prelude + "public enum R { Ok(void) } public i32 Main() => 0;", "E0426");
    expectCode("buffer payload field",
               prelude + "public enum R { Ok(buffer) } public i32 Main() => 0;", "E0426");
    expectCode("missing comma in payload list",
               prelude + "public enum R { Ok(i32 str) } public i32 Main() => 0;", "E0426");
    expectCode("unknown payload type",
               prelude + "public enum R { Ok(Nope) } public i32 Main() => 0;", "E0205");

    {
        std::string overflowSource = prelude + "public enum E0 { A(i32) }\n";
        for (int i = 1; i < 30; ++i) {
            overflowSource += "public enum E" + std::to_string(i) + " { A(E" +
                              std::to_string(i - 1) + ", E" + std::to_string(i - 1) + ") }\n";
        }
        overflowSource += "public i32 Main() => 0;\n";
        expectCode("payload enum layout overflow", overflowSource, "E0427");
    }
    expectCode("self-referential payload enum cycle",
               prelude + "public enum E { A(E) } public i32 Main() => 0;", "E0428");
    expectCode("mutual payload enum cycle",
               prelude + "public enum E { A(F), B } public enum F { X(E), Y } "
               "public i32 Main() => 0;", "E0428");
    expectCode("payload enum cycle through struct",
               prelude + "public enum E { A(S) } public struct S { public E e; } "
               "public i32 Main() => 0;", "E0428");
    expectCode("payload enum cycle through struct reversed declaration order",
               prelude + "public struct S { public E e; } public enum E { A(S) } "
               "public i32 Main() => 0;", "E0428");
    expectCode("pure struct cycle keeps E0317",
               prelude + "public struct Node { public i32 V; public Node Next; } "
               "public i32 Main() => 0;", "E0317");

    expectCode("payload constructor wrong argument count",
               prelude + colorResult + "public i32 Main() { Result r = Result.Ok(1); return 0; }",
               "E0429");
    expectCode("payload constructor extra argument",
               prelude + colorResult +
                   "public i32 Main() { Result r = Result.Ok(1, \"a\", 2); return 0; }",
               "E0429");
    expectCode("payload variant bare value",
               prelude + colorResult + "public i32 Main() { Result r = Result.Ok; return 0; }",
               "E0429");
    expectCode("unit variant called with parentheses",
               prelude + colorResult + "public i32 Main() { Result r = Result.None(); return 0; }",
               "E0429");
    expectCode("bare payload pattern",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok => return 1; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;", "E0429");
    expectCode("parenthesized unit pattern",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a, s) => return a; "
                   "Result.Err(e) => return e; Result.None(v) => return 0; } } "
                   "public i32 Main() => 0;", "E0429");
    expectCode("binding pattern wrong arity",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a) => return a; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;", "E0429");
    expectCode("binding pattern empty parentheses",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok() => return 1; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;", "E0429");
    {
        // An arity-error binding pattern still marks its variant covered.
        Diagnostics diags;
        analyze(prelude + colorResult +
                    "private i32 F(Result r) { match (r) { Result.Ok(a) => return a; "
                    "Result.Err(e) => return e; Result.None => return 0; } } "
                    "public i32 Main() => 0;", diags);
        check(hasCode(diags, "E0429"), "arity-error pattern reports E0429");
        check(!hasCode(diags, "E0423"),
              "arity-error binding pattern still counts as covered (no E0423)");
    }

    expectCode("duplicate binding name",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a, a) => return a; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;", "E0430");
    expectCode("binding pattern combined with another pattern",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a, s), Result.Err(e) => return a; "
                   "Result.None => return 0; } } public i32 Main() => 0;", "E0441");
    expectCode("binding pattern combined with unit pattern in expression match",
               prelude + colorResult +
                   "private i32 F(Result r) => match (r) { Result.Ok(a, s), Result.None => a, "
                   "Result.Err(e) => e }; public i32 Main() => 0;", "E0441");
    expectCode("duplicate binding name in expression match",
               prelude + colorResult +
                   "private i32 F(Result r) => match (r) { Result.Ok(a, a) => 1, "
                   "Result.Err(e) => e, Result.None => 0 }; public i32 Main() => 0;", "E0430");

    expectClean("wildcard binding",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(_, s) => return 1; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;");
    expectClean("mut binding",
                prelude + colorResult +
                    "private i32 F(Result r) { match (r) { Result.Ok(mut a, s) => { a += 1; return a; } "
                    "Result.Err(e) => return e; Result.None => return 0; } } "
                    "public i32 Main() => 0;");
    expectCode("in binding",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(in a, s) => return a; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;", "E0431");
    expectCode("ref binding",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(ref a, s) => return a; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;", "E0431");
    expectCode("nested enum pattern on i32",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(Result.Ok(a, b), s) => return 1; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;", "E0310");
    expectClean("nested literal payload pattern",
                prelude + colorResult +
                    "private i32 F(Result r) { match (r) { Result.Ok(1, s) => return 1; "
                    "Result.Ok(other, s) => return other; "
                    "Result.Err(e) => return e; Result.None => return 0; } } "
                    "public i32 Main() => 0;");
    expectClean("typed binding",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a: i32, s) => return a; "
                   "Result.Err(e) => return e; Result.None => return 0; } } "
                   "public i32 Main() => 0;");

    expectCode("void match expression result",
               prelude + colorResult +
                   "private void Log() { } private i32 F(Color c) => match (c) { "
                   "Color.Red => Log(), else => Log() }; public i32 Main() => 0;", "E0432");
    expectCode("buffer match expression result",
               prelude + colorResult +
                   "private i32 F(Color c) { mut i32 n = 0; n = match (c) { "
                   "Color.Red => Buffer.New(4), else => Buffer.New(4) }; return n; } "
                   "public i32 Main() => 0;", "E0432");

    expectCode("block match expression arm",
               prelude + colorResult +
                   "private i32 F(Color c) => match (c) { Color.Red => { 1 }, else => 2 }; "
                   "public i32 Main() => 0;", "E0433");
    expectCode("return match expression arm",
               prelude + colorResult +
                   "private i32 F(Color c) => match (c) { Color.Red => return 1, else => 2 }; "
               "public i32 Main() => 0;", "E0433");
    expectCode("break match expression arm",
               prelude + colorResult +
                   "private i32 F(Color c) { while (true) { i32 x = match (c) { "
                   "Color.Red => break, else => 0 }; } return 0; } "
                   "public i32 Main() => 0;", "E0433");
    expectCode("continue match expression arm",
               prelude + colorResult +
                   "private i32 F(Color c) { while (true) { i32 x = match (c) { "
                   "Color.Red => continue, else => 0 }; } return 0; } "
                   "public i32 Main() => 0;", "E0433");

    expectClean("statement match guard",
                prelude + colorResult +
                    "private i32 F(Color c) { match (c) { Color.Red if true => return 0; "
                    "else => return 1; } } public i32 Main() => 0;");
    expectClean("expression match guard",
                prelude + colorResult +
                    "private i32 F(Color c) => match (c) { Color.Red if true => 0, else => 1 }; "
                    "public i32 Main() => 0;");
    expectCode("else guard",
               prelude + colorResult +
                   "private i32 F(Color c) { match (c) { Color.Red => return 0; "
                   "else if true => return 1; } } public i32 Main() => 0;", "E0434");

    // ---------------------------------------------------------------------
    // Payload enum construction/validation and existing diagnostics.
    // ---------------------------------------------------------------------
    expectCode("payload constructor argument type mismatch",
               prelude + colorResult +
                   "public i32 Main() { Result r = Result.Ok(\"bad\", 5); return 0; }",
               "E0310");
    expectCode("payload constructor in argument mode",
               prelude + colorResult +
                   "public i32 Main() { i32 n = 3; Result r = Result.Ok(in n, \"a\"); return 0; }",
               "E0360");
    expectCode("match expression arm type mismatch",
               prelude + colorResult +
                   "private i32 F(Color c) { mut i32 v = 0; v = match (c) { "
                   "Color.Red => 1, else => \"bad\" }; return v; } "
                   "public i32 Main() => 0;", "E0310");
    {
        Diagnostics diags;
        analyze(prelude + colorResult +
                    "private i32 F(Color c) { mut i32 v = 0; v = match (c) { "
                    "Color.Red => 1, else => \"bad\" }; return v; } "
                    "public i32 Main() => 0;", diags);
        check(hasCode(diags, "E0310"), "match expression mismatch reports E0310");
        checkEq(countCode(diags, "E0310"), 1,
                "match expression mismatch reports a single E0310");
    }

    expectClean("payload enum structural equality",
                prelude + colorResult +
                    "public i32 Main() { Result a = Result.Ok(1, \"a\"); "
                    "Result b = Result.Ok(1, \"a\"); Result c = Result.None; "
                    "bool same = a == b; bool diff = a != c; bool tag = c == Result.None; return 0; }");
    expectClean("payload enum nested structural equality",
                prelude + colorResult +
                    "public struct P { public i32 X; public str S; } "
                    "public enum Wrap { Empty, One(Result), Pair(P, f64), Unit } "
                    "public i32 Main() { Wrap a = Wrap.One(Result.Ok(1, \"a\")); "
                    "Wrap b = Wrap.One(Result.Ok(1, \"a\")); Wrap c = Wrap.Pair(P(2, \"b\"), 0.0); "
                    "Wrap d = Wrap.Pair(P(2, \"b\"), -0.0); Wrap e = Wrap.Unit; "
                    "bool same = a == b; bool diff = c != Wrap.Empty; bool zero = c == d; "
                    "bool unit = e == Wrap.Unit; bool ne = e != Wrap.Empty; return 0; }");
    expectCode("payload enum structural delegate field rejected",
               prelude + "public delegate i32 D(i32 x); public struct P { public i32 X; public D Cb; } "
                         "public enum Wrap { None, One(P) } public i32 Inc(i32 x) => x + 1; "
                         "public i32 Main() { Wrap a = Wrap.One(P(1, Inc)); "
                         "Wrap b = Wrap.One(P(1, Inc)); return a == b ? 1 : 0; }",
               "E0313");
    expectCode("payload enum ordering rejected",
               prelude + colorResult +
                   "public i32 Main() { Result a = Result.Ok(1, \"a\"); "
                   "Result b = Result.None; return a < b ? 1 : 0; }", "E0311");
    expectCode("payload enum arithmetic rejected",
               prelude + colorResult +
                   "public i32 Main() { Result a = Result.Ok(1, \"a\"); "
                   "Result b = Result.None; Result c = a + b; return 0; }", "E0311");
    expectCode("payload enum cast rejected",
               prelude + colorResult +
                   "public i32 Main() { Result a = Result.Ok(1, \"a\"); return a as i32; }",
               "E0315");
    expectClean("payload enum ternary allowed",
                prelude + colorResult +
                    "public i32 Main() { Result a = Result.Ok(1, \"a\"); Result b = Result.None; "
                    "Result c = 1 == 1 ? a : b; Result d = 1 == 2 ? a : b; return 0; }");
    expectCode("payload enum member access rejected",
               prelude + colorResult +
                   "public i32 Main() { Result a = Result.Ok(1, \"a\"); return a.X; }",
               "E0412");
    expectCode("unknown payload enum method rejected",
               prelude + colorResult +
                   "public i32 Main() { Result a = Result.Ok(1, \"a\"); return a.Missing(); }",
               "E0403");
    expectCode("payload enum unknown variant rejected",
               prelude + colorResult +
                   "public i32 Main() { Result a = Result.Bogus; return 0; }", "E0412");
    expectCode("direct enum type call rejected",
               prelude + colorResult + "public i32 Main() { Result r = Result(0); return 0; }",
               "E0416");
    expectCode("discarding payload enum expression rejected",
               prelude + colorResult + "public i32 Main() { Result.Ok(1, \"a\"); return 0; }",
               "E0336");

    expectCode("binding assignment rejected even when outer local is mutable",
               prelude + colorResult +
                   "private i32 F(Result r) { mut i32 x = 5; match (r) { "
                   "Result.Ok(x, s) => { x = 1; } Result.Err(e) => { } Result.None => { } } "
                   "return x; } public i32 Main() => 0;", "E0320");
    expectCode("aggregate binding field assignment rejected",
               prelude + "public struct Pair { public i32 N; } "
               "public enum Wrap { W(Pair), Empty } "
               "private i32 F(Wrap w) { match (w) { Wrap.W(pair) => { pair.N = 1; } "
               "Wrap.Empty => { } } return 0; } public i32 Main() => 0;", "E0320");
    expectCode("binding ref borrow rejected",
               prelude + colorResult +
                   "private i32 Take(ref i32 v) { v = v + 1; return v; } "
                   "private i32 F(Result r) { match (r) { Result.Ok(x, s) => { "
                   "return Take(ref x); } Result.Err(e) => { return e; } "
                   "Result.None => { return 0; } } } public i32 Main() => 0;", "E0362");
    expectClean("binding in borrow and value reads allowed",
                prelude + colorResult +
                    "private i32 Take(in i32 v) => v; "
                    "private i32 F(Result r) { match (r) { Result.Ok(x, s) => { "
                    "return Take(in x) + x + Str.Length(s); } Result.Err(e) => { return e; } "
                    "Result.None => { return 0; } } } public i32 Main() => F(Result.None);");
    expectCode("binding not visible outside arm",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(x, s) => { } "
                   "Result.Err(e) => { } Result.None => { } } return x; } "
                   "public i32 Main() => F(Result.None);", "E0321");

    expectCode("non-scalar match expression scrutinee",
               prelude + "private i32 F(f64 n) => match (n) { else => 0 }; "
               "public i32 Main() => 0;", "E0420");
    expectCode("foreign payload enum pattern",
               prelude + colorResult + "public enum Shape { Circle(i32), Dot } "
               "private i32 F(Result r) { match (r) { Shape.Circle(n) => return n; "
               "else => return 0; } } public i32 Main() => 0;", "E0421");
    expectCode("non-variant pattern on payload enum",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { 1 => return 1; else => return 0; } } "
                   "public i32 Main() => 0;", "E0440");
    expectCode("duplicate payload variant pattern",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a, s) => return a; "
                   "Result.Ok(b, t) => return b; Result.Err(e) => return e; "
                   "Result.None => return 0; } } public i32 Main() => 0;", "E0422");
    expectCode("payload pattern after else",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a, s) => return a; "
                   "else => return 1; Result.None => return 2; } } public i32 Main() => 0;",
               "E0422");
    expectCode("non-exhaustive statement match on payload enum",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a, s) => return a; } "
                   "return 0; } public i32 Main() => 0;", "E0423");
    expectCode("non-exhaustive expression match on payload enum",
               prelude + colorResult +
                   "private i32 F(Result r) => match (r) { Result.Ok(a, s) => a }; "
                   "public i32 Main() => 0;", "E0423");
    expectCode("duplicate else in payload match",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { Result.Ok(a, s) => return a; "
                   "else => return 1; else => return 2; } } public i32 Main() => 0;", "E0424");
    expectCode("else not last in payload match",
               prelude + colorResult +
                   "private i32 F(Result r) { match (r) { else => return 1; "
                   "Result.Ok(a, s) => return a; } } public i32 Main() => 0;", "E0424");

    // Payload enum and containing struct C ABI rejection.
    expectCode("payload enum export parameter rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "export public i32 Take(R r) => 0; public i32 Main() => 0;", "E0393");
    expectCode("payload enum export return rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "export public R Get() => R.Err; public i32 Main() => 0;", "E0391");
    expectCode("payload enum extern parameter rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "extern(\"libc.so.6\", \"msvcrt.dll\") void Take(R r); "
               "public i32 Main() => 0;", "E0385");
    expectCode("payload enum extern return rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "extern(\"libc.so.6\", \"msvcrt.dll\") R Get(); public i32 Main() => 0;",
               "E0385");
    expectCode("payload enum struct export parameter rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "public struct Box { public R r; } "
               "export public i32 Take(Box b) => 0; public i32 Main() => 0;", "E0393");
    expectCode("payload enum struct export return rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "public struct Box { public R r; } "
               "export public Box Get() => Box(R.Err); public i32 Main() => 0;", "E0391");
    expectCode("payload enum struct extern parameter rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "public struct Box { public R r; } "
               "extern(\"libc.so.6\", \"msvcrt.dll\") void Take(Box b); "
               "public i32 Main() => 0;", "E0385");
    expectCode("payload enum struct extern return rejected",
               prelude + "public enum R { Ok(i32, str), Err } "
               "public struct Box { public R r; } "
               "extern(\"libc.so.6\", \"msvcrt.dll\") Box Get(); public i32 Main() => 0;",
               "E0385");

    // Payload enum declaration validation retains existing enum codes.
    expectCode("duplicate payload variant name",
               prelude + "public enum R { Ok(i32), Ok(str) } public i32 Main() => 0;",
               "E0411");
    expectCode("duplicate payload variant discriminant",
               prelude + "public enum R { Ok(i32) = 3, Err(str) = 3 } public i32 Main() => 0;",
               "E0414");
    expectCode("payload variant auto discriminant overflow",
               prelude + "public enum R { Ok(i32) = 2147483647, Err(bool) } "
               "public i32 Main() => 0;", "E0414");
    expectCode("payload enum name conflict",
               prelude + "public struct R { public i32 X; } public enum R { Ok(i32) } "
               "public i32 Main() => 0;", "E0410");
    expectClean("scalar enum equality and ternary unchanged",
                prelude + colorResult +
                    "public i32 Main() { Color a = Color.Red; Color b = Color.Green; "
                    "Color c = a == b ? Color.Blue : Color.Green; "
                    "return c == Color.Green ? 0 : 1; }");

    // Payload enum methods inspect payloads through match(this), guards, and
    // whole-receiver assignment; field access remains E0412.
    expectClean("payload enum methods with match guards and whole assignment",
                prelude +
                    "public enum Result { Ok(i32, str), Err(i32), None, "
                    "public i32 Score() => match (this) { "
                    "Result.Ok(n, s) if n > 10 => n + Str.Length(s) + 100, "
                    "Result.Ok(n, s) => n + Str.Length(s), "
                    "Result.Err(e) => e, Result.None => -1, }; "
                    "public bool IsOk() => match (this) { Result.Ok(v, s) => true, else => false, }; "
                    "public mut void Clear() { this = Result.None; } "
                    "public mut void Reset(i32 n, str s) { this = Result.Ok(n, s); } } "
                    "public i32 Main() { mut Result r = Result.Ok(4, \"ab\"); "
                    "if (!r.IsOk() || r.Score() != 6) { return 1; } "
                    "r.Clear(); if (r.IsOk() || r.Score() != -1) { return 2; } "
                    "r.Reset(11, \"xyz\"); if (r.Score() != 114) { return 3; } return 0; }");
    expectCode("payload enum readonly this fields rejected",
               prelude +
                   "public enum Result { Ok(i32, str), None, "
                   "public i32 Bad() => this.Ok; } public i32 Main() => 0;",
               "E0412");
    expectCode("payload enum method receiver assignment readonly",
               prelude +
                   "public enum Result { Ok(i32, str), None, "
                   "public i32 Bad() { this = Result.None; return 0; } } "
                   "public i32 Main() => 0;",
               "E0407");
    expectCode("payload enum mut method on immutable local",
               prelude +
                   "public enum Result { Ok(i32, str), None, "
                   "public mut void Clear() { this = Result.None; } } "
                   "public i32 Main() { Result r = Result.None; r.Clear(); return 0; }",
               "E0405");
    expectCode("payload enum method match binding immutable",
               prelude +
                   "public enum Result { Ok(i32, str), None, "
                   "public i32 Bad() { match (this) { Result.Ok(x, s) => { x = 2; return x; } "
                   "Result.None => { return 0; } } return 0; } } "
                   "public i32 Main() => 0;",
               "E0320");

    if (failures != 0) {
        std::cerr << failures << " payload enum test failure(s)\n";
    }
    return failures == 0 ? 0 : 1;
}
