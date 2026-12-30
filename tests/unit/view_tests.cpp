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

const Function* findMethod(const Program& program, std::string_view owner, std::string_view name) {
    for (const auto& fn : program.functions) {
        if (fn && fn->isMethod && fn->ownerName == owner && fn->name == name) return fn.get();
    }
    return nullptr;
}

const Expr* memberRootVar(const Expr* expr) {
    while (expr && expr->kind == Expr::Kind::Member) expr = expr->a.get();
    return expr && expr->kind == Expr::Kind::Var ? expr : nullptr;
}

const Expr* chainRootVar(const Expr* expr) {
    while (expr && (expr->kind == Expr::Kind::Member || expr->kind == Expr::Kind::Index)) {
        expr = expr->a.get();
    }
    return expr && expr->kind == Expr::Kind::Var ? expr : nullptr;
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
public struct Deep {
    public i32 Value;
}
public struct Nest {
    public Holder H;
    public Deep D;
}
public struct Cell {
    public i32 Tag;
    public buffer Data;
}
public struct MoveHolder {
    public Point Inner;
    public buffer Data;
}
public enum Maybe {
    Some(Point),
    None
}
public enum Side {
    Left,
    Right
}
public struct Flagged {
    public bool On;
    public Side Kind;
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
    expectClean("field initializer accepted",
                head + "Point p = Point(1, 2); Holder h = Holder(p); in Point pv = h.Inner; i32 x = pv.X; }");
    expectOne("scalar field initializer reports unsupported declared type",
              head + "Point p = Point(1, 2); in i32 x = p.X; }", "E0606");
    expectOne("deferred index initializer",
              head + "buffer data = Buffer.New(8); in i32 x = data[0]; }", "E0609");
    expectOne("deferred buffer index initializer",
              head + "buffer data = Buffer.New(8); in buffer view = data[0]; }", "E0609");
    expectOne("deferred string view",
              "using std; public void Main() { str name = \"hi\"; in str sv = name; }", "E0609");
    expectClean("concrete generic struct shared view",
                "using std; public struct Box<T> { public T Value; } "
                "public i32 Main() { mut Box<i32> bx = Box::<i32>(1); "
                "in Box<i32> bv = bx; i32 x = bv.Value; "
                "ref Box<i32> br = bx; br.Value = 2; return x + bx.Value; }");
    expectClean("concrete generic struct immutable ref view",
                "using std; public struct Box<T> { public T Value; } "
                "public void Main() { Box<i32> bx = Box::<i32>(1); in Box<i32> bv = bx; "
                "in Box<i32> ba = bv; i32 x = ba.Value; }");
    expectClean("concrete transitively generic struct view",
                "using std; public struct Box<T> { public T Value; } "
                "public struct Wrap { public Box<i32> Inner; } "
                "public i32 Main() { mut Box<i32> bx = Box::<i32>(1); mut Wrap w = Wrap(bx); "
                "in Wrap wv = w; i32 a = wv.Inner.Value; "
                "in Box<i32> wf = w.Inner; i32 b = wf.Value; "
                "ref Box<i32> wr = w.Inner; wr.Value = 3; return a + b + w.Inner.Value; }");
    expectClean("concrete transitively generic ref view",
                "using std; public struct Box<T> { public T Value; } "
                "public struct Wrap { public Box<i32> Inner; } "
                "public void Main() { mut Box<i32> bx = Box::<i32>(1); mut Wrap w = Wrap(bx); "
                "ref Wrap wv = w; ref Box<i32> wf = wv.Inner; wf.Value = 3; }");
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
    expectClean("in and ref this views in generic struct method clone",
                "using std; public struct Box<T> { public T Value; "
                "public i32 ReadThis() { in Box<T> p = this; return p.Value as i32; } "
                "public mut void AddThis() { ref Box<T> p = this; p.Value = p.Value + 1; } } "
                "public i32 Main() { mut Box<i32> b = Box::<i32>(1); "
                "i32 x = b.ReadThis(); b.AddThis(); return x + b.Value; }");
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

void testFieldViewSlots() {
    const std::string source = R"(
using std;
public struct Deep {
    public i32 Value;
}
public struct Inner {
    public Deep Deep;
}
public struct Holder {
    public Inner Inner;
}
public i32 Main() {
    mut Holder h = Holder(Inner(Deep(5)));
    ref Deep rd = h.Inner.Deep;
    rd.Value = 7;
    ref Deep rda = rd;
    rda.Value = 8;
    in Inner iv = h.Inner;
    in Deep dv = h.Inner.Deep;
    in Holder hv = h;
    in Inner hvi = hv.Inner;
    in Holder ha = h;
    in Inner hvi2 = ha.Inner;
    return iv.Deep.Value + dv.Value + hvi.Deep.Value + hvi2.Deep.Value;
}
)";
    Diagnostics diags;
    analyzeInspect(source, diags, [&](Sema& sema, const Program& program) {
        check(!diags.hasErrors(), "field view slot source analyzes cleanly");
        if (diags.hasErrors()) {
            for (const auto& d : diags.items()) {
                std::cerr << "  " << d.code << ": " << d.message << '\n';
            }
        }
        const Function* mainFn = findFree(program, "Main");
        check(mainFn != nullptr, "field view slot Main present");
        if (!mainFn) return;
        const Stmt* rd = findViewDecl(*mainFn, "rd");
        const Stmt* rda = findViewDecl(*mainFn, "rda");
        const Stmt* iv = findViewDecl(*mainFn, "iv");
        const Stmt* dv = findViewDecl(*mainFn, "dv");
        const Stmt* hv = findViewDecl(*mainFn, "hv");
        const Stmt* hvi = findViewDecl(*mainFn, "hvi");
        const Stmt* ha = findViewDecl(*mainFn, "ha");
        const Stmt* hvi2 = findViewDecl(*mainFn, "hvi2");
        check(rd && rda && iv && dv && hv && hvi && ha && hvi2,
              "field view declarations present");
        const Expr* hRoot = iv ? memberRootVar(iv->expr.get()) : nullptr;
        check(hRoot != nullptr && hRoot->symbol == 0, "h.Inner roots at owner local slot 0");
        if (!hRoot) return;
        const int hSlot = hRoot->symbol;
        auto checkFieldView = [&](const Stmt* decl, const char* name, Mode mode) {
            check(decl != nullptr, std::string("field view '") + name + "' declaration present");
            if (!decl) return;
            auto it = sema.viewSlots_.find(decl->localSlot);
            check(it != sema.viewSlots_.end(),
                  std::string("field view '") + name + "' has view table entry");
            if (it == sema.viewSlots_.end()) return;
            check(it->second.valid, std::string("field view '") + name + "' is valid");
            check(it->second.slot == decl->localSlot,
                  std::string("field view '") + name + "' keeps one slot");
            check(it->second.ownerSlot == hSlot,
                  std::string("field view '") + name + "' resolves canonical ownerSlot");
            check(it->second.mode == mode,
                  std::string("field view '") + name + "' has expected mode");
            check(decl->mode == mode && decl->isMut == (mode == Mode::Ref),
                  std::string("field view '") + name + "' AST mode/isMutable matches");
        };
        checkFieldView(rd, "rd", Mode::Ref);
        checkFieldView(rda, "rda", Mode::Ref);
        checkFieldView(iv, "iv", Mode::In);
        checkFieldView(dv, "dv", Mode::In);
        checkFieldView(hv, "hv", Mode::In);
        checkFieldView(hvi, "hvi", Mode::In);
        checkFieldView(ha, "ha", Mode::In);
        checkFieldView(hvi2, "hvi2", Mode::In);
        if (hvi) {
            const Expr* sourceRoot = memberRootVar(hvi->expr.get());
            check(sourceRoot && sourceRoot->name == "hv",
                  "hv.Inner keeps source view as initializer root");
            check(sourceRoot && sourceRoot->symbol != hSlot,
                  "hv.Inner canonical owner differs from source view slot");
        }
        if (hvi2) {
            const Expr* sourceRoot = memberRootVar(hvi2->expr.get());
            check(sourceRoot && sourceRoot->name == "ha",
                  "field-of-alias keeps alias as initializer root");
        }
        if (rd && rda && iv && dv && hv && hvi && ha && hvi2) {
            std::unordered_set<int> slots;
            for (const Stmt* decl : {rd, rda, iv, dv, hv, hvi, ha, hvi2}) {
                slots.insert(decl->localSlot);
            }
            check(slots.size() == 8, "each Main field view allocates a distinct slot");
            check(mainFn->localCount == 9, "each field view adds exactly one local slot");
            check(sema.viewSlots_.size() == 8, "field views occupy one view table entry each");
        }
    });

    const std::string thisSource = R"(
using std;
public void Main() {}
public struct Point {
    public i32 X;
    public i32 Y;
}
public struct Holder {
    public Point Inner;
    public i32 Read() {
        in Point rv = this.Inner;
        return rv.X;
    }
    public mut void Both() {
        in Point iv = Inner;
        i32 x = iv.X;
        ref Point rv = this.Inner;
        rv.X = x;
    }
}
)";
    Diagnostics thisDiags;
    analyzeInspect(thisSource, thisDiags, [&](Sema& sema, const Program& program) {
        check(!thisDiags.hasErrors(), "this field view source analyzes cleanly");
        if (thisDiags.hasErrors()) {
            for (const auto& d : thisDiags.items()) {
                std::cerr << "  " << d.code << ": " << d.message << '\n';
            }
        }
        const Function* readFn = findMethod(program, "Holder", "Read");
        const Function* bothFn = findMethod(program, "Holder", "Both");
        check(readFn != nullptr && bothFn != nullptr, "this field view methods present");
        if (readFn) {
            const Stmt* rv = findViewDecl(*readFn, "rv");
            check(rv != nullptr, "read-only this.Inner view present");
            const Expr* root = rv ? memberRootVar(rv->expr.get()) : nullptr;
            check(root && root->name == "this", "read-only this.Inner roots at this");
        }
        if (!bothFn) return;
        const Stmt* iv = findViewDecl(*bothFn, "iv");
        const Stmt* rv = findViewDecl(*bothFn, "rv");
        check(iv && rv, "mut this.Inner views present");
        if (!iv || !rv) return;
        const Expr* ivRoot = memberRootVar(iv->expr.get());
        const Expr* rvRoot = memberRootVar(rv->expr.get());
        check(iv->expr && iv->expr->kind == Expr::Kind::Member && ivRoot &&
                  ivRoot->name == "this",
              "implicit this field view rewrites to this.Inner");
        check(rv->expr && rv->expr->kind == Expr::Kind::Member && rvRoot &&
                  rvRoot->name == "this",
              "explicit this field view keeps this root");
        check(ivRoot && rvRoot && ivRoot->symbol == rvRoot->symbol,
              "both this field views root at the same receiver slot");
        auto checkThisView = [&](const Stmt* decl, const char* name, Mode mode,
                                 const Expr* root) {
            auto it = sema.viewSlots_.find(decl->localSlot);
            check(it != sema.viewSlots_.end(),
                  std::string("this field view '") + name + "' has view table entry");
            if (it == sema.viewSlots_.end()) return;
            check(it->second.valid, std::string("this field view '") + name + "' is valid");
            check(it->second.slot == decl->localSlot,
                  std::string("this field view '") + name + "' keeps one slot");
            check(root && it->second.ownerSlot == root->symbol,
                  std::string("this field view '") + name + "' roots at this slot");
            check(it->second.mode == mode,
                  std::string("this field view '") + name + "' has expected mode");
        };
        checkThisView(iv, "iv", Mode::In, ivRoot);
        checkThisView(rv, "rv", Mode::Ref, rvRoot);
        check(iv->localSlot != rv->localSlot, "this field views allocate distinct slots");
        check(bothFn->localCount == 4,
              "each this field view allocates exactly one local slot");
        check(sema.viewSlots_.size() == 2,
              "this field views occupy one view table entry each");
    });
}

void testFieldViewAcceptance() {
    expectClean("struct field view read write and nll owner mutation", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    in Point pv = h.Inner;
    i32 a = pv.X + pv.Y;
    ref Point pr = h.Inner;
    pr.X = 9;
    i32 b = pr.X;
    h.Inner.X = 12;
    return a + b + h.Inner.X;
}
)");
    expectClean("nested field views", prelude + R"(
public i32 Main() {
    mut Nest n = Nest(Holder(Point(1, 2)), Deep(5));
    in Point pv = n.H.Inner;
    i32 a = pv.X;
    in Deep dv = n.D;
    i32 b = dv.Value;
    ref Point rp = n.H.Inner;
    rp.Y = 7;
    i32 c = rp.Y;
    ref Deep rd = n.D;
    rd.Value = 8;
    i32 d = rd.Value;
    return a + b + c + d;
}
)");
    expectClean("this field views in read-only and mut methods", prelude + R"(
public struct FieldMethods {
    public Point Inner;
    public i32 Read() {
        in Point pv = this.Inner;
        return pv.X + pv.Y;
    }
    public i32 ReadImplicit() {
        in Point pv = Inner;
        return pv.X;
    }
    public mut void Bump() {
        ref Point pv = this.Inner;
        pv.X = pv.X + 1;
    }
    public mut void BumpImplicit() {
        ref Point pv = Inner;
        pv.Y = pv.Y + 1;
    }
}
public i32 Main() {
    mut Point p = Point(1, 2);
    mut FieldMethods fm = FieldMethods(p);
    fm.Bump();
    fm.BumpImplicit();
    return fm.Read() + fm.ReadImplicit();
}
)");
    expectClean("field views through source views and aliases", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    in Holder hv = h;
    in Point hvInner = hv.Inner;
    i32 a = hvInner.X;
    ref Holder rh = h;
    ref Point rhInner = rh.Inner;
    rhInner.X = 5;
    i32 b = rhInner.X;
    ref Holder rh2 = h;
    in Point inFromRef = rh2.Inner;
    i32 c = inFromRef.X;
    in Holder ha = h;
    in Point fieldOfAlias = ha.Inner;
    in Point aliasOfField = fieldOfAlias;
    i32 d = aliasOfField.X;
    return a + b + c + d;
}
)");
    expectClean("buffer field views through owner and immutable parameter", prelude + R"(
private i32 ReadCellData(in Cell cell) {
    in buffer v = cell.Data;
    return Buffer.Length(in v) + v[0];
}
public i32 Main() {
    mut Cell cell = Cell(1, Buffer.New(8));
    cell.Data[0] = 3;
    u64 ptr = Buffer.Pointer(in cell.Data);
    in buffer bv = cell.Data;
    if (Buffer.Pointer(in bv) != ptr) { return 1; }
    i32 n = ReadCellData(in cell);
    i32 len = Buffer.Length(in bv);
    ref buffer rv = cell.Data;
    rv[1] = 9;
    i32 m = cell.Data[1];
    return n + len + m;
}
)");
    expectClean("field view nll block and loop liveness", prelude + R"(
private i32 LoopFieldView(mut Holder h, bool go) {
    in Point pv = h.Inner;
    mut i32 sum = 0;
    while (go) {
        sum += pv.X;
    }
    h.Inner.X = 9;
    return sum + h.Inner.X;
}
private i32 LoopFieldBody(mut Holder h, bool go) {
    mut i32 sum = 0;
    while (go) {
        ref Point pv = h.Inner;
        pv.X = pv.X + 1;
        sum += pv.X;
    }
    h.Inner.X = 3;
    return sum + h.Inner.X;
}
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    in Point pv = h.Inner;
    mut i32 x = 0;
    {
        x = pv.X;
    }
    h.Inner.X = 4;
    {
        ref Point inner = h.Inner;
        inner.X = 5;
    }
    h.Inner.X = 6;
    return x + h.Inner.X + LoopFieldView(h, false) + LoopFieldBody(h, false);
}
)");
}

void testFieldViewDiagnostics() {
    const std::string head = prelude + "public void Main() { ";
    expectOne("field view mismatch against field type",
              head + "Point p = Point(1, 2); Holder h = Holder(p); in Holder hv = h.Inner; }",
              "E0310");
    expectOne("nested field view mismatch uses final field type",
              head + "Point p = Point(1, 2); Nest n = Nest(Holder(p), Deep(3)); in Deep dv = n.H.Inner; }",
              "E0310");
    expectOne("nested leaf field view mismatch uses final field type",
              head + "Point p = Point(1, 2); Nest n = Nest(Holder(p), Deep(3)); in Point pv = n.D; }",
              "E0310");
    expectOne("scalar field view unsupported", head + "Point p = Point(1, 2); in i32 x = p.X; }", "E0606");
    expectOne("bool field view unsupported",
              head + "Flagged f = Flagged(false, Side.Left); in bool b = f.On; }", "E0606");
    expectOne("enum field view unsupported",
              head + "Flagged f = Flagged(false, Side.Left); in Side s = f.Kind; }", "E0606");
    expectOne("ref field view immutable local",
              head + "Point p = Point(1, 2); Holder h = Holder(p); ref Point pv = h.Inner; }", "E0362");
    expectOne("ref field view immutable borrowed parameter",
              prelude + "private void Bad(in Holder h) { ref Point pv = h.Inner; } public void Main() {}",
              "E0362");
    expectOne("ref field view from in view",
              head + "Point p = Point(1, 2); mut Holder h = Holder(p); in Holder hv = h; ref Point pv = hv.Inner; }",
              "E0362");
    expectOne("ref field view read-only this",
              prelude + "public struct BadThis { public Point Inner; public void Bad() { ref Point pv = this.Inner; } } public void Main() {}",
              "E0362");
    expectOne("field view call member root",
              prelude + "private Holder MakeHolder(Point p) => Holder(p); public void Main() { Point p = Point(1, 2); in Point pv = MakeHolder(p).Inner; }",
              "E0607");
    expectOne("field view constructor member root",
              head + "in Point pv = Holder(Point(1, 2)).Inner; }", "E0607");
    expectOne("field view conditional member root",
              head + "bool go = true; Point p = Point(1, 2); Holder a = Holder(p); Holder b = Holder(p); in Point pv = (go ? a : b).Inner; }",
              "E0607");
    expectClean("field view generic owner root", prelude + R"(
public struct GenericBox<T> { public Point Inner; }
public i32 Main() {
    mut Point p = Point(1, 2);
    mut GenericBox<i32> box = GenericBox::<i32>(p);
    in Point pv = box.Inner;
    i32 a = pv.X;
    ref Point pr = box.Inner;
    pr.Y = 4;
    return a + box.Inner.Y;
}
)");
    expectOne("field view generic field type mismatch", prelude + R"(
public struct GenBox<T> { public T Value; }
public struct WrapGen { public GenBox<i32> Item; }
public void Main() {
    GenBox<i32> b = GenBox::<i32>(1);
    WrapGen w = WrapGen(b);
    in Point pv = w.Item;
}
)",
              "E0310");
    expectClean("field view generic field type matching", prelude + R"(
public struct GenBox<T> { public T Value; }
public struct WrapGen { public GenBox<i32> Item; }
public i32 Main() {
    mut GenBox<i32> b = GenBox::<i32>(1);
    mut WrapGen w = WrapGen(b);
    in GenBox<i32> gv = w.Item;
    i32 a = gv.Value;
    ref GenBox<i32> gr = w.Item;
    gr.Value = 2;
    return a + w.Item.Value;
}
)");
    expectClean("field view index chain",
                head + "Point p = Point(1, 2); [Holder; 1] rows = [Holder(p)]; in Point pv = rows[0].Inner; i32 x = pv.X; }");
    expectOne("array field scalar index unsupported",
              "using std; public struct Row { public [i32; 2] Items; } public void Main() { Row row = Row([1, 2]); in i32 x = row.Items[0]; }",
              "E0606");
    expectOne("str field view deferred",
              prelude + "public struct Named { public str Name; } public void Main() { Named n = Named(\"hi\"); in str sv = n.Name; }",
              "E0609");
    expectOne("field view captured root", prelude + R"(
public delegate i32 FieldDelegate(i32 x);
public i32 Main() {
    Point p = Point(1, 2);
    Holder h = Holder(p);
    FieldDelegate f = (i32 x) => { in Point pv = h.Inner; return pv.X + x; };
    return f(1);
}
)",
              "E0712");
    expectOne("owner field mutation conflicts with field view", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    in Point pv = h.Inner;
    h.Inner.X = 3;
    return pv.X;
}
)",
              "E0605");
    expectOne("sibling field mutation conflicts with field view", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Nest n = Nest(Holder(p), Deep(3));
    in Point pv = n.H.Inner;
    n.D.Value = 4;
    return pv.X + n.D.Value;
}
)",
              "E0605");
    expectOne("call conflict with field view", prelude + R"(
private void TouchHolder(ref Holder h) { h.Inner.X = h.Inner.X + 1; }
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    in Point pv = h.Inner;
    TouchHolder(ref h);
    return pv.X;
}
)",
              "E0605");
    expectOne("live ref source conflicts with field view", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    ref Holder rh = h;
    in Point pv = rh.Inner;
    return rh.Inner.X + pv.X;
}
)",
              "E0605");
    expectCode("owner drop conflicts with struct field view", prelude + R"(
public void Main() {
    mut MoveHolder h = MoveHolder(Point(3, 4), Buffer.New(8));
    in Point pv = h.Inner;
    drop h;
    i32 x = pv.X;
}
)",
               "E0603");
    expectCode("owner drop conflicts with buffer field view", prelude + R"(
public void Main() {
    Cell cell = Cell(1, Buffer.New(8));
    in buffer v = cell.Data;
    drop cell;
    i32 n = Buffer.Length(in v);
}
)",
               "E0603");
    expectCode("owner move conflicts with struct field view", prelude + R"(
private void ConsumeMoveHolder(MoveHolder h) {}
public void Main() {
    MoveHolder h = MoveHolder(Point(3, 4), Buffer.New(8));
    in Point pv = h.Inner;
    ConsumeMoveHolder(h);
    i32 x = pv.X;
}
)",
               "E0603");
    expectCode("owner move conflicts with buffer field view", prelude + R"(
private void ConsumeCell(Cell c) {}
public void Main() {
    Cell cell = Cell(1, Buffer.New(8));
    in buffer v = cell.Data;
    ConsumeCell(cell);
    i32 n = Buffer.Length(in v);
}
)",
               "E0603");
    expectOne("owner reassignment conflicts with struct field view", prelude + R"(
public void Main() {
    mut MoveHolder h = MoveHolder(Point(3, 4), Buffer.New(8));
    in Point pv = h.Inner;
    h = MoveHolder(Point(5, 6), Buffer.New(4));
    i32 x = pv.X;
}
)",
              "E0603");
    expectOne("buffer field reassignment conflicts with buffer field view", prelude + R"(
public void Main() {
    mut Cell cell = Cell(1, Buffer.New(8));
    in buffer v = cell.Data;
    cell.Data = Buffer.New(4);
    i32 n = Buffer.Length(in v);
}
)",
              "E0603");
    expectOne("field view declaration on definitely moved owner", prelude + R"(
public void Main() {
    Cell cell = Cell(1, Buffer.New(8));
    drop cell;
    in buffer v = cell.Data;
}
)",
              "E0373");
    expectOne("struct field view declaration on definitely moved owner", prelude + R"(
public void Main() {
    MoveHolder h = MoveHolder(Point(3, 4), Buffer.New(8));
    drop h;
    in Point pv = h.Inner;
}
)",
              "E0373");
    expectOne("field view declaration on maybe moved owner", prelude + R"(
public void Main() {
    mut Cell cell = Cell(1, Buffer.New(8));
    bool go = false;
    if (go) { drop cell; }
    in buffer v = cell.Data;
}
)",
              "E0600");
    expectOne("struct field view declaration on maybe moved owner", prelude + R"(
public void Main() {
    mut MoveHolder h = MoveHolder(Point(3, 4), Buffer.New(8));
    bool go = false;
    if (go) { drop h; }
    in Point pv = h.Inner;
}
)",
              "E0600");
    expectOne("struct field view escape return", prelude + R"(
private Point EscapeField(Holder h) {
    in Point pv = h.Inner;
    return pv;
}
public void Main() {}
)",
              "E0604");
    expectOne("buffer field view escape return", prelude + R"(
private buffer EscapeBuffer(Cell cell) {
    in buffer v = cell.Data;
    return v;
}
public void Main() {}
)",
              "E0604");
    expectOne("field view owned struct use", prelude + R"(
public void Main() {
    Point p = Point(1, 2);
    Holder h = Holder(p);
    in Point pv = h.Inner;
    ConsumePoint(pv);
}
)",
              "E0608");
    expectOne("field view owned buffer use", prelude + R"(
public void Main() {
    Cell cell = Cell(1, Buffer.New(8));
    in buffer v = cell.Data;
    ConsumeBuffer(v);
}
)",
              "E0608");
    expectOne("alias of field view owned use", prelude + R"(
public void Main() {
    Point p = Point(1, 2);
    Holder h = Holder(p);
    in Point pv = h.Inner;
    in Point pa = pv;
    ConsumePoint(pa);
}
)",
              "E0608");
    expectOne("loop backedge keeps field view live at owner mutation", prelude + R"(
public i32 Main() {
    mut Point p = Point(1, 2);
    mut Holder h = Holder(p);
    in Point pv = h.Inner;
    mut bool go = false;
    while (go) {
        i32 x = pv.X;
        h.Inner.X = 3;
    }
    return pv.X;
}
)",
              "E0605");
}

void testGenericViewAcceptance() {
    expectClean("whole array views of concrete generic structs", R"(
using std;
public struct Box<T> { public T Value; }
public i32 Main() {
    mut [Box<i32>; 2] items = [Box::<i32>(1), Box::<i32>(2)];
    in [Box<i32>; 2] iv = items;
    i32 a = iv[0].Value;
    ref [Box<i32>; 2] rv = items;
    rv[1].Value = 5;
    return a + items[1].Value;
}
)");
    expectClean("generic struct array fields and field views", R"(
using std;
public struct GridBox<T> { public [T; 2] Items; }
public i32 Main() {
    mut GridBox<i32> g = GridBox::<i32>([1, 2]);
    in GridBox<i32> gv = g;
    in [i32; 2] iv = g.Items;
    i32 a = gv.Items[1] + iv[0];
    ref [i32; 2] rv = g.Items;
    rv[0] = 7;
    return a + g.Items[0];
}
)");
    expectClean("field view of generic array field with generic elements", R"(
using std;
public struct Box<T> { public T Value; }
public struct GridBox<T> { public [T; 2] Items; }
public i32 Main() {
    mut GridBox<Box<i32>> g = GridBox::<Box<i32>>([Box::<i32>(1), Box::<i32>(2)]);
    in [Box<i32>; 2] iv = g.Items;
    i32 a = iv[1].Value;
    ref [Box<i32>; 2] rv = g.Items;
    rv[0].Value = 5;
    return a + g.Items[0].Value;
}
)");
    expectClean("const generic struct array fields and this views", R"(
using std;
public struct Buf<const N: i32> {
    public [i32; N] Data;
    public i32 ReadData() { in [i32; N] dv = this.Data; return dv[1]; }
    public mut void BumpData() { ref [i32; N] dv = this.Data; dv[0] = dv[0] + 1; }
    public i32 ReadThis() { in Buf<N> pv = this; return pv.Data[0]; }
    public mut void BumpThis() { ref Buf<N> pv = this; pv.Data[0] = pv.Data[0] + 1; }
}
public i32 Main() {
    mut Buf<4> b = Buf::<4>([1, 2, 3, 4]);
    in Buf<4> bv = b;
    i32 a = bv.Data[0];
    in [i32; 4] iv = b.Data;
    i32 c = iv[2];
    ref [i32; 4] rv = b.Data;
    rv[1] = 6;
    i32 d = b.ReadData() + b.ReadThis();
    b.BumpData();
    b.BumpThis();
    return a + c + d + b.Data[1];
}
)");
    expectClean("view aliases of concrete generic structs and arrays", R"(
using std;
public struct Box<T> { public T Value; }
public i32 Main() {
    mut Box<i32> b = Box::<i32>(1);
    in Box<i32> v = b;
    in Box<i32> a1 = v;
    in Box<i32> a2 = a1;
    i32 x = a2.Value;
    ref Box<i32> r = b;
    ref Box<i32> ra = r;
    ra.Value = 4;
    mut [Box<i32>; 2] items = [Box::<i32>(1), Box::<i32>(2)];
    in [Box<i32>; 2] av = items;
    in [Box<i32>; 2] aa = av;
    i32 y = aa[1].Value;
    ref [Box<i32>; 2] ar = items;
    ref [Box<i32>; 2] ara = ar;
    ara[0].Value = 6;
    return x + y + b.Value + items[0].Value;
}
)");
    expectClean("generic function clone views with concrete generic struct argument", R"(
using std;
public struct Box<T> { public T Value; }
private i32 ReadGeneric<T>(in T value) {
    in T pv = value;
    return pv.Value;
}
private i32 BumpGeneric<T>(ref T value) {
    ref T pv = value;
    pv.Value = pv.Value + 1;
    return pv.Value;
}
public i32 Main() {
    mut Box<i32> b = Box::<i32>(1);
    i32 a = ReadGeneric(b);
    i32 c = BumpGeneric(ref b);
    return a + c + b.Value;
}
)");
    expectClean("generic buffer field views", R"(
using std;
public struct GCell<T> { public i32 Tag; public buffer Data; public T Value; }
public i32 Main() {
    mut GCell<i32> c = GCell::<i32>(1, Buffer.New(8), 2);
    in buffer iv = c.Data;
    i32 n = Buffer.Length(in iv);
    ref buffer rv = c.Data;
    rv[0] = 7;
    return n + c.Data[0];
}
)");
}

void testGenericViewDiagnostics() {
    const std::string head = R"(
using std;
public struct Box<T> { public T Value; }
public struct MoveBox<T> { public T Value; public buffer Data; }
public struct GCell<T> { public i32 Tag; public buffer Data; }
public struct GridBox<T> { public [T; 2] Items; }
public struct WrapGen { public Box<i32> Item; }
private void ConsumeMoveBox(MoveBox<i32> m) {}
private void ConsumeGCell(GCell<i32> c) {}
private void ConsumeBox(Box<i32> b) {}
private void ConsumeBuffer(buffer b) {}
)";
    expectCode("generic view owner drop conflict", head + R"(
public void Main() {
    MoveBox<i32> m = MoveBox::<i32>(1, Buffer.New(8));
    in MoveBox<i32> v = m;
    drop m;
    i32 x = v.Value;
}
)", "E0603");
    expectCode("generic buffer field view owner drop conflict", head + R"(
public void Main() {
    GCell<i32> c = GCell::<i32>(1, Buffer.New(8));
    in buffer v = c.Data;
    drop c;
    i32 n = Buffer.Length(in v);
}
)", "E0603");
    expectCode("generic view owner move conflict", head + R"(
public void Main() {
    MoveBox<i32> m = MoveBox::<i32>(1, Buffer.New(8));
    in MoveBox<i32> v = m;
    ConsumeMoveBox(m);
    i32 x = v.Value;
}
)", "E0603");
    expectCode("generic buffer field view owner move conflict", head + R"(
public void Main() {
    GCell<i32> c = GCell::<i32>(1, Buffer.New(8));
    in buffer v = c.Data;
    ConsumeGCell(c);
    i32 n = Buffer.Length(in v);
}
)", "E0603");
    expectOne("generic view owner reassignment conflict", head + R"(
public void Main() {
    mut Box<i32> b = Box::<i32>(1);
    in Box<i32> v = b;
    b = Box::<i32>(2);
    i32 x = v.Value;
}
)", "E0603");
    expectOne("generic buffer field view owner reassignment conflict", head + R"(
public void Main() {
    mut GCell<i32> c = GCell::<i32>(1, Buffer.New(8));
    in buffer v = c.Data;
    c = GCell::<i32>(2, Buffer.New(4));
    i32 n = Buffer.Length(in v);
}
)", "E0603");
    expectOne("generic buffer field reassignment conflict", head + R"(
public void Main() {
    mut GCell<i32> c = GCell::<i32>(1, Buffer.New(8));
    in buffer v = c.Data;
    c.Data = Buffer.New(4);
    i32 n = Buffer.Length(in v);
}
)", "E0603");
    expectOne("generic view owner field mutation conflict", head + R"(
public i32 Main() {
    mut Box<i32> b = Box::<i32>(1);
    in Box<i32> v = b;
    b.Value = 3;
    return v.Value;
}
)", "E0605");
    expectOne("generic array field view owner mutation conflict", head + R"(
public i32 Main() {
    mut GridBox<i32> g = GridBox::<i32>([1, 2]);
    in [i32; 2] v = g.Items;
    g.Items[0] = 3;
    return v[0];
}
)", "E0605");
    expectOne("generic view escape return", head + R"(
private Box<i32> Escape(Box<i32> b) {
    in Box<i32> v = b;
    return v;
}
public void Main() {}
)", "E0604");
    expectOne("generic field view escape return", head + R"(
private Box<i32> Escape(WrapGen w) {
    in Box<i32> v = w.Item;
    return v;
}
public void Main() {}
)", "E0604");
    expectOne("generic buffer field view escape return", head + R"(
private buffer Escape(GCell<i32> c) {
    in buffer v = c.Data;
    return v;
}
public void Main() {}
)", "E0604");
    expectOne("generic view owned struct use", head + R"(
public void Main() {
    Box<i32> b = Box::<i32>(1);
    in Box<i32> v = b;
    ConsumeBox(v);
}
)", "E0608");
    expectOne("generic field view owned struct use", head + R"(
public void Main() {
    Box<i32> b = Box::<i32>(1);
    WrapGen w = WrapGen(b);
    in Box<i32> v = w.Item;
    ConsumeBox(v);
}
)", "E0608");
    expectOne("generic buffer field view owned buffer use", head + R"(
public void Main() {
    GCell<i32> c = GCell::<i32>(1, Buffer.New(8));
    in buffer v = c.Data;
    ConsumeBuffer(v);
}
)", "E0608");
    expectOne("generic view type mismatch", head + R"(
public void Main() {
    Box<i32> b = Box::<i32>(1);
    in Box<i64> v = b;
}
)", "E0310");
    expectOne("generic field view type mismatch", head + R"(
public void Main() {
    Box<i32> b = Box::<i32>(1);
    WrapGen w = WrapGen(b);
    in Box<i64> v = w.Item;
}
)", "E0310");
    expectOne("ref generic view immutable root", head + R"(
public void Main() {
    Box<i32> b = Box::<i32>(1);
    ref Box<i32> v = b;
}
)", "E0362");
    expectOne("ref generic field view immutable root", head + R"(
public void Main() {
    Box<i32> b = Box::<i32>(1);
    WrapGen w = WrapGen(b);
    ref Box<i32> v = w.Item;
}
)", "E0362");
    expectClean("generic array index view", head + R"(
public i32 Main() {
    [Box<i32>; 2] items = [Box::<i32>(1), Box::<i32>(2)];
    in Box<i32> v = items[0];
    return v.Value;
}
)");
    expectOne("generic array field scalar index unsupported", head + R"(
public void Main() {
    GridBox<i32> g = GridBox::<i32>([1, 2]);
    in i32 v = g.Items[0];
}
)", "E0606");
    expectOne("generic str field view deferred", head + R"(
public struct NamedG<T> { public T Value; public str Name; }
public void Main() {
    NamedG<i32> n = NamedG::<i32>(1, "hi");
    in str v = n.Name;
}
)", "E0609");
    expectOne("generic enum view unsupported", head + R"(
public enum Opt<T> { None, Some(T) }
public void Main() {
    Opt<i32> o = Opt.Some(1);
    in Opt<i32> v = o;
}
)", "E0606");
    expectOne("generic scalar field view unsupported", head + R"(
public void Main() {
    Box<i32> b = Box::<i32>(1);
    in i32 v = b.Value;
}
)", "E0606");
    Diagnostics layoutDiags;
    analyze(head + R"(
public struct Node<T> { public T Value; public Node<T> Next; }
private i32 Touch(Node<i32> n) {
    in Node<i32> v = n;
    return v.Value;
}
public i32 Main() => 0;
)", layoutDiags);
    check(hasCode(layoutDiags, "E0506") && !hasCode(layoutDiags, "E0609"),
          "recursive generic layout with view keeps E0506 and no E0609");
}

void testIndexViewSlots() {
    const std::string source = R"(
using std;
public struct Point {
    public i32 X;
    public i32 Y;
}
public struct Holder {
    public Point Inner;
}
public void Main() {
    mut i32 index = 0;
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    [Holder; 2] rows = [Holder(Point(1, 2)), Holder(Point(3, 4))];
    in [i32; 2] row = grid[index];
    in [i32; 2] rowAlias = row;
    in [i32; 2] gridRow = grid[index];
    in Point field = rows[0].Inner;
    in [Holder; 2] rowArray = rows;
    in Point fieldFromView = rowArray[1].Inner;
}
)";
    Diagnostics diags;
    analyzeInspect(source, diags, [&](Sema& sema, const Program& program) {
        check(!diags.hasErrors(), "index view slot source analyzes cleanly");
        if (diags.hasErrors()) {
            for (const auto& d : diags.items()) {
                std::cerr << "  " << d.code << ": " << d.message << '\n';
            }
        }
        const Function* mainFn = findFree(program, "Main");
        check(mainFn != nullptr, "index view slot Main present");
        if (!mainFn) return;
        const Stmt* row = findViewDecl(*mainFn, "row");
        const Stmt* rowAlias = findViewDecl(*mainFn, "rowAlias");
        const Stmt* gridRow = findViewDecl(*mainFn, "gridRow");
        const Stmt* field = findViewDecl(*mainFn, "field");
        const Stmt* rowArray = findViewDecl(*mainFn, "rowArray");
        const Stmt* fieldFromView = findViewDecl(*mainFn, "fieldFromView");
        const Expr* gridRoot = row ? chainRootVar(row->expr.get()) : nullptr;
        const Expr* rowsRoot = field ? chainRootVar(field->expr.get()) : nullptr;
        check(gridRoot && gridRoot->name == "grid" && rowsRoot && rowsRoot->name == "rows",
              "index chain roots resolve to owner locals");
        if (!gridRoot || !rowsRoot) return;
        const int gridSlot = gridRoot->symbol;
        const int rowsSlot = rowsRoot->symbol;
        check(gridSlot >= 0 && rowsSlot >= 0 && gridSlot != rowsSlot,
              "index chain owner locals have distinct slots");
        auto checkIndexView = [&](const Stmt* decl, const char* name, int ownerSlot) {
            check(decl != nullptr, std::string("index view '") + name + "' declaration present");
            if (!decl) return;
            auto it = sema.viewSlots_.find(decl->localSlot);
            check(it != sema.viewSlots_.end(),
                  std::string("index view '") + name + "' has view table entry");
            if (it == sema.viewSlots_.end()) return;
            check(it->second.valid, std::string("index view '") + name + "' is valid");
            check(it->second.slot == decl->localSlot,
                  std::string("index view '") + name + "' keeps one slot");
            check(it->second.ownerSlot == ownerSlot,
                  std::string("index view '") + name + "' resolves canonical ownerSlot");
            check(it->second.mode == Mode::In,
                  std::string("index view '") + name + "' has expected mode");
            check(decl->mode == Mode::In && !decl->isMut,
                  std::string("index view '") + name + "' AST mode/isMutable matches");
        };
        checkIndexView(row, "row", gridSlot);
        checkIndexView(rowAlias, "rowAlias", gridSlot);
        checkIndexView(gridRow, "gridRow", gridSlot);
        checkIndexView(field, "field", rowsSlot);
        checkIndexView(rowArray, "rowArray", rowsSlot);
        checkIndexView(fieldFromView, "fieldFromView", rowsSlot);
        const Expr* sourceRoot = fieldFromView ? chainRootVar(fieldFromView->expr.get()) : nullptr;
        check(sourceRoot && sourceRoot->name == "rowArray",
              "field index chain keeps source view as initializer root");
        check(sourceRoot && rowArray && sourceRoot->symbol == rowArray->localSlot &&
                  sourceRoot->symbol != rowsSlot,
              "field index source view slot differs from canonical owner");
        check(row && row->expr && row->expr->kind == Expr::Kind::Index,
              "index view AST keeps Index initializer");
        check(field && field->expr && field->expr->kind == Expr::Kind::Member,
              "index field view AST keeps Member initializer");
        std::unordered_set<int> slots;
        for (const Stmt* decl : {row, rowAlias, gridRow, field, rowArray, fieldFromView}) {
            if (decl) slots.insert(decl->localSlot);
        }
        check(slots.size() == 6, "each index view allocates a distinct slot");
        check(mainFn->localCount == 11, "each index view adds exactly one local slot");
        check(sema.viewSlots_.size() == 6, "index views occupy one view table entry each");
    });

    Diagnostics badDiags;
    const std::string badSource = R"(
using std;
public void Main() {
    [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    in [[i32; 2]; 2] bad = row;
    in [i32; 2] fromBad = bad[0];
}
)";
    analyzeInspect(badSource, badDiags, [&](Sema& sema, const Program& program) {
        const Function* fn = findFree(program, "Main");
        check(fn != nullptr, "invalid index source Main present");
        if (!fn) return;
        const Stmt* row = findViewDecl(*fn, "row");
        const Stmt* bad = findViewDecl(*fn, "bad");
        const Stmt* fromBad = findViewDecl(*fn, "fromBad");
        auto infoFor = [&](const Stmt* decl) -> const Sema::ViewInfo* {
            if (!decl) return nullptr;
            auto it = sema.viewSlots_.find(decl->localSlot);
            return it == sema.viewSlots_.end() ? nullptr : &it->second;
        };
        const Sema::ViewInfo* rowInfo = infoFor(row);
        const Sema::ViewInfo* badInfo = infoFor(bad);
        const Sema::ViewInfo* fromBadInfo = infoFor(fromBad);
        check(rowInfo && rowInfo->valid, "valid index source view stays valid");
        check(badInfo && !badInfo->valid, "mismatched view source is marked invalid");
        check(badInfo && rowInfo && badInfo->ownerSlot == rowInfo->ownerSlot,
              "invalid view source keeps canonical ownerSlot");
        check(fromBadInfo && !fromBadInfo->valid && fromBadInfo->ownerSlot == -1,
              "index chain over invalid source is invalid with ownerSlot -1");
        check(fromBadInfo && fromBad && fromBadInfo->slot == fromBad->localSlot,
              "invalid derived index view keeps one slot");
        check(sema.viewSlots_.size() == 3,
              "invalid derived index view allocates one view entry");
    });
    check(badDiags.errorCount() == 1 && hasCode(badDiags, "E0310"),
          "index chain over invalid source reports only the source E0310");
}

void testIndexViewAcceptance() {
    expectClean("index view nested dynamic and ref mutation", R"(
using std;
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    mut i32 index = 0;
    in [i32; 2] row = grid[index];
    i32 x = row[0];
    index = 1;
    i32 y = row[1];
    ref [i32; 2] edit = grid[index];
    edit[0] = 9;
    i32 z = grid[1][0];
    return x + y + z;
}
)");
    expectClean("index element field and array-field views", R"(
using std;
public struct Pt { public i32 X; public i32 Y; }
public struct Entry { public Pt Inner; public [[i32; 2]; 2] Items; }
public i32 Main() {
    mut [Entry; 2] entries = [Entry(Pt(1, 2), [[3, 4], [5, 6]]), Entry(Pt(7, 8), [[9, 10], [11, 12]])];
    in Pt pv = entries[0].Inner;
    i32 a = pv.X;
    in [i32; 2] fieldElem = entries[1].Items[0];
    in [i32; 2] fieldElemAlias = fieldElem;
    i32 b = fieldElemAlias[1];
    ref Pt pr = entries[1].Inner;
    pr.Y = 80;
    i32 c = pr.Y;
    i32 d = entries[1].Inner.Y;
    ref [i32; 2] re = entries[0].Items[1];
    re[0] = 50;
    i32 e = entries[0].Items[1][0];
    return a + b + c + d + e;
}
)");
    expectClean("this index chains in read and mut methods", prelude + R"(
public struct IndexGridOwner {
    public [[i32; 2]; 2] Grid;
    public i32 ReadRow(i32 index) {
        in [i32; 2] row = this.Grid[index];
        return row[0] + row[1];
    }
    public mut void SetRow(i32 index, i32 value) {
        ref [i32; 2] row = this.Grid[index];
        row[1] = value;
    }
    public mut void SetCell(i32 rowIndex, i32 columnIndex, i32 value) {
        ref [i32; 2] row = this.Grid[rowIndex];
        row[columnIndex] = value;
    }
}
public i32 Main() {
    mut IndexGridOwner owner = IndexGridOwner([[1, 2], [3, 4]]);
    owner.SetRow(1, 40);
    owner.SetCell(0, 1, 20);
    return owner.ReadRow(0) + owner.Grid[1][1];
}
)");
    expectClean("index views through source views and aliases", R"(
using std;
public struct Pt { public i32 X; public i32 Y; }
public struct Holder { public Pt Inner; }
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [[i32; 2]; 2] av = grid;
    in [i32; 2] row = av[1];
    i32 a = row[0];
    in [i32; 2] alias = row;
    i32 b = alias[1];
    in [[i32; 2]; 2] avAlias = av;
    in [i32; 2] nested = avAlias[0];
    i32 c = nested[0];
    ref [[i32; 2]; 2] rv = grid;
    ref [i32; 2] rrow = rv[0];
    rrow[1] = 9;
    i32 d = grid[0][1];
    mut [Holder; 2] rows = [Holder(Pt(5, 6)), Holder(Pt(7, 8))];
    in [Holder; 2] rowView = rows;
    in Pt pv = rowView[1].Inner;
    i32 e = pv.X;
    ref Holder rv2 = rows[1];
    ref Pt rp = rv2.Inner;
    rp.Y = 80;
    i32 f = rows[1].Inner.Y;
    return a + b + c + d + e + f;
}
)");
    expectClean("generic array element views and aliases", R"(
using std;
public struct Box<T> { public T Value; }
public struct GridBox<T> { public [T; 2] Items; }
public i32 Main() {
    mut [Box<i32>; 2] boxes = [Box::<i32>(1), Box::<i32>(2)];
    in Box<i32> bv = boxes[1];
    in Box<i32> ba = bv;
    i32 a = ba.Value;
    ref Box<i32> br = boxes[0];
    br.Value = 5;
    i32 b = boxes[0].Value;
    ref [Box<i32>; 2] all = boxes;
    in Box<i32> fromAll = all[1];
    i32 c = fromAll.Value;
    mut GridBox<Box<i32>> grid = GridBox::<Box<i32>>([Box::<i32>(3), Box::<i32>(4)]);
    in Box<i32> gv = grid.Items[1];
    in Box<i32> ga = gv;
    i32 d = ga.Value;
    ref Box<i32> gr = grid.Items[0];
    gr.Value = 6;
    i32 e = grid.Items[0].Value;
    return a + b + c + d + e;
}
)");
    expectClean("index view nll block and loop liveness", prelude + R"(
private i32 LoopIndexView(mut [[i32; 2]; 2] grid, bool go) {
    in [i32; 2] row = grid[0];
    mut i32 sum = 0;
    while (go) {
        sum += row[0];
    }
    grid[1][0] = 9;
    return sum + grid[1][0];
}
private i32 LoopIndexBody(mut [[i32; 2]; 2] grid, bool go) {
    mut i32 sum = 0;
    while (go) {
        ref [i32; 2] row = grid[0];
        row[1] = row[1] + 1;
        sum += row[1];
    }
    grid[0][0] = 3;
    return sum + grid[0][0];
}
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    mut i32 x = 0;
    {
        x = row[0];
    }
    grid[1][0] = 4;
    {
        ref [i32; 2] inner = grid[1];
        inner[0] = 5;
    }
    grid[1][1] = 6;
    return x + grid[0][0] + grid[1][1] + LoopIndexView(grid, false) + LoopIndexBody(grid, false);
}
)");
    expectClean("index view nll owner reassign after last use", R"(
using std;
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    i32 x = row[0];
    grid = [[5, 6], [7, 8]];
    return x + grid[0][0];
}
)");
    expectClean("buffer array element views", R"(
using std;
public i32 Main() {
    mut [buffer; 2] pair = [Buffer.New(8), Buffer.New(4)];
    in buffer first = pair[0];
    i32 a = Buffer.Length(in first);
    ref buffer second = pair[1];
    second[0] = 9;
    i32 b = Buffer.ReadByte(in pair[1], 0);
    drop pair;
    return a + b;
}
)");
}

void testIndexViewDiagnostics() {
    const std::string gridHead = prelude + R"(
private [[i32; 2]; 2] MakeGrid() => [[1, 2], [3, 4]];
public delegate i32 IndexDelegate(i32 x);
)";
    const std::string head = gridHead + "public void Main() { ";
    expectOne("index view scalar element unsupported",
              head + "[i32; 2] data = [1, 2]; in i32 v = data[0]; }", "E0606");
    expectOne("index view nested scalar element unsupported",
              head + "[[i32; 2]; 2] grid = [[1, 2], [3, 4]]; in i32 v = grid[0][1]; }", "E0606");
    expectOne("index view final type mismatch",
              head + "[[i32; 2]; 2] grid = [[1, 2], [3, 4]]; in [i32; 3] v = grid[0]; }", "E0310");
    expectOne("index field chain final type mismatch",
              head + "[Holder; 1] rows = [Holder(Point(1, 2))]; in Point pv = rows[0]; }", "E0310");
    expectOne("index view call root temporary",
              head + "in [i32; 2] row = MakeGrid()[0]; }", "E0607");
    expectOne("index view conditional root temporary",
              head + "[[i32; 2]; 2] a = [[1, 2], [3, 4]]; [[i32; 2]; 2] b = [[5, 6], [7, 8]]; "
                     "bool go = true; in [i32; 2] row = (go ? a : b)[0]; }",
              "E0607");
    expectOne("ref index view immutable local root",
              head + "[[i32; 2]; 2] grid = [[1, 2], [3, 4]]; ref [i32; 2] row = grid[0]; }",
              "E0362");
    expectOne("ref index view immutable borrowed parameter",
              gridHead + "private void Bad(in [[i32; 2]; 2] grid) { ref [i32; 2] row = grid[0]; } "
                         "public void Main() {}",
              "E0362");
    expectOne("ref index view from shared source view",
              head + "mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]]; in [[i32; 2]; 2] whole = grid; "
                     "ref [i32; 2] row = whole[0]; }",
              "E0362");
    expectOne("ref index view read-only this", prelude + R"(
public struct IndexThis {
    public [[i32; 2]; 2] Grid;
    public void Bad() { ref [i32; 2] row = this.Grid[0]; }
}
public void Main() {}
)", "E0362");
    expectOne("index view captured root", gridHead + R"(
public i32 Main() {
    [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    IndexDelegate f = (i32 x) => { in [i32; 2] row = grid[0]; return row[0] + x; };
    return f(1);
}
)", "E0712");
    expectOne("field index view captured root", gridHead + R"(
public i32 Main() {
    [Holder; 1] rows = [Holder(Point(1, 2))];
    IndexDelegate f = (i32 x) => { in Point pv = rows[0].Inner; return pv.X + x; };
    return f(1);
}
)", "E0712");
    expectOne("index view owner mutation conflict", prelude + R"(
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    grid[0][0] = 9;
    return row[0];
}
)", "E0605");
    expectOne("index view sibling element mutation conflict", prelude + R"(
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    grid[1][0] = 9;
    return row[0];
}
)", "E0605");
    expectOne("index field view sibling element conflict", prelude + R"(
public i32 Main() {
    mut [Holder; 2] rows = [Holder(Point(1, 2)), Holder(Point(3, 4))];
    in Point pv = rows[0].Inner;
    rows[1].Inner.X = 9;
    return pv.X;
}
)", "E0605");
    expectOne("index view call borrow conflict", prelude + R"(
private void TouchGrid(ref [[i32; 2]; 2] grid) { grid[0][0] = 1; }
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    TouchGrid(ref grid);
    return row[0];
}
)", "E0605");
    expectOne("index view live source conflict", prelude + R"(
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    ref [[i32; 2]; 2] whole = grid;
    in [i32; 2] row = whole[0];
    return whole[0][0] + row[0];
}
)", "E0605");
    expectOne("loop backedge index view owner mutation", prelude + R"(
public i32 Main() {
    mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    mut bool go = false;
    while (go) {
        i32 x = row[0];
        grid[1][0] = x;
    }
    return row[0];
}
)", "E0605");
    expectCode("index view owner drop conflict", prelude + R"(
public i32 Main() {
    [buffer; 2] pair = [Buffer.New(8), Buffer.New(8)];
    in buffer view = pair[0];
    drop pair;
    return Buffer.Length(in view);
}
)", "E0603");
    expectCode("index view owner move conflict", prelude + R"(
private void ConsumePair([buffer; 2] pair) {}
public i32 Main() {
    [buffer; 2] pair = [Buffer.New(8), Buffer.New(8)];
    in buffer view = pair[0];
    ConsumePair(pair);
    return Buffer.Length(in view);
}
)", "E0603");
    expectOne("index view owner reassign conflict", prelude + R"(
public i32 Main() {
    mut [buffer; 2] pair = [Buffer.New(8), Buffer.New(8)];
    in buffer view = pair[0];
    pair = [Buffer.New(4), Buffer.New(4)];
    return Buffer.Length(in view);
}
)", "E0603");
    expectOne("index view escape return", prelude + R"(
private [i32; 2] Escape([[i32; 2]; 2] grid) {
    in [i32; 2] row = grid[0];
    return row;
}
public void Main() {}
)", "E0604");
    expectOne("index view owned array use", prelude + R"(
private void ConsumeRow([i32; 2] row) {}
public void Main() {
    [[i32; 2]; 2] grid = [[1, 2], [3, 4]];
    in [i32; 2] row = grid[0];
    ConsumeRow(row);
}
)", "E0608");
    expectOne("index view owned buffer use", head + "mut [buffer; 2] pair = [Buffer.New(8), Buffer.New(8)]; "
                                                   "in buffer view = pair[0]; ConsumeBuffer(view); }",
              "E0608");
    expectOne("index field view owned struct use", prelude + R"(
public void Main() {
    Point p = Point(1, 2);
    [Holder; 1] rows = [Holder(p)];
    in Point pv = rows[0].Inner;
    ConsumePoint(pv);
}
)", "E0608");
    expectOne("generic index view type mismatch", R"(
using std;
public struct Box<T> { public T Value; }
public void Main() {
    [Box<i32>; 2] boxes = [Box::<i32>(1), Box::<i32>(2)];
    in Box<i64> v = boxes[0];
}
)", "E0310");
    expectOne("ref generic index view immutable root", R"(
using std;
public struct Box<T> { public T Value; }
public void Main() {
    [Box<i32>; 2] boxes = [Box::<i32>(1), Box::<i32>(2)];
    ref Box<i32> v = boxes[0];
}
)", "E0362");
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
    testFieldViewSlots();
    testFieldViewAcceptance();
    testFieldViewDiagnostics();
    testIndexViewSlots();
    testIndexViewAcceptance();
    testIndexViewDiagnostics();
    testGenericViewAcceptance();
    testGenericViewDiagnostics();
    testSlotCountAndAst();
    testMiscClean();
    if (failures != 0) {
        std::cerr << failures << " view unit check(s) failed\n";
        return 1;
    }
    return 0;
}
