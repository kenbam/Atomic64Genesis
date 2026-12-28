// schedule IN.bin OUT.bin ROUNDS ANCHOR...: puts the instructions of an RSP program into an order with fewer waits.
// Works on each stretch of code between two branch targets alone. An instruction moves only if the result stays the
// same, and useful ones fill the places after branches. Anchors (hex, from the start of the program) keep their
// address; everything else moves up. Times come from the same rules as in sim/.
#include "../sim/rsp.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <string>

using std::vector;
typedef Rsp::Op Op;
#define RD (op >> 11 & 31)
#define RT (op >> 16 & 31)
#define RS (op >> 21 & 31)

struct Node {
    uint32_t op;
    Op o;
    int target = -1;                        // of a branch, as a place in the old program
    vector<int> before;                     // must come first
    uint8_t reads = 0, writes = 0;          // accumulator, VCO, VCC, VCE
    int source[4] = {-1, -1, -1, -1};       // who wrote what it reads, -1: before this block
    vector<int> readers[4];
};
struct Block { int start; vector<Node> n; int branch = -1; bool loop = false, slot = false; vector<int> order; int was = 0, now = 0; };

static bool is_break(uint32_t op) { return op >> 26 == 0 && (op & 63) == 0x0d; }

// Cycles of a sequence, as Rsp::run counts them. `twice`: the block again after itself.
static int cycles(const vector<Node>& n, const vector<int>& order, int branch, bool twice) {
    struct Stage { bool load; uint32_t r, v; } past[3] = {};
    int time = 0, once = 0;
    auto stall = [&] { past[2] = past[1]; past[1] = past[0]; past[0] = {}; time++; };
    static const Op nop = Rsp::decode(0);
    for (int round = 0; round < 1 + twice; round++) {
        bool single = false, slot = false;
        for (size_t i = 0; i < order.size();) {
            auto at = [&](size_t k) -> const Op& { return order[k] < 0 ? nop : n[order[k]].o; };
            const Op& a = at(i);
            uint32_t defs = a.bypass ? 0 : a.def, uses = a.use, vuse = a.vuse, vdef = a.vdef;
            bool load = a.load, store = a.store, branches = a.branch;
            int step = 1;
            if (!single && !a.branch && !slot && i + 1 < order.size()) {
                const Op& b = at(i + 1);
                if (a.vector != b.vector && !(a.vdef & (b.vuse | b.vdef)) && !(a.cdef & (b.cuse | b.cdef))) {
                    step = 2; uses |= b.use; if (!b.bypass) defs |= b.def;
                    vuse |= b.vuse; vdef |= b.vdef; load |= b.load; store |= b.store; branches |= b.branch;
                }
            }
            defs &= ~1u;
            if (uses & past[0].r) stall(), stall(); else if (uses & past[1].r) stall();
            if (vuse & past[0].v) stall(), stall(), stall(); else if (vuse & past[1].v) stall(), stall(); else if (vuse & past[2].v) stall();
            if (store) while (past[1].load) stall();
            past[2] = past[1]; past[1] = past[0]; past[0] = {load, defs, vdef};
            time++;
            if (slot) stall();
            slot = branches && branch >= 0;
            single = branches;
            i += step;
        }
        if (!round) once = time;
    }
    return twice ? time - once : time;
}

struct Range { int root; int from, length; uint32_t mask; };

// FAR=1: places reached through different registers never meet. True for fm.S, not for every program.
static const bool far = getenv("FAR") != nullptr;

static void depend(Block& b) {
    vector<Node>& n = b.n;
    const int count = int(n.size());
    vector<int> writer(32, -1);
    vector<vector<int>> users(32), vusers(32);
    struct Part { int node; uint32_t bytes; };
    vector<vector<Part>> vwriters(32);
    vector<vector<int>> covered(32);        // writers that a later one replaced
    // What is known of the integer registers: root value and distance
    struct Known { int root; int add; } known[32];
    for (int i = 0; i < 32; i++) known[i] = {i, 0};
    int roots = 32;
    struct Access { int node, root, from, length; bool store, wall; };
    vector<Access> memory;
    int last[4] = {-1, -1, -1, -1};
    for (int i = 0; i < count; i++) {
        Node& x = n[i];
        const uint32_t op = x.op;
        auto edge = [&](int k) { if (k >= 0 && k != i) x.before.push_back(k); };
        // memory, before the registers change
        const int kind = op >> 26;
        const bool cop0 = kind == 0x10;
        if (cop0 || (kind >= 0x20 && kind < 0x40)) {
            Access a = {i, 0, 0, 0, false, cop0};
            if (!cop0) {
                int offset = int16_t(op), size = 1 << (kind & 3);
                if ((kind & 3) == 3) size = 4;
                a.store = kind >= 0x28 && kind < 0x30;
                if (kind == 0x32 || kind == 0x3a) {
                    static const int scale[12] = {1, 2, 4, 8, 16, 16, 8, 8, 16, 16, 1, 16};
                    static const int sizes[12] = {1, 2, 4, 8, 16, 16, 16, 16, 16, 16, 16, 16};
                    const int k = RD;
                    offset = (int32_t(op << 25) >> 25) * scale[k]; size = sizes[k];
                    a.store = kind == 0x3a;
                }
                a.root = known[RS].root; a.from = known[RS].add + offset; a.length = size;
            }
            for (auto& m : memory) {
                if (!(m.store || a.store || m.wall || a.wall)) continue;
                if (far && !m.wall && !a.wall && m.root != a.root) continue;
                if (!m.wall && !a.wall && m.root == a.root) {
                    const int d = (a.from - m.from) & 4095, e = (m.from - a.from) & 4095;
                    if (d >= m.length && e >= a.length) continue;
                }
                edge(m.node);
            }
            memory.push_back(a);
        }
        for (int r = 1; r < 32; r++) if (x.o.use >> r & 1) edge(writer[r]), users[r].push_back(i);
        for (int r = 1; r < 32; r++) if (x.o.def >> r & 1) {
            edge(writer[r]);
            for (int u : users[r]) edge(u);
            users[r].clear(); writer[r] = i;
        }
        if (x.o.def & ~1u) {
            Known k = {roots++, 0};
            int r = 31; while (!(x.o.def >> r & 1)) r--;
            if ((kind == 8 || kind == 9) && r == int(RT)) k = {known[RS].root, known[RS].add + int16_t(op)};
            if (kind == 0 && ((op & 63) == 0x20 || (op & 63) == 0x21) && (RS == 0 || RT == 0)) k = known[RS ? RS : RT];
            if (kind == 0 && (op & 63) == 0x25 && (RS == 0 || RT == 0)) k = known[RS ? RS : RT];
            if (kind == 0x0d && RS == 0) k = {0, int(op & 0xffff)};
            known[r] = k;
        }
        // vector registers, byte by byte
        for (int r = 0; r < 32; r++) if (x.o.vuse >> r & 1) { for (auto& w : vwriters[r]) edge(w.node); vusers[r].push_back(i); }
        for (int r = 0; r < 32; r++) if (x.o.vdef >> r & 1) {
            uint32_t bytes = 0xffff;
            const int e = op >> 7 & 15;
            if (kind == 0x32 && RD <= 4) bytes = ((1u << std::min(1 << RD, 16)) - 1) << e & 0xffff;
            if (kind == 0x32 && RD == 11) bytes = 3u << (((r - e / 2) & 7) * 2);
            if (kind == 0x12 && !(op >> 25 & 1)) bytes = 3u << e & 0xffff;
            vector<Part> keep;
            for (auto& w : vwriters[r]) if (w.bytes & bytes) edge(w.node); else keep.push_back(w);
            for (int u : vusers[r]) edge(u);
            // Readers so far stay remembered while other bytes get filled, so that later parts wait for them too.
            if (bytes == 0xffff) vusers[r].clear();
            keep.push_back({i, bytes});
            vwriters[r] = keep;
        }
        // accumulator and flags
        const int f = op & 63;
        if (x.o.vector && f != 0x37) {
            const bool mac = f >= 8 && f <= 15, sar = f == 0x1d;
            if (mac || sar) x.reads |= 1;
            if (!sar) x.writes |= 1;
            if (f == 0x10 || f == 0x11 || (f >= 0x20 && f <= 0x26)) x.reads |= 2;
            if ((f >= 0x10 && f <= 0x15 && f != 0x13) || (f >= 0x20 && f <= 0x27)) x.writes |= 2;
            if (f == 0x27 || (f >= 0x24 && f <= 0x26)) x.reads |= 4;
            if (f >= 0x20 && f <= 0x26) x.writes |= 4;
            if (f >= 0x24 && f <= 0x26) x.reads |= 8, x.writes |= 8;
        }
        if (kind == 0x12 && !(op >> 25 & 1) && (RS == 2 || RS == 6)) (RS == 2 ? x.reads : x.writes) |= 2 << std::min<int>(RD & 3, 2);
    }
    // An instruction that only changes the lowest part of the accumulator belongs to the sum that goes on after it.
    bool needed = false;
    for (int i = count - 1; i >= 0; i--) {
        const int f = n[i].op & 63;
        if (n[i].writes & 1) {
            const bool full = f < 8;
            if (needed && !full) n[i].reads |= 1;
            if (full) needed = false;
        }
        // Every instruction that writes the accumulator sets all of its lowest part.
        const bool low = f == 0x1d && n[i].o.vector && (n[i].op >> 21 & 15) == 10;
        if ((n[i].reads & 1) && !low) needed = true;
    }
    for (int i = 0; i < count; i++) for (int k = 0; k < 4; k++) {
        if (n[i].reads >> k & 1) { n[i].source[k] = last[k]; if (last[k] >= 0) n[last[k]].readers[k].push_back(i), n[i].before.push_back(last[k]); }
        if (n[i].writes >> k & 1) last[k] = i;
    }
    for (int k = 0; k < 4; k++) {
        // The flags may be read later: the last to write them stays last. Readers of the old value go first.
        if (k && last[k] >= 0) for (int i = 0; i < count; i++) if (i != last[k] && (n[i].writes >> k & 1)) n[last[k]].before.push_back(i);
        for (int i = 0; i < count; i++) if ((n[i].reads >> k & 1) && n[i].source[k] < 0)
            for (int j = 0; j < count; j++) if (j != i && (n[j].writes >> k & 1) && !(j < i)) n[j].before.push_back(i);
    }
    if (b.branch >= 0) {
        // At most one instruction comes after the branch, and a branch's own delay slot may depend on it (ra).
    }
    for (auto& x : n) { std::sort(x.before.begin(), x.before.end()); x.before.erase(std::unique(x.before.begin(), x.before.end()), x.before.end()); }
}

struct Search {
    const Block& b;
    const vector<Node>& n;
    int count;
    vector<vector<int>> after;
    vector<vector<char>> ancestor;
    vector<double> length;
    vector<vector<int>> opens[4];          // for a writer: others that must be done before its sum starts

    explicit Search(const Block& block) : b(block), n(block.n), count(int(block.n.size())) {
        after.resize(count); length.assign(count, 0); ancestor.assign(count, vector<char>(count, 0));
        for (int i = 0; i < count; i++) for (int k : n[i].before) after[k].push_back(i);
        // the order in the file is one that works, but edges may point backwards for the flags: use a proper order
        vector<int> left(count), queue;
        for (int i = 0; i < count; i++) if (!(left[i] = int(n[i].before.size()))) queue.push_back(i);
        for (size_t q = 0; q < queue.size(); q++) for (int k : after[queue[q]]) if (!--left[k]) queue.push_back(k);
        if (int(queue.size()) != count) { fprintf(stderr, "circle in block at %x\n", b.start * 4); exit(1); }
        for (int i : queue) for (int k : n[i].before) { ancestor[i][k] = 1; for (int j = 0; j < count; j++) ancestor[i][j] |= ancestor[k][j]; }
        for (int q = count - 1; q >= 0; q--) {
            const int i = queue[q];
            for (int k : after[i]) {
                const bool vector_wait = n[i].o.vdef & n[k].o.vuse, load_wait = !n[i].o.bypass && (n[i].o.def & n[k].o.use);
                length[i] = std::max(length[i], length[k] + (vector_wait ? 4 : load_wait ? 3 : 1));
            }
        }
        for (int k = 0; k < 4; k++) {
            opens[k].resize(count);
            for (int i = 0; i < count; i++) if (n[i].writes >> k & 1) {
                std::set<int> chain = {i};
                vector<int> todo = {i};
                while (!todo.empty()) {
                    const int x = todo.back(); todo.pop_back();
                    for (int r : n[x].readers[k]) if (chain.insert(r).second && (n[r].writes >> k & 1)) todo.push_back(r);
                }
                std::set<int> first;
                for (int x : chain) for (int j = 0; j < count; j++) if (ancestor[x][j] && !chain.count(j) && (n[j].writes >> k & 1)) first.insert(j);
                for (int x : chain) first.erase(x);
                opens[k][i].assign(first.begin(), first.end());
            }
        }
    }

    // Builds an order by taking, each time, what can start soonest. Empty if it got stuck.
    vector<int> build(const vector<double>& rank) {
        vector<int> order, left(count);
        vector<char> done(count, 0);
        for (int i = 0; i < count; i++) left[i] = int(n[i].before.size());
        struct Stage { bool load; uint32_t r, v; } past[3] = {};
        int open[4] = {-1, -1, -1, -1};         // writer whose readers are not all done
        int waiting[4] = {};
        for (int k = 0; k < 4; k++) for (auto& x : n) if ((x.reads >> k & 1) && x.source[k] < 0) waiting[k]++;
        int partner = -1;                       // half of a pair that can still be completed
        int rest = count;
        while (rest) {
            int best = -1; double value = -1e9; bool paired = false; int waits = 0;
            for (int i = 0; i < count; i++) if (!done[i] && !left[i]) {
                if (i == b.branch && rest > 2) continue;
                bool free = true;
                for (int k = 0; k < 4 && free; k++) if (n[i].writes >> k & 1) {
                    if (waiting[k] > ((n[i].reads >> k & 1) && n[i].source[k] == open[k] ? 1 : 0)) free = false;
                    if (free && !((n[i].reads >> k & 1) && n[i].source[k] >= 0)) for (int j : opens[k][i]) if (!done[j]) { free = false; break; }
                }
                if (!free) continue;
                const Op& o = n[i].o;
                int wait = 0;
                bool pair = partner >= 0 && n[partner].o.vector != o.vector && !n[partner].o.branch && !(n[partner].o.vdef & (o.vuse | o.vdef)) && !(n[partner].o.cdef & (o.cuse | o.cdef));
                const Stage* p = pair ? past + 1 : past;       // the pair's own cycle is past[0]
                const int depth = pair ? 2 : 3;
                if (o.use & p[0].r) wait = 2; else if (o.use & p[1].r) wait = 1;
                for (int s = 0; s < depth; s++) if (o.vuse & p[s].v) { wait = std::max(wait, 3 - s); break; }
                if (o.store && p[1].load) wait = std::max(wait, 1);
                if (pair && wait) pair = false, wait++;
                const double v = rank[i] - wait * 1000.0 + (pair ? 500.0 : 0);
                if (v > value) value = v, best = i, paired = pair, waits = wait;
            }
            if (best < 0) return {};
            const Op& o = n[best].o;
            if (paired) {
                past[0].load |= o.load; past[0].v |= o.vdef; if (!o.bypass) past[0].r |= o.def & ~1u;
                partner = -1;
            } else {
                for (int s = 0; s <= waits; s++) past[2] = past[1], past[1] = past[0], past[0] = {};
                past[0] = {o.load, o.bypass ? 0 : o.def & ~1u, o.vdef};
                partner = best;
            }
            for (int k = 0; k < 4; k++) {
                if (n[best].reads >> k & 1) waiting[k]--;
                if (n[best].writes >> k & 1) open[k] = best, waiting[k] = int(n[best].readers[k].size());
            }
            done[best] = 1; order.push_back(best); rest--;
            for (int k : after[best]) left[k]--;
            if (best == b.branch) partner = -1;
        }
        return finish(order);
    }

    // The place after a branch is always there; if nothing useful came after it, it stays empty.
    vector<int> finish(vector<int> order) const {
        if (b.slot && order.back() == b.branch) {
            // move the last independent instruction there
            for (int q = int(order.size()) - 2; q >= 0; q--) {
                const int i = order[q];
                bool fine = !ancestor[b.branch][i];
                for (int r = q + 1; r < int(order.size()) && fine; r++) {
                    if (ancestor[order[r]][i]) fine = false;
                    for (int k = 0; k < 4; k++) if (((n[i].writes | n[i].reads) >> k & 1) && ((n[order[r]].writes | n[order[r]].reads) >> k & 1)) fine = false;
                }
                if (fine) { order.erase(order.begin() + q); order.push_back(i); return order; }
            }
            order.push_back(-1);
        }
        return order;
    }

    vector<int> run(const vector<int>& start, int rounds, int& best) {
        vector<int> order = start;
        best = cycles(n, start, b.branch, b.loop) * 16 + int(start.size());
        std::mt19937 random(b.start * 7919 + 1);
        vector<double> rank = length, keep = rank;
        for (int i = 0; i < count; i++) keep[i] = rank[i] = length[i] * 4 + (count - i) * 0.01;
        int current = 1 << 30;
        std::uniform_real_distribution<double> d(-1, 1);
        int stuck = 0;
        for (int r = 0; r < rounds; r++) {
            if (r) {
                rank = keep;
                const int changes = 1 + random() % 3;
                for (int c = 0; c < changes; c++) rank[random() % count] += d(random) * (random() % 4 ? 12 : 100);
            }
            const vector<int> o = build(rank);
            if (o.empty()) { stuck++; continue; }
            const int cost = cycles(n, o, b.branch, b.loop) * 16 + int(o.size());
            if (cost <= current || random() % 4000 == 0) current = cost, keep = rank;
            if (cost < best) best = cost, order = o;
        }
        if (stuck == rounds) printf("%4x: no order found\n", b.start * 4);
        return order;
    }
};

int main(int argc, char** argv) {
    vector<uint8_t> in(8192);
    FILE* f = fopen(argv[1], "rb");
    if (!f || fread(in.data(), 1, in.size(), f) != in.size()) return fprintf(stderr, "cannot read %s\n", argv[1]), 1;
    fclose(f);
    const int rounds = atoi(argv[3]);
    vector<int> anchors = {0};
    for (int i = 4; i < argc; i++) anchors.push_back(int(strtol(argv[i], nullptr, 16) / 4));
    std::sort(anchors.begin(), anchors.end());
    anchors.push_back(int(in.size() / 4));
    const int total = int(in.size() / 4);
    vector<uint32_t> code(total);
    for (int i = 0; i < total; i++) code[i] = in[i * 4] << 24 | in[i * 4 + 1] << 16 | in[i * 4 + 2] << 8 | in[i * 4 + 3];
    // Targets are places in the program as it was linked, both parts one after the other.
    auto target = [&](int i) {
        const uint32_t op = code[i];
        const int kind = op >> 26;
        if (kind == 2 || kind == 3) return int((op << 2 & 0x1fff) / 4);
        if (kind == 1 || (kind >= 4 && kind <= 7)) return i + 1 + int16_t(op);
        return -1;
    };
    std::set<int> leaders(anchors.begin(), anchors.end());
    for (int i = 0; i < total; i++) if (Rsp::decode(code[i]).branch) {
        if (target(i) >= 0) leaders.insert(target(i));
        leaders.insert(i + (is_break(code[i]) ? 1 : 2));
    }
    vector<uint32_t> out(total, 0);
    std::map<int, int> moved;               // old place of a block: new place
    struct Fix { int at, target; };
    vector<Fix> fixes;
    long was = 0, now = 0;
    for (size_t a = 0; a + 1 < anchors.size(); a++) {
        int end = anchors[a + 1];
        while (end > anchors[a] && !code[end - 1]) end--;
        if (end > anchors[a] && Rsp::decode(code[end - 1]).branch && !is_break(code[end - 1])) end++;
        int at = anchors[a];
        for (int i = anchors[a]; i < end;) {
            Block b;
            b.start = i;
            int stop = *leaders.upper_bound(i);
            stop = std::min(stop, end);
            vector<int> original;
            for (int k = i; k < stop; k++) {
                const Op o = Rsp::decode(code[k]);
                if (!code[k]) { original.push_back(-1); continue; }
                Node x; x.op = code[k]; x.o = o;
                if (o.branch) {
                    b.branch = int(b.n.size()); x.target = target(k);
                    b.slot = !is_break(code[k]);
                    b.loop = x.target == i;
                }
                original.push_back(int(b.n.size()));
                b.n.push_back(x);
            }
            moved[i] = at;
            if (!b.n.empty()) {
                depend(b);
                Search s(b);
                vector<int> plain;          // the old order without its empty places
                for (int k : original) if (k >= 0) plain.push_back(k);
                if (b.slot && plain.back() == b.branch) plain = s.finish(plain);
                const int before = cycles(b.n, original, b.slot ? b.branch : -1, b.loop);
                Block c = b; if (!b.slot) c.branch = b.branch;
                int best;
                vector<int> order = s.run(plain, rounds, best);
                const int after = cycles(b.n, order, b.slot ? b.branch : -1, b.loop);
                if (getenv("SHOW") && before > 8) printf("%4x: %3d to %3d cycles, %3zu to %3zu instructions%s\n", i * 4, before, after, original.size(), order.size(), b.loop ? ", loop" : "");
                was += before; now += after;
                for (int k : order) {
                    if (k >= 0 && b.n[k].target >= 0) fixes.push_back({at, b.n[k].target});
                    out[at++] = k < 0 ? 0 : b.n[k].op;
                }
            }
            i = stop;
        }
        if (at > anchors[a + 1]) return fprintf(stderr, "part at %x got too long\n", anchors[a] * 4), 1;
        printf("part at %x: %d bytes, %d before\n", anchors[a] * 4, (at - anchors[a]) * 4, (end - anchors[a]) * 4);
    }
    for (auto& x : fixes) {
        uint32_t& op = out[x.at];
        if (!moved.count(x.target)) return fprintf(stderr, "no block at %x\n", x.target * 4), 1;
        const int to = moved[x.target];
        if (op >> 26 == 2 || op >> 26 == 3) op = (op & 0xfc000000) | ((0x04002000 + to * 4) >> 2 & 0x3ffffff);
        else op = (op & 0xffff0000) | uint16_t(to - x.at - 1);
    }
    if (const char* name = getenv("MAP")) {         // where the labels went: lines of ADDRESS NAME in, the same out
        char label[200]; unsigned address;
        std::string path = name;
        FILE *a = fopen((path + ".in").c_str(), "r"), *b = fopen(path.c_str(), "w");
        while (a && b && fscanf(a, "%x %199s", &address, label) == 2) if (moved.count(address / 4)) fprintf(b, "%x %s\n", moved[address / 4] * 4, label);
        if (a) fclose(a);
        if (b) fclose(b);
    }
    printf("all blocks once: %ld cycles, %ld before\n", now, was);
    f = fopen(argv[2], "wb");
    for (uint32_t w : out) for (int s = 24; s >= 0; s -= 8) fputc(w >> s & 255, f);
    return fclose(f);
}
