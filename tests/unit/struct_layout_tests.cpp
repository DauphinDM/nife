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
        for (auto& def : part.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

const StructField* field(const StructDef& def, std::string_view name) {
    for (const auto& f : def.fields) {
        if (f.name == name) return &f;
    }
    return nullptr;
}

const StructDef* structNamed(const Program& program, std::string_view name) {
    for (const auto& def : program.structs) {
        if (def->name == name) return def.get();
    }
    return nullptr;
}

void checkField(const StructDef& def, std::string_view name, std::uint32_t offset) {
    const StructField* f = field(def, name);
    check(f != nullptr, std::string(def.name) + ": missing field " + std::string(name));
    if (f) checkEq(f->offset, offset, std::string(def.name) + "." + std::string(name) + " offset");
}

bool hasCode(const Diagnostics& diags, std::string_view code) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return true;
    }
    return false;
}

bool hasDiagnostic(const Diagnostics& diags, std::string_view code, std::string_view message) {
    for (const auto& d : diags.items()) {
        if (d.code == code && d.message == message) return true;
    }
    return false;
}

}

int main() {
    const std::string layoutSource = R"(
namespace Layout;
public void Main() {}
public struct All {
    public bool Flag;
    public i32 Small;
    public u32 Unsigned;
    public f32 Half;
    public i64 Wide;
    public u64 Full;
    public f64 Double;
    public str Text;
}
public struct Inner { public bool A; public i32 B; }
public struct Outer { public bool X; public Inner In; public i64 Y; }
public struct Pad { public bool B; public i32 I; }
public struct Trailing { public i32 I; public bool B; }
)";
    Diagnostics diags;
    Program program = analyze(layoutSource, diags);
    check(!diags.hasErrors(), "layout source should analyze cleanly");
    checkEq(program.structs.size(), 5, "struct count");

    const StructDef* all = structNamed(program, "All");
    check(all != nullptr, "All struct present");
    if (all) {
        checkEq(all->align, 8, "All align");
        checkEq(all->size, 48, "All size");
        checkField(*all, "Flag", 0);
        checkField(*all, "Small", 4);
        checkField(*all, "Unsigned", 8);
        checkField(*all, "Half", 12);
        checkField(*all, "Wide", 16);
        checkField(*all, "Full", 24);
        checkField(*all, "Double", 32);
        checkField(*all, "Text", 40);
    }

    const StructDef* inner = structNamed(program, "Inner");
    check(inner != nullptr, "Inner struct present");
    if (inner) {
        checkEq(inner->align, 4, "Inner align");
        checkEq(inner->size, 8, "Inner size");
        checkField(*inner, "A", 0);
        checkField(*inner, "B", 4);
    }

    const StructDef* outer = structNamed(program, "Outer");
    check(outer != nullptr, "Outer struct present");
    if (outer) {
        checkEq(outer->align, 8, "Outer align");
        checkEq(outer->size, 24, "Outer size");
        checkField(*outer, "X", 0);
        checkField(*outer, "In", 4);
        checkField(*outer, "Y", 16);
    }

    const StructDef* pad = structNamed(program, "Pad");
    check(pad != nullptr, "Pad struct present");
    if (pad) {
        checkEq(pad->align, 4, "Pad align");
        checkEq(pad->size, 8, "Pad size");
        checkField(*pad, "B", 0);
        checkField(*pad, "I", 4);
    }

    const StructDef* trailing = structNamed(program, "Trailing");
    check(trailing != nullptr, "Trailing struct present");
    if (trailing) {
        checkEq(trailing->align, 4, "Trailing align");
        checkEq(trailing->size, 8, "Trailing size");
        checkField(*trailing, "I", 0);
        checkField(*trailing, "B", 4);
    }

    Diagnostics recursiveDiags;
    analyze(R"(
namespace Layout;
public void Main() {}
public struct Node { public i32 V; public Node Next; }
)",
            recursiveDiags);
    check(hasCode(recursiveDiags, "E0317"), "self-recursive layout should report E0317");

    Diagnostics mutualDiags;
    analyze(R"(
namespace Layout;
public void Main() {}
public struct A { public B Other; }
public struct B { public A Other; }
)",
            mutualDiags);
    check(hasCode(mutualDiags, "E0317"), "mutually recursive layout should report E0317");

    Diagnostics emptyDiags;
    analyze(R"(
namespace Layout;
public void Main() {}
public struct Empty { }
)",
            emptyDiags);
    check(hasCode(emptyDiags, "E0326"), "empty struct should report E0326");

    Diagnostics shadowDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; }",
        "namespace B; using A; public i32 P() => 7; public i32 Main() => P();",
    }, shadowDiags);
    check(!shadowDiags.hasErrors(), "current namespace function should shadow used struct constructor");

    Diagnostics usedFunctionDiags;
    analyzeFiles({
        "namespace A; public i32 F() => 1;",
        "namespace B; using A; private i32 F() => 2; public i32 Main() => F();",
    }, usedFunctionDiags);
    check(!usedFunctionDiags.hasErrors(), "inaccessible private function should not hide used public function");

    Diagnostics ambiguousStructDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; }",
        "namespace C; public struct P { public i32 X; }",
        "namespace B; using A; using C; public i32 Main() { P p = P(1); return p.X; }",
    }, ambiguousStructDiags);
    check(hasCode(ambiguousStructDiags, "E0332"), "two used struct constructors should report E0332");

    Diagnostics ambiguousKindDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; }",
        "namespace C; public i32 P(i32 x) => x;",
        "namespace B; using A; using C; public i32 Main() => P(1);",
    }, ambiguousKindDiags);
    check(hasCode(ambiguousKindDiags, "E0332"), "used struct constructor and function should report E0332");

    Diagnostics privateIgnoredDiags;
    analyzeFiles({
        "namespace A; private struct P { public i32 X; }",
        "namespace C; public struct P { public i32 X; }",
        "namespace B; using A; using C; public i32 Main() { P p = P(4); return p.X; }",
    }, privateIgnoredDiags);
    check(!privateIgnoredDiags.hasErrors(), "private foreign struct should not create type ambiguity");

    Diagnostics privateOnlyDiags;
    analyzeFiles({
        "namespace A; private struct P { public i32 X; }",
        "namespace B; using A; public i32 Main() { P p = P(1); return p.X; }",
    }, privateOnlyDiags);
    check(hasCode(privateOnlyDiags, "E0318"), "private foreign struct alone should report E0318");

    Diagnostics foreignCtorDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; private i32 Y; }",
        "namespace B; using A; public i32 Main() { P p = P(1, 2); return p.X; }",
    }, foreignCtorDiags);
    check(foreignCtorDiags.errorCount() == 1 &&
          hasDiagnostic(foreignCtorDiags, "E0329", "cannot initialize private field 'Y'"),
          "foreign construction with private field should report one E0329");

    Diagnostics nestedNsCtorDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; private i32 Y; }",
        "namespace A.Sub; using A; public i32 Main() { P p = P(1, 2); return p.X; }",
    }, nestedNsCtorDiags);
    check(nestedNsCtorDiags.errorCount() == 1 &&
          hasDiagnostic(nestedNsCtorDiags, "E0329", "cannot initialize private field 'Y'"),
          "nested namespace construction should follow exact-namespace field privacy");

    Diagnostics foreignCtorNoCascadeDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; private i32 Y; }",
        "namespace B; using A; public i32 Main() { P p = P(1); return p.X; }",
    }, foreignCtorNoCascadeDiags);
    check(foreignCtorNoCascadeDiags.errorCount() == 1 &&
          hasDiagnostic(foreignCtorNoCascadeDiags, "E0329", "cannot initialize private field 'Y'"),
          "foreign private-field construction should not cascade an arity diagnostic");

    Diagnostics sameNsCtorDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; private i32 Y; }",
        "namespace A; public i32 Main() { P p = P(1, 2); return p.X + p.Y; }",
    }, sameNsCtorDiags);
    check(!sameNsCtorDiags.hasErrors(), "same-namespace private-field construction should be accepted");

    Diagnostics publicCtorDiags;
    analyzeFiles({
        "namespace A; public struct P { public i32 X; public i32 Y; }",
        "namespace B; using A; public i32 Main() { P p = P(1, 2); return p.X + p.Y; }",
    }, publicCtorDiags);
    check(!publicCtorDiags.hasErrors(), "foreign all-public construction should be accepted");

    Diagnostics genericCtorDiags;
    analyzeFiles({
        "namespace A; public struct Box<T> { public T Value; private i32 Secret; }",
        "namespace B; using A; public i32 Main() { Box<i32> b = Box::<i32>(1, 2); return b.Value; }",
    }, genericCtorDiags);
    check(genericCtorDiags.errorCount() == 1 &&
          hasDiagnostic(genericCtorDiags, "E0329", "cannot initialize private field 'Secret'"),
          "foreign generic construction should report one E0329");

    Diagnostics sameNsGenericCtorDiags;
    analyzeFiles({
        "namespace A; public struct Box<T> { public T Value; private i32 Secret; }",
        "namespace A; public i32 Main() { Box<i32> b = Box::<i32>(1, 2); return b.Value + b.Secret; }",
    }, sameNsGenericCtorDiags);
    check(!sameNsGenericCtorDiags.hasErrors(), "same-namespace generic construction should be accepted");

    Diagnostics builtinConflictDiags;
    analyze(R"(
namespace std.Buffer;
public struct New { public i32 X; }
public i32 Main() => 0;
)",
            builtinConflictDiags);
    check(hasCode(builtinConflictDiags, "E0316"), "struct conflicting with builtin should report E0316");

    return failures == 0 ? 0 : 1;
}
