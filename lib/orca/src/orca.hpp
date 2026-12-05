// Orca engine in C++ - a faithful port of hundredrabbits/Orca (MIT): grid, locks, variables, every operator, MIDI / CC / mono output.
// Ported from the Swift OrcaCore (already proven identical to the real JS interpreter) and re-verified against the JS in tests/.
// Pure logic: one call to step() = one Orca frame; it returns the MIDI messages that frame sends.
#pragma once
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <cmath>
#include <algorithm>
#include <memory>

namespace orca {

struct Midi { uint8_t b[3]; };

struct Mulberry32 {
    uint32_t a = 1;
    double next() {
        a += 0x6D2B79F5u;
        uint32_t t = (a ^ (a >> 15)) * (1u | a);
        t = (t + ((t ^ (t >> 7)) * (61u | t))) ^ t;
        return double(t ^ (t >> 14)) / 4294967296.0;
    }
};

struct Port {
    int x = 0, y = 0, cMin = 0, cMax = 36;
    char def = 0;
    bool bang = false, output = false, sensitive = false;
    Port() {}
    Port(int x_, int y_, int mn = 0, int mx = 0, char d = 0, bool b = false, bool o = false, bool s = false)
        : x(x_), y(y_), cMin(mn == 0 ? 0 : mn), cMax(mx == 0 ? 36 : mx), def(d), bang(b), output(o), sensitive(s) {}
};
inline Port P(int x, int y) { return Port(x, y); }
inline Port Pmin(int x, int y, int mn) { return Port(x, y, mn); }
inline Port Pmax(int x, int y, int mx, char def = 0) { return Port(x, y, 0, mx, def); }
inline Port Pout(int x, int y, bool sens = false, bool bang = false) { return Port(x, y, 0, 0, 0, bang, true, sens); }

static const char* KEYS = "0123456789abcdefghijklmnopqrstuvwxyz";
static const char NOTE_NAMES[12] = {'C','c','D','d','E','F','f','G','g','A','a','B'};

inline char lowerc(char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; }
inline char upperc(char c) { return (c >= 'a' && c <= 'z') ? char(c - 32) : c; }
inline bool isAlphaC(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

inline const char* transposeLookup(char n) {
    switch (n) {
        case 'A': return "A0"; case 'a': return "a0"; case 'B': return "B0"; case 'C': return "C0"; case 'c': return "c0";
        case 'D': return "D0"; case 'd': return "d0"; case 'E': return "E0"; case 'F': return "F0"; case 'f': return "f0";
        case 'G': return "G0"; case 'g': return "g0"; case 'H': return "A0"; case 'h': return "a0"; case 'I': return "B0";
        case 'J': return "C1"; case 'j': return "c1"; case 'K': return "D1"; case 'k': return "d1"; case 'L': return "E1";
        case 'M': return "F1"; case 'm': return "f1"; case 'N': return "G1"; case 'n': return "g1"; case 'O': return "A1";
        case 'o': return "a1"; case 'P': return "B1"; case 'Q': return "C2"; case 'q': return "c2"; case 'R': return "D2";
        case 'r': return "d2"; case 'S': return "E2"; case 'T': return "F2"; case 't': return "f2"; case 'U': return "G2";
        case 'u': return "g2"; case 'V': return "A2"; case 'v': return "a2"; case 'W': return "B2"; case 'X': return "C3";
        case 'x': return "c3"; case 'Y': return "D3"; case 'y': return "d3"; case 'Z': return "E3";
        case 'e': return "F0"; case 'l': return "F1"; case 's': return "F2"; case 'z': return "F3"; case 'b': return "C1";
        case 'i': return "C1"; case 'p': return "C2"; case 'w': return "C3";
    }
    return nullptr;
}

struct MidiItem { int channel, octave; char note; int velocity, length; bool isPlayed = false; };

struct CC { int type, channel, a, b; };

struct Engine;
struct Op;

struct Engine {
    int w = 1, h = 1, f = 0;
    std::vector<char> cells{'.'};
    std::vector<bool> locks;
    std::map<char, char> variables;
    Mulberry32 rng;
    struct OpSnap { int x, y; char kind, glyph; bool passive; std::vector<std::pair<const char*, Port>> ports; };
    std::vector<OpSnap> lastOps;      // the operators of the last frame with their final ports: what the screen needs to colour inputs and outputs
    bool snapshotOps = false;
    std::vector<Midi> out;
    std::vector<std::shared_ptr<MidiItem>> midiStack;
    std::map<int, MidiItem> monoStack;
    std::vector<CC> ccStack;
    int ccOffset = 64;

    explicit Engine(uint32_t seed = 1) { rng.a = seed; reset(); }

    bool isAllowed(char g) const {
        if (g == '.') return true;
        char l = lowerc(g);
        return (l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '*' || l == '#' || l == '$' || l == ':' || l == '!' || l == '?' || l == '%' || l == '=' || l == ';';
    }
    void reset(int nw = -1, int nh = -1) { f = 0; if (nw > 0) w = nw; if (nh > 0) h = nh; cells.assign(w * h, '.'); release(); }
    void load(int nw, int nh, const std::string& text) {
        w = nw; h = nh; f = 0;
        std::string t;
        for (char c : text) if (c != '\n') t += c;
        size_t a = t.find_first_not_of(" \t\r\n"), b = t.find_last_not_of(" \t\r\n");
        t = a == std::string::npos ? "" : t.substr(a, b - a + 1);
        cells.clear();
        for (char ch : t) { if ((int)cells.size() >= w * h) break; cells.push_back(isAllowed(ch) ? ch : '.'); }
        while ((int)cells.size() < w * h) cells.push_back('.');
        release();
    }
    void loadPatch(const std::string& text) {
        std::vector<std::string> lines; std::string cur;
        for (char c : text) { if (c == '\r') continue; if (c == '\n') { lines.push_back(cur); cur.clear(); } else cur += c; }
        lines.push_back(cur);
        if (!lines.empty() && lines.back().empty()) lines.pop_back();
        int nw = 1; for (auto& l : lines) nw = std::max(nw, (int)l.size());
        int nh = std::max(1, (int)lines.size());
        std::string all;
        for (auto& l : lines) { all += l; all += std::string(nw - l.size(), '.'); }
        load(nw, nh, all);
    }
    void resize(int nw, int nh) {
        nw = std::max(1, nw); nh = std::max(1, nh);
        if (nw == w && nh == h) return;
        std::vector<char> n(nw * nh, '.');
        for (int y = 0; y < std::min(h, nh); y++) for (int x = 0; x < std::min(w, nw); x++) n[y * nw + x] = cells[y * w + x];
        w = nw; h = nh; cells = n; release();
    }
    bool inBounds(int x, int y) const { return x >= 0 && x < w && y >= 0 && y < h; }
    int indexAt(int x, int y) const { return inBounds(x, y) ? x + w * y : -1; }
    char glyphAt(int x, int y) const { int i = indexAt(x, y); return (i >= 0 && i < (int)cells.size()) ? cells[i] : '\0'; }
    int valueOf(char g) const {
        if (g == '\0' || g == '.' || g == '*') return 0;
        char l = lowerc(g);
        for (int i = 0; i < 36; i++) if (KEYS[i] == l) return i;
        return -1;
    }
    char keyOf(int v, bool up = false) const { char c = KEYS[((v % 36) + 36) % 36]; return up ? upperc(c) : c; }
    bool write(int x, int y, char g) {
        if (g == '\0' || !inBounds(x, y) || glyphAt(x, y) == g) return false;
        cells[indexAt(x, y)] = isAllowed(g) ? g : '.';
        return true;
    }
    std::string text() const { return std::string(cells.begin(), cells.end()); }
    void release() { locks.assign(w * h, false); variables.clear(); }
    void lock(int x, int y) { int i = indexAt(x, y); if (i >= 0) locks[i] = true; }
    bool lockAt(int x, int y) const { int i = indexAt(x, y); return i >= 0 && locks[i]; }
    char valueIn(char key) const { auto it = variables.find(key); return it == variables.end() ? '.' : it->second; }

    std::vector<Midi>& step();

    // midi
    bool transpose(char n, int o, int& id, int& value) const {
        const char* t = transposeLookup(n); if (!t) return false;
        int octave = std::min(8, std::max(0, o + (t[1] - '0')));
        value = -1; for (int i = 0; i < 12; i++) if (NOTE_NAMES[i] == t[0]) value = i;
        id = std::min(127, std::max(0, octave * 12 + value + 24));
        return true;
    }
    void trigger(const MidiItem& item, bool down) {
        int id, val; if (!transpose(item.note, item.octave, id, val)) return;
        int c = (down ? 0x90 : 0x80) + item.channel;
        int v = int(double(item.velocity) / 16.0 * 127);
        if (id == 0 || c == 127) return;
        out.push_back({{uint8_t(c), uint8_t(id), uint8_t(std::max(0, std::min(127, v)))}});
    }
    void midiRelease(const MidiItem& item, int id) { trigger(item, false); if (id >= 0 && id < (int)midiStack.size()) midiStack[id] = nullptr; }
    void midiPush(int channel, int octave, char note, int velocity, int length) {
        auto item = std::make_shared<MidiItem>(MidiItem{channel, octave, note, velocity, length});
        for (int id = 0; id < (int)midiStack.size(); id++) {
            auto& dup = midiStack[id];
            if (dup && dup->channel == channel && dup->octave == octave && dup->note == note) midiRelease(*item, id);
        }
        midiStack.push_back(item);
    }
    void midiRun() {
        for (int id = 0; id < (int)midiStack.size(); id++) {
            auto item = midiStack[id]; if (!item) continue;
            if (!item->isPlayed) { trigger(*item, true); item->isPlayed = true; }
            if (item->length < 1) midiRelease(*item, id); else item->length -= 1;
        }
    }
    void ccRun() {
        for (auto& m : ccStack) {
            if (m.type == 0) out.push_back({{uint8_t(0xb0 + m.channel), uint8_t(std::max(0, std::min(127, ccOffset + m.a))), uint8_t(std::max(0, std::min(127, m.b)))}});
            else out.push_back({{uint8_t(0xe0 + m.channel), uint8_t(std::max(0, std::min(127, m.a))), uint8_t(std::max(0, std::min(127, m.b)))}});
        }
    }
    void monoPush(int channel, int octave, char note, int velocity, int length) {
        auto it = monoStack.find(channel);
        if (it != monoStack.end()) { trigger(it->second, false); monoStack.erase(it); }
        monoStack[channel] = MidiItem{channel, octave, note, velocity, length};
    }
    void monoRun() {
        std::vector<int> ids; for (auto& kv : monoStack) ids.push_back(kv.first);
        for (int id : ids) {
            auto it = monoStack.find(id); if (it == monoStack.end()) continue;
            if (it->second.length < 1) { trigger(it->second, false); monoStack.erase(it->second.channel); }
            it = monoStack.find(id); if (it == monoStack.end()) continue;
            if (!it->second.isPlayed) { trigger(it->second, true); it->second.isPlayed = true; }
            it->second.length -= 1;
        }
    }
    void restartFrames() { f = 0; midiStack.clear(); monoStack.clear(); }
    std::vector<Midi> allNotesOff() {
        std::vector<Midi> m; for (int c = 0; c < 16; c++) m.push_back({{uint8_t(0xB0 + c), 123, 0}});
        midiStack.clear(); monoStack.clear(); return m;
    }
};

struct Op {
    Engine& o; char kind; int x, y; bool passive; char glyph;
    std::vector<std::pair<const char*, Port>> ports;      // port names are fixed labels (no string per port per frame: the Cardputer ran out of memory)
    Op(Engine& e, char k, int x_, int y_, bool p) : o(e), kind(k), x(x_), y(y_), passive(p) {
        glyph = passive ? upperc(kind) : kind;
        if (std::string("*#$:!?%=;").find(kind) != std::string::npos) { passive = true; glyph = kind; }
        setupPorts();
    }
    const Port* port(const char* n) const { for (auto& p : ports) if (!strcmp(p.first, n)) return &p.second; return nullptr; }
    static const char* inName(int k) { static char t[36][5]; static bool ok = false; if (!ok) { for (int i = 0; i < 36; i++) snprintf(t[i], 5, "in%d", i); ok = true; } return t[k < 0 ? 0 : k > 35 ? 35 : k]; }
    static const char* outName(int k) { static char t[36][6]; static bool ok = false; if (!ok) { for (int i = 0; i < 36; i++) snprintf(t[i], 6, "out%d", i); ok = true; } return t[k < 0 ? 0 : k > 35 ? 35 : k]; }
    void setPort(const char* n, const Port& p) { for (auto& q : ports) if (!strcmp(q.first, n)) { q.second = p; return; } ports.push_back({n, p}); }
    void setupPorts() {
        switch (kind) {
        case 'a': case 'b': case 'l': case 'm': setPort("a", P(-1, 0)); setPort("b", P(1, 0)); setPort("output", Pout(0, 1, true)); break;
        case 'c': setPort("rate", Pmin(-1, 0, 1)); setPort("mod", P(1, 0)); setPort("output", Pout(0, 1, true)); break;
        case 'd': setPort("rate", Pmin(-1, 0, 1)); setPort("mod", Pmin(1, 0, 1)); setPort("output", Pout(0, 1, false, true)); break;
        case 'f': setPort("a", P(-1, 0)); setPort("b", P(1, 0)); setPort("output", Pout(0, 1, false, true)); break;
        case 'g': setPort("x", P(-3, 0)); setPort("y", P(-2, 0)); setPort("len", Pmin(-1, 0, 1)); break;
        case 'h': setPort("output", Pout(0, 1)); break;
        case 'i': setPort("step", P(-1, 0)); setPort("mod", P(1, 0)); setPort("output", Pout(0, 1, true)); break;
        case 'k': setPort("len", Pmin(-1, 0, 1)); break;
        case 'o': setPort("x", P(-2, 0)); setPort("y", P(-1, 0)); setPort("output", Pout(0, 1)); break;
        case 'p': setPort("key", P(-2, 0)); setPort("len", Pmin(-1, 0, 1)); setPort("val", P(1, 0)); break;
        case 'q': setPort("x", P(-3, 0)); setPort("y", P(-2, 0)); setPort("len", Pmin(-1, 0, 1)); break;
        case 'r': setPort("a", P(-1, 0)); setPort("b", P(1, 0)); setPort("output", Pout(0, 1, true)); break;
        case 't': setPort("key", P(-2, 0)); setPort("len", Pmin(-1, 0, 1)); setPort("output", Pout(0, 1)); break;
        case 'u': setPort("step", Pmin(-1, 0, 0)); setPort("max", Pmin(1, 0, 1)); setPort("output", Pout(0, 1, false, true)); break;
        case 'v': setPort("write", P(-1, 0)); setPort("read", P(1, 0)); break;
        case 'x': setPort("x", P(-2, 0)); setPort("y", P(-1, 0)); setPort("val", P(1, 0)); break;
        case 'z': setPort("rate", P(-1, 0)); setPort("target", P(1, 0)); setPort("output", Pout(0, 1, true)); break;
        case ':': case '%': setPort("channel", P(1, 0)); setPort("octave", Pmax(2, 0, 8)); setPort("note", P(3, 0)); setPort("velocity", Pmax(4, 0, 16, 'f')); setPort("length", Pmax(5, 0, 32, '1')); break;
        case '!': setPort("channel", P(1, 0)); setPort("knob", P(2, 0)); setPort("value", P(3, 0)); break;
        case '?': setPort("channel", Pmax(1, 0, 15)); setPort("lsb", P(2, 0)); setPort("msb", P(3, 0)); break;
        case '=': setPort("path", P(1, 0)); break;
        default: break;
        }
    }
    char listenGlyph(const Port* p) const {
        if (!p) return '.';
        char g = o.glyphAt(x + p->x, y + p->y);
        return ((g == '.' || g == '*') && p->def) ? p->def : g;
    }
    char listenGlyphP(Port p) const { return listenGlyph(&p); }
    int listenValue(const Port* p) const {
        if (!p) return 0;
        char g = listenGlyph(p);
        return std::min(p->cMax, std::max(p->cMin, o.valueOf(g)));
    }
    int lv(const char* n) const { return listenValue(port(n)); }
    char lg(const char* n) const { return listenGlyph(port(n)); }
    bool hasNeighbor(char g) const { return o.glyphAt(x + 1, y) == g || o.glyphAt(x - 1, y) == g || o.glyphAt(x, y + 1) == g || o.glyphAt(x, y - 1) == g; }
    bool shouldUpperCase() const {
        const Port* out = port("output"); if (!out || !out->sensitive) return false;
        char v = listenGlyphP(P(1, 0));
        if (!isAlphaC(v)) return false;
        return upperc(v) == v;
    }
    void outputGlyph(int g, const Port* p) {   // g < 0 means nothing to write
        if (!p || g < 0) return;
        char c = char(g);
        o.write(x + p->x, y + p->y, shouldUpperCase() ? upperc(c) : c);
    }
    void bangOut(bool b) {
        const Port* p = port("output"); if (!p) return;
        o.write(x + p->x, y + p->y, b ? '*' : '.'); o.lock(x + p->x, y + p->y);
    }
    void move(int dx, int dy) {
        int nx = x + dx, ny = y + dy;
        if (!o.inBounds(nx, ny)) { o.write(x, y, '*'); return; }
        if (o.glyphAt(nx, ny) != '.') { o.write(x, y, '*'); return; }
        o.write(x, y, '.'); x += dx; y += dy; o.write(x, y, glyph); o.lock(x, y);
    }
    static bool isNum(char g) { return g >= '0' && g <= '9'; }

    int payloadGlyph = -1; bool payloadBang = false;
    void operation() {
        switch (kind) {
        case 'a': payloadGlyph = o.keyOf(lv("a") + lv("b")); break;
        case 'b': payloadGlyph = o.keyOf(std::abs(lv("b") - lv("a"))); break;
        case 'c': { int rate = lv("rate"), mod = lv("mod"); payloadGlyph = mod == 0 ? -1 : o.keyOf((o.f / rate) % mod); break; }
        case 'd': { int rate = lv("rate"), mod = lv("mod"); payloadBang = (o.f % (mod * rate) == 0) || mod == 1; break; }
        case 'e': move(1, 0); passive = false; break;
        case 'f': payloadBang = lg("a") == lg("b"); break;
        case 'g': {
            int len = lv("len"), px = lv("x"), py = lv("y") + 1;
            for (int off = 0; off < len; off++) {
                Port inP = P(off + 1, 0), outP = Pout(px + off, py);
                setPort(inName(off), inP); setPort(outName(off), outP);
                outputGlyph(listenGlyph(&inP), &outP);
            }
            break; }
        case 'h': o.lock(x, y + 1); break;
        case 'i': { int step = lv("step"), mod = lv("mod"), val = lv("output"); payloadGlyph = mod != 0 ? o.keyOf((val + step) % mod) : '0'; break; }
        case 'j': {
            char val = listenGlyphP(P(0, -1));
            if (val != 'J') {
                int i = 0;
                while (o.inBounds(x, y + i)) { i++; if (listenGlyphP(P(0, i)) != glyph) break; }
                setPort("input", P(0, -1)); setPort("output", Pout(0, i));
                payloadGlyph = val;
            }
            break; }
        case 'k': {
            int len = lv("len");
            for (int off = 0; off < len; off++) {
                char key = o.glyphAt(x + off + 1, y); o.lock(x + off + 1, y);
                if (key == '.') continue;
                Port inP = P(off + 1, 0), outP = Pout(off + 1, 1);
                setPort(inName(off), inP); setPort(outName(off), outP);
                outputGlyph(uint8_t(o.valueIn(key)), &outP);
            }
            break; }
        case 'l': { int a = lv("a"), b = lv("b"); payloadGlyph = o.keyOf(a > b ? b : a); break; }
        case 'm': payloadGlyph = o.keyOf(lv("a") * lv("b")); break;
        case 'n': move(0, -1); passive = false; break;
        case 'o': { int px = lv("x"), py = lv("y"); setPort("read", P(px + 1, py)); payloadGlyph = uint8_t(lg("read")); break; }
        case 'p': {
            int len = lv("len"), key = lv("key");
            for (int off = 0; off < len; off++) o.lock(x + off, y + 1);
            setPort("output", Pout(key % len, 1));
            payloadGlyph = uint8_t(lg("val"));
            break; }
        case 'q': {
            int len = lv("len"), px = lv("x"), py = lv("y");
            for (int off = 0; off < len; off++) {
                Port inP = P(px + off + 1, py), outP = Pout(off - len + 1, 1);
                setPort(inName(off), inP); setPort(outName(off), outP);
                outputGlyph(listenGlyph(&inP), &outP);
            }
            break; }
        case 'r': {
            int a = lv("a"), b = lv("b");
            if (a == b) payloadGlyph = o.keyOf(a);
            else if (a > b) payloadGlyph = o.keyOf(int(o.rng.next() * double(a - b + 1) + double(b)));
            else payloadGlyph = o.keyOf(int(o.rng.next() * double(b - a + 1) + double(a)));
            break; }
        case 's': move(0, 1); passive = false; break;
        case 't': {
            int len = lv("len"), key = lv("key");
            for (int off = 0; off < len; off++) o.lock(x + off + 1, y);
            setPort("val", P((key % len) + 1, 0));
            payloadGlyph = uint8_t(lg("val"));
            break; }
        case 'u': { int step = lv("step"), mx = lv("max"); int bucket = (step * (o.f + mx - 1)) % mx + step; payloadBang = bucket >= mx; break; }
        case 'v': {
            char wr = lg("write"), rd = lg("read");
            if (wr == '.' && rd != '.') setPort("output", Pout(0, 1));
            if (wr != '.') o.variables[wr] = rd; else payloadGlyph = uint8_t(o.valueIn(rd));
            break; }
        case 'w': move(-1, 0); passive = false; break;
        case 'x': { int px = lv("x"), py = lv("y") + 1; setPort("output", Pout(px, py)); payloadGlyph = uint8_t(lg("val")); break; }
        case 'y': {
            char val = listenGlyphP(P(-1, 0));
            if (val != 'Y') {
                int i = 0;
                while (o.inBounds(x + i, y)) { i++; if (listenGlyphP(P(i, 0)) != glyph) break; }
                setPort("input", P(-1, 0)); setPort("output", Pout(i, 0));
                payloadGlyph = val;
            }
            break; }
        case 'z': {
            int rate = lv("rate"), target = lv("target"), val = lv("output");
            int mod = val <= target - rate ? rate : (val >= target + rate ? -rate : target - val);
            payloadGlyph = o.keyOf(val + mod);
            break; }
        case '#': {
            int xx = x + 1;
            while (xx <= o.w) { o.lock(xx, y); if (o.glyphAt(xx, y) == glyph) break; xx++; }
            o.lock(x, y);
            break; }
        case ':': case '%': {
            if (!hasNeighbor('*')) return;
            if (lg("channel") == '.' || lg("octave") == '.' || lg("note") == '.') return;
            if (isNum(lg("note"))) return;
            int channel = lv("channel"); if (channel > 15) return;
            if (kind == ':') o.midiPush(channel, lv("octave"), lg("note"), lv("velocity"), lv("length"));
            else o.monoPush(channel, lv("octave"), lg("note"), lv("velocity"), lv("length"));
            break; }
        case '!': {
            if (!hasNeighbor('*')) return;
            if (lg("channel") == '.' || lg("knob") == '.') return;
            int channel = lv("channel"); if (channel > 15) return;
            int knob = lv("knob"), raw = lv("value");
            o.ccStack.push_back({0, channel, knob, int(std::ceil(double(127 * raw) / 35.0))});
            break; }
        case '?': {
            if (!hasNeighbor('*')) return;
            if (lg("channel") == '.' || lg("lsb") == '.') return;
            int channel = lv("channel"), rl = lv("lsb"), rm = lv("msb");
            o.ccStack.push_back({1, channel, int(std::ceil(double(127 * rl) / 35.0)), int(std::ceil(double(127 * rm) / 35.0))});
            break; }
        case '=': for (int k = 2; k <= 36; k++) { char g = o.glyphAt(x + k, y); o.lock(x + k, y); if (g == '.') break; } break;
        case ';': for (int k = 1; k <= 36; k++) { char g = o.glyphAt(x + k, y); o.lock(x + k, y); if (g == '.') break; } break;
        default: break;
        }
    }
    void run() {
        switch (kind) {
        case '*': o.write(x, y, '.'); return;
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9': return;
        case '$': for (int k = 1; k <= 36; k++) { char g = o.glyphAt(x + k, y); o.lock(x + k, y); if (g == '.') break; } return;
        default: break;
        }
        operation();
        for (auto& pp : ports) if (!pp.second.bang) o.lock(x + pp.second.x, y + pp.second.y);
        const Port* outp = port("output");
        if (outp) {
            if (outp->bang) bangOut(payloadBang);
            else if (kind != 'h') outputGlyph(payloadGlyph, outp);
        }
    }
};

inline std::vector<Midi>& Engine::step() {
    out.clear();
    midiStack.erase(std::remove(midiStack.begin(), midiStack.end(), nullptr), midiStack.end());
    ccStack.clear();
    std::vector<Op> runtime;
    { int cnt = 0; for (char g : cells) if (g != '.' && isAllowed(g)) cnt++; runtime.reserve(cnt); }      // one allocation of the right size (doubling needed 3x the room on the Cardputer)
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        char g = glyphAt(x, y);
        if (g == '.' || !isAllowed(g)) continue;
        runtime.emplace_back(*this, lowerc(g), x, y, g == upperc(g));
    }
    release();
    for (auto& op : runtime) {
        if (lockAt(op.x, op.y)) continue;
        if (op.passive || op.hasNeighbor('*')) op.run();
    }
    if (snapshotOps) { lastOps.clear(); lastOps.shrink_to_fit(); lastOps.reserve(runtime.size()); for (auto& op : runtime) lastOps.push_back({op.x, op.y, op.kind, op.glyph, op.passive, std::move(op.ports)}); }      // the ports move across: runtime is finished with
    f += 1;
    midiRun(); ccRun(); monoRun();
    return out;
}

}  // namespace orca
