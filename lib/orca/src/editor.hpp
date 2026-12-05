// Orca's cursor, selection, typing, drag, comment, copy/paste and undo history (cursor.js + history.js), ported from the verified Swift Editor.
#pragma once
#include "orca.hpp"
#include <climits>
#ifndef ORCA_HISTORY_LIMIT
#define ORCA_HISTORY_LIMIT 30
#endif

namespace orca {

inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline std::string trimWs(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
inline std::vector<std::string> splitLines(const std::string& in) {
    std::string s; for (size_t i = 0; i < in.size(); i++) { if (in[i] == '\r' && i + 1 < in.size() && in[i + 1] == '\n') continue; s += in[i]; }
    std::vector<std::string> out; std::string cur;
    for (char c : s) { if (c == '\n') { out.push_back(cur); cur.clear(); } else cur += c; }
    out.push_back(cur); return out;
}

struct History {
    int index = 0; std::vector<std::string> frames;
    void reset() { index = 0; frames.clear(); }
    void record(const std::string& d) { if (index == (int)frames.size()) append(d); else fork(d); trim(); index = (int)frames.size(); }
    void append(const std::string& d) {
        if (d.empty()) return;
        if (index - 1 >= 0 && index - 1 < (int)frames.size() && frames[index - 1] == d) return;
        frames.push_back(d);
    }
    void fork(const std::string& d) { frames.resize(std::min((int)frames.size(), index + 1)); append(d); }
    void trim(int limit = ORCA_HISTORY_LIMIT) { if ((int)frames.size() < limit) return; frames.erase(frames.begin()); }
    bool undo(std::string& out) {
        if (index == 0) return false;
        index = clampi(index - 1, 0, (int)frames.size() - 2);
        if (index >= 0 && index < (int)frames.size()) { out = frames[index]; return true; } return false;
    }
    bool redo(std::string& out) {
        if (index + 1 > (int)frames.size() - 1) return false;
        index = clampi(index + 1, 0, (int)frames.size() - 1); out = frames[index]; return true;
    }
};

struct Editor {
    Engine& orca; History history;
    int x = 0, y = 0, w = 0, h = 0, minX = 0, maxX = 0, minY = 0, maxY = 0; bool ins = false;
    static constexpr int NIL = INT_MIN;
    explicit Editor(Engine& e) : orca(e) { history.reset(); history.record(orca.text()); }
    void open(const std::string& text) { orca.loadPatch(text); history.reset(); history.record(orca.text()); x = y = w = h = 0; calc(); }
    void resizeGrid(int nw, int nh) { orca.resize(nw, nh); history.reset(); history.record(orca.text()); x = std::min(x, orca.w - 1); y = std::min(y, orca.h - 1); w = h = 0; calc(); }
    void select(int nx = NIL, int ny = NIL, int nw = NIL, int nh = NIL) {
        int X = nx == NIL ? x : nx, Y = ny == NIL ? y : ny, W = nw == NIL ? w : nw, H = nh == NIL ? h : nh;
        int rx = clampi(X, 0, orca.w - 1), ry = clampi(Y, 0, orca.h - 1);
        int rw = clampi(W, -x, orca.w - 1), rh = clampi(H, -y, orca.h - 1);
        if (x == rx && y == ry && w == rw && h == rh) return;
        x = rx; y = ry; w = rw; h = rh; calc();
    }
    void selectAll() { select(0, 0, orca.w, orca.h); ins = false; }
    void move(int dx, int dy) { select(x + dx, y - dy); }
    void moveTo(int nx, int ny) { select(nx, ny); }
    void scale(int dw, int dh) { select(x, y, w + dw, h - dh); }
    void scaleTo(int nw, int nh) { select(x, y, nw, nh); }
    void reset(bool pos = false) { select(pos ? 0 : x, pos ? 0 : y, 0, 0); ins = false; }
    char read() const { return orca.glyphAt(x, y); }
    void write(char g) {
        if (!orca.isAllowed(g)) return;
        if (orca.write(x, y, g) && ins) move(1, 0);
        history.record(orca.text());
    }
    void erase() {
        for (int yy = minY; yy <= maxY; yy++) for (int xx = minX; xx <= maxX; xx++) orca.write(xx, yy, '.');
        history.record(orca.text());
    }
    void backspace() { if (ins) { erase(); move(-1, 0); } else erase(); }
    void drag(int dx, int dy) {
        ins = false; std::string block = selection(); erase(); move(dx, dy);
        writeBlock(minX, minY, block, false); history.record(orca.text());
    }
    std::string selection() const { return getBlock(minX, minY, maxX - minX + 1, maxY - minY + 1); }
    std::string getBlock(int bx, int by, int bw, int bh) const {
        std::string lines;
        for (int yy = by; yy < by + bh; yy++) { for (int xx = bx; xx < bx + bw; xx++) { char g = orca.glyphAt(xx, yy); if (g != '\0') lines += g; } lines += '\n'; }
        return lines;
    }
    void writeBlock(int bx, int by, const std::string& block, bool overlap) {
        if (block.empty()) return;
        int yy = by;
        for (auto& line : splitLines(block)) {
            int xx = bx;
            for (char g : line) { orca.write(xx, yy, (overlap && g == '.') ? orca.glyphAt(xx, yy) : g); xx++; }
            yy++;
        }
    }
    void comment() {
        std::string block = selection();
        auto lines = splitLines(trimWs(block));
        char ch = (!block.empty() && block[0] == '#') ? '.' : '#';
        std::string res;
        for (size_t i = 0; i < lines.size(); i++) {
            const std::string& line = lines[i];
            std::string inner = line.size() > 1 ? line.substr(1, std::max<int>(1, (int)line.size() - 1) - 1) : "";
            res += std::string(1, ch) + inner + std::string(1, ch);
            if (i + 1 < lines.size()) res += '\n';
        }
        writeBlock(minX, minY, res, false); history.record(orca.text());
    }
    void toUpperCase() { std::string s = selection(); for (auto& c : s) c = upperc(c); writeBlock(minX, minY, s, false); }
    void toLowerCase() { std::string s = selection(); for (auto& c : s) c = lowerc(c); writeBlock(minX, minY, s, false); }
    void paste(const std::string& text) {
        std::string data = trimWs(text);
        writeBlock(minX, minY, data, ins); history.record(orca.text());
        auto lines = splitLines(data);
        scaleTo((int)lines[0].size() - 1, (int)lines.size() - 1);
    }
    void undo() { std::string f; if (history.undo(f) && f.size() == orca.cells.size()) orca.cells.assign(f.begin(), f.end()); }
    void redo() { std::string f; if (history.redo(f) && f.size() == orca.cells.size()) orca.cells.assign(f.begin(), f.end()); }
    void calc() { minX = x < x + w ? x : x + w; minY = y < y + h ? y : y + h; maxX = x > x + w ? x : x + w; maxY = y > y + h ? y : y + h; }
};

}  // namespace orca
