#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "support/diagnostics.h"

#include <cstdint>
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

bool hasCode(const Diagnostics& diags, std::string_view code) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return true;
    }
    return false;
}

const Function* findFree(const Program& program, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && !fn->isMethod && fn->name == name) return fn.get();
    }
    return nullptr;
}

const Function* findMethod(const Program& program, std::string_view owner, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->ownerName == owner && fn->name == name) return fn.get();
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

const Expr* findCall(const Function& fn, std::string_view name, std::size_t nth = 0) {
    if (!fn.body) return nullptr;
    std::size_t seen = 0;
    for (const auto& stmt : fn.body->stmts) {
        if (!stmt) continue;
        const Expr* e = nullptr;
        if (stmt->kind == Stmt::Kind::VarDecl || stmt->kind == Stmt::Kind::ExprStmt) {
            e = stmt->expr.get();
        }
        if (!e || e->kind != Expr::Kind::Call) continue;
        const std::string builtinName = std::string("$") + std::string(name);
        if (e->name != name && e->builtin != builtinName) continue;
        if (seen == nth) return e;
        ++seen;
    }
    return nullptr;
}

void checkMode(const Expr* e, std::size_t index, Mode expected, const std::string& label) {
    check(e != nullptr, label + " call exists");
    if (!e) return;
    check(index < e->args.size(), label + " has argument " + std::to_string(index));
    if (index >= e->args.size()) return;
    check(e->args[index]->mode == expected, label + " argument mode");
}

void expectClean(const std::string& label, const std::string& source) {
    Diagnostics diags;
    analyze(source, diags);
    check(!diags.hasErrors(), label + " should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
    }
}

void expectCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
}

void expectInferredCode(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(hasCode(diags, code), label + " should report " + std::string(code));
    check(!hasCode(diags, "E0360"), label + " should not report E0360 for an omitted mode");
}

} // namespace

int main() {
    const std::string metadataSource = R"(
namespace Meta;
using std;

public struct Counter {
    public i32 Value;
    public i32 Read(in Counter other) => this.Value + other.Value;
    public mut void Add(in Counter other, i32 delta) {
        this.Value = this.Value + other.Value + delta;
    }
}
public enum Choice { Some(i32), None }
private i32 ReadValue(in i32 v) => v;
private void WriteValue(ref i32 v, i32 next) { v = next; }
private i32 TakeValue(i32 v) => v;
private i32 Mix(in i32 a, ref i32 b, i32 k) { b = b + a + k; return b; }

public i32 Main() {
    mut i32 x = 1;
    i32 rv = ReadValue(x);
    i32 rvExplicit = ReadValue(in x);
    WriteValue(x, 5);
    WriteValue(ref x, 6);
    i32 tv = TakeValue(x);
    mut i32 y = 2;
    i32 mixed = Mix(in x, y, 1);
    i32 inferredMix = Mix(x, y, 2);
    mut Counter p = Counter(1);
    Counter q = Counter(2);
    i32 cr = p.Read(q);
    p.Add(in q, 3);
    p.Add(q, 4);
    Counter copy = Counter(x);
    Choice ch = Choice.Some(x);
    mut buffer data = Buffer.New(16);
    i32 len = Buffer.Length(data);
    Buffer.Write32(data, 0, 7);
    i32 rd = Buffer.Read32(in data, 0);
    return rv + rvExplicit + tv + mixed + inferredMix + cr + copy.Value + len + rd;
}
)";

    Diagnostics metadataDiags;
    Program metadata = analyze(metadataSource, metadataDiags);
    check(!metadataDiags.hasErrors(), "mode inference metadata source should analyze cleanly");
    if (metadataDiags.hasErrors()) {
        for (const auto& d : metadataDiags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
    } else {
        const Function* readValue = findFree(metadata, "ReadValue");
        const Function* writeValue = findFree(metadata, "WriteValue");
        const Function* add = findMethod(metadata, "Counter", "Add");
        const Function* mainFn = findFree(metadata, "Main");
        check(readValue != nullptr, "ReadValue function present");
        check(writeValue != nullptr, "WriteValue function present");
        check(add != nullptr, "Counter.Add method present");
        check(mainFn != nullptr, "Main function present");
        if (readValue && !readValue->params.empty()) {
            check(readValue->params[0].mode == Mode::In, "ReadValue parameter remains In");
        }
        if (writeValue && writeValue->params.size() >= 2) {
            check(writeValue->params[0].mode == Mode::Ref, "WriteValue parameter remains Ref");
            check(writeValue->params[1].mode == Mode::Value, "WriteValue value parameter remains Value");
        }
        if (add && add->params.size() >= 3) {
            check(add->params[0].mode == Mode::Ref, "Counter.Add receiver remains Ref");
            check(add->params[1].mode == Mode::In, "Counter.Add parameter remains In");
            check(add->params[2].mode == Mode::Value, "Counter.Add delta parameter remains Value");
        }
        if (mainFn) {
            const Expr* rv = varInit(*mainFn, "rv");
            check(rv && rv->kind == Expr::Kind::Call, "rv is a call");
            checkMode(rv, 0, Mode::In, "ReadValue(x)");
            if (rv && rv->args.size() == 1) {
                check(rv->args[0]->kind == Expr::Kind::Var, "ReadValue(x) argument is a variable");
            }
            checkMode(varInit(*mainFn, "rvExplicit"), 0, Mode::In, "ReadValue(in x)");

            const Expr* writeInferred = findCall(*mainFn, "WriteValue", 0);
            checkMode(writeInferred, 0, Mode::Ref, "WriteValue(x, 5)");
            checkMode(writeInferred, 1, Mode::Value, "WriteValue(x, 5) value arg");
            const Expr* writeExplicit = findCall(*mainFn, "WriteValue", 1);
            checkMode(writeExplicit, 0, Mode::Ref, "WriteValue(ref x, 6)");

            checkMode(varInit(*mainFn, "tv"), 0, Mode::Value, "TakeValue(x)");

            const Expr* mixed = varInit(*mainFn, "mixed");
            checkMode(mixed, 0, Mode::In, "Mix(in x, y, 1)");
            checkMode(mixed, 1, Mode::Ref, "Mix(in x, y, 1) ref arg");
            checkMode(mixed, 2, Mode::Value, "Mix(in x, y, 1) value arg");
            const Expr* inferredMix = varInit(*mainFn, "inferredMix");
            checkMode(inferredMix, 0, Mode::In, "Mix(x, y, 2)");
            checkMode(inferredMix, 1, Mode::Ref, "Mix(x, y, 2) ref arg");
            checkMode(inferredMix, 2, Mode::Value, "Mix(x, y, 2) value arg");

            const Expr* readCall = varInit(*mainFn, "cr");
            check(readCall != nullptr && readCall->kind == Expr::Kind::Call, "method call lowered to Call");
            if (readCall) {
                check(readCall->name == "Read", "p.Read(q) keeps method name");
                checkEq(readCall->args.size(), 2, "p.Read(q) argument count includes receiver");
                checkMode(readCall, 0, Mode::In, "p.Read(q) receiver");
                checkMode(readCall, 1, Mode::In, "p.Read(q) explicit arg");
            }
            const Expr* addIn = findCall(*mainFn, "Add", 0);
            checkMode(addIn, 0, Mode::Ref, "p.Add(in q, 3) receiver");
            checkMode(addIn, 1, Mode::In, "p.Add(in q, 3) explicit arg");
            checkMode(addIn, 2, Mode::Value, "p.Add(in q, 3) value arg");
            const Expr* addInferred = findCall(*mainFn, "Add", 1);
            checkMode(addInferred, 0, Mode::Ref, "p.Add(q, 4) receiver");
            checkMode(addInferred, 1, Mode::In, "p.Add(q, 4) inferred arg");
            checkMode(addInferred, 2, Mode::Value, "p.Add(q, 4) value arg");

            const Expr* copy = varInit(*mainFn, "copy");
            check(copy != nullptr && copy->kind == Expr::Kind::Construct, "Counter(x) is a constructor");
            checkMode(copy, 0, Mode::Value, "Counter(x)");
            const Expr* choice = varInit(*mainFn, "ch");
            check(choice != nullptr && choice->kind == Expr::Kind::EnumConstruct, "Choice.Some(x) is a payload constructor");
            checkMode(choice, 0, Mode::Value, "Choice.Some(x)");

            checkMode(varInit(*mainFn, "data"), 0, Mode::Value, "Buffer.New(16)");
            checkMode(varInit(*mainFn, "len"), 0, Mode::In, "Buffer.Length(data)");
            const Expr* write32 = findCall(*mainFn, "Buffer.Write32", 0);
            checkMode(write32, 0, Mode::Ref, "Buffer.Write32(data, 0, 7)");
            checkMode(write32, 1, Mode::Value, "Buffer.Write32(data, 0, 7) index");
            checkMode(write32, 2, Mode::Value, "Buffer.Write32(data, 0, 7) value");
            const Expr* rd = varInit(*mainFn, "rd");
            checkMode(rd, 0, Mode::In, "Buffer.Read32(in data, 0)");
            checkMode(rd, 1, Mode::Value, "Buffer.Read32(in data, 0) index");
        }
    }

    const std::string bad = "namespace Bad; using std; ";

    expectCode("free explicit ref on in parameter",
               bad +
                   "private i32 Read(in i32 v) => v; "
                   "public i32 Main() { mut i32 x = 1; return Read(ref x); }",
               "E0360");
    expectCode("by-value parameter rejects explicit in",
               bad +
                   "private i32 Take(i32 v) => v; "
                   "public i32 Main() { i32 x = 1; return Take(in x); }",
               "E0360");
    expectCode("by-value parameter rejects explicit ref",
               bad +
                   "private i32 Take(i32 v) => v; "
                   "public i32 Main() { mut i32 x = 1; return Take(ref x); }",
               "E0360");
    expectCode("method explicit ref on in parameter",
               bad +
                   "public struct P { public i32 X; public i32 Read(in P o) => X + o.X; } "
                   "public i32 Main() { mut P p = P(1); mut P q = P(2); return p.Read(ref q); }",
               "E0360");
    expectCode("builtin explicit ref on in parameter",
               bad +
                   "public i32 Main() { mut buffer b = Buffer.New(4); return Buffer.Length(ref b); }",
               "E0360");
    expectCode("builtin explicit in on ref parameter",
               bad +
                   "public i32 Main() { mut buffer b = Buffer.New(4); Buffer.Write32(in b, 0, 1); return 0; }",
               "E0360");

    expectInferredCode("free inferred in requires variable",
                       bad +
                           "private i32 Read(in i32 v) => v; "
                           "public i32 Main() => Read(1 + 2);",
                       "E0361");
    expectInferredCode("free inferred ref requires variable",
                       bad +
                           "private void Set(ref i32 v) { v = 1; } "
                           "public void Main() { Set(1 + 2); }",
                       "E0361");
    expectInferredCode("method inferred in requires variable",
                       bad +
                           "public struct P { public i32 X; public i32 Read(in P o) => X + o.X; } "
                           "public i32 Main() { P p = P(1); return p.Read(P(2)); }",
                       "E0361");
    expectInferredCode("builtin inferred in requires variable",
                       bad +
                           "public i32 Main() { return Buffer.Length(Buffer.New(4)); }",
                       "E0361");

    expectInferredCode("free inferred ref requires mutable local",
                       bad +
                           "private void Set(ref i32 v) { v = 1; } "
                           "public void Main() { i32 x = 1; Set(x); }",
                       "E0362");
    expectInferredCode("method inferred ref requires mutable argument",
                       bad +
                           "public struct P { public i32 X; public mut void Add(ref P o) { X = X + o.X; } } "
                           "public i32 Main() { mut P p = P(1); P q = P(2); p.Add(q); return p.X; }",
                       "E0362");
    expectInferredCode("builtin inferred ref requires mutable buffer",
                       bad +
                           "public i32 Main() { buffer b = Buffer.New(4); Buffer.Write32(b, 0, 1); return 0; }",
                       "E0362");

    expectInferredCode("inferred ref conflicts with inferred in",
                       bad +
                           "private i32 Two(ref i32 a, in i32 b) => a + b; "
                           "public i32 Main() { mut i32 x = 1; return Two(x, x); }",
                       "E0363");
    expectInferredCode("inferred method arg conflicts with receiver",
                       bad +
                           "public struct P { public i32 X; public mut void Combine(ref P o) { X = X + o.X; } } "
                           "public i32 Main() { mut P p = P(1); p.Combine(p); return p.X; }",
                       "E0363");
    expectInferredCode("builtin inferred ref conflicts with inferred in",
                       bad +
                           "public i32 Main() { mut buffer b = Buffer.New(8); "
                           "Buffer.Copy(b, 0, b, 0, 4); return 0; }",
                       "E0363");

    expectCode("struct constructor rejects explicit in",
               bad +
                   "public struct P { public i32 X; } "
                   "public i32 Main() { i32 x = 1; P p = P(in x); return p.X; }",
               "E0360");
    expectCode("struct constructor rejects explicit ref",
               bad +
                   "public struct P { public i32 X; } "
                   "public i32 Main() { mut i32 x = 1; P p = P(ref x); return p.X; }",
               "E0360");
    expectCode("payload constructor rejects explicit in",
               bad +
                   "public enum R { Ok(i32), None } "
                   "public i32 Main() { i32 x = 1; R r = R.Ok(in x); return 0; }",
               "E0360");
    expectCode("payload constructor rejects explicit ref",
               bad +
                   "public enum R { Ok(i32), None } "
                   "public i32 Main() { mut i32 x = 1; R r = R.Ok(ref x); return 0; }",
               "E0360");
    expectClean("constructors accept omitted by-value arguments",
                bad +
                    "public struct P { public i32 X; } public enum R { Ok(P), None } "
                    "public i32 Main() { P p = P(1); R r = R.Ok(p); return p.X; }");

    expectCode("mut method still rejects immutable receiver",
               bad +
                   "public struct P { public i32 X; public mut void Add(ref P o) { X = X + o.X; } } "
                   "public i32 Main() { P p = P(1); mut P q = P(2); p.Add(q); return p.X; }",
               "E0405");
    expectCode("method still rejects rvalue receiver",
               bad +
                   "public struct P { public i32 X; public i32 Read(in P o) => X + o.X; } "
                   "private P Make() => P(1); "
                   "public i32 Main() { mut P q = P(2); return Make().Read(q); }",
               "E0406");

    if (failures != 0) {
        std::cerr << failures << " ownership unit check(s) failed\n";
        return 1;
    }
    return 0;
}
