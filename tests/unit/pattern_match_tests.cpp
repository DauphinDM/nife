#include "frontend/generics.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

using namespace nife;

namespace {

int failures = 0;

bool check(bool ok, std::string_view label) {
    if (!ok) {
        std::cerr << "FAIL: " << label << '\n';
        ++failures;
    }
    return ok;
}

Program parse(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    return parser.parse();
}

Program analyzeFiles(std::initializer_list<std::string> files, std::string_view expected = {}) {
    Diagnostics diags;
    Program program;
    for (const auto& source : files) {
        auto part = parse(source, diags);
        for (auto& def : part.structs) program.structs.push_back(std::move(def));
        for (auto& def : part.enums) program.enums.push_back(std::move(def));
        for (auto& fn : part.functions) program.functions.push_back(std::move(fn));
        for (auto& def : part.interfaces) program.interfaces.push_back(std::move(def));
        for (auto& def : part.impls) program.impls.push_back(std::move(def));
        for (auto& def : part.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& def : part.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : part.functionTemplates) program.functionTemplates.push_back(std::move(fn));
        for (auto& c : part.constants) program.constants.push_back(std::move(c));
    }
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    bool ok = expected.empty() && !diags.hasErrors();
    for (const auto& d : diags.items()) {
        if (!expected.empty() && d.code == expected) ok = true;
    }
    if (!check(ok, expected.empty() ? "expected clean analysis" : expected)) {
        for (const auto& source : files) std::cerr << source << '\n';
        for (const auto& d : diags.items()) std::cerr << d.code << ": " << d.message << '\n';
        return {};
    }
    return program;
}

void testClone() {
    Diagnostics diags;
    auto program = parse(R"(
        namespace Clone;
        public struct Box<T> { public T Value; public T Other; }
        public enum Wrap<T> { A(Box<T>), B(Box<T>) }
        public T Get<T>(Wrap<T> w) {
            match (w) {
                Wrap.A(Box { Value: x: T, Other: _: T }) | Wrap.B(Box { Value: x }) => return x;
            }
        }
    )", diags);
    if (!check(!diags.hasErrors() && program.functionTemplates.size() == 1, "parse generic match")) return;
    auto& fn = *program.functionTemplates.front();
    auto& root = fn.body->stmts.at(0)->arms.at(0).patterns.at(0);
    if (!check(root.kind == Pattern::Kind::Or && root.alternatives.size() == 2, "or root")) return;
    auto& path = *root.alternatives.front();
    auto& box = *path.subpatterns.at(0);
    auto& x = *box.fields.at(0).pattern;
    check(path.kind == Pattern::Kind::Path && path.path == "Wrap.A", "enum path");
    check(box.kind == Pattern::Kind::Struct && box.fields.size() == 2, "nested struct");
    check(x.kind == Pattern::Kind::Binding && x.name == "x" && x.hasTypeAscription &&
          x.ascriptionType.kind == Type::Kind::TypeParam, "typed binding");
    check(box.fields.at(1).pattern->kind == Pattern::Kind::Wildcard, "nested wildcard");
    path.enumId = 3;
    box.structId = 4;
    box.fields.front().fieldIndex = 0;
    x.bindingSlot = 5;
    x.resolvedType = Type::I64;
    auto clone = cloneFunctionTemplateForInstance(fn, {{"T", Type::I32}}, 0, {Type::I32}, "Get32", -1);
    const auto& copy = clone->body->stmts.at(0)->arms.at(0).patterns.at(0);
    const auto& a = *copy.alternatives.at(0);
    const auto& b = *a.subpatterns.at(0);
    const auto& value = *b.fields.at(0).pattern;
    check(copy.alternatives.at(1)->path == "Wrap.B" && &value != &x, "deep clone alternatives");
    check(value.ascriptionType == Type::I32 && b.fields.at(1).pattern->ascriptionType == Type::I32 &&
          x.ascriptionType.kind == Type::Kind::TypeParam, "substitute only in clone");
    check(a.enumId == -1 && b.structId == -1 && b.fields.front().fieldIndex == -1 &&
          value.bindingSlot == -1 && value.resolvedType == Type::Error, "reset clone resolution");
}

void testSlots() {
    auto program = analyzeFiles({R"(
        namespace Slots;
        public struct Pair { public i32 X; public i32 Y; }
        public enum E { A(Pair) = 7, B(i32, i32), C(i32, i32) }
        public i32 F(E e) {
            return match (e) {
                E.A(Pair { Y, X }) | E.B(X, Y), E.C(Y, X) if X > Y => X,
                _ => 0
            };
        }
        public i32 Main() => 0;
    )"});
    if (program.functions.empty()) return;
    const auto& expr = *program.functions.front()->body->stmts.at(0)->expr;
    const auto& arm = expr.matchArms.at(0);
    const auto& either = arm.patterns.at(0);
    const auto& a = *either.alternatives.at(0);
    const auto& b = *either.alternatives.at(1);
    const auto& c = arm.patterns.at(1);
    const auto& pair = *a.subpatterns.at(0);
    check(a.enumId == 0 && a.variant == 0 && a.discriminant == 7 &&
          a.resolvedType.kind == Type::Kind::PayloadEnum, "resolved enum");
    check(pair.structId == 0 && pair.resolvedType.kind == Type::Kind::Struct &&
          pair.fields.at(0).fieldIndex == 1 && pair.fields.at(1).fieldIndex == 0, "field order");
    const int x = pair.fields.at(1).pattern->bindingSlot;
    const int y = pair.fields.at(0).pattern->bindingSlot;
    check(pair.fields.front().shorthand && pair.fields.front().pattern->resolvedType == Type::I32 &&
          x >= 0 && y >= 0 && x != y, "distinct shorthand bindings");
    check(b.subpatterns.at(0)->bindingSlot == x && b.subpatterns.at(1)->bindingSlot == y &&
          c.subpatterns.at(0)->bindingSlot == y && c.subpatterns.at(1)->bindingSlot == x,
          "or and comma alternatives share slots by name");
    check(arm.guard && arm.guard->a->symbol == x && arm.guard->b->symbol == y &&
          arm.body->symbol == x, "guard and body read shared slots");
    check(expr.exhaustive && expr.matchArms.at(1).patterns.at(0).bindingSlot == -1,
          "wildcard covers without binding");
}

void testCoverage() {
    const std::string prefix =
        "namespace Match; public enum E { A(i32), B(i32), C(bool) } "
        "public struct S { public E Item; public i32 N; } "
        "public enum W { Some(S), None } public i32 Main() => 0; ";
    auto match = [&](const std::string& arms, std::string_view code = {}) {
        analyzeFiles({prefix + "private i32 F(W w) => match (w) { " + arms + " };"}, code);
    };
    match("W.Some(S { N }) => N, W.None => 0");
    match("W.Some(S { Item: E.A(x) | E.B(x) }) if x > 0 => x, _ => 0");
    match("W.Some(S { Item: E.A(_) }) => 1, W.None => 0", "E0423");
    match("W.Some(_) if true => 1, W.None => 0", "E0423");
    match("W.Some(S {}) => 1, W.Some(_) => 2, W.None => 0", "E0422");
    match("_ => 1, W.None => 0", "E0422");
    match("W.Some(S { Item: _ | E.A(_) }) => 1, W.None => 0", "E0422");
    match("W.Some(_ | S {}) => 1, W.None => 0", "E0422");
    match("W.Some(S { Item: E.A(_) | _ }) => 1, W.None => 0");
    match("W.Some(S { Item: E.A(_) | E.B(_) }) => 1, W.None => 0", "E0423");
    match("W.Some(S { N }) if N => N, _ => 0", "E0310");
    match("W.Some(S { N }) => N, W.None => N", "E0321");
    match("W.Some(S { Item: E.A(x), N: x }) => 1, _ => 0", "E0430");
    match("W.Some(S { Item: E.A(x) | E.B(y) }) => 1, _ => 0", "E0441");
    match("W.Some(S { Item: E.A(x) | E.C(x) }) => 1, _ => 0", "E0441");
    match("W.Some(S { N: _, N: _ }) => 1, _ => 0", "E0442");
    match("W.Some(S { Missing }) => 1, _ => 0", "E0442");
    match("W.Some(S { N: x: i64 }) => 1, _ => 0", "E0443");
    match("W.Some(_: E) => 1, _ => 0", "E0443");
    analyzeFiles({prefix + "private S F(S s) => match (s) { whole: S => whole };"});
    analyzeFiles({prefix + "private i32 F(S s) { match (s) { S { N } => return N; } }"});
    analyzeFiles({prefix + "private void F(S s) { match (s) { S { N } => { N = 1; } } }"}, "E0320");
    analyzeFiles({prefix + "private i32 F(S s) => match (s) { S { N } if N > 0 => N };"}, "E0423");
}

void testPrivacy() {
    const std::string def = "namespace Lib; public struct S { private i32 N; }";
    const std::string use =
        "private i32 Read(S s) => match (s) { S { N } => N }; public i32 Main() => 0;";
    analyzeFiles({def, "namespace Lib; " + use});
    analyzeFiles({def, "namespace App; using Lib; " + use}, "E0442");
}

void testRanges() {
    const std::string clean = R"(
        namespace Rng;
        public enum Tok { Num(i32), Other }
        public struct Pair { public i32 X; public i32 Y; }
        private i32 A(i32 x) => match (x) {
            -10..=-5 => 1,
            0..=9 => 2,
            10..20 => 3,
            _ => 0,
        };
        private i32 B(i64 x) => match (x) { -1000000000000..=-1 => 1, 0..1000000000000 => 2, _ => 0 };
        private i32 C(u64 x) => match (x) { 0..=9 => 1, 10..=4294967296 => 2, _ => 0 };
        private i32 D(Tok t) => match (t) { Tok.Num(100..=199) => 1, Tok.Other => 2, else => 0 };
        private i32 E(Pair p) => match (p) { Pair { X: 1..=5, Y: 10..20 } => 1, _ => 0 };
        private i32 F<T>(T unused, i32 x) => match (x) { 0..=9 => 1, _ => 0 };
        public const i32 Lo = 5;
        public const i32 Hi = 9;
        public const i32 Limit = 40;
        private i32 G(i32 x) => match (x) {
            Rng.Lo..=Rng.Hi => 1,
            30..=Rng.Limit => 2,
            _ => 0,
        };
        private i32 H(i32 x) => match (x) { 0..2 => 1, 2..4 => 2, 4..=5 => 3, _ => 0 };
        private i32 O(i32 x) => match (x) { ..-10 => 1, -10..0 => 2, 0..Rng.Lo => 3, Rng.Lo.. => 4, _ => 0 };
        private i32 P(u32 x) => match (x) { 0.. => 1 };
        private i32 Q(i32 x) { const i32 N = 7; return match (x) { ..N => 1, N.. => 2, _ => 3 }; }
        public i32 Main() => 0;
    )";
    analyzeFiles({clean});
    const std::string prefix = "namespace Rng; private i32 F(i32 x) => ";
    analyzeFiles({prefix + "match (x) { 5..=4 => 1, _ => 0 };"}, "E0440");
    analyzeFiles({prefix + "match (x) { 5..5 => 1, _ => 0 };"}, "E0440");
    analyzeFiles({prefix + "match (x) { 1..=3 => 1, 2 => 2, _ => 0 };"}, "E0422");
    analyzeFiles({prefix + "match (x) { 2 => 1, 1..=3 => 2, _ => 0 };"}, "E0422");
    analyzeFiles({prefix + "match (x) { 0..=99999999999999999999999 => 1, _ => 0 };"}, "E0302");
    analyzeFiles({prefix + "match (x) { 0..=1 | 1..=2 => 1, _ => 0 };"}, "E0422");
    analyzeFiles({"namespace Rng; private i32 F(u32 x) => match (x) { -1..=3 => 1, _ => 0 };"}, "E0310");
    analyzeFiles({"namespace Rng; private i32 F(bool b) => match (b) { true..=false => 1, _ => 0 };"}, "E0440");
    analyzeFiles({R"(namespace Rng; private i32 F(str s) => match (s) { "a"..="z" => 1, _ => 0 };)"}, "E0440");
    analyzeFiles({R"(namespace Rng; public struct P { public i32 X; } private i32 F(P p) => match (p) { P { X: 1..=2 } => 1, _ => 0 }; public i32 Main() => 0;)"});
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 1..=3 if x > 1 => 1, 2..=4 => 2, _ => 0 }; public i32 Main() => 0;"});
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 0..=Nope => 1, _ => 0 }; public i32 Main() => 0;"}, "E0465");
    analyzeFiles({"namespace Rng; public const str S = \"x\"; private i32 F(i32 x) => match (x) { 0..=S => 1, _ => 0 }; public i32 Main() => 0;"}, "E0310");
    analyzeFiles({"namespace Rng; public const i32 Lo = 9; public const i32 Hi = 5; private i32 F(i32 x) => match (x) { Lo..=Hi => 1, _ => 0 }; public i32 Main() => 0;"}, "E0440");
    analyzeFiles({"namespace Rng; public const i32 K = 3; private i32 F(i32 x) => match (x) { 1..=5 => 1, K => 2, _ => 0 }; public i32 Main() => 0;"}, "E0422");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { .. => 1, _ => 0 }; public i32 Main() => 0;"}, "E0440");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 5..= => 1, _ => 0 }; public i32 Main() => 0;"}, "E0440");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { 0.. => 1, 5 => 2, _ => 0 }; public i32 Main() => 0;"}, "E0422");
    analyzeFiles({"namespace Rng; private i32 F(i32 x) => match (x) { ..=5 => 1, 3.. => 2, _ => 0 }; public i32 Main() => 0;"}, "E0422");
    analyzeFiles({"namespace Rng; private i32 F(u32 x) => match (x) { ..=-1 => 1, _ => 0 }; public i32 Main() => 0;"}, "E0310");
    analyzeFiles({"namespace Rng; private i32 F(u32 x) => match (x) { 0.. => 1 }; public i32 Main() => 0;"});
}

void testProvenance() {
    const std::string defs = R"(
        namespace Prov;
        public interface I { i32 F(); }
        public interface J { i32 G(); }
        public struct S { public i32 X; }
        impl I for S { i32 F() => this.X; }
        impl J for S { i32 G() => 2; }
    )";
    analyzeFiles({defs + R"(
        private i32 FromT<T: I, U: J>(T e, U u) => match (e) {
            x: T => x.F(),
        };
        private i32 FromU<T: I, U: J>(T e, U u) => match (e) {
            x: U => x.F(),
        };
        public i32 Main() { S s = S(1); return FromT::<S, S>(s, s) + FromU::<S, S>(s, s); }
    )"});
    analyzeFiles({defs + R"(
        private i32 Bad<T: I, U: J>(T e, U u) => match (e) {
            x: U => x.G(),
        };
        public i32 Main() { S s = S(1); return Bad::<S, S>(s, s); }
    )"}, "E0403");
}

}

int main() {
    testClone();
    testSlots();
    testCoverage();
    testProvenance();
    testPrivacy();
    testRanges();
    return failures == 0 ? 0 : 1;
}
