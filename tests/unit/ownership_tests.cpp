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

void expectOne(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(diags.errorCount() == 1 && hasCode(diags, code), label + " should report only " + std::string(code));
    if (diags.errorCount() != 1 || !hasCode(diags, code)) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
    }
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
                   "public struct P { public i32 X; public mut i32 Read(in P o) => X + o.X; } "
                   "private P Make() => P(1); "
                   "public i32 Main() { mut P q = P(2); return Make().Read(q); }",
               "E0406");

    Diagnostics ownersDiags;
    Program owners = analyze(R"(
using std;
private buffer Forward(buffer data) => data;
private void drop(mut i32 n) { n += 1; }
private buffer Replace(mut buffer b) {
    b[0] = 1;
    b = Forward(b);
    drop b;
    b = Buffer.New(2);
    return b;
}
public void Main() {
    mut i32 drop = 2;
    drop = 3;
    drop(drop);
    buffer a = Replace(Buffer.New(drop));
    buffer b = Forward(a);
    drop b;
}
)", ownersDiags);
    check(!ownersDiags.hasErrors(), "owned arguments and contextual drop analyze cleanly");
    if (!ownersDiags.hasErrors()) {
        const auto* replace = findFree(owners, "Replace");
        const auto* mainFn = findFree(owners, "Main");
        check(replace && replace->params[0].isMut && replace->params[0].mode == Mode::Value,
              "mutable owner remains a by-value parameter");
        if (replace && replace->body->stmts.size() == 5) {
            const auto& body = replace->body->stmts;
            check(body[1]->expr->b->args[0]->take, "reassignment consumes owned argument on RHS");
            check(body[2]->kind == Stmt::Kind::Drop && body[2]->expr->take, "drop consumes owner");
            check(body[4]->expr->take, "return consumes owned parameter");
        }
        if (mainFn) {
            const Expr* a = varInit(*mainFn, "a");
            const Expr* b = varInit(*mainFn, "b");
            check(a && !a->args[0]->take, "fresh call has no source slot to clear");
            check(b && b->args[0]->take, "owned argument clears local slot");
            check(findCall(*mainFn, "drop") != nullptr, "drop(identifier) remains a call");
        }
    }

    const std::string prelude = R"(
using std;
public enum Side { Left, Right }
private bool Take(buffer b) => Buffer.Length(b) > 0;
private i32 Size(buffer b) => Buffer.Length(b);
private void F(mut buffer b, bool p, Side side) {
)";
    const auto body = [&](const std::string& text) { return prelude + text + "} public void Main() {}"; };
    expectClean("nested move then reinitialize", body("{ buffer inner = b; } b = Buffer.New(4); drop b;"));
    expectClean("different moves on disjoint paths", body("if (p) { drop b; } else { Size(b); }"));
    expectClean("returning branch does not join", body("if (p) { drop b; return; } drop b;"));
    expectClean("returning match arm does not join",
                body("match (side) { Side.Left => { drop b; return; } Side.Right => {} } drop b;"));
    expectClean("redundant else does not join",
                body("match (side) { Side.Left, Side.Right => {} else => drop b; } drop b;"));
    expectClean("assignment restores maybe moved owner",
                body("if (p) drop b; b = Buffer.New(4); b = Buffer.New(Buffer.Length(b)); drop b;"));
    expectClean("each loop declaration is initialized",
                body("while (p) { buffer item = Buffer.New(1); drop item; }"));
    expectClean("all backedges reinitialize",
                body("while (p) { drop b; b = Buffer.New(2); if (p) continue; } drop b;"));
    expectClean("break and continue have no normal exit",
                body("while (p) { if (p) { drop b; break; } if (p) continue; Size(b); return; }"));
    expectClean("nested loops use their own exits",
                body("while (p) { while (p) { drop b; break; } b = Buffer.New(1); continue; } drop b;"));
    expectClean("short circuit guards disjoint moves", body("if (p && Take(b)) return; b = Buffer.New(2);"));
    expectClean("owned argument after completed borrow",
                bad + "private void F(i32 n, buffer b) {} public void Main() {"
                      "buffer b = Buffer.New(3); F(Buffer.Length(b), b); }");
    expectClean("mutable scalar and struct values",
                bad + "public struct P { public i32 X; } private i32 Set(mut P p, mut i32 x) {"
                      "x += 1; p.X = x; return p.X; } public i32 Main() => Set(P(0), 1);");
    expectClean("generic fixed buffer parameter and mutable instance",
                bad + "private T F<T>(mut buffer b, T x) { b[0] = 1; drop b; return x; } "
                      "public i32 Main() { buffer b = Buffer.New(1); return F(b, 2); }");

    expectOne("one branch moves", body("if (p) Size(b); Buffer.Length(b);"), "E0600");
    expectOne("both branches move", body("if (p) Size(b); else drop b; Buffer.Length(b);"), "E0373");
    expectOne("move after return in alternate branch",
              body("if (p) { return; } else drop b; Size(b);"), "E0373");
    expectOne("ambiguous drop", body("if (p) drop b; drop b;"), "E0600");
    expectOne("indexed write after move", body("drop b; b[0] = 3;"), "E0373");
    expectOne("borrow after inner move", body("{ buffer inner = b; } Buffer.Write32(b, 0, 3);"), "E0373");
    expectOne("RHS sees pre-assignment state", body("drop b; b = Buffer.New(Buffer.Length(b));"), "E0373");
    expectOne("loop may run zero times", body("while (p) { drop b; break; } drop b;"), "E0600");
    expectOne("zero iterations do not restore moved slot",
              body("drop b; while (p) { b = Buffer.New(2); } Size(b);"), "E0600");
    expectOne("backedge reaches earlier move once", body("while (p) { Size(b); }"), "E0600");
    expectOne("continue bypasses assignment",
              body("while (p) { drop b; if (p) continue; b = Buffer.New(3); }"), "E0600");
    expectOne("loop header observes backedge",
              body("while (Buffer.Length(b) > 0) { b = Buffer.New(1); drop b; }"), "E0600");
    expectOne("condition evaluated before exit", body("while (Take(b)) { return; } Size(b);"), "E0373");
    expectOne("match joins live exits",
              body("match (side) { Side.Left => drop b; else => {} } Size(b);"), "E0600");
    expectOne("match expression joins argument moves",
              body("i32 n = match (side) { Side.Left => Size(b), else => 1 }; Size(b);"), "E0600");
    expectOne("ternary joins argument moves", body("i32 n = p ? Size(b) : 1; drop b;"), "E0600");
    expectOne("short circuit may skip move", body("bool n = p || Take(b); drop b;"), "E0600");
    expectOne("short circuit taken branch", body("if (p && Take(b)) drop b;"), "E0373");
    expectOne("earlier argument already moved",
              bad + "private void F(buffer b, i32 n) {} public void Main() {"
                    "buffer b = Buffer.New(1); F(b, b[0]); }", "E0373");
    expectOne("earlier argument still borrows",
              bad + "private void F(in buffer a, buffer b) {} public void Main() {"
                    "buffer b = Buffer.New(1); F(b, b); }", "E0363");
    expectOne("pending index borrow prevents nested move", body("b[0] = Size(b);"), "E0363");
    expectOne("pending ref loan blocks nested in borrow",
              bad + "public struct Cell { public buffer Data; } "
                    "private i32 Read(in Cell c) => Buffer.Length(in c.Data); "
                    "private void Pair(ref buffer first, i32 second) {} "
                    "private void TryLoan(mut Cell item) { Pair(ref item.Data, Read(in item)); } "
                    "public void Main() {}",
              "E0363");
    expectClean("nested shared read inside ref buffer call",
                bad + "private i32 Read(in buffer b) => Buffer.Length(b); "
                      "private void Write(ref buffer b, i32 value) {} "
                      "public void Main() { mut buffer b = Buffer.New(4); Write(ref b, Read(in b)); }");
    expectOne("inferred generic call consumes fixed buffer argument",
              bad + "private T F<T>(buffer b, T x) => x; public i32 Main() {"
                    "buffer b = Buffer.New(1); F(b, 2); return b[0]; }", "E0373");
    expectOne("method call consumes explicit owned argument",
              bad + "public struct P { public i32 X; public void Use(buffer b) { drop b; } } "
                    "public void Main() { P p = P(1); buffer b = Buffer.New(1); p.Use(b); drop b; }", "E0373");
    expectOne("immutable owner reassignment", bad + "private void F(buffer b) { b = Buffer.New(1); } "
              "public void Main() {}", "E0320");
    expectOne("immutable owner cannot be written", bad + "private void F(buffer b) { b[0] = 1; } "
              "public void Main() {}", "E0362");
    expectOne("explicit mode on owned argument", body("Size(in b);"), "E0360");
    expectOne("borrowed argument cannot be moved", bad + "private void F(buffer b) {} "
              "private void G(ref buffer b) { F(b); } public void Main() {}", "E0371");
    expectOne("assignment is not a fresh owner", body("buffer c = (b = Buffer.New(3));"), "E0371");
    expectOne("unknown drop target", body("drop missing;"), "E0321");
    expectOne("scalar drop", body("drop p;"), "E0601");
    expectOne("self assignment", body("b = b;"), "E0610");
    expectOne("native owner", bad + "extern(\"libc.so.6\", \"msvcrt.dll\") void F(buffer b); "
              "public void Main() {}", "E0370");
    expectOne("bare buffer", body("Buffer.New(1);"), "E0376");
    expectOne("buffer conditional", body("b = p ? Buffer.New(1) : Buffer.New(2);"), "E0375");
    expectOne("buffer match", body("b = match (side) { else => Buffer.New(1) };"), "E0432");
    expectClean("guard move does not leak into disjoint variant",
                body("match (side) { Side.Left if Take(b) => {} Side.Left => {} "
                     "Side.Right => { Size(b); } }"));
    expectClean("guard read then fallback drops owner",
                body("match (side) { Side.Left if Buffer.Length(in b) > 0 => {} "
                     "Side.Left => { drop b; } Side.Right => { drop b; } }"));
    expectClean("reassignment restores owner after guarded move",
                body("match (side) { Side.Left if Take(b) => {} else => {} } "
                     "b = Buffer.New(4); Size(b);"));
    expectOne("guard move makes owner maybe moved",
              body("match (side) { Side.Left if Take(b) => {} else => {} } Size(b);"),
              "E0600");
    expectOne("guard move definitely consumes owner on all paths",
              body("match (side) { Side.Left if Take(b) => {} Side.Left => {} "
                   "Side.Right => { drop b; } } Size(b);"),
              "E0373");
    expectOne("later same-variant arm sees guard move",
              body("match (side) { Side.Left if Take(b) => {} "
                   "Side.Left => { Size(b); } Side.Right => {} }"),
              "E0373");
    expectOne("else path sees guard move",
              body("match (side) { Side.Left if Take(b) => {} else => { Size(b); } }"),
              "E0600");
    expectOne("guard move used by matching arm body",
              body("match (side) { Side.Left if Take(b) => { Size(b); } "
                   "Side.Left => {} Side.Right => {} }"),
              "E0373");
    expectOne("multi-pattern guard collapses moved and maybe-moved paths",
              body("match (side) { Side.Left if Take(b) => {} "
                   "Side.Right if p && Take(b) => {} "
                   "Side.Left, Side.Right if Size(b) > 0 => {} else => {} }"),
              "E0373");
    expectClean("multi-pattern guard borrows live owner",
                body("match (side) { Side.Left, Side.Right if Buffer.Length(in b) > 0 => { drop b; } "
                     "else => { drop b; } }"));

    for (const std::string mode : {"in", "ref"}) {
        const std::string param = bad + "private void F(" + mode + " buffer b) { ";
        expectOne("drop " + mode, param + "drop b; } public void Main() {}", "E0601");
        expectOne("reassign " + mode, param + "b = Buffer.New(1); } public void Main() {}", "E0602");
        for (const auto& modifiers : {"mut " + mode, mode + " mut"}) {
            expectOne("invalid modifiers " + modifiers,
                      bad + "private void F(" + modifiers + " buffer b) {} public void Main() {}", "E0611");
        }
    }

    if (failures != 0) {
        std::cerr << failures << " ownership unit check(s) failed\n";
        return 1;
    }
    return 0;
}
