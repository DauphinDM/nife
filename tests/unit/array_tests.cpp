#include "codegen/abi.h"
#include "codegen/codegen.h"
#include "frontend/generics.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <iostream>
#include <string>
#include <string_view>

using namespace nife;

namespace {

int failures = 0;

void check(bool ok, const std::string& label) {
    if (!ok) {
        std::cerr << "FAIL: " << label << '\n';
        ++failures;
    }
}

Program parse(const std::string& source, Diagnostics& diags) {
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    return parser.parse();
}

void expectCode(const Diagnostics& diags, std::string_view code, const std::string& source) {
    for (const auto& d : diags.items()) {
        if (d.code == code) return;
    }
    if (code.empty() && !diags.hasErrors()) return;
    check(false, "expected " + (code.empty() ? "clean analysis" : std::string(code)) + ": " + source);
    for (const auto& d : diags.items()) std::cerr << d.code << ": " << d.message << '\n';
}

void testParser() {
    Diagnostics diags;
    Program p = parse("private [[i32; 2]; 2] Make() { return [[1, 2], [3; 2]]; }", diags);
    check(!diags.hasErrors() && p.functions.size() == 1, "parse nested array function");
    if (p.functions.size() == 1) {
        const auto& fn = *p.functions.front();
        check(fn.returnType.isArray() && fn.returnType.arrayLengthExpr &&
                  fn.returnType.arrayElement().isArray() && fn.returnType.arrayElement().arrayLengthExpr,
              "nested return type");
        const auto* lit = fn.body && fn.body->stmts.size() == 1 ? fn.body->stmts[0]->expr.get() : nullptr;
        check(lit && lit->kind == Expr::Kind::ArrayLit && lit->args.size() == 2 &&
              lit->args[0]->kind == Expr::Kind::ArrayLit && lit->args[0]->args.size() == 2 &&
              lit->args[1]->kind == Expr::Kind::ArrayRepeat && lit->args[1]->arrayCountExpr &&
              lit->args[1]->arrayCountExpr->kind == Expr::Kind::IntLit &&
              lit->args[1]->arrayCountExpr->intValue == 2 &&
              lit->args[1]->a && lit->args[1]->a->intValue == 3, "list and repeat AST");
    }
    // Constant array lengths/repeat counts parse as deferred expressions.
    Diagnostics deferred;
    Program expr = parse(R"(
public const i32 N = 2;
private [i32; N + 1] Row() => [1, 2, 3];
private [i32; 2] Fill() => [0; N];
public i32 Main() => 0;
)", deferred);
    check(!deferred.hasErrors() && expr.functions.size() == 3, "constant array lengths parse");
    if (expr.functions.size() == 3) {
        const auto& row = *expr.functions[0];
        const auto& fill = *expr.functions[1];
        check(row.returnType.isArray() && row.returnType.arrayLength == 0 && row.returnType.arrayLengthExpr,
              "array length expression deferred to sema");
        const auto* repeat = fill.body && fill.body->stmts.size() == 1 ? fill.body->stmts[0]->expr.get() : nullptr;
        check(repeat && repeat->kind == Expr::Kind::ArrayRepeat && repeat->arrayCountExpr,
              "repeat count expression deferred to sema");
    }
    for (const auto& source : {"private [i32; ] F() => [1];",
                               "private [i32; 1] F() => [1; ];",
                               "private [i32; 2 F() => [1];"}) {
        Diagnostics bad;
        parse(source, bad);
        check(bad.hasErrors(), std::string("malformed array type rejected: ") + source);
    }
}

void testTypes() {
    Program p;
    const Type row = Type::arrayType(Type::I32, 4);
    const Type matrix = Type::arrayType(row, 2);
    const Type other = Type::arrayType(Type::I32, 3);
    check(row.isArray() && row.isAggregate() && !row.hasTypeArgs() && row.arrayElement() == Type::I32 &&
          row.arrayLength == 4 && row != other && row != Type::arrayType(Type::Bool, 4), "array identity");
    check(typeName(matrix) == "[[i32; 4]; 2]", "nested type name");
    const Type generic = Type::arrayType(Type::arrayType(Type::typeParam("T"), 4), 2);
    const Type concrete = substituteTypeParams(generic, {{"T", Type::I32}});
    check(typeContainsTypeParam(generic) && concrete == matrix && !typeContainsTypeParam(concrete),
          "recursive array substitution");
    check(encodeConcreteTypeMangle(matrix, p) == "A2:A4:I", "nested array encoding");
    check(genericArgsKey({row}, p) != genericArgsKey({other}, p), "length in cache key");
    check(genericMethodArgsKey({row}, {other}, p) != genericMethodArgsKey({other}, {row}, p),
          "distinct owner and method array keys");
}

Program analyze(const std::string& source, std::string_view code = {}) {
    Diagnostics diags;
    Program p = parse(source, diags);
    if (!diags.hasErrors()) {
        Sema sema(p, diags, false);
        sema.analyze();
    }
    expectCode(diags, code, source);
    return p;
}

void testLayout() {
    Program p = analyze(R"(
public struct Small { public [i32; 2] Values; }
public struct Outer { public Small Inner; }
public struct Mixed { public [bool; 3] Flags; public [[i32; 2]; 2] Grid; public [str; 2] Names; }
public enum Packet { Empty, Data([Small; 2]) }
public struct Batch { public [Packet; 2] Items; }
public i32 Main() => 0;
)");
    if (failures) return;
    check(p.structs.size() == 4 && p.enums.size() == 1, "layout definitions");
    if (failures) return;
    const auto& small = *p.structs[0];
    const auto& mixed = *p.structs[2];
    check(small.size == 8 && small.align == 4, "i32 pair layout");
    check(mixed.size == 40 && mixed.align == 8 && mixed.fields.size() == 3 &&
          mixed.fields[1].offset == 4 && mixed.fields[2].offset == 24, "nested array stride and padding");
    check(p.enums[0]->payloadSize == 16 && p.enums[0]->size == 20 && p.structs[3]->size == 40,
          "Copy array payload and array of payload enums");
    for (const Type& type : {Type::arrayType(Type::I32, 2), Type::structType(small.id),
                             Type::structType(p.structs[1]->id)}) {
        const auto sysv = abi::classifySysV(type, p);
        const auto win = abi::classifyWindows(type, p);
        check(sysv.size == 8 && sysv.inMemory(), "small array forces System V memory");
        check(win.size == 8 && !win.direct && win.byReference && win.sret, "small array forces Windows indirect");
    }
}

void testSemantics() {
    analyze(R"(
private T Copy<T>(T value) => value;
private [i32; 2] Pair() => [1, 2];
private i32 First(in [i32; 2] a) => a[0];
private void Set(ref [i32; 2] a) { a[0] = 4; }
public i32 Main() {
    mut [i32; 2] a = Pair();
    [i32; 2] b = a;
    [[i32; 2]; 2] grid = [b, [3; 2]];
    ref [i32; 2] w = a;
    w[1] = grid[0][0];
    Set(ref a);
    in [i32; 2] r = a;
    i32 n = r[1];
    a = Copy::<[i32; 2]>([5, 6]);
    return First(in a) + n + b[0];
}
)");
    const std::string main = " public i32 Main() => 0;";
    analyze("public struct Huge { public [[i32; 1024]; 524288] Data; }" + main, "E0700");
    analyze("public const i32 Good = 3; private [i32; Good * 2 + 1] Row() => [1, 2, 3, 4, 5, 6, 7];" + main);
    analyze("private [i32; 2] Fill() => [0; 1 + 1];" + main);
    for (const std::string length : {"0", "-1", "N", "1.5", "2147483648"}) {
        analyze("private [i32; " + length + "] Bad() => [1, 2];" + main, "E0700");
    }
    for (const std::string count : {"0", "-1", "N", "1.5", "2147483648"}) {
        analyze("private [i32; 1] Bad() => [1; " + count + "];" + main, "E0701");
    }
    analyze("private void Consume([[buffer; 1]; 2] a) { drop a; }" + main);
    analyze("private [[buffer; 1]; 2] Bad([buffer; 1] a) => [a; 2];" + main, "E0703");
    for (const std::string literal : {"[]", "[1]", "[1, 2, 3]", "[1; 3]"}) {
        analyze("private [i32; 2] Bad() => " + literal + ";" + main, "E0701");
    }
    analyze("public void Main() { [1, 2]; }", "E0701");
    analyze("export public [i32; 2] Make() => [0; 2];" + main, "E0391");
    analyze("public struct S { public [i32; 2] X; } export public i32 Read(S s) => 0;" + main, "E0393");
    analyze("extern(\"libc.so.6\", \"ucrtbase.dll\") void Take([i32; 2] a);" + main, "E0385");
    const std::string head = "public void Main() { mut [i32; 2] a = [0; 2]; ";
    analyze(head + "a[0] += 1; a[0] <<= 2; }");
    analyze(head + "bool same = a == a; bool diff = a != a; bool lit = a == [0, 0]; }");
    analyze("public enum C { A, B } public void Main() { [C; 2] x = [C.A, C.B]; [C; 2] y = [C.A, C.B]; bool s = x == y; }");
    analyze("public void Main() { [str; 2] x = [\"a\", \"b\"]; bool s = x != x; }");
    analyze("public void Main() { [[f64; 2]; 2] x = [[0.0, 1.0]; 2]; bool s = x == x; }");
    analyze("public struct P { public i32 X; } public void Main() { [P; 2] a = [P(1); 2]; bool s = a == a; }");
    analyze("public enum O { A, B(i32) } public void Main() { [O; 2] a = [O.A; 2]; bool s = a == a; }");
    analyze("public struct P { public i32 X; public str S; public f64 F; } "
            "public void Main() { [P; 2] a = [P(1, \"a\", 0.0), P(2, \"b\", 1.5)]; "
            "[P; 2] b = [P(1, \"a\", -0.0), P(2, \"b\", 1.5)]; "
            "[P; 2] c = [P(1, \"a\", 0.0), P(2, \"c\", 1.5)]; "
            "bool s = a == b; bool d = a != c; bool lit = a == [P(1, \"a\", 0.0), P(2, \"b\", 1.5)]; }");
    analyze("public enum O { A, B(i32), C(str, bool) } "
            "public void Main() { [O; 2] a = [O.A, O.B(1)]; [O; 2] b = [O.A, O.C(\"x\", true)]; "
            "bool s = a == b; bool d = a != b; bool lit = a == [O.A, O.B(1)]; }");
    analyze("public struct P { public i32 X; } public bool operator ==(P a, P b) => a.X == b.X; "
            "public void Main() { [P; 2] a = [P(1); 2]; [P; 2] b = [P(1), P(2)]; bool s = a == b; bool d = a != b; }");
    analyze("public struct P { public i32 X; } public bool operator ==(P a, P b) => a.X == b.X; "
            "public void Main() { [[P; 2]; 2] a = [[P(1), P(2)], [P(3), P(4)]]; "
            "[[P; 2]; 2] b = [[P(1), P(2)], [P(3), P(4)]]; bool s = a != b; }");
    analyze("public enum O { A, B(i32) } public bool operator ==(O a, O b) => true; "
            "public void Main() { [O; 2] a = [O.A; 2]; [O; 2] b = [O.A, O.B(1)]; bool s = a == b; }");
    analyze("public struct Q { public i32 X; } public bool operator !=(Q a, Q b) => a.X != b.X; "
            "public void Main() { [Q; 2] a = [Q(1); 2]; bool s = a != a; }");
    analyze("public struct Q { public i32 X; public i32 Tag; } public bool operator !=(Q a, Q b) => a.X != b.X; "
            "public void Main() { [Q; 2] a = [Q(1, 5); 2]; [Q; 2] b = [Q(1, 9); 2]; bool s = a == b; }");
    analyze("public struct A { public i32 X; } public struct B { public i32 X; } "
            "public bool operator ==(B a, B b) => a.X == b.X; "
            "public void Main() { [A; 2] a = [A(1); 2]; bool s = a == a; }");
    analyze("public enum C { A, B } public bool operator ==(C a, C b) => false; "
            "public void Main() { [C; 2] a = [C.A, C.B]; bool s = a == a; }");
    analyze("public delegate i32 D(i32 x); public struct P { public i32 X; public D Cb; } "
            "public i32 Inc(i32 x) => x + 1; "
            "public void Main() { [P; 2] a = [P(1, Inc), P(2, Inc)]; bool s = a == a; }", "E0313");
    analyze("using std; public struct P { public buffer B; } "
            "public void Main() { [P; 2] a = [P(Buffer.New(1)), P(Buffer.New(2))]; bool s = a == a; }",
            "E0703");
    analyze("public struct P { public i32 X; } public void Main() { P a = P(1); P b = P(2); "
            "P c = true ? a : b; P d = false ? a : b; }");
    analyze("public void Main() { [i32; 2] a = [1, 2]; [i32; 2] b = true ? a : [3, 4]; "
            "[i32; 2] c = false ? [5, 6] : a; }");
    analyze("public struct P { public i32 X; } public void Main() { [P; 2] a = [P(1), P(2)]; "
            "[P; 2] b = [P(3), P(4)]; [P; 2] c = true ? a : b; }");
    analyze("public void Main() { [[i32; 2]; 2] a = [[1, 2], [3, 4]]; "
            "[[i32; 2]; 2] b = false ? a : [[5, 6], [7, 8]]; }");
    analyze("using std; public void Main() { [buffer; 1] a = [Buffer.New(1)]; "
            "[buffer; 1] b = [Buffer.New(2)]; [buffer; 1] c = true ? a : b; }", "E0703");
    analyze("using std; public struct O { public buffer B; } public void Main() { "
            "O a = O(Buffer.New(1)); O b = O(Buffer.New(2)); O c = true ? a : b; }", "E0703");
    analyze("using std; public void Main() { [buffer; 1] a = [Buffer.New(1)]; bool s = a == a; }", "E0703");
    analyze("public void Main() { [i32; 2] a = [1; 2]; [i32; 3] b = [1; 3]; bool s = a == b; }", "E0310");
    analyze("public void Main() { mut [f64; 2] a = [0.0; 2]; a[0] += 0.5; }");
    analyze("public void Main() { mut [f64; 2] a = [0.0; 2]; a[0] &= 1; }", "E0323");
    analyze("public void Main() { mut [bool; 2] a = [true; 2]; a[0] += true; }", "E0323");
    analyze("public struct P { public i32 X; public f64 F; } "
            "public i32 Main() { mut P p = P(1, 1.0); p.X += 1; p.X <<= 1; p.F *= 2.0; return p.X; }");
    analyze("public struct P { public f64 F; } "
            "public i32 Main() { mut P p = P(1.0); p.F >>= 1; return 0; }", "E0323");
    analyze("public struct P { public bool B; } "
            "public i32 Main() { mut P p = P(true); p.B += true; return 0; }", "E0323");
    analyze("public struct P { public i32 X; } "
            "public i32 Main() { mut [P; 2] a = [P(1), P(2)]; a[0] += P(3); return 0; }", "E0323");
    analyze("public enum C { A, B } "
            "public i32 Main() { mut [C; 2] a = [C.A, C.B]; a[0] += C.B; return 0; }", "E0323");
    analyze("public enum C { A, B(i32) } "
            "public i32 Main() { mut [C; 2] a = [C.A, C.B(1)]; a[0] += C.B(1); return 0; }", "E0323");
    analyze("public void Main() { mut buffer b = Buffer.New(4); b[0] += 1; }", "E0325");
    analyze(head + "a; }", "E0336");
    analyze(head + "in i32 v = a[0]; }", "E0606");
    analyze("public struct Row { public i32 Tag; public [i32; 2] Items; } "
            "public void Main() { mut Row row = Row(1, [1, 2]); "
            "in [i32; 2] rv = row.Items; i32 n = rv[0] + rv[1]; "
            "ref [i32; 2] re = row.Items; re[0] = 5; "
            "i32 x = n + row.Items[0]; }");
    analyze("public struct Row { public i32 Tag; public [i32; 2] Items; } "
            "public void Main() { mut Row row = Row(1, [1, 2]); "
            "in Row rrow = row; in [i32; 2] rv = rrow.Items; i32 x = rv[1]; }");
    analyze("public struct Row { public i32 Tag; public [i32; 2] Items; } "
            "public void Main() { Row row = Row(1, [1, 2]); in [i32; 3] v = row.Items; }",
            "E0310");
    analyze("public struct Box<T> { public T Value; } "
            "public struct Wrap { public [Box<i32>; 2] Items; } "
            "public void Main() { Box<i32> b = Box::<i32>(1); Wrap w = Wrap([b, b]); "
            "in [i32; 2] v = w.Items; }", "E0310");
    analyze("public struct Box<T> { public T Value; } "
            "public struct Wrap { public [Box<i32>; 2] Items; } "
            "public void Main() { mut Box<i32> b = Box::<i32>(1); mut Wrap w = Wrap([b, b]); "
            "in [Box<i32>; 2] v = w.Items; i32 x = v[0].Value; "
            "ref [Box<i32>; 2] r = w.Items; r[1].Value = 4; "
            "i32 y = w.Items[1].Value; }");
    analyze("public struct Box<T> { public T Value; } "
            "public void Main() { mut [Box<i32>; 2] a = [Box::<i32>(1), Box::<i32>(2)]; "
            "in [Box<i32>; 2] v = a; i32 x = v[0].Value; "
            "ref [Box<i32>; 2] r = a; r[0].Value = 3; i32 y = a[0].Value; }");
    analyze("public struct Box<T> { public T Value; } "
            "public struct GridBox<T> { public [T; 2] Items; } "
            "public void Main() { mut GridBox<Box<i32>> g = GridBox::<Box<i32>>([Box::<i32>(1), Box::<i32>(2)]); "
            "in [Box<i32>; 2] v = g.Items; i32 x = v[1].Value; "
            "ref [Box<i32>; 2] r = g.Items; r[0].Value = 4; i32 y = g.Items[0].Value; }");
    analyze("public struct Buf<const N: i32> { public [i32; N] Data; } "
            "public void Main() { mut Buf<4> b = Buf::<4>([1, 2, 3, 4]); "
            "in Buf<4> whole = b; in [i32; 4] v = b.Data; i32 x = v[2] + whole.Data[0]; "
            "ref [i32; 4] r = b.Data; r[1] = 5; i32 y = b.Data[1]; }");
    analyze("public struct Row { public i32 Tag; public [i32; 2] Items; } "
            "public void Main() { mut Row row = Row(1, [1, 2]); "
            "in [i32; 2] v = row.Items; row = Row(2, [3, 4]); i32 x = v[0]; }", "E0603");
    analyze(head + "in [i32; 2] v = a; a = [1; 2]; i32 x = v[0]; }", "E0603");
    analyze(head + "in [i32; 2] v = a; in [i32; 2] u = v; i32 n = u[0]; }");
    analyze(head + "in [i32; 2] v = a; in [i32; 2] u = v; a = [3, 4]; i32 n = u[0]; }", "E0603");
    analyze(head + "in [i32; 2] v = a; [i32; 2] b = v; }", "E0608");
    analyze("private [i32; 2] Bad([i32; 2] a) { in [i32; 2] v = a; return v; }" + main, "E0604");
    analyze("public void Main() { mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]]; "
            "in [i32; 2] row = grid[1]; i32 x = row[0]; "
            "ref [i32; 2] edit = grid[0]; edit[1] = 5; i32 y = grid[0][1]; }");
    analyze("private i32 ReadRow(in [[i32; 2]; 2] grid, i32 i) { "
            "in [i32; 2] row = grid[i]; return row[0]; }" + main);
    analyze("public struct MatrixRow { public i32 Tag; public [[i32; 2]; 2] Items; } "
            "public void Main() { mut MatrixRow row = MatrixRow(1, [[1, 2], [3, 4]]); "
            "in [i32; 2] item = row.Items[0]; i32 x = item[1]; "
            "ref [i32; 2] edit = row.Items[1]; edit[0] = 9; i32 y = row.Items[1][0]; }");
    analyze("public struct Box<T> { public T Value; } "
            "public void Main() { mut [Box<i32>; 2] boxes = [Box::<i32>(1), Box::<i32>(2)]; "
            "in Box<i32> bv = boxes[1]; in Box<i32> ba = bv; i32 x = ba.Value; "
            "ref Box<i32> br = boxes[0]; br.Value = 7; i32 y = boxes[0].Value; }");
    analyze("public void Main() { mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]]; "
            "in [i32; 2] row = grid[0]; grid = [[5, 6], [7, 8]]; i32 x = row[0]; }", "E0603");
    analyze("public void Main() { mut [[i32; 2]; 2] grid = [[1, 2], [3, 4]]; "
            "in [i32; 2] row = grid[0]; i32 x = row[0]; "
            "grid = [[5, 6], [7, 8]]; i32 y = grid[0][0]; }");
}

void testLargeFrames() {
    for (Target target : {Target::LinuxX64, Target::WindowsX64}) {
        const auto generate = [&](const std::string& source, std::string_view code = {}) {
            Program p = analyze(source);
            if (failures) return;
            Diagnostics diags;
            const auto module = Codegen(p, diags, target).generate();
            expectCode(diags, code, source);
            check(module.text.size() < 4096, "bounded large aggregate code size");
        };
        generate("public i32 Main() { [i32; 100000] a = [1; 100000]; return a[1]; }");
        generate("public enum Packet { Empty, Data([i32; 100000]) } "
                 "public i32 Main() { Packet p = Packet.Empty; return 0; }");
        generate("public i32 Main() { [i32; 268435456] a = [1; 268435456]; return a[1]; }", "E0700");
        generate("public i32 Main() { i32 n = 0; [i32; 268435454] a = [1; 268435454]; return n; }", "E0700");
        generate("private i32 Read([i32; 200000000] a) => a[0]; "
                 "public i32 Main() { [i32; 200000000] a = [1; 200000000]; return Read(a); }", "E0700");
    }
}

void testUnusedHelper() {
    for (Target target : {Target::LinuxX64, Target::WindowsX64}) {
        Program p = analyze("public i32 Main() => 0;");
        if (failures) return;
        Diagnostics diags;
        Codegen codegen(p, diags, target, false);
        const MachineModule module = codegen.generate();
        check(!diags.hasErrors(), "scalar program codegen");
        for (const auto& symbol : module.symbols) {
            check(symbol.name.find("$Array") == std::string::npos, "unused array helper omitted");
        }
    }
}

}

int main(int argc, char** argv) {
    testParser();
    if (argc == 2 && std::string_view(argv[1]) == "--parser-only") return failures != 0;
    testTypes();
    testLayout();
    testSemantics();
    testLargeFrames();
    testUnusedHelper();
    return failures != 0;
}
