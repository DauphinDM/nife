#include "frontend/sema.h"

#include <algorithm>

namespace nife {
namespace {

enum class State : unsigned char { Unknown, Live, Moved, MaybeMoved };

struct Access {
    const Expr& use;
    int block;
    State before;
    bool borrowed;
};

struct SlotState {
    State entry = State::Unknown;
    State exit = State::Unknown;
};

struct Block {
    std::vector<int> predecessors;
    std::unordered_map<int, SlotState> slots;
    std::size_t visited = 0;
};

struct OwnerFlow {
    const Program& program;
    const std::unordered_set<int>& owners;
    std::vector<int> borrows;
    std::vector<Access> accesses;
    std::vector<Block> blocks;
    std::vector<int> work;
    std::size_t generation = 0;
    int current = 0;

    OwnerFlow(const Program& program, const Function& fn, const std::unordered_set<int>& slots)
        : program(program), owners(slots), blocks(1) {
        for (const auto& param : fn.params) {
            if (param.type == Type::Buffer && param.mode == Mode::Value) init(param.slot);
        }
        statement(*fn.body);
    }

    int block() {
        blocks.emplace_back();
        return static_cast<int>(blocks.size()) - 1;
    }

    void connect(int target) {
        if (current >= 0 && target >= 0) blocks[target].predecessors.push_back(current);
    }

    void init(int slot) {
        if (owners.contains(slot)) blocks[current].slots[slot].exit = State::Live;
    }

    void condition(const Expr& e, int yes, int no) {
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang) {
            condition(*e.a, no, yes);
        } else if (e.kind == Expr::Kind::Binary &&
                   (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe)) {
            const int right = block();
            if (e.op == TokenKind::AmpAmp) condition(*e.a, right, no);
            else condition(*e.a, yes, right);
            current = right;
            condition(*e.b, yes, no);
        } else {
            expression(e);
            connect(yes);
            connect(no);
        }
    }

    template<typename Arms, typename Visit>
    void match(const Expr& scrutinee, const Arms& arms, Visit visit) {
        expression(scrutinee);
        if (arms.empty()) return;
        const int start = current;
        const int end = block();
        const int id = scrutinee.type.enumId;
        std::size_t covered = 0;
        for (const auto& arm : arms) {
            if (arm.isElse && covered && id >= 0 && covered == program.enums[id]->variants.size()) break;
            covered += arm.patterns.size();
            current = start;
            const int body = block();
            connect(body);
            current = body;
            if (arm.body) visit(*arm.body);
            connect(end);
        }
        current = blocks[end].predecessors.empty() ? -1 : end;
    }

    void expression(const Expr& e) {
        if (e.kind == Expr::Kind::Var) {
            if (e.type == Type::Buffer && owners.contains(e.symbol)) {
                State& state = blocks[current].slots[e.symbol].exit;
                const bool borrowed = e.take && std::find(borrows.begin(), borrows.end(), e.symbol) != borrows.end();
                accesses.push_back({e, current, state, borrowed});
                if (e.take) state = State::Moved;
            }
            return;
        }
        if (e.kind == Expr::Kind::Assign && e.a && e.a->kind == Expr::Kind::Var && e.a->type == Type::Buffer) {
            if (e.b) expression(*e.b);
            init(e.a->symbol);
            return;
        }
        if (e.kind == Expr::Kind::Match) {
            match(*e.a, e.matchArms, [&](const Expr& body) { expression(body); });
            return;
        }
        if (e.kind == Expr::Kind::Ternary) {
            const int yes = block(), no = block(), end = block();
            condition(*e.a, yes, no);
            current = yes;
            expression(*e.b);
            connect(end);
            current = no;
            expression(*e.c);
            connect(end);
            current = end;
            return;
        }
        if (e.kind == Expr::Kind::Binary && (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe)) {
            const int end = block();
            condition(e, end, end);
            current = end;
            return;
        }
        if (e.a) expression(*e.a);
        if (e.b) expression(*e.b);
        const auto keep = borrows.size();
        for (const auto& arg : e.args) {
            expression(*arg);
            if (arg->kind == Expr::Kind::Var && arg->type == Type::Buffer &&
                arg->mode != Mode::Value && owners.contains(arg->symbol)) {
                borrows.push_back(arg->symbol);
            }
        }
        borrows.resize(keep);
    }

    void statement(const Stmt& s, int header = -1, int exit = -1) {
        if (current < 0) return;
        switch (s.kind) {
            case Stmt::Kind::Block:
                for (const auto& child : s.stmts) statement(*child, header, exit);
                break;
            case Stmt::Kind::If: {
                const int yes = block(), no = block(), end = block();
                condition(*s.expr, yes, no);
                current = yes;
                statement(*s.thenBranch, header, exit);
                connect(end);
                current = no;
                if (s.elseBranch) statement(*s.elseBranch, header, exit);
                connect(end);
                current = blocks[end].predecessors.empty() ? -1 : end;
                break;
            }
            case Stmt::Kind::While: {
                const int head = block(), body = block(), end = block();
                connect(head);
                current = head;
                condition(*s.expr, body, end);
                current = body;
                statement(*s.thenBranch, head, end);
                connect(head);
                current = end;
                break;
            }
            case Stmt::Kind::Match:
                match(*s.expr, s.arms, [&](const Stmt& arm) { statement(arm, header, exit); });
                break;
            case Stmt::Kind::Break:
            case Stmt::Kind::Continue:
                connect(s.kind == Stmt::Kind::Break ? exit : header);
                current = -1;
                break;
            case Stmt::Kind::VarDecl:
            case Stmt::Kind::ExprStmt:
            case Stmt::Kind::Drop:
            case Stmt::Kind::Return:
                if (s.expr) expression(*s.expr);
                if (s.kind == Stmt::Kind::VarDecl && s.declaredType == Type::Buffer) init(s.localSlot);
                if (s.kind == Stmt::Kind::Return) current = -1;
                break;
        }
    }

    State stateAt(const Access& access) {
        if (access.before != State::Unknown) return access.before;
        const int slot = access.use.symbol;
        Block& start = blocks[access.block];
        SlotState& facts = start.slots.at(slot);
        if (facts.entry != State::Unknown) return facts.entry;
        ++generation;
        work = start.predecessors;
        while (!work.empty()) {
            Block& b = blocks[work.back()];
            work.pop_back();
            if (b.visited == generation) continue;
            b.visited = generation;
            const auto it = b.slots.find(slot);
            if (it == b.slots.end() || it->second.exit == State::Unknown) {
                work.insert(work.end(), b.predecessors.begin(), b.predecessors.end());
                continue;
            }
            const State incoming = it->second.exit;
            if (facts.entry == State::Unknown) facts.entry = incoming;
            else if (facts.entry != incoming) facts.entry = State::MaybeMoved;
            if (facts.entry == State::MaybeMoved) break;
        }
        if (facts.exit == State::Unknown) facts.exit = facts.entry;
        return facts.entry;
    }
};

}

void Sema::checkOwnership(const Function& fn) {
    OwnerFlow flow(program_, fn, moveSlots_);
    for (const auto& access : flow.accesses) {
        const Expr& e = access.use;
        const State state = flow.stateAt(access);
        if (state == State::Moved) {
            reportError(e.loc, "E0373", "use of moved buffer '" + e.name + "'");
        } else if (state == State::MaybeMoved) {
            reportError(e.loc, "E0600", "buffer '" + e.name + "' may have been moved");
        } else if (access.borrowed) {
            reportError(e.loc, "E0363", "cannot move buffer '" + e.name + "' borrowed by an earlier argument");
        }
    }
}

}
