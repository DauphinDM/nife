#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"

#include <iostream>
#include <string>
#include <vector>

using namespace nife;

namespace {

Program parseAll(const std::vector<std::string>& sources, Diagnostics& diags) {
    Program program;
    for (const auto& source : sources) {
        Lexer lexer(source, diags);
        Parser parser(lexer.lex(), diags);
        Program file = parser.parse();
        for (auto& def : file.structs) program.structs.push_back(std::move(def));
        for (auto& def : file.enums) program.enums.push_back(std::move(def));
        for (auto& fn : file.functions) program.functions.push_back(std::move(fn));
        for (auto& decl : file.constants) program.constants.push_back(std::move(decl));
        for (auto& def : file.interfaces) program.interfaces.push_back(std::move(def));
        for (auto& def : file.impls) program.impls.push_back(std::move(def));
        for (auto& def : file.structTemplates) program.structTemplates.push_back(std::move(def));
        for (auto& def : file.enumTemplates) program.enumTemplates.push_back(std::move(def));
        for (auto& fn : file.functionTemplates) program.functionTemplates.push_back(std::move(fn));
    }
    return program;
}

bool hasCode(const Diagnostics& diags, const std::string& code) {
    for (const auto& item : diags.items()) {
        if (item.code == code) return true;
    }
    return false;
}

void dump(const Diagnostics& diags) {
    for (const auto& item : diags.items()) {
        std::cerr << item.code << ": " << item.message << '\n';
    }
}

bool analyze(const std::vector<std::string>& sources, Diagnostics& diags, Program& program) {
    program = parseAll(sources, diags);
    if (!diags.hasErrors()) {
        Sema sema(program, diags, false);
        sema.analyze();
    }
    return !diags.hasErrors();
}

bool expectClean(const std::string& label, const std::vector<std::string>& sources) {
    Diagnostics diags;
    Program program;
    if (!analyze(sources, diags, program)) {
        std::cerr << label << ": expected clean analysis\n";
        dump(diags);
        return false;
    }
    return true;
}

bool expectCode(const std::string& label, const std::vector<std::string>& sources,
                const std::string& code) {
    Diagnostics diags;
    Program program;
    analyze(sources, diags, program);
    if (!hasCode(diags, code)) {
        std::cerr << label << ": expected " << code << '\n';
        dump(diags);
        return false;
    }
    return true;
}

const char* kLib = R"(
namespace Lib;
using std;
public const i32 Limit = 7;
private const i32 Hidden = 9;
public struct Box<T> { public T Value; }
public enum Mode { Off, On }
public struct Plain { public i32 X; }
public i32 Add(i32 x) => x + Limit;
public T Echo<T>(T x) => x;
private i32 Secret() => 3;
)";

const char* kOther = R"(
namespace Other;
public const i32 Limit = 11;
public i32 Add(i32 x) => x;
)";

}

int main() {
    if (!expectClean("whole namespace and selective imports", {
            kLib,
            R"(
using std;
using Lib;
using Lib.Limit;
using Lib.Add;
using Lib.Box;
using Lib.Mode;
using Lib.Plain;
using Lib.Echo;
public i32 Main() {
    Box<i32> b = Box::<i32>(Limit);
    Plain p = Plain(Add(1));
    Mode m = Mode.On;
    return b.Value + p.X == 22 && m == Mode.On && Echo::<i32>(3) == 3 ? 0 : 1;
}
)"}) ||
        !expectClean("namespace aliases in types, calls, enums, constants, patterns", {
            kLib,
            R"(
using std;
using Lib as L;
private T Double<T>(T x) => x + x;
private i32 Use() {
    L.Box<i32> b = L.Box::<i32>(L.Add(L.Limit));
    L.Mode m = L.Mode.On;
    i32 n = match (m) { L.Mode.On => Double(L.Limit), L.Mode.Off => 0, };
    L.Plain p = L.Plain(n);
    return b.Value + p.X + L.Echo::<i32>(0);
}
public i32 Main() => Use();
)"}) ||
        !expectClean("selective import loses to current namespace declaration", {
            kLib,
            R"(
using Lib.Limit;
private i32 Limit() => 1;
public i32 Main() => Limit();
)"}) ||
        !expectClean("whole dotted namespace import and alias", {
            R"(
namespace A.B;
public i32 F() => 1;
public struct S { public i32 X; }
)",
            R"(
using A.B;
using A.B as D;
public i32 Main() {
    S s = S(D.F());
    return s.X + F() == 2 ? 0 : 1;
}
)"}) ||
        !expectClean("selective interface import and alias UFCS", {
            R"(
namespace IfaceLib;
public interface Addable { i32 Add(i32 x); }
public struct S { public i32 N; }
impl Addable for S { public i32 Add(i32 x) => N + x; }
)",
            R"(
using IfaceLib.Addable;
using IfaceLib.S;
using IfaceLib as L;
public i32 Main() {
    S s = S(40);
    return s.Add(2) == 42 && L.Addable.Add(s, 0) == 40 ? 0 : 1;
}
)"}) ||
        !expectClean("generic clone keeps selective and alias imports", {
            kLib,
            R"(
using std;
using Lib.Limit;
using Lib.Box;
using Lib as L;
private T Twice<T>(T x) => x + (Limit as T);
private i32 Use() {
    L.Box<i32> b = L.Box::<i32>(Twice(Limit));
    return b.Value;
}
public i32 Main() => Use();
)"}) ||
        !expectCode("selective unknown symbol", {kLib, R"(
using Lib.Missing;
public i32 Main() => 0;
)"}, "E0470") ||
        !expectCode("selective unknown namespace prefix", {kLib, R"(
using Lib.Sub.Missing;
public i32 Main() => 0;
)"}, "E0470") ||
        !expectCode("selective private symbol", {kLib, R"(
using Lib.Secret;
public i32 Main() => 0;
)"}, "E0471") ||
        !expectCode("selective private constant", {kLib, R"(
using Lib.Hidden;
public i32 Main() => 0;
)"}, "E0471") ||
        !expectCode("duplicate alias", {kLib, R"(
using Lib as X;
using Lib as X;
public i32 Main() => 0;
)"}, "E0473") ||
        !expectCode("alias conflicts with local declaration", {kLib, R"(
public struct X { public i32 N; }
using Lib as X;
public i32 Main() => 0;
)"}, "E0473") ||
        !expectCode("reserved alias", {kLib, R"(
using Lib as std;
public i32 Main() => 0;
)"}, "E0473") ||
        !expectCode("builtin type alias", {kLib, R"(
using Lib as i32;
public i32 Main() => 0;
)"}, "E0473") ||
        !expectCode("unknown alias target", {kLib, R"(
using Missing as X;
public i32 Main() => 0;
)"}, "E0470") ||
        !expectCode("non-namespace alias target", {kLib, R"(
using Lib.Add as A;
public i32 Main() => 0;
)"}, "E0470") ||
        !expectCode("alias targets alias", {kLib, R"(
using Lib as X;
using X as Y;
public i32 Main() => 0;
)"}, "E0474") ||
        !expectCode("selective import through alias", {kLib, R"(
using Lib as X;
using X.Add;
public i32 Main() => 0;
)"}, "E0474") ||
        !expectCode("whole import through alias", {kLib, R"(
using Lib as X;
using X;
public i32 Main() => 0;
)"}, "E0474") ||
        !expectCode("alias as unqualified value", {kLib, R"(
using Lib as X;
public i32 Main() => X;
)"}, "E0474") ||
        !expectCode("alias as unqualified type", {kLib, R"(
using Lib as X;
public X Main() => 0;
)"}, "E0474") ||
        !expectCode("alias as unqualified call", {kLib, R"(
using Lib as X;
public i32 Main() => X();
)"}, "E0474") ||
        !expectCode("ambiguous selective imports", {kLib, kOther, R"(
using Lib.Add;
using Other.Add;
public i32 Main() => Add(1);
)"}, "E0472") ||
        !expectCode("ambiguous selective and whole imports", {kLib, kOther, R"(
using Lib.Add;
using Other;
public i32 Main() => Add(1);
)"}, "E0472")) {
        return 1;
    }
    return 0;
}
