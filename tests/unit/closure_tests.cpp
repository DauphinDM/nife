#include "codegen/codegen.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "frontend/sema.h"
#include "machine/module.h"

#include <algorithm>
#include <iostream>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace nife;

namespace {

void analyzeSource(const std::string& source, Diagnostics& diags, Program& program,
                   bool shared = false) {
    Lexer lexer(source, diags);
    Parser parser(lexer.lex(), diags);
    program = parser.parse();
    if (!diags.hasErrors()) {
        Sema sema(program, diags, shared);
        sema.analyze();
    }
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

bool expectClean(const std::string& label, const std::string& source,
                 Program* out = nullptr, bool shared = false) {
    Diagnostics diags;
    Program program;
    analyzeSource(source, diags, program, shared);
    if (diags.hasErrors()) {
        std::cerr << label << ": expected clean analysis\n";
        dump(diags);
        return false;
    }
    if (out) *out = std::move(program);
    return true;
}

bool expectCode(const std::string& label, const std::string& source,
                const std::string& code) {
    Diagnostics diags;
    Program program;
    analyzeSource(source, diags, program);
    if (!hasCode(diags, code)) {
        std::cerr << label << ": expected " << code << '\n';
        dump(diags);
        return false;
    }
    return true;
}

const Function* findFunction(const Program& program, const std::string& name) {
    for (const auto& up : program.functions) {
        if (up && up->name == name) return up.get();
    }
    return nullptr;
}

const Function* findClosure(const Program& program, std::size_t ordinal = 0) {
    std::size_t seen = 0;
    for (const auto& up : program.functions) {
        if (!up || !up->isClosure) continue;
        if (seen == ordinal) return up.get();
        ++seen;
    }
    return nullptr;
}

void collectDelegateValues(const Expr* e, std::vector<const Expr*>& out) {
    if (!e) return;
    if (e->kind == Expr::Kind::DelegateValue) out.push_back(e);
    collectDelegateValues(e->a.get(), out);
    collectDelegateValues(e->b.get(), out);
    collectDelegateValues(e->c.get(), out);
    for (const auto& arg : e->args) collectDelegateValues(arg.get(), out);
    for (const auto& arm : e->matchArms) {
        collectDelegateValues(arm.guard.get(), out);
        collectDelegateValues(arm.body.get(), out);
    }
}

void collectDelegateValues(const Stmt* s, std::vector<const Expr*>& out) {
    if (!s) return;
    collectDelegateValues(s->expr.get(), out);
    collectDelegateValues(s->thenBranch.get(), out);
    collectDelegateValues(s->elseBranch.get(), out);
    for (const auto& child : s->stmts) collectDelegateValues(child.get(), out);
    for (const auto& arm : s->arms) {
        collectDelegateValues(arm.guard.get(), out);
        collectDelegateValues(arm.body.get(), out);
    }
}

void collectEnvLoads(const Expr* e, std::vector<const Expr*>& out) {
    if (!e) return;
    if (e->kind == Expr::Kind::EnvLoad) out.push_back(e);
    collectEnvLoads(e->a.get(), out);
    collectEnvLoads(e->b.get(), out);
    collectEnvLoads(e->c.get(), out);
    for (const auto& arg : e->args) collectEnvLoads(arg.get(), out);
    for (const auto& arm : e->matchArms) {
        collectEnvLoads(arm.guard.get(), out);
        collectEnvLoads(arm.body.get(), out);
    }
}

void collectEnvLoads(const Stmt* s, std::vector<const Expr*>& out) {
    if (!s) return;
    collectEnvLoads(s->expr.get(), out);
    collectEnvLoads(s->thenBranch.get(), out);
    collectEnvLoads(s->elseBranch.get(), out);
    for (const auto& child : s->stmts) collectEnvLoads(child.get(), out);
    for (const auto& arm : s->arms) {
        collectEnvLoads(arm.guard.get(), out);
        collectEnvLoads(arm.body.get(), out);
    }
}

bool hasSymbolContaining(const MachineModule& module, const std::string& needle) {
    for (const auto& symbol : module.symbols) {
        if (symbol.name.find(needle) != std::string::npos) return true;
    }
    return false;
}

}

int main() {
    const std::string layoutSource = R"(
public delegate i32 D(i32 x);
public struct Pair { public i32 X; public i64 Y; }
public i32 Main() {
    i32 n = 1;
    bool b = true;
    Pair p = Pair(2, 3 as i64);
    D f = (i32 x) => x + n + (b ? p.X : 0) + (p.Y as i32);
    return f(1);
}
)";
    {
        Program program;
        if (!expectClean("closure capture layout", layoutSource, &program)) return 1;
        const Function* mainFn = findFunction(program, "Main");
        const Function* closure = findClosure(program);
        if (!mainFn || !closure || closure->params.empty() ||
            closure->params.front().name != "__env" ||
            closure->params.front().type != Type::U64) {
            std::cerr << "closure function or hidden environment parameter missing\n";
            return 1;
        }
        std::vector<const Expr*> literals;
        collectDelegateValues(mainFn->body.get(), literals);
        if (literals.size() != 1 || literals.front()->captures.empty()) {
            std::cerr << "capturing delegate value not found\n";
            return 1;
        }
        const Expr& value = *literals.front();
        if (value.captures.size() != 3 || value.captures[0].name != "n" ||
            value.captures[0].envOffset != 0 ||
            value.captures[1].name != "b" || value.captures[1].envOffset != 4 ||
            value.captures[2].name != "p" || value.captures[2].envOffset != 8 ||
            value.envSize != 24 || value.envSlot < 0 ||
            !value.delegateFrameEnv) {
            std::cerr << "capture layout offsets/order mismatch\n";
            return 1;
        }
        if (!(value.captures[0].sourceSlot < value.captures[1].sourceSlot &&
              value.captures[1].sourceSlot < value.captures[2].sourceSlot)) {
            std::cerr << "captures are not in lexical source-slot order\n";
            return 1;
        }
        for (const auto& capture : value.captures) {
            if (std::find(mainFn->pinnedSlots.begin(), mainFn->pinnedSlots.end(),
                          capture.sourceSlot) == mainFn->pinnedSlots.end()) {
                std::cerr << "capture source slot is not pinned\n";
                return 1;
            }
        }
        if (mainFn->localCount < value.envSlot + 3) {
            std::cerr << "environment slots are not retained in the creating frame\n";
            return 1;
        }
        std::vector<const Expr*> loads;
        collectEnvLoads(closure->body.get(), loads);
        if (loads.size() != 4) {
            std::cerr << "expected four EnvLoad reads, got " << loads.size() << '\n';
            return 1;
        }
        std::set<std::uint32_t> offsets;
        for (const Expr* load : loads) offsets.insert(load->envOffset);
        const std::set<std::uint32_t> expectedOffsets = {0, 4, 8};
        if (offsets != expectedOffsets) {
            std::cerr << "EnvLoad offsets do not match capture layout\n";
            return 1;
        }
        Program second;
        if (!expectClean("closure layout determinism", layoutSource, &second)) return 1;
        const Function* closure2 = findClosure(second);
        const Function* main2 = findFunction(second, "Main");
        std::vector<const Expr*> literals2;
        collectDelegateValues(main2->body.get(), literals2);
        if (!closure2 || closure2->linkName() != closure->linkName() ||
            literals2.size() != 1 ||
            literals2.front()->envSize != value.envSize ||
            literals2.front()->envSlot != value.envSlot) {
            std::cerr << "closure layout/symbols are not deterministic\n";
            return 1;
        }
    }

    {
        const std::string reverseSource = R"(
public delegate i32 D(i32 x);
public i32 Main() {
    i32 a = 1;
    i32 c = 2;
    D f = (i32 x) => x + c + a;
    return f(0);
}
)";
        Program program;
        if (!expectClean("closure lexical ordering", reverseSource, &program)) return 1;
        std::vector<const Expr*> literals;
        collectDelegateValues(findFunction(program, "Main")->body.get(), literals);
        if (literals.size() != 1 || literals.front()->captures.size() != 2 ||
            literals.front()->captures[0].name != "a" ||
            literals.front()->captures[0].envOffset != 0 ||
            literals.front()->captures[1].name != "c" ||
            literals.front()->captures[1].envOffset != 4) {
            std::cerr << "captures not ordered by lexical declaration\n";
            return 1;
        }
    }

    {
        const std::string sharedSource = R"(
public delegate i32 Transform(i32 x);
export public i32 Api(i32 x) {
    i32 base = x;
    Transform f = (i32 y) => y + base;
    return f(1);
}
)";
        for (auto target : {Target::LinuxX64, Target::WindowsX64}) {
            Diagnostics diags;
            Program program;
            analyzeSource(sharedSource, diags, program, true);
            if (diags.hasErrors()) {
                std::cerr << "shared closure source failed\n";
                dump(diags);
                return 1;
            }
            const MachineModule module = Codegen(program, diags, target, true).generate();
            if (diags.hasErrors() || module.exports.size() != 1 ||
                module.exports.front().name != "Api") {
                std::cerr << "shared closure export surface mismatch\n";
                return 1;
            }
            std::set<std::string> names;
            for (const auto& symbol : module.symbols) {
                if (!names.insert(symbol.name).second) {
                    std::cerr << "duplicate closure codegen symbol " << symbol.name << '\n';
                    return 1;
                }
            }
            if (!hasSymbolContaining(module, "$delegate$lit$")) {
                std::cerr << "reachable capturing closure function missing\n";
                return 1;
            }
        }
    }

    {
        const std::string flowSource = R"(
public delegate i32 D(i32 x);
private i32 Inc(i32 x) => x + 1;
private i32 Use(D f, i32 x) => f(x);
public i32 Main() {
    mut D f = Inc;
    if (Inc(1) == 2) {
        i32 n = 40;
        f = (i32 x) => x + n;
    }
    f = Inc;
    return Use(f, 41);
}
)";
        if (!expectClean("frameEnv overwrite clears provenance", flowSource)) return 1;
        const std::string recursionSource = R"(
public delegate i32 Rec(i32 n);
public i32 Main() {
    mut Rec f = (i32 n) => 0;
    f = (i32 n) => n <= 0 ? 0 : n + f(n - 1);
    return f(4);
}
)";
        if (!expectClean("recursive capturing closure", recursionSource)) return 1;
        const std::string inParamSource = R"(
public delegate i32 D(i32 x);
private i32 Apply(in D f, i32 x) => f(x);
private i32 Forward(in D f, i32 x) => Apply(in f, x);
public i32 Main() {
    i32 n = 40;
    D f = (i32 x) => x + n;
    return Forward(in f, 2);
}
)";
        if (!expectClean("in delegate forwarding", inParamSource)) return 1;
    }

    const std::vector<std::tuple<std::string, std::string, std::string>> diagnostics = {
        {"capture str",
         "public delegate i32 D(i32 x); public i32 Main() { str s = \"a\"; D f = (i32 x) => s == \"a\" ? x : 0; return 0; }",
         "E0710"},
        {"capture buffer",
         "using std; public delegate i32 D(i32 x); public i32 Main() { mut buffer b = Buffer.New(1); D f = (i32 x) => Buffer.Length(in b); return 0; }",
         "E0710"},
        {"capture immutable delegate",
         "public delegate i32 D(i32 x); private i32 Inc(i32 x) => x; public i32 Main() { D g = Inc; D f = (i32 x) => g(x); return 0; }",
         "E0710"},
        {"capture this",
         "public delegate i32 D(i32 x); public struct S { public i32 N; public D Make() => (i32 x) => this.N + x; } public i32 Main() => 0;",
         "E0710"},
        {"capture move struct",
         "using std; public delegate i32 D(i32 x); public struct O { public buffer B; public i32 N; } public i32 Main() { O o = O(Buffer.New(1), 2); D f = (i32 x) => x + o.N; return 0; }",
         "E0710"},
        {"return frameEnv",
         "public delegate i32 D(i32 x); private D Make(i32 n) => (i32 x) => x + n; public i32 Main() => 0;",
         "E0711"},
        {"store frameEnv in struct field",
         "public delegate i32 D(i32 x); public struct H { public D F; } public i32 Main() { i32 n = 1; mut H h = H((i32 x) => x); D f = (i32 x) => x + n; h.F = f; return 0; }",
         "E0711"},
        {"capture frameEnv delegate",
         "public delegate i32 D(i32 x); public i32 Main() { i32 n = 1; mut D outer = (i32 x) => x + n; D inner = (i32 x) => outer(x); return 0; }",
         "E0711"},
        {"branch join pass frameEnv",
         "public delegate i32 D(i32 x); private i32 Use(D f, i32 x) => f(x); public i32 Main() { mut D f = (i32 x) => x; if (true) { i32 n = 1; f = (i32 x) => x + n; } return Use(f, 1); }",
         "E0713"},
        {"mutate captured variable",
         "public delegate i32 D(i32 x); public i32 Main() { mut i32 n = 1; D f = (i32 x) => { n = x; return n; }; return 0; }",
         "E0712"},
        {"borrow captured variable",
         "public delegate i32 D(i32 x); private i32 Read(in i32 n) => n; public i32 Main() { i32 n = 1; D f = (i32 x) => Read(in n); return 0; }",
         "E0712"},
        {"mut method on captured value",
         "public delegate i32 D(i32 x); public struct V { public i32 X; public mut void Bump() { X = X + 1; } } public i32 Main() { mut V v = V(1); D f = (i32 x) => { v.Bump(); return x; }; return 0; }",
         "E0712"},
        {"in delegate param return",
         "public delegate i32 D(i32 x); private D Escape(in D f) => f; public i32 Main() => 0;",
         "E0713"},
        {"in delegate param copy",
         "public delegate i32 D(i32 x); private i32 Copy(in D f) { D g = f; return g(1); } public i32 Main() => 0;",
         "E0713"},
        {"frameEnv by-value argument",
         "public delegate i32 D(i32 x); private i32 Use(D f, i32 x) => f(x); public i32 Main() { i32 n = 1; D f = (i32 x) => x + n; return Use(f, 1); }",
         "E0713"},
        {"capture in delegate param",
         "public delegate i32 D(i32 x); private i32 Wrap(in D f) { D g = (i32 x) => f(x); return g(1); } public i32 Main() => 0;",
         "E0713"},
    };
    for (const auto& [label, source, code] : diagnostics) {
        if (!expectCode(label, source, code)) return 1;
    }

    return 0;
}
