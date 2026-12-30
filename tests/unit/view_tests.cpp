#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "support/diagnostics.h"
#include "frontend/const_eval.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Test-only access to Sema's view table so alias canonicalization and
// invalidation can be asserted directly without widening the production API.
#define private public
#include "frontend/sema.h"
#undef private

using namespace nife;

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

Program parseSource(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    auto tokens = lexer.lex();
    Parser parser(std::move(tokens), diags);
    return parser.parse();
}

Program analyze(const std::string& source, Diagnostics& diags) {
    Program program = parseSource(source, diags);
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return program;
}

Program analyzeInspect(const std::string& source, Diagnostics& diags,
                       const std::function<void(Sema&, const Program&)>& inspect) {
    Program program = parseSource(source, diags);
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
        inspect(sema, program);
    }
    return program;
}

Program parseOnly(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    auto tokens = lexer.lex();
    Parser parser(std::move(tokens), diags);
    return parser.parse();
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

void collectStmts(const Stmt& s, std::vector<const Stmt*>& out) {
    out.push_back(&s);
    for (const auto& child : s.stmts) {
        if (child) collectStmts(*child, out);
    }
    if (s.thenBranch) collectStmts(*s.thenBranch, out);
    if (s.elseBranch) collectStmts(*s.elseBranch, out);
    for (const auto& arm : s.arms) {
        if (arm.body) collectStmts(*arm.body, out);
    }
}

const Stmt* findViewDecl(const Function& fn, std::string_view name) {
    if (!fn.body) return nullptr;
    std::vector<const Stmt*> stmts;
    collectStmts(*fn.body, stmts);
    for (const Stmt* s : stmts) {
        if (s->kind == Stmt::Kind::ViewDecl && s->name == name) return s;
    }
    return nullptr;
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
    if (!hasCode(diags, code)) {
        for (const auto& d : diags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
    }
}

void expectOne(const std::string& label, const std::string& source, std::string_view code) {
    Diagnostics diags;
    analyze(source, diags);
    check(diags.errorCount() == 1 && hasCode(diags, code),
          label + " should report only " + std::string(code));
    if (diags.errorCount() != 1 || !hasCode(diags, code)) {
        for (const auto& d : diags.items()) {
            std::cerr << "  " << d.code << ": " << d.message << '\n';
        }
    }
}

const std::string prelude = R"(
using std;
public struct Point {
    public i32 X;
    public i32 Y;
    public i32 Read() => this.X + this.Y;
    public mut void Add(i32 d) { this.X = this.X + d; }
    public i32 ReadThis() {
        in Point pv = this;
        return pv.X + pv.Y;
    }
    public mut void AddThis(i32 d) {
        ref Point pm = this;
        pm.X = pm.X + d;
    }
}
public struct Holder {
    public Point Inner;
}
public enum Maybe {
    Some(Point),
    None
}
public enum Side {
    Left,
    Right
}
private void Sink(buffer b) {}
private i32 Peek(in buffer b) => Buffer.Length(b);
private void Touch(ref buffer b) { b[0] = 1; }
private void F(ref buffer a, in buffer b) {}
private void ConsumeBuffer(buffer b) {}
private void ConsumePoint(Point p) {}
private T ConsumeGeneric<T>(T x) => x;
private Point MakePoint() => Point(4, 5);
private Point RetStruct(Point p) => p;
)";

void testParser() {
    Diagnostics diags;
    const std::string source = R"(
public void Main() {
    i32 x = 1;
    in buffer ro = owner;
    ref Point pm = point;
    if (cond) { in Point pv = point; }
    while (cond) ref Point w = point;
    match (side) {
        Side.Left => in buffer ml = owner;
        else => ref Point mr = point;
    }
}
)";
    Program program = parseOnly(source, diags);
    check(!diags.hasErrors(), "view parser source should parse cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }
    const Function* mainFn = findFree(program, "Main");
    check(mainFn != nullptr && mainFn->body != nullptr, "view parser Main function present");
    if (!mainFn || !mainFn->body) return;
    std::vector<const Stmt*> stmts;
    collectStmts(*mainFn->body, stmts);
    int viewCount = 0;
    for (const Stmt* s : stmts) {
        if (s->kind == Stmt::Kind::ViewDecl) ++viewCount;
    }
    check(viewCount == 6, "parser records all six view declarations");
    const Stmt* xDecl = nullptr;
    for (const Stmt* s : stmts) {
        if (s->kind == Stmt::Kind::VarDecl && s->name == "x") xDecl = s;
    }
    check(xDecl != nullptr && xDecl->mode == Mode::Value, "normal declaration mode defaults to Value");
    const Stmt* ro = findViewDecl(*mainFn, "ro");
    const Stmt* pm = findViewDecl(*mainFn, "pm");
    const Stmt* pv = findViewDecl(*mainFn, "pv");
    const Stmt* w = findViewDecl(*mainFn, "w");
    const Stmt* ml = findViewDecl(*mainFn, "ml");
    const Stmt* mr = findViewDecl(*mainFn, "mr");
    check(ro && ro->mode == Mode::In && ro->declaredType == Type::Buffer && ro->expr &&
              ro->expr->kind == Expr::Kind::Var && ro->localSlot == -1,
          "in buffer view declaration AST shape");
    check(pm && pm->mode == Mode::Ref && pm->declaredType.kind == Type::Kind::Struct &&
              pm->declaredType.name == "Point" && pm->expr && pm->isMut,
          "ref struct view declaration AST shape");
    check(pv && pv->mode == Mode::In, "view declaration in if block AST shape");
    check(w && w->mode == Mode::Ref, "view declaration as while body AST shape");
    check(ml && ml->mode == Mode::In, "in view declaration in match arm AST shape");
    check(mr && mr->mode == Mode::Ref, "ref view declaration in match else arm AST shape");
}

void testParserMutCombinations() {
    const std::string head = "using std; private void F(buffer b) { ";
    const std::string tail = " } public void Main() {}";
    for (const char* decl : {"in mut buffer a = b;", "ref mut buffer a = b;",
                             "mut in buffer a = b;", "mut ref buffer a = b;"}) {
        expectOne("invalid view mut combination " + std::string(decl), head + decl + tail, "E0611");
    }
    expectClean("call modes and contextual drop remain intact",
                R"(
using std;
private i32 Read(in i32 v) => v;
private void Write(ref i32 v, i32 n) { v = n; }
public i32 Main() {
    mut i32 drop = 1;
    drop = 2;
    i32 a = Read(drop);
    Write(drop, 3);
    i32 b = Read(in drop);
    Write(ref drop, 4);
    return a + b + drop;
}
)");
}

void testCleanLoansAndAccess() {
    expectClean("shared buffer views and builtin calls",
                prelude + R"(
public i32 Main() {
    mut buffer owner = Buffer.New(16);
    in buffer a = owner;
    in buffer b = owner;
    i32 total = Buffer.Length(a) + Buffer.Length(b) + Peek(a) + Peek(b);
    drop owner;
    return total;
}
)");
    expectClean("declaration-only view loans end at declaration",
                prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    drop b;
    mut Point p = Point(1, 2);
    in Point pv = p;
    p = Point(3, 4);
}
)");
    expectClean("nll last use ends loan before owner reuse",
                prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    i32 n = Buffer.Length(v);
    drop b;
    b = Buffer.New(4);
    return n + Buffer.Length(b);
}
)");
    expectClean("nll rhs view use then owner reassignment",
                prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    b = Buffer.New(Buffer.Length(v));
    return Buffer.Length(b);
}
)");
    expectClean("owner move after view last use",
                prelude + R"(
public void Main() {
    buffer b = Buffer.New(8);
    in buffer v = b;
    i32 n = Buffer.Length(v);
    Sink(b);
}
)");
    expectClean("struct views, fields, methods, reborrows and this views",
                prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    i32 a = pv.X + pv.Y;
    Point copy = Point(pv.X, pv.Y);
    ref Point pm = p;
    pm.X = 5;
    pm.Add(2);
    i32 b = pm.Read();
    i32 c = p.X;
    i32 d = pm.ReadThis();
    pm.AddThis(1);
    i32 e = p.ReadThis();
    return a + b + c + d + e + copy.X;
}
)");
    expectClean("struct views of params and match bindings",
                prelude + R"(
private i32 ReadIn(in Point p) {
    in Point pv = p;
    return pv.X;
}
private i32 ReadOwned(Point p) {
    in Point pv = p;
    return pv.X;
}
private i32 ReadMut(mut Point p) {
    ref Point pv = p;
    pv.X = pv.X + 1;
    return pv.X;
}
private i32 ReadRef(ref Point p) {
    ref Point pv = p;
    pv.X = pv.X + 1;
    return pv.X;
}
public i32 Main() {
    Point p = Point(3, 4);
    i32 a = ReadIn(p);
    i32 b = ReadOwned(p);
    mut Point m = Point(5, 6);
    i32 c = ReadMut(m);
    i32 d = ReadRef(ref m);
    mut i32 e = 0;
    match (Maybe.Some(p)) {
        Maybe.Some(v) => {
            in Point pv = v;
            e = pv.X;
        }
        Maybe.None => { e = 0; }
    }
    return a + b + c + d + e;
}
)");
    expectClean("generic function concrete non-generic struct view",
                prelude + R"(
private i32 ReadGeneric<T>(in T value) {
    in T pv = value;
    return pv.X;
}
public i32 Main() {
    Point p = Point(7, 8);
    return ReadGeneric(p);
}
)");
    expectClean("generic function concrete non-generic ref struct view",
                prelude + R"(
private i32 BumpGeneric<T>(ref T value) {
    ref T pv = value;
    pv.X = pv.X + 1;
    return pv.X;
}
public i32 Main() {
    mut Point p = Point(7, 8);
    return BumpGeneric(ref p);
}
)");
    expectClean("view declarations in branches loops and match arms",
                prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut bool cond = false;
    Side side = Side.Left;
    if (cond) {
        in Point pv = p;
        i32 x = pv.X;
    } else {
        ref Point pm = p;
        pm.X = 2;
    }
    while (cond) {
        in Point pw = p;
        i32 y = pw.X;
    }
    match (side) {
        Side.Left => {
            in Point pv3 = p;
            i32 z = pv3.X;
        }
        Side.Right => {
            ref Point pm3 = p;
            pm3.X = 3;
        }
    }
    return p.X;
}
)");
    expectClean("view in loop does not leak across iterations or past loop",
                prelude + R"(
private void LoopView(mut buffer b, bool p) {
    while (p) {
        in buffer v = b;
        i32 n = Buffer.Length(v);
        if (p) { break; }
        continue;
    }
    drop b;
}
public void Main() {}
)");
    expectClean("view used inside loop ends before owner drop after loop",
                prelude + R"(
private void LoopUse(mut buffer b, bool p) {
    in buffer v = b;
    while (p) {
        i32 n = Buffer.Length(v);
    }
    drop b;
}
public void Main() {}
)");
    expectClean("branch last uses end before owner drop",
                prelude + R"(
private void BranchView(mut buffer b, bool p) {
    in buffer v = b;
    if (p) {
        i32 n = Buffer.Length(v);
        drop b;
    } else {
        i32 m = Buffer.Length(v);
        drop b;
    }
}
public void Main() {}
)");
    expectClean("owner read while shared view live is not a borrow event",
                prelude + R"(
public void Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    i32 x = p.X;
    i32 y = pv.X;
    mut buffer b = Buffer.New(8);
    in buffer bv = b;
    i32 z = Buffer.Length(bv);
    i32 w = b[0];
    i32 q = Buffer.Length(bv);
}
)");
    expectClean("shared then ref view after nll last use",
                prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    i32 x = pv.X;
    ref Point pm = p;
    pm.X = 3;
    i32 y = pm.X;
    return x + y;
}
)");
    expectClean("mutable view self reborrow as in and ref",
                prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    Touch(ref v);
    i32 n = Peek(in v);
    i32 m = Buffer.Length(v);
    drop b;
    return n + m;
}
)");
    expectClean("nested struct field reads and writes through views",
                prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    in Holder hv = h;
    Point inner = hv.Inner;
    i32 a = inner.X + hv.Inner.Y;
    ref Holder rh = h;
    rh.Inner.X = 5;
    i32 b = h.Inner.X;
    return a + b;
}
)");
    expectClean("owner mutation after last shared view use",
                prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    i32 x = pv.X;
    p.X = 3;
    return x + p.X;
}
)");
    expectClean("ref buffer view direct builtin read and write",
                prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    Buffer.Write32(v, 0, 7);
    i32 x = Buffer.Read32(in v, 0);
    drop b;
    return x;
}
)");
    expectClean("declaration-only shared view does not block ref declaration",
                prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point a = p;
    ref Point b = p;
    b.X = 3;
    return b.X;
}
)");
    expectClean("shared view concurrent with owner reads",
                prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    i32 n = b[0] + Buffer.Length(b) + Buffer.Length(v);
    return n;
}
)");
}

void testViewDeclValidation() {
    const std::string head = prelude + "public void Main() { ";
    expectOne("unsupported scalar view type", head + "i32 x = 1; in i32 v = x; }", "E0606");
    expectOne("unsupported bool view type", head + "bool x = true; in bool v = x; }", "E0606");
    expectOne("unsupported enum view type",
              prelude + "public enum Color { Red, Blue } public void Main() { Color c = Color.Red; in Color v = c; }",
              "E0606");
    expectOne("enum variant initializer for unsupported enum view",
              prelude + "public enum Color { Red, Blue } public void Main() { in Color v = Color.Red; }",
              "E0606");
    expectOne("enum variant initializer for buffer view is temporary",
              prelude + "public enum Color { Red, Blue } public void Main() { in buffer v = Color.Red; }",
              "E0607");
    expectOne("unsupported payload enum view type",
              head + "Maybe x = Maybe.Some(Point(1, 2)); in Maybe v = x; }", "E0606");
    expectOne("unsupported void view type", head + "in void v = 1; }", "E0606");
    expectOne("generic instantiated scalar view type",
              prelude + R"(
private void Bad<T>(T x) { in T v = x; }
public void Main() { Bad::<i32>(1); }
)",
              "E0606");
    expectOne("view type mismatch",
              head + "Point p = Point(1, 2); Holder h = Holder(p); in Point pv = h; }", "E0310");
    expectOne("temporary call initializer", head + "in buffer v = Buffer.New(8); }", "E0607");
    expectOne("temporary function call initializer", head + "in Point pv = MakePoint(); }", "E0607");
    expectOne("temporary constructor initializer", head + "in Point pv = Point(1, 2); }", "E0607");
    expectOne("temporary match initializer",
              head + "Side s = Side.Left; Point p = Point(1, 2); "
                     "in Point pv = match (s) { Side.Left => p, else => p }; }",
              "E0607");
    expectOne("deferred field initializer",
              head + "Point p = Point(1, 2); Holder h = Holder(p); in Point pv = h.Inner; }", "E0609");
    expectOne("deferred field initializer precedes unsupported type",
              head + "Point p = Point(1, 2); in i32 x = p.X; }", "E0609");
    expectOne("deferred index initializer",
              head + "buffer data = Buffer.New(8); in i32 x = data[0]; }", "E0609");
    expectOne("deferred buffer index initializer",
              head + "buffer data = Buffer.New(8); in buffer view = data[0]; }", "E0609");
    expectOne("deferred string view",
              "using std; public void Main() { str name = \"hi\"; in str sv = name; }", "E0609");
    expectOne("deferred generic struct view",
              "using std; public struct Box<T> { public T Value; } "
              "public void Main() { Box<i32> bx = Box::<i32>(1); in Box<i32> bv = bx; }",
              "E0609");
    expectOne("deferred transitively generic struct view",
              "using std; public struct Box<T> { public T Value; } "
              "public struct Wrap { public Box<i32> Inner; } "
              "public void Main() { Box<i32> bx = Box::<i32>(1); Wrap w = Wrap(bx); in Wrap wv = w; }",
              "E0609");
    expectOne("ref view immutable local buffer",
              head + "buffer b = Buffer.New(8); ref buffer v = b; }", "E0362");
    expectOne("ref view immutable local struct",
              head + "Point p = Point(1, 2); ref Point v = p; }", "E0362");
    expectOne("ref view immutable owned parameter",
              prelude + "private void Bad(buffer b) { ref buffer v = b; } public void Main() {}",
              "E0362");
    expectOne("ref view in parameter struct",
              prelude + "private void Bad(in Point p) { ref Point v = p; } public void Main() {}",
              "E0362");
    expectOne("ref view immutable match binding",
              prelude + R"(
public void Main() {
    Point p = Point(1, 2);
    match (Maybe.Some(p)) {
        Maybe.Some(v) => { ref Point pv = v; }
        Maybe.None => {}
    }
}
)",
              "E0362");
    expectOne("ref view generic struct method this",
              "using std; public struct Box<T> { public T Value; public mut void M() { ref Box<T> p = this; } } "
              "public void Main() { mut Box<i32> b = Box::<i32>(1); b.M(); }",
              "E0609");
}

void testMutationAndViewBindingDiagnostics() {
    const std::string head = prelude + "public void Main() { ";
    expectOne("field write through shared view", head + "mut Point p = Point(1, 2); in Point pv = p; pv.X = 3; }", "E0320");
    expectOne("index write through shared view",
              head + "mut buffer b = Buffer.New(8); in buffer v = b; v[0] = 1; }", "E0362");
    expectOne("ref call through shared view",
              head + "mut buffer b = Buffer.New(8); in buffer v = b; Buffer.Write32(v, 0, 1); }", "E0362");
    expectOne("mut method through shared view",
              head + "mut Point p = Point(1, 2); in Point pv = p; pv.Add(3); }", "E0405");
    expectOne("reassign in view buffer",
              head + "mut buffer b = Buffer.New(8); mut buffer c = Buffer.New(4); in buffer v = b; v = c; }", "E0602");
    expectOne("reassign ref view buffer",
              head + "mut buffer b = Buffer.New(8); mut buffer c = Buffer.New(4); ref buffer v = b; v = c; }", "E0602");
    expectOne("reassign in view struct",
              head + "mut Point p = Point(1, 2); mut Point q = Point(3, 4); in Point v = p; v = q; }", "E0602");
    expectOne("reassign ref view struct",
              head + "mut Point p = Point(1, 2); mut Point q = Point(3, 4); ref Point v = p; v = q; }", "E0602");
    expectOne("drop shared view", head + "mut buffer b = Buffer.New(8); in buffer v = b; drop v; }", "E0601");
    expectOne("drop ref view", head + "mut buffer b = Buffer.New(8); ref buffer v = b; drop v; }", "E0601");
    expectOne("view local not owning buffer argument",
              head + "mut buffer b = Buffer.New(8); in buffer v = b; ConsumeBuffer(v); }", "E0608");
    expectOne("view local not owning buffer return",
              prelude + "private buffer Bad() { mut buffer b = Buffer.New(8); in buffer v = b; return v; } public void Main() {}",
              "E0604");
}

void testConflicts() {
    expectOne("ref conflicts with live shared declaration",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    ref Point pm = p;
    return pv.X + pm.X;
}
)",
              "E0605");
    expectOne("shared conflicts with live ref declaration",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    ref Point pm = p;
    in Point pv = p;
    return pv.X + pm.X;
}
)",
              "E0605");
    expectOne("ref conflicts with live ref declaration",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    ref Point a = p;
    ref Point b = p;
    return a.X + b.X;
}
)",
              "E0605");
    expectOne("owner field write conflicts with live shared view",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    p.X = 3;
    return pv.X;
}
)",
              "E0605");
    expectOne("owner field write conflicts with live ref view",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    ref Point pm = p;
    p.X = 3;
    return pm.X;
}
)",
              "E0605");
    expectOne("owner index write conflicts with live shared view",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    b[0] = 1;
    return Buffer.Length(v);
}
)",
              "E0605");
    expectOne("owner index write conflicts with live ref view",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    b[0] = 1;
    return Buffer.Length(v);
}
)",
              "E0605");
    expectOne("owner index read conflicts with live ref view",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    i32 x = b[0];
    return x + Buffer.Length(v);
}
)",
              "E0605");
    expectOne("builtin ref borrow conflicts with live shared view",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Buffer.Write32(b, 0, 1);
    return Buffer.Length(v);
}
)",
              "E0605");
    expectOne("shared call borrow conflicts with live ref view",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    i32 n = Buffer.Length(b);
    return n + Buffer.Length(v);
}
)",
              "E0605");
    expectOne("mut method receiver conflicts with live shared view",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    p.Add(3);
    return pv.X;
}
)",
              "E0605");
    expectOne("mut method receiver conflicts with live ref view",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    ref Point pm = p;
    p.Add(3);
    return pm.X;
}
)",
              "E0605");
    expectOne("shared call borrow conflicts with separate live ref view",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    i32 n = Peek(in b);
    return n + Buffer.Length(v);
}
)",
              "E0605");
    expectOne("ref view live conflicts with owner call borrow via shared view",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    Buffer.Write32(b, 0, 1);
    return Buffer.Length(v);
}
)",
              "E0605");
}

void testCallsAndReborrow() {
    expectOne("intra-call owner then view alias",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    F(ref b, in v);
}
)",
              "E0363");
    expectOne("intra-call borrow then owner move alias",
              prelude + R"(
private void Mix(in buffer a, buffer b) {}
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Mix(in v, b);
}
)",
              "E0363");
    expectOne("intra-call view then owner alias",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    F(ref v, in b);
}
)",
              "E0363");
    expectCode("intra-call view then view alias",
               prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer a = b;
    in buffer c = b;
    F(ref a, in c);
}
)",
               "E0363");
    expectOne("shared view reborrow as ref rejected",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Touch(ref v);
}
)",
              "E0362");
    expectClean("self reborrow mutable view as ref and in",
                prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer v = b;
    Touch(ref v);
    i32 a = Peek(in v);
    i32 c = Buffer.Length(v);
    drop b;
    return a + c;
}
)");
    expectClean("owner and shared view arguments shared-compatible",
                prelude + R"(
private i32 Two(in buffer a, in buffer b) => Buffer.Length(a) + Buffer.Length(b);
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    i32 n = Two(in b, in b);
    i32 m = Two(in b, in v);
    return n + m;
}
)");
}

void testEscapesAndOwnedUses() {
    expectOne("return buffer view escapes",
              prelude + "private buffer Escape() { mut buffer b = Buffer.New(8); in buffer v = b; return v; } public void Main() {}",
              "E0604");
    expectOne("return struct view escapes",
              prelude + "private Point Escape() { mut Point p = Point(1, 2); in Point pv = p; return pv; } public void Main() {}",
              "E0604");
    expectOne("assignment to non-view variable escapes",
              prelude + R"(
public void Main() {
    mut Point p = Point(1, 2);
    mut Point q = Point(3, 4);
    in Point pv = p;
    q = pv;
}
)",
              "E0604");
    expectOne("field assignment escapes",
              prelude + R"(
public void Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    mut Holder h = Holder(Point(3, 4));
    h.Inner = pv;
}
)",
              "E0604");
    expectOne("buffer owner reassignment from view escapes",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    b = v;
}
)",
              "E0604");
    expectOne("normal buffer local initializer from view",
              prelude + "public void Main() { mut buffer b = Buffer.New(8); in buffer v = b; buffer c = v; }",
              "E0608");
    expectOne("normal struct local initializer from view",
              prelude + "public void Main() { Point p = Point(1, 2); in Point pv = p; Point q = pv; }",
              "E0608");
    expectOne("by-value buffer argument from view",
              prelude + "public void Main() { mut buffer b = Buffer.New(8); in buffer v = b; ConsumeBuffer(v); }",
              "E0608");
    expectOne("by-value struct argument from view",
              prelude + "public void Main() { Point p = Point(1, 2); in Point pv = p; ConsumePoint(pv); }",
              "E0608");
    expectOne("generic by-value argument from view",
              prelude + "public void Main() { Point p = Point(1, 2); in Point pv = p; Point q = ConsumeGeneric(pv); }",
              "E0608");
    expectOne("constructor field argument from view",
              prelude + "public void Main() { Point p = Point(1, 2); in Point pv = p; Holder h = Holder(pv); }",
              "E0608");
    expectOne("enum payload constructor argument from view",
              prelude + "public void Main() { Point p = Point(1, 2); in Point pv = p; Maybe m = Maybe.Some(pv); }",
              "E0608");
    expectOne("native extern argument from view",
              prelude + R"(
extern("libc.so.6", "msvcrt.dll") void Native(in buffer b);
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    unsafe { Native(v); }
    return 0;
}
)",
              "E0608");
    expectOne("match expression value arm from view",
              prelude + R"(
public i32 Main() {
    Side s = Side.Left;
    Point p = Point(1, 2);
    in Point pv = p;
    Point r = match (s) { Side.Left => pv, else => p };
    return r.X;
}
)",
              "E0608");
    expectOne("buffer match expression value arm from view",
              prelude + R"(
public void Main() {
    Side s = Side.Left;
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    buffer r = match (s) { else => v };
}
)",
              "E0608");
}

void testControlFlowAndMovedPriority() {
    expectCode("owner drop in branch with live view",
               prelude + R"(
private void Bad(mut buffer b, bool p) {
    in buffer v = b;
    if (p) { drop b; }
    i32 n = Buffer.Length(v);
}
public void Main() {}
)",
               "E0603");
    expectOne("owner reassignment in branch with live view",
              prelude + R"(
private void Bad(mut buffer b, bool p) {
    in buffer v = b;
    if (p) { b = Buffer.New(8); }
    i32 n = Buffer.Length(v);
}
public void Main() {}
)",
              "E0603");
    expectCode("owner move with live view",
               prelude + R"(
private void Bad(buffer b, bool p) {
    in buffer v = b;
    Sink(b);
    i32 n = Buffer.Length(v);
}
public void Main() {}
)",
               "E0603");
    expectOne("owner reassignment with live view",
              prelude + R"(
private void Bad(mut buffer b) {
    in buffer v = b;
    b = Buffer.New(8);
    i32 n = Buffer.Length(v);
}
public void Main() {}
)",
              "E0603");
    expectOne("struct owner reassignment with live view",
              prelude + R"(
private void Bad(mut Point p) {
    in Point pv = p;
    p = Point(3, 4);
    i32 n = pv.X;
}
public void Main() {}
)",
              "E0603");
    expectOne("borrowed struct parameter reassignment with live shared view",
              prelude + R"(
private void Bad(ref Point p) {
    in Point pv = p;
    p = Point(3, 4);
    i32 n = pv.X;
}
public void Main() {}
)",
              "E0603");
    expectOne("borrowed struct parameter reassignment with live ref view",
              prelude + R"(
private void Bad(ref Point p) {
    ref Point pv = p;
    p = Point(3, 4);
    i32 n = pv.X;
}
public void Main() {}
)",
              "E0603");
    expectClean("borrowed struct parameter reassignment after view last use",
                prelude + R"(
private i32 Good(ref Point p) {
    ref Point pv = p;
    i32 x = pv.X;
    p = Point(3, 4);
    return x + p.X;
}
public void Main() {}
)");
    expectClean("declaration-only loan does not block drop",
                prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    drop b;
}
)");
    expectOne("view declaration on definitely moved owner",
              prelude + R"(
public void Main() {
    buffer b = Buffer.New(8);
    drop b;
    in buffer v = b;
}
)",
              "E0373");
    expectOne("view declaration on maybe moved owner",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    bool p = false;
    if (p) { drop b; }
    in buffer v = b;
}
)",
              "E0600");
    expectCode("owner operation takes moved priority over live loan",
               prelude + R"(
private void Bad(mut buffer b, bool p) {
    in buffer v = b;
    if (p) { drop b; }
    drop b;
    i32 n = Buffer.Length(v);
}
public void Main() {}
)",
               "E0600");
    expectCode("view use after owner move is rejected",
               prelude + R"(
public i32 Main() {
    buffer b = Buffer.New(8);
    in buffer v = b;
    drop b;
    i32 n = Buffer.Length(v);
    return n;
}
)",
               "E0373");
    expectOne("loop backedge keeps view live at owner mutation",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    mut bool go = false;
    while (go) {
        i32 x = pv.X;
        p.X = 3;
    }
    return pv.X;
}
)",
              "E0605");
    expectOne("shared view vs ref view through calls",
              prelude + R"(
private void Bad(mut buffer b) {
    in buffer v = b;
    Buffer.Write32(b, 0, 1);
    i32 n = Buffer.Length(v);
}
public void Main() {}
)",
              "E0605");
}

void testMatchGuardViews() {
    expectClean("guard view read releases loan before owner reuse", prelude + R"(
private i32 GuardRelease() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Side s = Side.Left;
    i32 r = match (s) {
        Side.Left if Buffer.Length(in v) > 0 => 1,
        else => 0,
    };
    b = Buffer.New(4);
    return r + Buffer.Length(in b);
}
public i32 Main() => GuardRelease();
)");
    expectClean("guard view last use allows owner mutation in arm body", prelude + R"(
private i32 GuardArmMutation() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Side s = Side.Left;
    mut i32 r = 0;
    match (s) {
        Side.Left if Buffer.Length(in v) > 0 => {
            b[0] = 7;
            r = b[0];
        }
        else => {}
    }
    return r;
}
public i32 Main() => GuardArmMutation();
)");
    expectClean("guard arm local view ends with arm scope", prelude + R"(
private i32 GuardArmView() {
    mut Point p = Point(1, 2);
    Side s = Side.Left;
    mut i32 r = 0;
    match (s) {
        Side.Left if p.X > 0 => {
            in Point pv = p;
            r = pv.X + pv.Y;
        }
        else => {}
    }
    p.X = 9;
    return r + p.X;
}
public i32 Main() => GuardArmView();
)");
    expectOne("owner mutation after guard view use conflicts", prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Side s = Side.Left;
    i32 r = match (s) {
        Side.Left if Buffer.Length(in v) > 0 => 1,
        else => 0,
    };
    b[0] = 1;
    return r + Buffer.Length(in v);
}
)", "E0605");
    expectOne("mutating call in guard conflicts with live view", prelude + R"(
private bool Bump(ref buffer b) { b[0] = b[0] + 1; return true; }
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Side s = Side.Left;
    i32 r = match (s) {
        Side.Left if Bump(b) => 1,
        else => 0,
    };
    return r + Buffer.Length(in v);
}
)", "E0605");
    expectCode("owner move in guard while borrowed by live view", prelude + R"(
private bool Take(buffer b) => Buffer.Length(b) > 0;
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Side s = Side.Left;
    i32 r = match (s) {
        Side.Left if Take(b) => 1,
        else => 0,
    };
    return r + Buffer.Length(in v);
}
)", "E0603");
    expectOne("guard owned struct use from view", prelude + R"(
private bool CheckOwned(Point p) => p.X > 0;
public i32 Main() {
    Point p = Point(1, 2);
    in Point pv = p;
    Side s = Side.Left;
    return match (s) {
        Side.Left if CheckOwned(pv) => 1,
        else => 0,
    };
}
)", "E0608");
    expectOne("guard owned buffer use from view", prelude + R"(
private bool CheckBuffer(buffer b) => Buffer.Length(b) > 0;
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Side s = Side.Left;
    return match (s) {
        Side.Left if CheckBuffer(v) => 1,
        else => 0,
    };
}
)", "E0608");
    expectOne("guard ref borrow of shared view", prelude + R"(
private bool BumpShared(ref buffer b) { b[0] = b[0] + 1; return true; }
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    Side s = Side.Left;
    i32 r = match (s) {
        Side.Left if BumpShared(v) => 1,
        else => 0,
    };
    return r + Buffer.Length(in v);
}
)", "E0362");
}

void testViewAliases() {
    const std::string source = R"(
using std;
public struct Point {
    public i32 X;
    public i32 Y;
}
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer bv = b;
    in buffer ba = bv;
    in buffer ba2 = ba;
    ref buffer br = b;
    ref buffer bra = br;
    in buffer brc = bra;
    mut Point p = Point(1, 2);
    in Point pv = p;
    in Point pa = pv;
    in Point pa2 = pa;
    ref Point pr = p;
    ref Point pra = pr;
    in Point prc = pra;
    mut [i32; 2] data = [1, 2];
    in [i32; 2] av = data;
    in [i32; 2] aa = av;
    in [i32; 2] aaa = aa;
    ref [i32; 2] ar = data;
    ref [i32; 2] ara = ar;
    in [i32; 2] arc = ara;
}
)";
    Diagnostics diags;
    analyzeInspect(source, diags, [&](Sema& sema, const Program& program) {
        check(!diags.hasErrors(), "view alias resolution source analyzes cleanly");
        const Function* fn = findFree(program, "Main");
        check(fn != nullptr, "view alias resolution Main present");
        if (!fn) return;
        const Stmt* bv = findViewDecl(*fn, "bv");
        const Stmt* pv = findViewDecl(*fn, "pv");
        const Stmt* av = findViewDecl(*fn, "av");
        const int bSlot = bv && bv->expr ? bv->expr->symbol : -2;
        const int pSlot = pv && pv->expr ? pv->expr->symbol : -2;
        const int aSlot = av && av->expr ? av->expr->symbol : -2;
        auto checkAlias = [&](const std::string& name, int ownerSlot, Mode mode) {
            const Stmt* decl = findViewDecl(*fn, name);
            check(decl != nullptr, "view alias '" + name + "' declaration present");
            if (!decl) return;
            auto it = sema.viewSlots_.find(decl->localSlot);
            check(it != sema.viewSlots_.end(), "view alias '" + name + "' has view table entry");
            if (it == sema.viewSlots_.end()) return;
            check(it->second.valid, "view alias '" + name + "' is valid");
            check(it->second.slot == decl->localSlot, "view alias '" + name + "' keeps one slot");
            check(it->second.ownerSlot == ownerSlot,
                  "view alias '" + name + "' resolves canonical ownerSlot");
            check(it->second.mode == mode, "view alias '" + name + "' has expected mode");
            check(decl->mode == mode && decl->isMut == (mode == Mode::Ref),
                  "view alias '" + name + "' AST mode/isMutable matches");
        };
        for (const char* name : {"bv", "ba", "ba2"}) {
            checkAlias(name, bSlot, Mode::In);
        }
        checkAlias("br", bSlot, Mode::Ref);
        checkAlias("bra", bSlot, Mode::Ref);
        checkAlias("brc", bSlot, Mode::In);
        for (const char* name : {"pv", "pa", "pa2", "prc"}) {
            checkAlias(name, pSlot, Mode::In);
        }
        checkAlias("pr", pSlot, Mode::Ref);
        checkAlias("pra", pSlot, Mode::Ref);
        for (const char* name : {"av", "aa", "aaa", "arc"}) {
            checkAlias(name, aSlot, Mode::In);
        }
        checkAlias("ar", aSlot, Mode::Ref);
        checkAlias("ara", aSlot, Mode::Ref);
        const Stmt* ba = findViewDecl(*fn, "ba");
        const Stmt* aaa = findViewDecl(*fn, "aaa");
        const Stmt* aa = findViewDecl(*fn, "aa");
        const Stmt* ara = findViewDecl(*fn, "ara");
        const Stmt* ar = findViewDecl(*fn, "ar");
        check(ba && ba->expr && bv && ba->expr->symbol == bv->localSlot,
              "alias initializer references immediate source view slot");
        check(aaa && aaa->expr && aa && aaa->expr->symbol == aa->localSlot,
              "chained alias initializer references immediate source view slot");
        check(ara && ara->expr && ar && ara->expr->symbol == ar->localSlot,
              "ref array alias initializer references immediate source view slot");
        check(sema.viewSlots_.size() == 18, "all view aliases occupy distinct view table slots");
        check(fn->localCount == 21, "each view alias allocates exactly one local slot");
    });

    Diagnostics badDiags;
    const std::string badSource = R"(
using std;
public struct Point {
    public i32 X;
    public i32 Y;
}
public struct Holder {
    public Point Inner;
}
public void Main() {
    Point p = Point(1, 2);
    Holder h = Holder(p);
    in Point bad = h;
    in Point badAlias = bad;
    ref Point badRef = bad;
}
)";
    analyzeInspect(badSource, badDiags, [&](Sema& sema, const Program& program) {
        const Function* fn = findFree(program, "Main");
        check(fn != nullptr, "invalid alias source Main present");
        if (!fn) return;
        const Stmt* bad = findViewDecl(*fn, "bad");
        const Stmt* badAlias = findViewDecl(*fn, "badAlias");
        const Stmt* badRef = findViewDecl(*fn, "badRef");
        auto infoFor = [&](const Stmt* decl) -> const Sema::ViewInfo* {
            if (!decl) return nullptr;
            auto it = sema.viewSlots_.find(decl->localSlot);
            return it == sema.viewSlots_.end() ? nullptr : &it->second;
        };
        const Sema::ViewInfo* badInfo = infoFor(bad);
        const Sema::ViewInfo* aliasInfo = infoFor(badAlias);
        const Sema::ViewInfo* refInfo = infoFor(badRef);
        check(badInfo && !badInfo->valid, "invalid source view is marked invalid");
        check(aliasInfo && !aliasInfo->valid && aliasInfo->ownerSlot == -1,
              "alias of invalid source is invalid with ownerSlot -1");
        check(refInfo && !refInfo->valid && refInfo->ownerSlot == -1,
              "ref alias of invalid source is invalid with ownerSlot -1");
        check(sema.viewSlots_.size() == 3, "invalid aliases still allocate one view entry each");
    });
    check(badDiags.errorCount() == 2 && hasCode(badDiags, "E0310") && hasCode(badDiags, "E0362"),
          "invalid alias source reports only independent E0310/E0362 without cascades");
}

void testViewAliasDiagnostics() {
    expectOne("alias type mismatch from view",
              prelude + R"(
public void Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    in Holder hv = pv;
}
)",
              "E0310");
    expectOne("ref alias from in view",
              prelude + R"(
public void Main() {
    mut Point p = Point(1, 2);
    in Point pv = p;
    ref Point pr = pv;
}
)",
              "E0362");
    expectOne("alias reassign view binding",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    mut buffer c = Buffer.New(4);
    in buffer v = b;
    in buffer w = v;
    w = c;
}
)",
              "E0602");
    expectOne("alias drop view binding",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    in buffer w = v;
    drop w;
}
)",
              "E0601");
    expectOne("alias escape return",
              prelude + R"(
private buffer EscapeAlias() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    in buffer w = v;
    return w;
}
public void Main() {}
)",
              "E0604");
    expectOne("owned buffer argument from alias",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    in buffer w = v;
    ConsumeBuffer(w);
}
)",
              "E0608");
    expectOne("owned struct argument from alias",
              prelude + R"(
public void Main() {
    Point p = Point(1, 2);
    in Point pv = p;
    in Point pw = pv;
    ConsumePoint(pw);
}
)",
              "E0608");
    expectOne("alias owner reassignment conflict",
              prelude + R"(
private void BadAliasReassign(mut buffer b) {
    in buffer v = b;
    in buffer w = v;
    b = Buffer.New(8);
    i32 n = Buffer.Length(in w);
}
public void Main() {}
)",
              "E0603");
    expectCode("alias owner drop conflict",
               prelude + R"(
private void BadAliasDrop(mut buffer b) {
    in buffer v = b;
    in buffer w = v;
    drop b;
    i32 n = Buffer.Length(in w);
}
public void Main() {}
)",
               "E0603");
    expectCode("alias owner move conflict",
               prelude + R"(
private void BadAliasMove(buffer b) {
    in buffer v = b;
    in buffer w = v;
    Sink(b);
    i32 n = Buffer.Length(in w);
}
public void Main() {}
)",
               "E0603");
    expectOne("alias owner mutation conflict",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point v = p;
    in Point w = v;
    p.X = 3;
    return w.X;
}
)",
              "E0605");
    expectOne("alias call borrow conflict",
              prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    in buffer w = v;
    Buffer.Write32(b, 0, 1);
    return Buffer.Length(in w);
}
)",
              "E0605");
    expectOne("shared alias conflicts with live ref source",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    ref Point r = p;
    in Point a = r;
    return r.X + a.X;
}
)",
              "E0605");
    expectOne("ref alias conflicts with live ref source",
              prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    ref Point r = p;
    ref Point s = r;
    return r.X + s.X;
}
)",
              "E0605");
    expectOne("alias call conflict with owner in one call",
              prelude + R"(
public void Main() {
    mut buffer b = Buffer.New(8);
    ref buffer r = b;
    ref buffer r2 = r;
    F(ref r2, in b);
}
)",
              "E0363");

    {
        Diagnostics moved;
        analyze(prelude + R"(
public void Main() {
    buffer b = Buffer.New(8);
    in buffer v = b;
    drop b;
    in buffer w = v;
}
)",
                moved);
        check(moved.errorCount() == 2 && hasCode(moved, "E0373") && hasCode(moved, "E0603") &&
                  !hasCode(moved, "E0605"),
              "moved owner alias source reports E0373 priority without E0605");
    }
    {
        Diagnostics maybe;
        analyze(prelude + R"(
public void Main() {
    buffer b = Buffer.New(8);
    in buffer v = b;
    bool go = false;
    if (go) { drop b; }
    in buffer w = v;
}
)",
                maybe);
        check(maybe.errorCount() == 2 && hasCode(maybe, "E0600") && hasCode(maybe, "E0603") &&
                  !hasCode(maybe, "E0605"),
              "maybe-moved owner alias source reports E0600 priority without E0605");
    }
}

void testViewAliasLiveness() {
    expectClean("shared aliases may overlap declaration", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point v = p;
    in Point w = v;
    return v.X + w.X;
}
)");
    expectClean("in alias allowed from dead ref source", prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    ref buffer r = b;
    in buffer a = r;
    i32 n = Buffer.Length(in a);
    drop b;
    return n;
}
)");
    expectClean("ref alias allowed from dead ref source", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    ref Point r = p;
    ref Point r2 = r;
    r2.X = 9;
    i32 x = r2.X;
    p.Y = 5;
    return x + p.X + p.Y;
}
)");
    expectOne("source use at alias creation extends loan to declaration", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point v = p;
    p.X = 3;
    in Point w = v;
    return w.X;
}
)",
              "E0605");
    expectClean("alias last use frees owner mutation", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point v = p;
    in Point w = v;
    i32 x = w.X;
    p.X = 9;
    return x + p.X;
}
)");
    expectClean("alias last use frees owner move", prelude + R"(
public void Main() {
    buffer b = Buffer.New(8);
    in buffer v = b;
    in buffer w = v;
    i32 n = Buffer.Length(in w);
    Sink(b);
}
)");
    expectClean("alias last use frees owner drop and reassignment", prelude + R"(
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    in buffer w = v;
    i32 n = Buffer.Length(in w);
    drop b;
    b = Buffer.New(n + 4);
    return Buffer.Length(in b);
}
)");
    expectClean("branch alias last uses allow owner drop", prelude + R"(
private void BranchAlias(mut buffer b, bool p) {
    in buffer v = b;
    in buffer w = v;
    if (p) {
        i32 n = Buffer.Length(in w);
        drop b;
    } else {
        i32 m = Buffer.Length(in w);
        drop b;
    }
}
public void Main() {}
)");
    expectOne("branch owner mutation conflicts with live alias", prelude + R"(
private i32 BranchAliasMutation(mut Point p, bool go) {
    in Point v = p;
    in Point w = v;
    if (go) { p.X = 3; }
    return w.X;
}
public void Main() {}
)",
              "E0605");
    expectClean("loop local alias releases owner between iterations", prelude + R"(
private void LoopAlias(mut buffer b, bool go) {
    while (go) {
        in buffer v = b;
        in buffer w = v;
        i32 n = Buffer.Length(in w);
        b[0] = 1;
    }
}
public void Main() {}
)");
    expectOne("loop backedge keeps alias live at owner mutation", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    in Point v = p;
    in Point w = v;
    mut bool go = false;
    while (go) {
        i32 x = w.X;
        p.X = 3;
    }
    return w.X;
}
)",
              "E0605");
    expectClean("guard reads through alias release loan for owner mutation", prelude + R"(
private i32 GuardAlias() {
    mut buffer b = Buffer.New(8);
    b[0] = 5;
    in buffer v = b;
    in buffer w = v;
    Side s = Side.Left;
    i32 r = match (s) {
        Side.Left if Buffer.Length(in w) > 0 => Buffer.ReadByte(in w, 0),
        else => 0,
    };
    b[0] = 9;
    return r + b[0];
}
public i32 Main() => GuardAlias();
)");
}

void testSlotCountAndAst() {
    Diagnostics diags;
    const std::string source = R"(
using std;
public struct Big {
    public i64 X;
    public i64 Y;
}
public i32 Main() {
    mut Big b = Big(1, 2);
    in Big bv = b;
    return bv.X > 0 ? 1 : 0;
}
)";
    Program program = analyze(source, diags);
    check(!diags.hasErrors(), "struct view slot count source should analyze cleanly");
    if (diags.hasErrors()) {
        for (const auto& d : diags.items()) std::cerr << "  " << d.code << ": " << d.message << '\n';
        return;
    }
    const Function* mainFn = findFree(program, "Main");
    check(mainFn != nullptr, "struct view Main present");
    if (!mainFn) return;
    const Stmt* bv = findViewDecl(*mainFn, "bv");
    check(bv != nullptr, "struct view declaration present");
    if (bv) {
        check(bv->declaredType.kind == Type::Kind::Struct && bv->declaredType.structId >= 0,
              "struct view declared type resolved");
        check(bv->expr && bv->expr->kind == Expr::Kind::Var && bv->expr->symbol == 0,
              "struct view initializer resolves owner slot");
        check(bv->localSlot == 2, "struct view reserves one slot after two-slot aggregate");
    }
    check(mainFn->localCount == 3, "struct view adds exactly one frame slot");

    Diagnostics bufferDiags;
    const std::string bufferSource = R"(
using std;
public i32 Main() {
    mut buffer b = Buffer.New(8);
    in buffer v = b;
    return Buffer.Length(v);
}
)";
    Program bufferProgram = analyze(bufferSource, bufferDiags);
    check(!bufferDiags.hasErrors(), "buffer view slot count source should analyze cleanly");
    if (!bufferDiags.hasErrors()) {
        const Function* fn = findFree(bufferProgram, "Main");
        const Stmt* v = fn ? findViewDecl(*fn, "v") : nullptr;
        check(fn && v && v->localSlot == 1 && fn->localCount == 2,
              "buffer view adds exactly one frame slot");
    }
}

void testMiscClean() {
    const std::string source = R"(
using std;
public struct P {
    public i32 X;
    public i32 Y;
}
private i32 Sum(in P p) {
    in P pv = p;
    return pv.X + pv.Y;
}
public i32 Main() {
    mut P p = P(1, 2);
    in P pv = p;
    i32 a = pv.X;
    ref P pm = p;
    pm.X = 9;
    i32 b = Sum(pm);
    i32 c = p.X;
    return a + b + c;
}
)";
    expectClean("basic struct and ref view flow", source);
}

} // namespace

int main() {
    testParser();
    testParserMutCombinations();
    testCleanLoansAndAccess();
    testViewDeclValidation();
    testMutationAndViewBindingDiagnostics();
    testConflicts();
    testCallsAndReborrow();
    testEscapesAndOwnedUses();
    testControlFlowAndMovedPriority();
    testMatchGuardViews();
    testViewAliases();
    testViewAliasDiagnostics();
    testViewAliasLiveness();
    testSlotCountAndAst();
    testMiscClean();
    if (failures != 0) {
        std::cerr << failures << " view unit check(s) failed\n";
        return 1;
    }
    return 0;
}
