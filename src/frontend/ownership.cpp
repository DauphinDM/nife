#include "frontend/sema.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nife {

struct Sema::OwnershipFlow {
    enum class State : unsigned char { Unknown, Live, Moved, MaybeMoved };

    enum class EventKind { OwnerAccess, OwnerInit, OwnerReassign, OwnerMutation, ScopeDrop, ViewDecl, ViewUse, CallBorrow };

    struct Block {
        std::vector<int> preds;
        std::vector<int> succs;
        std::vector<int> events;
    };

    struct Event {
        EventKind kind = EventKind::OwnerAccess;
        int block = -1;
        int seq = -1;
        SourceLoc loc;
        const Expr* expr = nullptr;
        int slot = -1;
        int viewSlot = -1;
        int ownerSlot = -1;
        int callId = -1;
        int argIndex = -1;
        Mode mode = Mode::Value;
        bool take = false;
        bool borrowed = false;
        bool suppressConflict = false;
        bool excludeOwnView = false;
        std::string name;
        State stateBefore = State::Unknown;
        std::vector<std::uint64_t> liveAfter;
    };

    struct PendingDiag {
        SourceLoc loc;
        std::string code;
        std::string message;
        int seq = -1;
    };

    struct ArgPlace {
        int slot = -1;
        int viewSlot = -1;
        const ViewInfo* view = nullptr;
    };

    Sema& sema;
    const Program& program;
    const Function& fn;
    const std::unordered_set<int>& owners;
    const std::unordered_map<int, PlaceInfo>& places;
    const std::unordered_map<int, ViewInfo>& views;

    std::vector<Block> blocks;
    std::vector<Event> events;
    std::vector<int> activeBorrows;
    std::vector<int> activeRefBorrows;
    std::vector<std::unordered_set<int>> callPassedViews;
    std::vector<std::vector<int>> scopeBuffers;
    std::vector<PendingDiag> pending;
    std::vector<int> viewList;
    std::unordered_map<int, int> viewBit;
    std::vector<char> reachable;
    int current = 0;
    int seqCounter = 0;

    OwnershipFlow(Sema& semaRef, const Function& function)
        : sema(semaRef), program(semaRef.program_), fn(function), owners(semaRef.moveSlots_),
          places(semaRef.ownerPlaces_), views(semaRef.viewSlots_) {}

    static State joinState(State a, State b) {
        if (a == State::Unknown) return b;
        if (b == State::Unknown) return a;
        if (a == b) return a;
        return State::MaybeMoved;
    }

    bool movePlace(int slot) const {
        const auto it = places.find(slot);
        return it != places.end() && program.isMove(it->second.type);
    }

    bool trackedPlace(int slot) const {
        const auto it = places.find(slot);
        if (it == places.end()) return false;
        const Type& type = it->second.type;
        return type == Type::Buffer || type.kind == Type::Kind::Struct || type.isArray();
    }

    int addBlock() {
        blocks.emplace_back();
        return static_cast<int>(blocks.size()) - 1;
    }

    void connect(int target) {
        if (current < 0 || target < 0) return;
        blocks[static_cast<std::size_t>(current)].succs.push_back(target);
        blocks[static_cast<std::size_t>(target)].preds.push_back(current);
    }

    int addEvent(Event ev) {
        if (current < 0) return -1;
        ev.block = current;
        ev.seq = seqCounter++;
        if ((ev.kind == EventKind::OwnerMutation || ev.kind == EventKind::OwnerReassign) &&
            movePlace(ev.slot) &&
            std::find(activeBorrows.begin(), activeBorrows.end(), ev.slot) != activeBorrows.end()) {
            addDiag(ev.loc, "E0363", "cannot replace a borrowed owner or subobject", ev.seq);
        }
        const int index = static_cast<int>(events.size());
        events.push_back(std::move(ev));
        blocks[static_cast<std::size_t>(current)].events.push_back(index);
        return index;
    }

    void addDiag(SourceLoc loc, std::string code, std::string message, int seq) {
        pending.push_back({loc, std::move(code), std::move(message), seq});
    }

    void buildViewList() {
        viewList.clear();
        viewBit.clear();
        for (const auto& entry : views) {
            if (entry.second.valid && entry.second.ownerSlot >= 0) {
                viewList.push_back(entry.first);
            }
        }
        std::sort(viewList.begin(), viewList.end());
        for (std::size_t i = 0; i < viewList.size(); ++i) {
            viewBit[viewList[i]] = static_cast<int>(i);
        }
    }

    void pushScope() { scopeBuffers.emplace_back(); }
    void popScope() {
        if (!scopeBuffers.empty()) scopeBuffers.pop_back();
    }

    void emitScopeDrops(SourceLoc loc) {
        if (current < 0 || scopeBuffers.empty()) return;
        const auto& slots = scopeBuffers.back();
        for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
            Event ev;
            ev.kind = EventKind::ScopeDrop;
            ev.loc = loc;
            ev.slot = *it;
            addEvent(std::move(ev));
        }
    }

    void emitScopeDropsForSlots(const std::vector<int>& slots, SourceLoc loc) {
        if (current < 0) return;
        for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
            Event ev;
            ev.kind = EventKind::ScopeDrop;
            ev.loc = loc;
            ev.slot = *it;
            addEvent(std::move(ev));
        }
    }

    void scopedStatement(const Stmt& s, int header, int exit, SourceLoc scopeLoc) {
        if (current < 0) return;
        pushScope();
        statement(s, header, exit);
        if (current >= 0) emitScopeDrops(scopeLoc);
        popScope();
    }

    static const Expr* chainRoot(const Expr* expr) {
        if (!expr || (expr->kind != Expr::Kind::Member && expr->kind != Expr::Kind::Index)) return nullptr;
        while (expr && (expr->kind == Expr::Kind::Member || expr->kind == Expr::Kind::Index)) {
            expr = expr->a.get();
        }
        return expr && expr->kind == Expr::Kind::Var ? expr : nullptr;
    }

    std::string rootName(const Expr* expr) const {
        if (const Expr* root = placeRoot(expr)) return root->name;
        return {};
    }

    ArgPlace rootPlace(const Expr* expr) const {
        ArgPlace result;
        const Expr* root = placeRoot(expr);
        if (!root || root->symbol < 0) return result;
        const auto vit = views.find(root->symbol);
        if (vit != views.end() && vit->second.valid && vit->second.ownerSlot >= 0) {
            result.slot = vit->second.ownerSlot;
            result.viewSlot = root->symbol;
            result.view = &vit->second;
            return result;
        }
        const auto pit = places.find(root->symbol);
        if (pit == places.end()) return result;
        result.slot = root->symbol;
        return result;
    }

    void condition(const Expr& e, int yes, int no) {
        if (e.kind == Expr::Kind::Unary && e.op == TokenKind::Bang && e.a) {
            condition(*e.a, no, yes);
        } else if (e.kind == Expr::Kind::Binary &&
                   (e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe)) {
            const int right = addBlock();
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

    enum class Coverage { None, Partial, Full };

    static Coverage patternCoverage(const Pattern& pattern, int outerVariant = -1) {
        switch (pattern.kind) {
            case Pattern::Kind::Binding:
            case Pattern::Kind::Wildcard:
                return Coverage::Full;
            case Pattern::Kind::Path:
                if (outerVariant < 0 || pattern.variant < 0) return Coverage::Partial;
                if (pattern.variant != outerVariant) return Coverage::None;
                for (const auto& child : pattern.subpatterns) {
                    if (!child || patternCoverage(*child) != Coverage::Full) return Coverage::Partial;
                }
                return Coverage::Full;
            case Pattern::Kind::Struct:
                for (const auto& field : pattern.fields) {
                    if (!field.pattern || patternCoverage(*field.pattern) != Coverage::Full) {
                        return Coverage::Partial;
                    }
                }
                return Coverage::Full;
            case Pattern::Kind::Or: {
                Coverage coverage = Coverage::None;
                for (const auto& alt : pattern.alternatives) {
                    if (alt) coverage = std::max(coverage, patternCoverage(*alt, outerVariant));
                }
                return coverage;
            }
            case Pattern::Kind::Literal:
                return Coverage::Partial;
        }
        return Coverage::Partial;
    }

    static bool patternIrrefutable(const Pattern& pattern) {
        switch (pattern.kind) {
            case Pattern::Kind::Binding:
            case Pattern::Kind::Wildcard:
                return true;
            case Pattern::Kind::Struct:
                return std::all_of(pattern.fields.begin(), pattern.fields.end(),
                                   [](const PatternField& field) {
                                       return field.pattern && patternIrrefutable(*field.pattern);
                                   });
            case Pattern::Kind::Or:
                return std::any_of(pattern.alternatives.begin(), pattern.alternatives.end(),
                                   [](const std::unique_ptr<Pattern>& alt) {
                                       return alt && patternIrrefutable(*alt);
                                   });
            default:
                return false;
        }
    }

    template<typename Arms, typename Visit>
    void matchFlow(const Expr& scrutinee, const Arms& arms, Visit visit) {
        expression(scrutinee);
        if (arms.empty() || current < 0) return;
        const int start = current;
        if (isInteger(scrutinee.type) || scrutinee.type == Type::Bool || scrutinee.type == Type::Str) {
            // Scalar arms are tested in source order; literal arms match only their value.
            const int end = addBlock();
            int pending = start;
            for (const auto& arm : arms) {
                if (pending < 0) break;
                const int body = addBlock();
                int next = -1;
                bool irrefutable = arm.isElse;
                for (const auto& pattern : arm.patterns) {
                    if (patternIrrefutable(pattern)) irrefutable = true;
                }
                if (irrefutable && !arm.guard) {
                    current = pending;
                    connect(body);
                    pending = -1;
                } else if (arm.guard) {
                    const int guard = addBlock();
                    next = addBlock();
                    current = pending;
                    connect(guard);
                    current = guard;
                    condition(*arm.guard, body, next);
                    pending = next;
                } else {
                    current = pending;
                    connect(body);
                    next = addBlock();
                    current = pending;
                    connect(next);
                    pending = next;
                }
                current = body;
                if (arm.body) visit(*arm.body, arm.loc);
                connect(end);
            }
            if (pending >= 0) {
                current = pending;
                connect(end);
            }
            current = blocks[static_cast<std::size_t>(end)].preds.empty() ? -1 : end;
            return;
        }
        const int enumId = scrutinee.type.enumId;
        const EnumDef* def = nullptr;
        if (scrutinee.type.isEnum() && enumId >= 0 &&
            static_cast<std::size_t>(enumId) < program.enums.size()) {
            def = program.enums[static_cast<std::size_t>(enumId)].get();
        }
        const int end = addBlock();
        const std::size_t variantCount = def && !def->variants.empty() ? def->variants.size() : 1;
        std::vector<int> dispatch(variantCount, -1);
        for (std::size_t v = 0; v < variantCount; ++v) {
            dispatch[v] = addBlock();
            current = start;
            connect(dispatch[v]);
        }
        for (const auto& arm : arms) {
            const int body = addBlock();
            for (std::size_t v = 0; v < variantCount; ++v) {
                const int from = dispatch[v];
                if (from < 0) continue;
                Coverage coverage = arm.isElse ? Coverage::Full : Coverage::None;
                for (const auto& pattern : arm.patterns) {
                    coverage = std::max(coverage, patternCoverage(pattern, static_cast<int>(v)));
                }
                if (coverage == Coverage::None) continue;
                current = from;
                if (!arm.guard) {
                    connect(body);
                    if (coverage == Coverage::Full) dispatch[v] = -1;
                    continue;
                }
                const int guard = addBlock();
                const int next = addBlock();
                connect(guard);
                if (coverage == Coverage::Partial) connect(next);
                current = guard;
                condition(*arm.guard, body, next);
                dispatch[v] = next;
            }
            if (blocks[static_cast<std::size_t>(body)].preds.empty()) continue;
            current = body;
            if (arm.body) visit(*arm.body, arm.loc);
            connect(end);
        }
        for (std::size_t v = 0; v < variantCount; ++v) {
            if (dispatch[v] < 0) continue;
            current = dispatch[v];
            connect(end);
        }
        current = blocks[static_cast<std::size_t>(end)].preds.empty() ? -1 : end;
    }

    void visitIndices(const Expr& place) {
        if (place.kind != Expr::Kind::Index && place.kind != Expr::Kind::Member) return;
        if (place.a) visitIndices(*place.a);
        if (place.kind == Expr::Kind::Index && place.b) expression(*place.b);
    }

    void handlePlaceAssign(const Expr& e) {
        const auto place = rootPlace(e.a.get());
        const auto keep = activeBorrows.size();
        if (place.slot >= 0) activeBorrows.push_back(place.slot);
        visitIndices(*e.a);
        if (e.b) expression(*e.b);
        activeBorrows.resize(keep);
        const Expr* root = placeRoot(e.a.get());
        if (!root || root->symbol < 0) return;
        if (movePlace(place.slot) && place.viewSlot < 0) expression(*root);
        const auto vit = views.find(root->symbol);
        if (vit != views.end() && vit->second.valid && vit->second.ownerSlot >= 0) {
            Event use;
            use.kind = EventKind::ViewUse;
            use.loc = root->loc;
            use.expr = root;
            use.slot = vit->second.ownerSlot;
            use.ownerSlot = vit->second.ownerSlot;
            use.viewSlot = root->symbol;
            use.mode = vit->second.mode;
            use.name = root->name;
            addEvent(std::move(use));
            if (vit->second.mode != Mode::Ref) return;
            Event mut;
            mut.kind = EventKind::OwnerMutation;
            mut.loc = e.loc;
            mut.expr = root;
            mut.slot = vit->second.ownerSlot;
            mut.viewSlot = root->symbol;
            mut.mode = Mode::Ref;
            mut.excludeOwnView = true;
            mut.name = root->name;
            addEvent(std::move(mut));
            return;
        }
        const auto pit = places.find(root->symbol);
        if (pit == places.end() || !trackedPlace(root->symbol) || !pit->second.isMutable) return;
        Event mut;
        mut.kind = (e.a->kind == Expr::Kind::Member || e.a->kind == Expr::Kind::Index) &&
                           program.isMove(e.a->type)
                       ? EventKind::OwnerReassign
                       : EventKind::OwnerMutation;
        mut.loc = e.loc;
        mut.expr = root;
        mut.slot = root->symbol;
        mut.mode = Mode::Ref;
        mut.name = root->name;
        addEvent(std::move(mut));
    }

    void handleAssign(const Expr& e) {
        if (!e.a) {
            if (e.b) expression(*e.b);
            return;
        }
        if (e.a->kind == Expr::Kind::Member || e.a->kind == Expr::Kind::Index) {
            handlePlaceAssign(e);
            return;
        }
        if (e.a->kind != Expr::Kind::Var || e.a->symbol < 0) {
            if (e.a->kind != Expr::Kind::Var) expression(*e.a);
            if (e.b) expression(*e.b);
            return;
        }
        const int lhsSlot = e.a->symbol;
        const auto vit = views.find(lhsSlot);
        if (vit != views.end() && vit->second.valid) {
            if (e.b) expression(*e.b);
            return;
        }
        const auto pit = places.find(lhsSlot);
        if (pit == places.end()) {
            if (e.b) expression(*e.b);
            return;
        }
        if (e.b) expression(*e.b);
        if (!trackedPlace(lhsSlot)) return;
        if (!pit->second.isMutable ||
            (pit->second.kind == LocalKind::BorrowedParam && program.isMove(pit->second.type))) {
            return;
        }
        if (e.op != TokenKind::Eq) return;
        Event ev;
        ev.kind = EventKind::OwnerReassign;
        ev.loc = e.loc;
        ev.slot = lhsSlot;
        ev.name = e.a->name;
        addEvent(std::move(ev));
    }

    void handleCall(const Expr& e) {
        if (e.a) expression(*e.a);
        if (e.b) expression(*e.b);
        const int callId = static_cast<int>(callPassedViews.size());
        callPassedViews.emplace_back();
        std::unordered_map<int, Mode> callBorrows;
        const std::size_t keep = activeBorrows.size();
        const std::size_t keepRef = activeRefBorrows.size();
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Expr* arg = e.args[i].get();
            if (!arg) continue;
            expression(*arg);
            if (arg->mode == Mode::Value) continue;
            const ArgPlace ap = rootPlace(arg);
            if (ap.slot < 0 || !trackedPlace(ap.slot)) continue;
            bool suppress = false;
            if (arg->mode == Mode::Ref) {
                if (ap.view) {
                    if (ap.view->mode != Mode::Ref) suppress = true;
                } else {
                    const auto pit = places.find(ap.slot);
                    if (pit != places.end() && !pit->second.isMutable) suppress = true;
                }
            }
            if (ap.viewSlot >= 0) callPassedViews[static_cast<std::size_t>(callId)].insert(ap.viewSlot);
            const auto bit = callBorrows.find(ap.slot);
            const auto placeIt = places.find(ap.slot);
            const bool pendingAggregateRoot = placeIt != places.end() &&
                                              movePlace(ap.slot) &&
                                              placeIt->second.type.isAggregate();
            const bool activeRef = pendingAggregateRoot &&
                                   std::find(activeRefBorrows.begin(), activeRefBorrows.end(), ap.slot) !=
                                       activeRefBorrows.end();
            const bool activeEarlierRef = pendingAggregateRoot &&
                                          std::find(activeBorrows.begin(), activeBorrows.begin() + keep, ap.slot) !=
                                              activeBorrows.begin() + keep;
            const bool conflict = (bit != callBorrows.end() &&
                                   (arg->mode == Mode::Ref || bit->second == Mode::Ref)) ||
                                  (pendingAggregateRoot &&
                                   (activeRef || (arg->mode == Mode::Ref && activeEarlierRef)));
            if (bit == callBorrows.end()) callBorrows[ap.slot] = arg->mode;
            else if (arg->mode == Mode::Ref) bit->second = Mode::Ref;
            Event ev;
            ev.kind = EventKind::CallBorrow;
            ev.loc = arg->loc;
            ev.expr = arg;
            ev.slot = ap.slot;
            ev.viewSlot = ap.viewSlot;
            ev.callId = callId;
            ev.argIndex = static_cast<int>(i);
            ev.mode = arg->mode;
            ev.suppressConflict = suppress;
            ev.name = rootName(arg);
            const int index = addEvent(std::move(ev));
            if (conflict && index >= 0) {
                addDiag(arg->loc, "E0363",
                        "conflicting borrows of '" + rootName(arg) + "' in one call",
                        events[static_cast<std::size_t>(index)].seq);
            }
            activeBorrows.push_back(ap.slot);
            if (arg->mode == Mode::Ref && e.builtin.empty() && pendingAggregateRoot) {
                activeRefBorrows.push_back(ap.slot);
            }
        }
        activeBorrows.resize(keep);
        activeRefBorrows.resize(keepRef);
    }

    void expression(const Expr& e) {
        if (current < 0) return;
        switch (e.kind) {
            case Expr::Kind::Var: {
                const auto vit = e.symbol >= 0 ? views.find(e.symbol) : views.end();
                if (vit != views.end() && vit->second.valid && vit->second.ownerSlot >= 0) {
                    Event use;
                    use.kind = EventKind::ViewUse;
                    use.loc = e.loc;
                    use.expr = &e;
                    use.slot = vit->second.ownerSlot;
                    use.ownerSlot = vit->second.ownerSlot;
                    use.viewSlot = e.symbol;
                    use.mode = vit->second.mode;
                    use.name = e.name;
                    addEvent(std::move(use));
                    return;
                }
                if (program.isMove(e.type) && owners.contains(e.symbol)) {
                    Event access;
                    access.kind = EventKind::OwnerAccess;
                    access.loc = e.loc;
                    access.expr = &e;
                    access.slot = e.symbol;
                    access.name = e.name;
                    access.take = e.take;
                    access.borrowed = e.take &&
                                      std::find(activeBorrows.begin(), activeBorrows.end(), e.symbol) !=
                                          activeBorrows.end();
                    addEvent(std::move(access));
                } else if (e.type.isArray() && e.mode == Mode::Value && trackedPlace(e.symbol)) {
                    Event access;
                    access.kind = EventKind::OwnerAccess;
                    access.loc = e.loc;
                    access.slot = e.symbol;
                    access.name = e.name;
                    addEvent(std::move(access));
                }
                return;
            }
            case Expr::Kind::Assign:
                handleAssign(e);
                return;
            case Expr::Kind::Call:
                handleCall(e);
                return;
            case Expr::Kind::Index: {
                if (e.a) expression(*e.a);
                const auto keep = activeBorrows.size();
                const auto place = rootPlace(&e);
                if (place.slot >= 0) activeBorrows.push_back(place.slot);
                if (e.b) expression(*e.b);
                activeBorrows.resize(keep);
                return;
            }
            case Expr::Kind::Member:
                if (e.type.isArray() && e.a) {
                    const ArgPlace place = rootPlace(e.a.get());
                    if (place.slot >= 0 && place.viewSlot < 0 && trackedPlace(place.slot)) {
                        Event access;
                        access.kind = EventKind::OwnerAccess;
                        access.loc = e.loc;
                        access.slot = place.slot;
                        access.name = rootName(e.a.get());
                        addEvent(std::move(access));
                    }
                }
                break;
            case Expr::Kind::Try: {
                expression(*e.a);
                const int failure = addBlock();
                const int success = addBlock();
                connect(failure);
                connect(success);
                current = success;
                return;
            }
            case Expr::Kind::Match:
                if (e.a) {
                    matchFlow(*e.a, e.matchArms, [&](const Expr& body, SourceLoc) {
                        expression(body);
                    });
                }
                return;
            case Expr::Kind::Ternary: {
                if (!e.a || !e.b || !e.c) return;
                const int yes = addBlock();
                const int no = addBlock();
                const int end = addBlock();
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
            case Expr::Kind::Binary:
                if ((e.op == TokenKind::AmpAmp || e.op == TokenKind::PipePipe) && e.a && e.b) {
                    const int end = addBlock();
                    condition(e, end, end);
                    current = end;
                    return;
                }
                break;
            default:
                break;
        }
        if (e.a) expression(*e.a);
        if (e.b) expression(*e.b);
        if (e.c) expression(*e.c);
        for (const auto& arg : e.args) {
            if (arg) expression(*arg);
        }
    }

    void statement(const Stmt& s, int header = -1, int exit = -1) {
        if (current < 0) return;
        switch (s.kind) {
            case Stmt::Kind::Block:
                pushScope();
                for (const auto& child : s.stmts) {
                    if (child) statement(*child, header, exit);
                }
                if (current >= 0) emitScopeDrops(s.loc);
                popScope();
                break;
            case Stmt::Kind::If: {
                const int yes = addBlock();
                const int no = addBlock();
                const int end = addBlock();
                if (s.expr) condition(*s.expr, yes, no);
                else {
                    connect(yes);
                    connect(no);
                }
                current = yes;
                if (s.thenBranch) scopedStatement(*s.thenBranch, header, exit, s.thenBranch->loc);
                connect(end);
                current = no;
                if (s.elseBranch) scopedStatement(*s.elseBranch, header, exit, s.elseBranch->loc);
                connect(end);
                current = blocks[static_cast<std::size_t>(end)].preds.empty() ? -1 : end;
                break;
            }
            case Stmt::Kind::While: {
                const int head = addBlock();
                const int body = addBlock();
                const int end = addBlock();
                connect(head);
                current = head;
                if (s.expr) condition(*s.expr, body, end);
                else {
                    connect(body);
                    connect(end);
                }
                current = body;
                if (s.thenBranch) scopedStatement(*s.thenBranch, head, end, s.thenBranch->loc);
                connect(head);
                current = end;
                break;
            }
            case Stmt::Kind::For: {
                // init; while (cond) { body } step; with continue targeting step.
                pushScope();
                if (s.forInit) statement(*s.forInit, -1, -1);
                const int head = addBlock();
                const int body = addBlock();
                const int step = addBlock();
                const int end = addBlock();
                connect(head);
                current = head;
                if (s.expr) condition(*s.expr, body, end);
                else {
                    connect(body);
                }
                current = body;
                if (s.thenBranch) scopedStatement(*s.thenBranch, step, end, s.thenBranch->loc);
                if (current >= 0) connect(step);
                current = step;
                if (s.forStep) statement(*s.forStep, step, end);
                if (current >= 0) connect(head);
                current = end;
                if (current >= 0) emitScopeDrops(s.loc);
                popScope();
                break;
            }
            case Stmt::Kind::DoWhile: {
                const int body = addBlock();
                const int cond = addBlock();
                const int end = addBlock();
                connect(body);
                current = body;
                if (s.thenBranch) scopedStatement(*s.thenBranch, cond, end, s.thenBranch->loc);
                if (current >= 0) connect(cond);
                current = cond;
                if (s.expr) condition(*s.expr, body, end);
                else {
                    connect(body);
                    connect(end);
                }
                current = end;
                break;
            }
            case Stmt::Kind::Match:
                if (s.expr) {
                    matchFlow(*s.expr, s.arms, [&](const Stmt& body, SourceLoc loc) {
                        scopedStatement(body, header, exit, loc);
                    });
                }
                break;
            case Stmt::Kind::Break:
                connect(exit);
                current = -1;
                break;
            case Stmt::Kind::Continue:
                connect(header);
                current = -1;
                break;
            case Stmt::Kind::Return:
                if (s.expr) expression(*s.expr);
                current = -1;
                break;
            case Stmt::Kind::Drop:
                if (s.expr) expression(*s.expr);
                break;
            case Stmt::Kind::ExprStmt:
                if (s.expr) expression(*s.expr);
                break;
            case Stmt::Kind::ConstDecl:
                break;
            case Stmt::Kind::VarDecl: {
                if (s.expr) expression(*s.expr);
                if (program.isMove(s.declaredType) && s.localSlot >= 0) {
                    Event init;
                    init.kind = EventKind::OwnerInit;
                    init.loc = s.loc;
                    init.slot = s.localSlot;
                    init.name = s.name;
                    addEvent(std::move(init));
                    if (!scopeBuffers.empty()) scopeBuffers.back().push_back(s.localSlot);
                }
                break;
            }
            case Stmt::Kind::ViewDecl: {
                if (s.localSlot < 0) break;
                const auto vit = views.find(s.localSlot);
                if (vit == views.end() || !vit->second.valid) break;
                if (s.expr) {
                    const Expr& init = *s.expr;
                    const auto src = init.kind == Expr::Kind::Var && init.symbol >= 0
                                         ? views.find(init.symbol)
                                         : views.end();
                    if (src != views.end() && src->second.valid && src->second.ownerSlot >= 0) {
                        Event use;
                        use.kind = EventKind::ViewUse;
                        use.loc = init.loc;
                        use.expr = &init;
                        use.slot = src->second.ownerSlot;
                        use.ownerSlot = src->second.ownerSlot;
                        use.viewSlot = init.symbol;
                        use.mode = src->second.mode;
                        use.name = init.name;
                        addEvent(std::move(use));
                    } else if (const Expr* root = chainRoot(&init)) {
                        visitIndices(init);
                        if (root->symbol >= 0) {
                            const auto rootView = views.find(root->symbol);
                            if (rootView != views.end() && rootView->second.valid &&
                                rootView->second.ownerSlot >= 0) {
                                Event use;
                                use.kind = EventKind::ViewUse;
                                use.loc = root->loc;
                                use.expr = root;
                                use.slot = rootView->second.ownerSlot;
                                use.ownerSlot = rootView->second.ownerSlot;
                                use.viewSlot = root->symbol;
                                use.mode = rootView->second.mode;
                                use.name = root->name;
                                addEvent(std::move(use));
                            } else if (movePlace(root->symbol)) {
                                Event access;
                                access.kind = EventKind::OwnerAccess;
                                access.loc = root->loc;
                                access.expr = root;
                                access.slot = root->symbol;
                                access.name = root->name;
                                access.take = false;
                                addEvent(std::move(access));
                            }
                        }
                    } else if (program.isMove(vit->second.type)) {
                        expression(init);
                    }
                }
                Event decl;
                decl.kind = EventKind::ViewDecl;
                decl.loc = s.loc;
                decl.expr = s.expr.get();
                decl.slot = vit->second.ownerSlot;
                decl.ownerSlot = vit->second.ownerSlot;
                decl.viewSlot = vit->second.slot;
                decl.mode = vit->second.mode;
                decl.name = s.name;
                addEvent(std::move(decl));
                break;
            }
        }
    }

    void computeReachable() {
        reachable.assign(blocks.size(), 0);
        if (blocks.empty()) return;
        std::vector<int> stack;
        stack.push_back(0);
        reachable[0] = 1;
        while (!stack.empty()) {
            const int b = stack.back();
            stack.pop_back();
            for (const int s : blocks[static_cast<std::size_t>(b)].succs) {
                if (s < 0 || static_cast<std::size_t>(s) >= blocks.size()) continue;
                if (reachable[static_cast<std::size_t>(s)]) continue;
                reachable[static_cast<std::size_t>(s)] = 1;
                stack.push_back(s);
            }
        }
    }

    void applyMoveEvent(const Event& ev, std::unordered_map<int, State>& state) const {
        switch (ev.kind) {
            case EventKind::OwnerAccess:
                if (ev.take) state[ev.slot] = State::Moved;
                break;
            case EventKind::OwnerInit:
                state[ev.slot] = State::Live;
                break;
            case EventKind::OwnerReassign:
                state[ev.slot] = State::Live;
                break;
            case EventKind::ScopeDrop:
                state[ev.slot] = State::Moved;
                break;
            default:
                break;
        }
    }

    void computeMoveStates() {
        std::vector<std::unordered_map<int, State>> entry(blocks.size());
        if (!blocks.empty()) {
            for (const auto& param : fn.params) {
                if (program.isMove(param.type) && param.mode == Mode::Value && param.slot >= 0) {
                    entry[0][param.slot] = State::Live;
                }
            }
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t b = 0; b < blocks.size(); ++b) {
                if (!reachable[b]) continue;
                std::unordered_map<int, State> out = entry[b];
                for (const int index : blocks[b].events) {
                    applyMoveEvent(events[static_cast<std::size_t>(index)], out);
                }
                for (const int succ : blocks[b].succs) {
                    if (succ < 0 || static_cast<std::size_t>(succ) >= blocks.size() ||
                        !reachable[static_cast<std::size_t>(succ)]) {
                        continue;
                    }
                    for (const auto& fact : out) {
                        if (fact.second == State::Unknown) continue;
                        auto& target = entry[static_cast<std::size_t>(succ)];
                        const auto existing = target.find(fact.first);
                        const State old = existing == target.end() ? State::Unknown : existing->second;
                        const State joined = joinState(old, fact.second);
                        if (joined != old) {
                            target[fact.first] = joined;
                            changed = true;
                        }
                    }
                }
            }
        }
        for (std::size_t b = 0; b < blocks.size(); ++b) {
            if (!reachable[b]) continue;
            std::unordered_map<int, State> state = entry[b];
            for (const int index : blocks[b].events) {
                Event& ev = events[static_cast<std::size_t>(index)];
                const auto found = state.find(ev.slot);
                ev.stateBefore = found == state.end() ? State::Unknown : found->second;
                applyMoveEvent(ev, state);
            }
        }
    }

    static void setBit(std::vector<std::uint64_t>& bits, int index) {
        bits[static_cast<std::size_t>(index / 64)] |= std::uint64_t{1} << (index % 64);
    }

    static void clearBit(std::vector<std::uint64_t>& bits, int index) {
        bits[static_cast<std::size_t>(index / 64)] &= ~(std::uint64_t{1} << (index % 64));
    }

    static bool hasBit(const std::vector<std::uint64_t>& bits, int index) {
        const std::size_t word = static_cast<std::size_t>(index / 64);
        if (word >= bits.size()) return false;
        return ((bits[word] >> (index % 64)) & std::uint64_t{1}) != 0;
    }

    int viewBitIndex(int slot) const {
        const auto it = viewBit.find(slot);
        return it == viewBit.end() ? -1 : it->second;
    }

    void computeLiveness() {
        if (viewList.empty()) return;
        const std::size_t words = (viewList.size() + 63) / 64;
        std::vector<std::vector<std::uint64_t>> liveIn(blocks.size(),
                                                       std::vector<std::uint64_t>(words, 0));
        std::vector<std::vector<std::uint64_t>> liveOut(blocks.size(),
                                                        std::vector<std::uint64_t>(words, 0));
        bool changed = true;
        while (changed) {
            changed = false;
            for (std::size_t b = 0; b < blocks.size(); ++b) {
                if (!reachable[b]) continue;
                std::vector<std::uint64_t> out(words, 0);
                for (const int succ : blocks[b].succs) {
                    if (succ < 0 || static_cast<std::size_t>(succ) >= blocks.size() ||
                        !reachable[static_cast<std::size_t>(succ)]) {
                        continue;
                    }
                    for (std::size_t w = 0; w < words; ++w) {
                        out[w] |= liveIn[static_cast<std::size_t>(succ)][w];
                    }
                }
                std::vector<std::uint64_t> in = out;
                for (auto it = blocks[b].events.rbegin(); it != blocks[b].events.rend(); ++it) {
                    const Event& ev = events[static_cast<std::size_t>(*it)];
                    const int bit = viewBitIndex(ev.viewSlot);
                    if (bit < 0) continue;
                    if (ev.kind == EventKind::ViewUse) setBit(in, bit);
                    else if (ev.kind == EventKind::ViewDecl) clearBit(in, bit);
                }
                if (out != liveOut[b] || in != liveIn[b]) {
                    liveOut[b] = std::move(out);
                    liveIn[b] = std::move(in);
                    changed = true;
                }
            }
        }
        for (std::size_t b = 0; b < blocks.size(); ++b) {
            if (!reachable[b]) continue;
            std::vector<std::uint64_t> live = liveOut[b];
            for (auto it = blocks[b].events.rbegin(); it != blocks[b].events.rend(); ++it) {
                Event& ev = events[static_cast<std::size_t>(*it)];
                ev.liveAfter = live;
                const int bit = viewBitIndex(ev.viewSlot);
                if (bit < 0) continue;
                if (ev.kind == EventKind::ViewUse) setBit(live, bit);
                else if (ev.kind == EventKind::ViewDecl) clearBit(live, bit);
            }
        }
    }

    bool liveAfterHas(const Event& ev, int viewSlot) const {
        const int bit = viewBitIndex(viewSlot);
        if (bit < 0) return false;
        return hasBit(ev.liveAfter, bit);
    }

    bool anyLiveView(const Event& ev, int ownerSlot, int excludeView) const {
        for (const int vs : viewList) {
            if (vs == excludeView) continue;
            const auto it = views.find(vs);
            if (it == views.end() || it->second.ownerSlot != ownerSlot) continue;
            if (liveAfterHas(ev, vs)) return true;
        }
        return false;
    }

    bool findConflict(const Event& ev, int ownerSlot, Mode requested, int excludeView, int callId) const {
        for (const int vs : viewList) {
            if (vs == excludeView) continue;
            const auto it = views.find(vs);
            if (it == views.end() || it->second.ownerSlot != ownerSlot) continue;
            if (callId >= 0 && static_cast<std::size_t>(callId) < callPassedViews.size() &&
                callPassedViews[static_cast<std::size_t>(callId)].count(vs) != 0) {
                continue;
            }
            if (!liveAfterHas(ev, vs)) continue;
            if (requested == Mode::Ref || it->second.mode == Mode::Ref) return true;
        }
        return false;
    }

    void emitDiagnostics() {
        for (int index = 0; index < static_cast<int>(events.size()); ++index) {
            const Event& ev = events[static_cast<std::size_t>(index)];
            if (ev.block < 0 || static_cast<std::size_t>(ev.block) >= blocks.size() ||
                !reachable[static_cast<std::size_t>(ev.block)]) {
                continue;
            }
            switch (ev.kind) {
                case EventKind::OwnerAccess: {
                    if (!movePlace(ev.slot)) {
                        if (findConflict(ev, ev.slot, Mode::In, -1, -1)) {
                            addDiag(ev.loc, "E0605", "cannot read owner while a ref view is live", ev.seq);
                        }
                        break;
                    }
                    if (ev.stateBefore == State::Moved) {
                        addDiag(ev.loc, "E0373", "use of moved owner '" + ev.name + "'", ev.seq);
                    } else if (ev.stateBefore == State::MaybeMoved) {
                        addDiag(ev.loc, "E0600", "owner '" + ev.name + "' may have been moved", ev.seq);
                    } else if (ev.borrowed) {
                        addDiag(ev.loc, "E0363",
                                "cannot move owner '" + ev.name + "' while borrowed",
                                ev.seq);
                    }
                    if (ev.take && ev.stateBefore != State::Moved &&
                        ev.stateBefore != State::MaybeMoved &&
                        anyLiveView(ev, ev.slot, -1)) {
                        addDiag(ev.loc, "E0603",
                                "owner '" + ev.name + "' cannot be moved or dropped while borrowed by a live view",
                                ev.seq);
                    }
                    break;
                }
                case EventKind::OwnerInit:
                    break;
                case EventKind::OwnerReassign: {
                    if (!anyLiveView(ev, ev.slot, -1)) break;
                    if (movePlace(ev.slot) && ev.stateBefore == State::Moved) {
                        addDiag(ev.loc, "E0373", "use of moved buffer '" + ev.name + "'", ev.seq);
                    } else if (movePlace(ev.slot) && ev.stateBefore == State::MaybeMoved) {
                        addDiag(ev.loc, "E0600", "buffer '" + ev.name + "' may have been moved", ev.seq);
                    } else {
                        addDiag(ev.loc, "E0603",
                                "owner '" + ev.name + "' cannot be reassigned while borrowed by a live view",
                                ev.seq);
                    }
                    break;
                }
                case EventKind::ScopeDrop: {
                    if (!anyLiveView(ev, ev.slot, -1)) break;
                    if (movePlace(ev.slot) && ev.stateBefore == State::Moved) {
                        addDiag(ev.loc, "E0373", "use of moved buffer '" + ev.name + "'", ev.seq);
                    } else if (movePlace(ev.slot) && ev.stateBefore == State::MaybeMoved) {
                        addDiag(ev.loc, "E0600", "buffer '" + ev.name + "' may have been moved", ev.seq);
                    } else {
                        addDiag(ev.loc, "E0603",
                                "owner cannot be dropped at scope exit while borrowed by a live view", ev.seq);
                    }
                    break;
                }
                case EventKind::OwnerMutation: {
                    if (ev.suppressConflict) break;
                    const int exclude = ev.excludeOwnView ? ev.viewSlot : -1;
                    if (findConflict(ev, ev.slot, Mode::Ref, exclude, -1)) {
                        addDiag(ev.loc, "E0605",
                                "cannot mutate owner while a local view is live", ev.seq);
                    }
                    break;
                }
                case EventKind::ViewDecl: {
                    const bool movedOwner = movePlace(ev.slot) &&
                                            (ev.stateBefore == State::Moved ||
                                             ev.stateBefore == State::MaybeMoved);
                    if (!movedOwner && findConflict(ev, ev.slot, ev.mode, ev.viewSlot, -1)) {
                        addDiag(ev.loc, "E0605",
                                "cannot create conflicting view '" + ev.name + "' while another view is live",
                                ev.seq);
                    }
                    break;
                }
                case EventKind::ViewUse: {
                    if (!movePlace(ev.slot)) break;
                    if (ev.stateBefore == State::Moved) {
                        addDiag(ev.loc, "E0373", "use of moved buffer '" + ev.name + "'", ev.seq);
                    } else if (ev.stateBefore == State::MaybeMoved) {
                        addDiag(ev.loc, "E0600", "buffer '" + ev.name + "' may have been moved", ev.seq);
                    }
                    break;
                }
                case EventKind::CallBorrow: {
                    if (ev.suppressConflict) break;
                    if (movePlace(ev.slot) &&
                        (ev.stateBefore == State::Moved || ev.stateBefore == State::MaybeMoved)) {
                        break;
                    }
                    if (findConflict(ev, ev.slot, ev.mode, ev.viewSlot, ev.callId)) {
                        addDiag(ev.loc, "E0605",
                                "call borrow of '" + ev.name + "' conflicts with a live local view", ev.seq);
                    }
                    break;
                }
            }
        }
        auto moveDiagRank = [](const std::string& code) -> int {
            if (code == "E0373") return 3;
            if (code == "E0600") return 2;
            if (code == "E0603") return 1;
            return 0;
        };
        std::map<std::tuple<int, int, std::size_t>, int> movePriority;
        auto noteMoveDiag = [&](const SourceLoc& loc, const std::string& code) {
            const int rank = moveDiagRank(code);
            if (rank == 0) return;
            int& best = movePriority[std::make_tuple(loc.line, loc.col, loc.offset)];
            best = std::max(best, rank);
        };
        std::set<std::tuple<int, int, std::size_t, std::string>> seen;
        for (const auto& d : sema.diags_.items()) {
            seen.emplace(d.loc.line, d.loc.col, d.loc.offset, d.code);
            noteMoveDiag(d.loc, d.code);
        }
        for (const auto& d : pending) noteMoveDiag(d.loc, d.code);
        std::stable_sort(pending.begin(), pending.end(), [](const PendingDiag& a, const PendingDiag& b) {
            if (a.seq != b.seq) return a.seq < b.seq;
            return a.code < b.code;
        });
        for (const auto& d : pending) {
            const int rank = moveDiagRank(d.code);
            if (rank != 0) {
                const auto best = movePriority.find(std::make_tuple(d.loc.line, d.loc.col, d.loc.offset));
                if (best != movePriority.end() && rank < best->second) continue;
            }
            auto key = std::make_tuple(d.loc.line, d.loc.col, d.loc.offset, d.code);
            if (!seen.insert(key).second) continue;
            sema.reportError(d.loc, d.code, d.message);
        }
    }

    void run() {
        buildViewList();
        blocks.emplace_back();
        current = 0;
        std::vector<int> paramBufferSlots;
        for (const auto& param : fn.params) {
            if (program.isMove(param.type) && param.mode == Mode::Value && param.slot >= 0) {
                paramBufferSlots.push_back(param.slot);
            }
        }
        if (fn.body) statement(*fn.body);
        if (current >= 0) emitScopeDropsForSlots(paramBufferSlots, fn.loc);
        computeReachable();
        computeMoveStates();
        computeLiveness();
        emitDiagnostics();
    }
};

void Sema::checkOwnership(const Function& fn) {
    OwnershipFlow flow(*this, fn);
    flow.run();
}

}
