// Orcaputer: Orca with a built-in synth on the M5Stack Cardputer ADV.
// Engine and editor = the handheld's orca.hpp / editor.hpp, verified identical to the real JS Orca.
// Screen: 40 x 16 cells of 6 x 8 px. Rows 0-13 = the patch, rows 14-15 = Orca's two interface lines.
// Drawing rules (port colours, '+' markers, '@'/'~' cursor) follow the handheld client, which follows Orca's client.js.
#include <M5Cardputer.h>
#include <SD.h>
#include <new>
#include <dirent.h>
#include <unistd.h>
#include <SPI.h>
#include <Preferences.h>
#include "orca.hpp"
// undo history is whole-grid copies: on big patches keep fewer of them (about 48 KB in all)
static int g_histLimit = 30;
#define ORCA_HISTORY_LIMIT g_histLimit
#include "editor.hpp"
#include "opinfo.hpp"
#include "cardsynth.hpp"
#include <driver/i2s_std.h>
#include <freertos/queue.h>
#ifdef NC_USBMIDI
#include "USB.h"
#include "USBMIDI.h"
static USBMIDI usbMidi("ORCAPUTER");
#endif

using namespace orca;

// zoom (ctrl+= / ctrl+-, remembered): XS 3x6 = 80x20 patch (the whole largest patch), S 6x8 = 40x14, M 8x12 = 30x9, L 8x16 = 30x6, XL 12x16 = 20x6.
// Two rows below are Orca's interface lines. Patches are at most 80x20 here, so XS always shows all of one.
static int CW = 6, CH = 8, COLS = 40, ROWS = 16, VW = 40, VH = 14, sizeIdx = 0, textDY = 0;   /* textDY: glyph offset inside its cell */
static const int NSIZE = 5, MAXW = 80, MAXH = 20;
static const char* SIZE_NAME[NSIZE] = {"XS", "S", "M", "L", "XL"};
static const char* ORCA_DIR = "/sd/orca";

static Engine eng(1);
static Editor* edp = nullptr;
#define ed (*edp)
static M5Canvas canvas(&M5Cardputer.Display);
static bool sdOk = false;

// ---------- theme (Orca's default) ----------
static uint16_t BG, F_HIGH, F_MED, F_LOW, F_INV, B_HIGH, B_MED, B_LOW, B_INV;
static void theme() {
    BG = canvas.color565(0, 0, 0); F_HIGH = canvas.color565(255, 255, 255); F_MED = canvas.color565(0x77, 0x77, 0x77);
    F_LOW = canvas.color565(0x44, 0x44, 0x44); F_INV = canvas.color565(0, 0, 0); B_HIGH = canvas.color565(0xee, 0xee, 0xee);
    B_MED = canvas.color565(0x72, 0xde, 0xc2); B_LOW = canvas.color565(0x44, 0x44, 0x44); B_INV = canvas.color565(0xff, 0xb5, 0x45);
}

// ---------- state ----------
static bool paused = true;
static int bpm = 120, bpmTarget = 120;
static uint32_t nextFrameUs = 0;
static int gridW = 8, gridH = 8;
static int vx = 0, vy = 0;
static int rot = 0;
static std::string fileName = "untitled";
static std::string clip;
static bool cmdActive = false;
static std::string cmdQuery;
static std::string toastMsg;
static uint32_t toastUntil = 0;
static bool dirty = true;
static int midiSent = 0;

// 4 bytes a cell: the type, and which operator / port of lastOps it belongs to (a 232x40 patch = 37 KB)
struct Mark { int8_t type = -1; uint8_t port = 255; uint16_t op = 0; };
static std::vector<Mark> marks;

// file picker
static bool filesOpen = false;
static std::vector<std::string> files;
static int fileSel = 0;

static void applySize(int i) {
    sizeIdx = ((i % NSIZE) + NSIZE) % NSIZE;
    static const int cw[NSIZE] = {3, 6, 8, 8, 12}, ch[NSIZE] = {6, 8, 12, 16, 16};
    CW = cw[sizeIdx]; CH = ch[sizeIdx]; COLS = 240 / CW; ROWS = 135 / CH; VW = COLS; VH = ROWS - 2;
    canvas.setTextDatum(textdatum_t::top_left);
    if (sizeIdx == 0) { canvas.setFont(&fonts::TomThumb); canvas.setTextSize(1); }
    else if (sizeIdx == 3) { canvas.setFont(&fonts::AsciiFont8x16); canvas.setTextSize(1); }
    else if (sizeIdx == 2) { canvas.setFont(&fonts::Font8x8C64); canvas.setTextSize(1); }   /* a real 8x8 font, centred in the 8x12 cell (no stretched pixels) */
    else { canvas.setFont(&fonts::Font0); canvas.setTextSize(sizeIdx == 1 ? 1 : 2); }
    textDY = sizeIdx == 2 ? 2 : 0;
}
static void toast(const std::string& s) { toastMsg = s; toastUntil = millis() + 2500; dirty = true; Serial.printf("TOAST %s\n", s.c_str()); }

// ---------- MIDI out ----------
// ---------- the card's own sound: cardsynth on core 0 -> ES8311 codec -> headphones (32 kHz) ----------
static const int SR = 24000, ABLK = 256;   /* 24 kHz: a third more voices than 32 kHz on this chip */
static cs::Synth* synth = nullptr;
static cs::Easy easy[16]; static bool synthMore = false; static int eRow = 0;   /* the easy page (SOUND + four knobs) and whether the full page is open instead */
static QueueHandle_t midiQ = nullptr;
static i2s_chan_handle_t txh = nullptr;
static volatile int vol = 3;
static const float VOLG[] = {0.0f, 0.02f, 0.05f, 0.1f, 0.2f, 0.35f, 0.6f, 1.0f, 1.5f, 2.2f, 3.0f};   /* volume 0..10 */
static volatile uint32_t audioUs = 0, audioBlocks = 0, steals = 0; static TaskHandle_t audioTaskH = nullptr;
static const uint8_t ES = 0x18;
static uint32_t bootHeap[4] = {};
static void codecWrite(uint8_t reg, uint8_t val) { M5.In_I2C.writeRegister8(ES, reg, val, 100000); }
static void codecStart() {
    codecWrite(0x00, 0x80); delay(20); codecWrite(0x01, 0xBF); codecWrite(0x02, 0x18); codecWrite(0x0D, 0x01); codecWrite(0x0E, 0x02);
    codecWrite(0x12, 0x00); codecWrite(0x13, 0x10); codecWrite(0x14, 0x10); codecWrite(0x17, 0xBF); codecWrite(0x1C, 0x6A); codecWrite(0x32, 0xBF); codecWrite(0x37, 0x08);
}
static void i2sStart() {
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER); cc.dma_desc_num = 6; cc.dma_frame_num = ABLK;
    i2s_new_channel(&cc, &txh, nullptr);
    i2s_std_config_t sc = {}; sc.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SR);
    sc.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    sc.gpio_cfg.mclk = I2S_GPIO_UNUSED; sc.gpio_cfg.bclk = GPIO_NUM_41; sc.gpio_cfg.ws = GPIO_NUM_43; sc.gpio_cfg.dout = GPIO_NUM_42; sc.gpio_cfg.din = I2S_GPIO_UNUSED;
    i2s_channel_init_std_mode(txh, &sc); i2s_channel_enable(txh);
}
static void audioTask(void*) {
    static float fb[ABLK * 2]; static int16_t ob[ABLK * 2];
    for (;;) {
        Midi m; while (xQueueReceive(midiQ, &m, 0) == pdTRUE) {
            uint8_t st = m.b[0] & 0xF0, ch = m.b[0] & 0x0F;
            if (st == 0x90 && m.b[2]) synth->noteOn(ch, m.b[1], m.b[2]);
            else if (st == 0x80 || st == 0x90) synth->noteOff(ch, m.b[1]);
            else if (st == 0xB0 && m.b[1] == 123) synth->allOff();
            else if (st == 0xB0 && m.b[1] >= 64 && m.b[1] - 64 < cs::N_ROWS) { cs::rowSet(synth->bank[ch], m.b[1] - 64, m.b[2] / 127.f); synth->touch(ch); }
        }
        synth->bpm = (float)bpm;   /* synced LFOs and the synced delay follow the tempo */
        uint32_t t0 = micros(); synth->render(fb, ABLK); uint32_t took = micros() - t0; audioUs = audioUs + took; audioBlocks = audioBlocks + 1;
        /* overload guard: only a load that STAYS high (average of the last blocks over 90%) lets go of the oldest note.
           Single slow blocks are fine: the output buffer holds ~64 ms. */
        { static float load = 0; float l = took / (1e6f * ABLK / SR); load += (l - load) * 0.25f; if (load > 0.9f) { synth->stealOldest(); steals = steals + 1; load = 0.7f; } }
        float g = VOLG[vol] * 0.25f * 32767.f;
        /* a soft ceiling instead of a hard cut: straight up to 70% of full scale, then bends smoothly (loud sounds round off instead of crackling) */
        for (int i = 0; i < ABLK * 2; i++) { float x = fb[i] * g * (1.f / 32767.f), a = fabsf(x);
            if (a > 0.7f) { float d = (a - 0.7f) * (1.f / 0.3f); a = 0.7f + 0.3f * d / (1.f + d); x = x < 0 ? -a : a; }
            ob[i] = (int16_t)(x * 32767.f); }
        size_t bw = 0; i2s_channel_write(txh, ob, sizeof ob, &bw, portMAX_DELAY);
    }
}
static void synthBegin() {
    cs::sinInit(); cs::drumInit(); synth = new (std::nothrow) cs::Synth();   /* drumInit: the drums' sine table (the handheld fills it at start) */ if (!synth) { Serial.println("SYNTH no memory"); return; }
    synth->sr = SR; synth->isr = 1.f / SR;
    if (synth->fx.init(SR)) cs::gFx = &synth->fx; else Serial.println("FX no memory");
    // first sounds, all handheld presets (engine, preset number): 0 WARM SAW, 1 E PIANO, 2 MINOR CLOUD, 3 DEEP KICK, 4 ANALOG SNAP, 5 TIGHT HAT, 6 FAT BASS, 7 GLASS BELL,
    // 8 PLUCK DRIP, 9 TAPE STRINGS, a DUB RHODES, b ACID, c OPEN HAT, d DRY CLAP, e SHIMMER, f WIND
    static const uint8_t first[16][2] = {{cs::E_MACRO, 8}, {cs::E_FM, 7}, {cs::E_HYPER, 5}, {cs::E_DRUM, 0}, {cs::E_DRUM, 4}, {cs::E_DRUM, 9}, {cs::E_MACRO, 10}, {cs::E_FM, 8},
                                         {cs::E_MACRO, 5}, {cs::E_HYPER, 0}, {cs::E_FM, 3}, {cs::E_MACRO, 12}, {cs::E_DRUM, 10}, {cs::E_DRUM, 7}, {cs::E_HYPER, 2}, {cs::E_MACRO, 16}};
    (void)first; for (int c = 0; c < 16; c++) { easy[c].sound = (uint8_t)c; cs::easyApply(easy[c], synth->bank[c]); }   /* first sounds: the card's own 16 (cardsynth ncSound), one per channel */
    midiQ = xQueueCreate(64, sizeof(Midi));
    codecStart(); i2sStart();
    xTaskCreatePinnedToCore(audioTask, "audio", 6144, nullptr, 5, &audioTaskH, 0);
}

static uint8_t lockSent[16][128];   /* the note each held note-on was moved to (+1), so its note-off finds it even if the key changed meanwhile */
static void sendMidi(const Midi& in) {
    Midi m = in; uint8_t st0 = m.b[0] & 0xF0, c0 = m.b[0] & 0x0F, n0 = m.b[1] & 0x7F;
    if (st0 == 0x90 && m.b[2]) { int q = (synth && synth->bank[c0].engine == cs::E_DRUM) ? n0 : cs::lockNote(n0); lockSent[c0][n0] = (uint8_t)(q + 1); m.b[1] = (uint8_t)q; }   /* key lock (drum channels pass) */
    else if (st0 == 0x80 || st0 == 0x90) { if (lockSent[c0][n0]) { m.b[1] = lockSent[c0][n0] - 1; lockSent[c0][n0] = 0; } }
    if (midiQ) xQueueSend(midiQ, &m, 0);
    midiSent++;
#ifdef NC_USBMIDI
    uint8_t st = m.b[0] & 0xF0, ch = (m.b[0] & 0x0F) + 1;
    if (st == 0x90) usbMidi.noteOn(m.b[1], m.b[2], ch);
    else if (st == 0x80) usbMidi.noteOff(m.b[1], m.b[2], ch);
    else if (st == 0xB0) usbMidi.controlChange(m.b[1], m.b[2], ch);
    else if (st == 0xE0) usbMidi.pitchBend((uint16_t)(m.b[1] | (m.b[2] << 7)), ch);
#else
    Serial.printf("MIDI %02X %02X %02X\n", m.b[0], m.b[1], m.b[2]);
#endif
}
static void allNotesOff() { for (auto& m : eng.allNotesOff()) sendMidi(m); }

// ---------- clock ----------
static uint32_t frameUs() { return (uint32_t)(60000000.0 / bpm / 4.0); }
static void saveLock() { Preferences p; p.begin("ncorca", false); p.putUChar("lkey", cs::gLockKey); p.putUChar("lscl", cs::gLockScale); p.end(); }
static void setSpeed(int value, int target) {
    if (value) bpm = clampi(value, 60, 300);
    if (target) bpmTarget = clampi(target, 60, 300);
    if (bpm == bpmTarget) { Preferences p; p.begin("ncorca", false); p.putInt("bpm", bpmTarget); p.end(); }
    dirty = true;
}
static void modSpeed(int mod) { setSpeed(bpm + mod, bpm + mod); }
static void play() { if (!paused) return; paused = false; eng.f = 0; if (synth) synth->lfoClk = 0; nextFrameUs = micros(); dirty = true; }
static void stopClock() { if (paused) return; paused = true; allNotesOff(); dirty = true; }

// ---------- host sync: MIDI clock from the iPad / computer (24 ticks a beat, an Orca frame = 6 ticks) ----------
static void clockTask(void*);
static SemaphoreHandle_t engMx = nullptr;   /* the clock task and the loop take turns on the engine */
struct EngLock { EngLock() { if (engMx) xSemaphoreTakeRecursive(engMx, portMAX_DELAY); } ~EngLock() { if (engMx) xSemaphoreGiveRecursive(engMx); } };
static int countIn = 0, skipTicks = 0, bTick = 0; static bool frame0Done = false;   /* frame 0 already played on Start */   /* countIn: bars (4/4) of host clock to wait after Start, to match the host count-in */
static bool extSync = false, hostRun = false;   /* hostRun: the host pressed play; only its Stop ends sync */
static uint32_t evB[48], evT[48]; static int evN = 0; static void evLog(uint8_t b) { if (evN < 48) { evB[evN] = b; evT[evN] = millis(); evN++; } }          /* true while a host clock is arriving; the own clock waits */
static int extTick = 0;
static uint32_t extLastUs = 0, extBeatUs = 0;
static void runFrame();
#ifdef NC_USBMIDI
static uint32_t tkN = 0, tkPrev = 0, tkMax = 0, tkMin = 0xFFFFFFFF, tkPk = 0;
static void pollHost() {
    midiEventPacket_t p;
    while (usbMidi.readPacket(&p)) {
        uint8_t st = p.byte1; uint32_t us = micros(); EngLock lk;
        tkPk++; if (p.byte1 != 0xF8 || (evN && evB[evN - 1] != 0xF8)) evLog(p.byte1); if (st == 0xF8) { if (tkPrev) { uint32_t g = us - tkPrev; if (g > tkMax) tkMax = g; if (g < tkMin) tkMin = g; } tkPrev = us; tkN++; }
        if (st == 0xF8) {
            if (!extSync) { extSync = true; extTick = 0; dirty = true; }
            extLastUs = us;
            if (bTick++ % 24 == 0) { if (extBeatUs) { float iv = (float)(us - extBeatUs); static float avg = 0; avg = avg > 0 ? avg * 0.75f + iv * 0.25f : iv; int b = (int)lroundf(60000000.f / avg); if (b >= 20 && b <= 400 && b != bpm) { bpm = bpmTarget = b; dirty = true; } } extBeatUs = us; }
            if (skipTicks > 0) { skipTicks--; continue; }   /* still in the count-in */
            if (!paused && extTick % 6 == 0 && !(extTick == 0 && frame0Done)) runFrame();
            frame0Done = false;
            extTick = (extTick + 1) % 96;
        } else if (st == 0xFA || st == 0xFB) {
            if (!paused) allNotesOff();   /* only when something could be sounding: on a clean start the first note goes out first */
            extSync = true; hostRun = true; extLastUs = us; extTick = 0; bTick = 0; skipTicks = countIn * 96; extBeatUs = 0; paused = false; eng.f = 0; dirty = true;
            if (!skipTicks) { runFrame(); frame0Done = true; }   /* frame 0 right on Start (the host cannot send its first tick early) */
        }   /* Start and Continue both start Orca at frame 0: the next clock tick is frame 0 */
        else if (st == 0xFC) { hostRun = false; stopClock(); }
    }
    if (extSync && !hostRun && micros() - extLastUs > 500000) { EngLock lk; extSync = false; extBeatUs = 0; nextFrameUs = micros(); dirty = true; }   /* host clock gone: own clock again */
}
#else
static void pollHost() {}
#endif

// ---------- marks: which cells are operator ports ----------
static void computeMarks() {
    g_histLimit = clampi(48000 / std::max(1, eng.w * eng.h), 3, 30);
    marks.assign(eng.w * eng.h, Mark());
    for (int oi = 0; oi < (int)eng.lastOps.size() && oi < 65535; oi++) {
        auto& op = eng.lastOps[oi];
        if (eng.lockAt(op.x, op.y)) continue;
        bool draw = false;
        for (int i = 0; i < OP_INFO_N; i++) if (OP_INFO[i].key == op.kind) draw = OP_INFO[i].draw;
        bool upper = op.glyph == upperc(op.kind) && isAlphaC(op.glyph);
        bool forcedPassive = std::string("*#$:!?%=;").find(op.kind) != std::string::npos;
        if (draw && (upper || forcedPassive)) {
            int i = eng.indexAt(op.x, op.y);
            if (i >= 0) { marks[i].type = 0; marks[i].port = 255; marks[i].op = (uint16_t)oi; }
        }
        if (!op.passive) continue;
        for (int pi = 0; pi < (int)op.ports.size(); pi++) {
            auto& p = op.ports[pi];
            int type = p.second.output ? 3 : (p.second.x < 0 || p.second.y < 0 ? 1 : 2);
            int i = eng.indexAt(op.x + p.second.x, op.y + p.second.y);
            if (i >= 0) { marks[i].type = type; marks[i].port = (uint8_t)pi; marks[i].op = (uint16_t)oi; }
        }
    }
}
static std::string markLabel(int i) {
    const Mark& m = marks[i];
    if (m.op >= eng.lastOps.size()) return "";
    auto& op = eng.lastOps[m.op];
    if (m.port == 255) {
        for (int k = 0; k < OP_INFO_N; k++) if (OP_INFO[k].key == op.kind) { std::string n = OP_INFO[k].name; if (!n.empty()) n[0] = upperc(n[0]); return n; }
        return "";
    }
    if (m.port < op.ports.size()) return std::string(1, op.glyph) + "-" + op.ports[m.port].first;
    return "";
}

static void runFrame() {
    auto& out = eng.step();
    for (auto& m : out) sendMidi(m);
    // lastOps holds the port names that marks point at: recompute right after every step
    computeMarks();
    if (bpm != bpmTarget) setSpeed(bpm + (bpm < bpmTarget ? 1 : -1), 0);
    dirty = true;
}

// ---------- drawing ----------
static bool selected(int x, int y) { return x >= ed.minX && x <= ed.maxX && y >= ed.minY && y <= ed.maxY; }
static bool isCursor(int x, int y) { return x == ed.x && y == ed.y; }
static bool isMarker(int x, int y) { return x % gridW == 0 && y % gridH == 0; }
static bool isNear(int x, int y) { return x > (ed.x / gridW) * gridW - 1 && x <= (1 + ed.x / gridW) * gridW && y > (ed.y / gridH) * gridH - 1 && y <= (1 + ed.y / gridH) * gridH; }
static bool isLocals(int x, int y) { return isNear(x, y) && (x % (gridW / 4) == 0 && y % (gridH / 4) == 0); }
static bool markAt(int x, int y) { int i = eng.indexAt(x, y); return i >= 0 && i < (int)marks.size() && marks[i].type >= 0; }
static bool isInvisible(int x, int y) {
    return eng.glyphAt(x, y) == '.' && !isMarker(x, y) && !selected(x, y) && !isLocals(x, y) && !markAt(x, y) && !eng.lockAt(x, y);
}
static int makeStyle(int x, int y, char glyph, char selection) {
    if (selected(x, y)) return 4;
    bool locked = eng.lockAt(x, y);
    if (selection == glyph && !locked && selection != '.') return 6;
    if (glyph == '*' && !locked) return 2;
    if (markAt(x, y)) return marks[eng.indexAt(x, y)].type;
    if (locked) return 5;
    return 20;
}
static void drawSprite(int x, int y, char g, int type) {
    bool hasBg = false, hasFg = true; uint16_t bg = BG, fg = F_LOW;
    switch (type) {
        case 0: hasBg = true; bg = B_MED; fg = F_LOW; break;
        case 1: fg = B_MED; break;
        case 2: fg = B_HIGH; break;
        case 3: hasBg = true; bg = B_HIGH; fg = F_LOW; break;
        case 4: hasBg = true; bg = B_INV; fg = F_INV; break;
        case 5: fg = F_MED; break;
        case 6: fg = B_INV; break;
        case 7: hasFg = false; break;
        case 8: hasBg = true; bg = B_LOW; fg = F_HIGH; break;
        case 9: hasBg = true; bg = B_INV; fg = BG; break;
        case 10: hasBg = true; bg = BG; fg = F_HIGH; break;
        case 11: fg = B_INV; break;
        default: fg = F_LOW; break;
    }
    if (hasBg) canvas.fillRect(x * CW, y * CH, CW, CH, bg);
    if (hasFg && g > 32 && g < 127) { canvas.setTextColor(fg); char t[2] = {g, 0}; canvas.drawString(t, x * CW, y * CH + textDY); }   /* drawString keeps the top-left datum for every font (drawChar puts the tiny font on its baseline) */
}
static void writeText(const std::string& t, int ox, int oy, int limit = 50, int type = 2) {
    for (int i = 0; i < (int)t.size() && i < limit; i++) drawSprite(ox + i, oy, t[i], type);
}
static std::string inspectCursor() {
    if (ed.w != 0 || ed.h != 0) return "multi";
    int i = eng.indexAt(ed.x, ed.y);
    if (markAt(ed.x, ed.y)) return markLabel(i);
    if (eng.lockAt(ed.x, ed.y)) return "locked";
    return "empty";
}
static std::string fillStr(std::string t, int n, char c) { while ((int)t.size() < n) t += c; return t; }

static void drawProgram() {
    char selection = ed.read();
    if (ed.x < vx) vx = ed.x;
    if (ed.x >= vx + VW) vx = ed.x - VW + 1;
    if (ed.y < vy) vy = ed.y;
    if (ed.y >= vy + VH) vy = ed.y - VH + 1;
    vx = clampi(vx, 0, std::max(0, eng.w - VW)); vy = clampi(vy, 0, std::max(0, eng.h - VH));
    for (int y = vy; y < std::min(eng.h, vy + VH); y++) for (int x = vx; x < std::min(eng.w, vx + VW); x++) {
        if (isInvisible(x, y)) continue;
        char g = eng.glyphAt(x, y);
        char glyph = g != '.' ? g : (isCursor(x, y) ? (paused ? '~' : '@') : (isMarker(x, y) ? '+' : g));
        drawSprite(x - vx, y - vy, glyph, makeStyle(x, y, glyph, selection));
    }
}
/* Orca's two interface lines, laid out for the zoom: fields keep their full text and are spread evenly across the width;
   when they do not all fit, the least important ones are left out (never cut in half). Only the file name may be shortened with "..". */
struct Field { std::string t; int type; int prio; };
static std::string clipText(const std::string& t, int n) { if ((int)t.size() <= n) return t; if (n <= 2) return t.substr(0, std::max(0, n)); return t.substr(0, n - 2) + ".."; }
static void layoutLine(std::vector<Field> f, int y) {
    auto width = [&](const std::vector<Field>& v) { int w = 0; for (auto& x : v) w += (int)x.t.size(); return w + (int)v.size() - 1; };
    while (f.size() > 1 && width(f) > COLS) { int k = 0; for (int i = 1; i < (int)f.size(); i++) if (f[i].prio > f[k].prio) k = i; f.erase(f.begin() + k); }
    if (width(f) > COLS) f[0].t = clipText(f[0].t, COLS);
    int used = 0; for (auto& x : f) used += (int)x.t.size();
    int n = (int)f.size(), spare = COLS - used, x = 0;
    for (int i = 0; i < n; i++) {
        writeText(f[i].t, x, y, COLS - x, f[i].type);
        x += (int)f[i].t.size(); if (i < n - 1) x += n > 1 ? spare / (n - 1) + (i < spare % (n - 1) ? 1 : 0) : 0;
    }
}
static void drawInterface() {
    const int h = VH;
    int held = 0; for (auto& m : eng.midiStack) if (m) held++;
    held += (int)eng.monoStack.size();
    std::vector<Field> l1 = {
        {inspectCursor(), 2, 3},
        {std::to_string(ed.x) + "," + std::to_string(ed.y) + (ed.ins ? "+" : ""), ed.ins ? 1 : 2, 0},
        {std::to_string(ed.w) + ":" + std::to_string(ed.h), 2, 4},
        {std::to_string(eng.f) + "f" + (paused ? "~" : ""), 2, 1},
        {fillStr(std::string(std::min(held, 6), '|'), 6, '.'), 2, 2}};
    layoutLine(l1, h);
    if (cmdActive) { writeText(clipText(cmdQuery + (eng.f % 2 == 0 || paused ? "_" : ""), COLS), 0, h + 1, COLS); return; }
    if (millis() < toastUntil) { writeText(clipText(toastMsg, COLS), 0, h + 1, COLS, 2); return; }
    int diff = bpmTarget - bpm;
    std::string b = (extSync ? std::string("EXT") : std::string("")) + std::to_string(bpm) + (std::abs(diff) > 5 ? (diff > 0 ? "+" + std::to_string(diff) : std::to_string(diff)) : "") + ((diff == 0 && eng.f % 4 == 0) ? "*" : "");
    if (cs::gLockScale) b += std::string(" ") + cs::kKeyName[cs::gLockKey % 12] + cs::kScaleShort[cs::gLockScale % cs::N_SCALE];
    std::string size = std::to_string(eng.w) + "x" + std::to_string(eng.h), grid = std::to_string(gridW) + "/" + std::to_string(gridH);
    int nameRoom = COLS - (int)b.size() - 1; if (COLS >= 30) nameRoom -= (int)size.size() + 1; if (COLS >= 40) nameRoom -= (int)grid.size() + 1;
    std::vector<Field> l2 = {{size, 2, 2}, {grid, 2, 3}, {b, 2, 0}, {clipText(fileName, std::max(6, nameRoom)), 2, 1}};
    layoutLine(l2, h + 1);
}
static void drawFiles() {
    canvas.setTextColor(B_INV); canvas.drawString("OPEN  (enter = open, ` = back)", 0, 0);
    if (files.empty()) { canvas.setTextColor(F_MED); canvas.drawString(sdOk ? "no .orca files in /orca" : "no card", 0, 16); return; }
    int top = std::max(0, fileSel - 6);
    for (int i = top; i < (int)files.size() && i < top + 14; i++) {
        int y = 16 + (i - top) * CH;
        if (i == fileSel) { canvas.fillRect(0, y, 240, CH, B_INV); canvas.setTextColor(F_INV); } else canvas.setTextColor(F_HIGH);
        canvas.drawString(files[i].c_str(), 6, y);
    }
}
static void drawSynth(); static bool synthOpen = false;
static void render() {
    { EngLock lk; dirty = false;
      canvas.fillScreen(BG);
      if (synthOpen) drawSynth(); else if (filesOpen) drawFiles(); else { drawProgram(); drawInterface(); } }
    canvas.pushSprite(&M5Cardputer.Display, 0, 0);   /* the slow part (SPI) runs without the lock, so the clock is never held up by it */
}

// ---------- files ----------
static std::string pathOf(const std::string& n) { return std::string(ORCA_DIR) + "/" + n + ".orca"; }
static bool saveFile(const std::string& name) {
    if (!sdOk) { toast("no card"); return false; }
    FILE* f = fopen(pathOf(name).c_str(), "w");
    if (!f) { toast("save failed"); return false; }
    for (int y = 0; y < eng.h; y++) { fwrite(&eng.cells[y * eng.w], 1, eng.w, f); fputc('\n', f); }
    fclose(f); fileName = name;
    Preferences p; p.begin("ncorca", false); p.putString("file", fileName.c_str()); p.end();
    toast("saved " + name); return true;
}
static bool openFile(const std::string& name) {
    if (!sdOk) { toast("no card"); return false; }
    FILE* f = fopen(pathOf(name).c_str(), "r");
    if (!f) { toast("no file " + name); return false; }
    /* read in one piece of exactly the file's size (a growing string briefly needs 3x the room and crashed on an 18 KB patch) */
    fseek(f, 0, SEEK_END); long fsz = ftell(f); fseek(f, 0, SEEK_SET);
    if (fsz <= 0 || (size_t)fsz * 3 > heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)) { fclose(f); toast("too big for this card: " + name); return false; }
    std::string t; try { t.resize((size_t)fsz); } catch (const std::bad_alloc&) { fclose(f); toast("too big for this card: " + name); return false; }
    t.resize(fread(&t[0], 1, (size_t)fsz, f));
    fclose(f);
    /* size check first: each cell needs ~40 bytes here (grid, locks, port marks, operators, undo copies); a patch that would not fit is refused, not a crash */
    int pw = 0, ph = 0, cur = 0; for (char ch : t) { if (ch == '\r') continue; if (ch == '\n') { pw = std::max(pw, cur); cur = 0; ph++; } else cur++; } if (cur) { pw = std::max(pw, cur); ph++; }
    if (pw > MAXW || ph > MAXH) { toast("too big: " + std::to_string(pw) + "x" + std::to_string(ph) + " (max 80x20)"); Serial.printf("OPEN refused %s %dx%d over 80x20\n", name.c_str(), pw, ph); return false; }
    size_t need = (size_t)pw * ph * 40 + t.size() * 2 + 8192, have = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    if (need > have) { toast("too big for this card: " + std::to_string(pw) + "x" + std::to_string(ph)); Serial.printf("OPEN refused %s %dx%d need %u have %u\n", name.c_str(), pw, ph, (unsigned)need, (unsigned)have); return false; }
    allNotesOff();
    try { ed.open(t); } catch (const std::bad_alloc&) { toast("out of memory: " + name); ed.open(std::string(VW, '.') + "\n"); fileName = "untitled"; return false; }
    vx = vy = 0; fileName = name; computeMarks();
    Preferences p; p.begin("ncorca", false); p.putString("file", fileName.c_str()); p.end();
    /* a tempo written in the patch, e.g. a comment #room arp bpm72#: opening it sets that tempo */
    { size_t at = t.find("bpm"); while (at != std::string::npos) { int v = atoi(t.c_str() + at + 3); if (v >= 60 && v <= 300 && isdigit((unsigned char)t[at + 3])) { setSpeed(v, v); toast("opened " + name + "  " + std::to_string(v) + " bpm"); return true; } at = t.find("bpm", at + 3); } }
    toast("opened " + name); return true;
}
static void listFiles() {
    files.clear(); fileSel = 0;
    if (!sdOk) return;
    File d = SD.open("/orca");
    if (!d) return;
    for (File e = d.openNextFile(); e; e = d.openNextFile()) {
        std::string n = e.name(); size_t s = n.rfind('/'); if (s != std::string::npos) n = n.substr(s + 1);
        if (!e.isDirectory() && n.size() > 5 && n.substr(n.size() - 5) == ".orca") files.push_back(n.substr(0, n.size() - 5));
    }
    std::sort(files.begin(), files.end());
    for (int i = 0; i < (int)files.size(); i++) if (files[i] == fileName) fileSel = i;
}
static void newGrid(int w, int h) { allNotesOff(); eng.reset(w, h); eng.lastOps.clear(); ed.resizeGrid(w, h); ed.reset(true); vx = vy = 0; fileName = "untitled"; computeMarks(); }

// ---------- commander (Orca's query commands, plus card-only file and size commands) ----------
static void runCommand(const std::string& q) {
    std::string name = q, val;
    size_t c = q.find(':'); if (c != std::string::npos) { name = q.substr(0, c); val = q.substr(c + 1); }
    size_t s = name.find(' '); if (s != std::string::npos && val.empty()) { val = name.substr(s + 1); name = name.substr(0, s); }
    for (auto& ch : name) ch = lowerc(ch);
    int vi = val.empty() ? INT_MIN : atoi(val.c_str());
    auto is = [&](const char* n) { return name == n; };
    if (is("play")) play();
    else if (is("stop")) stopClock();
    else if (is("run")) runFrame();
    else if (is("countin")) { countIn = clampi(vi == INT_MIN ? 0 : vi, 0, 4); Preferences p; p.begin("ncorca", false); p.putInt("cin", countIn); p.end(); toast("count-in " + std::to_string(countIn) + (countIn == 1 ? " bar" : " bars")); }
    else if (is("bpm")) { if (vi != INT_MIN) setSpeed(vi, vi); }
    else if (is("lock")) {   /* lock = on/off (last scale), lock off, lock A minor, lock f# dorian */
        static uint8_t lastScale = 2; std::string v = val; for (auto& ch : v) ch = toupper((unsigned char)ch);
        if (v.empty()) { if (cs::gLockScale) { lastScale = cs::gLockScale; cs::gLockScale = 0; } else cs::gLockScale = lastScale; }
        else if (v == "OFF") { if (cs::gLockScale) lastScale = cs::gLockScale; cs::gLockScale = 0; }
        else { size_t sp = v.find(' '); std::string k = v.substr(0, sp), sc = sp == std::string::npos ? "" : v.substr(sp + 1);
            for (int i = 11; i >= 0; i--) if (k == cs::kKeyName[i]) { cs::gLockKey = (uint8_t)i; break; }
            if (k.size() == 2 && k[1] == 'B') for (int i = 0; i < 12; i++) if (k[0] == cs::kKeyName[i][0] && !cs::kKeyName[i][1]) cs::gLockKey = (uint8_t)((i + 11) % 12);
            int pick = 0; for (int i = 1; i < cs::N_SCALE; i++) if (!sc.empty() && std::string(cs::kScaleName[i]).compare(0, sc.size(), sc) == 0) { pick = i; break; }
            cs::gLockScale = (uint8_t)(pick ? pick : (cs::gLockScale ? cs::gLockScale : lastScale)); }
        saveLock();
        toast(cs::gLockScale ? std::string("key lock ") + cs::kKeyName[cs::gLockKey] + " " + cs::kScaleName[cs::gLockScale] : std::string("key lock off")); }
    else if (is("apm")) { if (vi != INT_MIN) setSpeed(0, vi); }
    else if (is("frame")) { if (vi != INT_MIN) eng.f = std::max(0, vi); }
    else if (is("rewind")) { if (vi != INT_MIN) eng.f = std::max(0, eng.f - vi); }
    else if (is("skip")) { if (vi != INT_MIN) eng.f += vi; }
    else if (is("find")) {
        size_t at = eng.text().find(val);
        if (!val.empty() && at != std::string::npos) ed.select(at % eng.w, at / eng.w, (int)val.size() - 1, 0);
    }
    else if (is("select")) {
        int a[4] = {0, 0, 0, 0}; int k = 0; std::string cur;
        for (char ch : val + ";") { if (ch == ';') { if (k < 4) a[k++] = atoi(cur.c_str()); cur.clear(); } else cur += ch; }
        ed.select(a[0], a[1], a[2], a[3]);
    }
    else if (is("write")) { if (!val.empty()) ed.writeBlock(ed.x, ed.y, val, false); }
    else if (is("time")) {
        char b[16]; int ms = int(250.0 * (eng.f * (60.0 / bpm)));
        snprintf(b, sizeof b, "%02d%02d", (ms / 60000) % 60, (ms / 1000) % 60); ed.writeBlock(ed.x, ed.y, b, false);
    }
    else if (is("save")) saveFile(val.empty() ? fileName : val);
    else if (is("open")) openFile(val);
    else if (is("new") || is("size")) {
        int w = 0, h = 0;
        if (sscanf(val.c_str(), "%dx%d", &w, &h) != 2) { w = VW; h = VH; }
        w = clampi(w, 1, MAXW); h = clampi(h, 1, MAXH);
        if (is("new")) newGrid(w, h); else { ed.resizeGrid(w, h); computeMarks(); }
        toast(std::string(is("new") ? "new " : "size ") + std::to_string(w) + "x" + std::to_string(h));
    }
    else if (is("grid")) { int a = 0, b = 0; if (sscanf(val.c_str(), "%dx%d", &a, &b) == 2) { gridW = clampi(a, 4, 16); gridH = clampi(b, 4, 16); } }
    else if (!name.empty()) toast("? " + name);
    dirty = true;
}

static int arrowOf(char c, int& dx, int& dy);
// ---------- SYNTH page (TAB): each Orca channel's sound. fn+;/. row, fn+,// change (Aa = bigger steps), 0-f picks the channel,
// ENTER plays a test note, ctrl+s saves all 16 sounds to /sd/orca/synth.bin. Orca's ! operator: knob k = row k (value 0..z). ----------
static int sCh = 0, sRow = 1, sTop = 0; static uint32_t auditionOff = 0; static int auditionCh = -1;
static const char* SYNTH_FILE = "/sd/orca/synth.bin";
static void saveSynth() {
    if (!sdOk || !synth) { toast("no card"); return; }
    FILE* f = fopen(SYNTH_FILE, "wb"); if (!f) { toast("save failed"); return; }
    uint32_t tag = 0x33595343, sz = sizeof(cs::Instrument); fwrite(&tag, 4, 1, f); fwrite(&sz, 4, 1, f); fwrite(synth->bank, sizeof(cs::Instrument), 16, f); fwrite(easy, sizeof easy, 1, f);
    float fx[4] = {synth->fx.size, synth->fx.damp, synth->fx.dtime, synth->fx.dfb}; fwrite(fx, sizeof fx, 1, f); fwrite(&synth->fx.sync, 1, 1, f); fclose(f); toast("sounds saved");
}
static void loadSynth() {
    if (!sdOk || !synth) return; FILE* f = fopen(SYNTH_FILE, "rb"); if (!f) return;
    uint32_t tag = 0, sz = 0; fread(&tag, 4, 1, f); fread(&sz, 4, 1, f);
    if ((tag == 0x31595343 || tag == 0x32595343 || tag == 0x33595343) && sz == sizeof(cs::Instrument)) { fread(synth->bank, sizeof(cs::Instrument), 16, f); for (auto& e : easy) e = cs::Easy();   /* an older file: its sounds count as changed by hand */
        if (tag != 0x31595343) fread(easy, sizeof easy, 1, f);
        float fx[4]; uint8_t sy = 0; if (tag == 0x33595343 && fread(fx, sizeof fx, 1, f) == 1 && fread(&sy, 1, 1, f) == 1) { synth->fx.size = fx[0]; synth->fx.damp = fx[1]; synth->fx.dtime = synth->fx.dcur = fx[2]; synth->fx.dfb = fx[3]; synth->fx.sync = sy < cs::N_DSYNC ? sy : 0; } }
    fclose(f);
}
static void drawEasy() {
    /* the easy page: header 0-12, seven rows of 15 px from 16 (CHANNEL, ENGINE, SOUND, TONE, SHAPE, SPACE, LENGTH), line at 121, help at 125 (Font0 6x8) */
    cs::Instrument& in = synth->bank[sCh]; const cs::Easy& e = easy[sCh]; const bool own = e.sound >= cs::soundCount();
    canvas.fillRect(0, 0, 240, 12, B_MED); canvas.setTextColor(F_INV);
    canvas.drawString((std::string("CH ") + "0123456789ABCDEF"[sCh]).c_str(), 4, 2); canvas.drawRightString(own ? "OWN SOUND" : "EASY", 236, 2);
    static const char* names[3] = {"CHANNEL", "ENGINE", "SOUND"};
    for (int r = 0; r < 7; r++) {
        int y = 16 + r * 15; bool sel = r == eRow;
        if (sel) canvas.fillRect(0, y - 3, 240, 14, B_INV);
        canvas.setTextColor(sel ? F_INV : F_MED); canvas.drawString(r < 3 ? names[r] : cs::kEasyName[r - 3], 6, y);
        if (r < 3) {
            char nm[28];
            if (r == 0) snprintf(nm, sizeof nm, "%c", "0123456789ABCDEF"[sCh]);
            else if (r == 1) snprintf(nm, sizeof nm, "%s", cs::kEngName[in.engine]);
            else if (!own) snprintf(nm, sizeof nm, "%s", cs::soundName(e.sound));
            else snprintf(nm, sizeof nm, "OWN (%.11s)", in.name);
            canvas.setTextColor(sel ? F_INV : F_HIGH); canvas.drawString("<", 66, y); canvas.drawRightString(">", 234, y); canvas.drawCentreString(nm, 150, y);
        } else if (!own) {
            float f = e.k[r - 3]; int bx = 66, bw = 136, bh = 5, by = y + 1; char v[8]; snprintf(v, sizeof v, "%d", (int)(f * 99.f + 0.5f));
            if (sel) { canvas.drawRect(bx - 1, by - 1, bw + 2, bh + 2, F_INV); canvas.fillRect(bx, by, (int)(f * bw + 0.5f), bh, F_INV); }
            else { canvas.fillRect(bx, by, bw, bh, F_LOW); canvas.fillRect(bx, by, (int)(f * bw + 0.5f), bh, B_MED); }
            canvas.drawFastVLine(bx + bw / 2, by - 2, bh + 4, sel ? F_INV : F_MED);   /* the middle mark: the sound as made */
            canvas.setTextColor(sel ? F_INV : F_HIGH); canvas.drawRightString(v, 234, y);
        } else { canvas.setTextColor(sel ? F_INV : F_LOW); canvas.drawString("pick a sound to use", 66, y); }
    }
    canvas.setTextColor(F_MED); canvas.drawFastHLine(0, 121, 240, F_LOW);
    canvas.drawString("TAB grid 0-F ch ENTER play M more", 4, 125);   /* 33 chars = 198 px */
    canvas.drawRightString("^S", 236, 125);
    applySize(sizeIdx);
}
static void drawSynth() {
    /* fixed design, independent of the grid zoom: header 0-12, ten rows of 11 px from 14, help line at 125 (Font0 6x8) */
    canvas.setFont(&fonts::Font0); canvas.setTextSize(1);
    if (!synth) { canvas.setTextColor(B_INV); canvas.drawString("no synth (memory)", 4, 4); applySize(sizeIdx); return; }
    if (!synthMore) { drawEasy(); return; }
    cs::Instrument& in = synth->bank[sCh]; char v[40];
    canvas.fillRect(0, 0, 240, 12, B_MED); canvas.setTextColor(F_INV);
    std::string head = std::string("CH ") + "0123456789ABCDEF"[sCh] + "   " + cs::kEngName[in.engine];
    canvas.drawString(head.c_str(), 4, 2);
    cs::rowText(in, 24, v, sizeof v); canvas.drawRightString(v, 236, 2);
    const int vis = 10, rh = 11, y0 = 14;
    if (sRow < sTop) sTop = sRow; if (sRow >= sTop + vis) sTop = sRow - vis + 1;
    for (int k = 0; k < vis && sTop + k < cs::N_ROWS; k++) {
        int r = sTop + k, y = y0 + k * rh; bool sel = r == sRow; cs::rowText(in, r, v, sizeof v);
        if (sel) canvas.fillRect(0, y - 1, 240, rh, B_INV);
        canvas.setTextColor(sel ? F_INV : F_MED); canvas.drawString(std::string(1, "0123456789abcdefghijklmnopqrstuvwxyz"[r]).c_str(), 4, y + 1);
        canvas.setTextColor(sel ? F_INV : F_HIGH); canvas.drawString(cs::rowName(in, r), 16, y + 1);
        bool numeric = !(r == 0 || r == 1 || r == 11 || r == 17 || r == 22 || r == 24 || cs::listSize(r));
        if (numeric) {
            /* a level bar between the name and the value */
            float f = cs::rowGet(in, r); int bx = 132, bw = 72, bh = 3, by = y + 3;
            /* selected row: dark outline with a dark fill on the orange, so the level still reads */
            if (sel) { canvas.drawRect(bx - 1, by - 1, bw + 2, bh + 2, F_INV); canvas.fillRect(bx, by, (int)(f * bw + 0.5f), bh, F_INV); }
            else { canvas.fillRect(bx, by, bw, bh, F_LOW); canvas.fillRect(bx, by, (int)(f * bw + 0.5f), bh, B_MED); }
        }
        canvas.setTextColor(sel ? F_INV : F_HIGH); canvas.drawRightString(v, 236, y + 1);
    }
    canvas.setTextColor(F_MED);
    canvas.drawFastHLine(0, 124, 240, F_LOW);
    canvas.drawString("TAB grid  0-F ch  ENTER play  M easy", 4, 126);   /* 36 chars = 216 px */
    applySize(sizeIdx);
}
static float rowStep(int r, bool big) {
    const cs::Instrument& in = synth->bank[sCh];
    if (r == 0) return 1.f / 3.f;
    if (r == 1) return in.engine == cs::E_MACRO ? 1.f / cs::N_MACRO : in.engine == cs::E_DRUM ? 1.f / cs::N_DRUM_MODEL : in.engine == cs::E_HYPER ? 1.f / cs::N_HCH : 1.f / 8.f;
    if (r == 11) return 0.5f;
    if (int n = cs::listSize(r)) return 1.f / (n - 1);
    if (r == 24) { int n = cs::presetWalk(in.engine, -1, nullptr); return n > 1 ? 1.f / (n - 1) : 1.f; }
    return big ? 0.1f : 0.02f;
}
static bool synthKeys(const Keyboard_Class::KeysState& ks, bool esc) {
    if (!synth) { synthOpen = false; return true; }
    if (esc || ks.tab) { synthOpen = false; return true; }
    if (ks.enter) {
        Midi on{{uint8_t(0x90 | sCh), 60, 100}}; if (midiQ) xQueueSend(midiQ, &on, 0); auditionCh = sCh; auditionOff = millis() + 400; return true; }
    if (ks.ctrl) { for (auto c : ks.word) if (lowerc(c) == 's') saveSynth(); return true; }
    for (auto c : ks.word) if (!ks.fn && lowerc(c) == 'm') { synthMore = !synthMore; return true; }
    if (!synthMore) {   /* the easy page: up/down a row, left/right the sound or a knob (shift: bigger steps) */
        cs::Easy& e = easy[sCh];
        for (auto c : ks.word) {
            int dx, dy;
            if (ks.fn && arrowOf(c, dx, dy)) {
                if (dy) eRow = clampi(eRow - dy, 0, 6);
                if (dx && eRow == 0) sCh = (sCh + dx + 16) % 16;
                else if (dx && eRow <= 2) {   /* ENGINE: the next engine's first sound; SOUND: the next sound of this engine */
                    uint8_t en = synth->bank[sCh].engine;
                    if (eRow == 1) { int li = 0; for (int q = 0; q < 4; q++) if (cs::kListEng[q] == en) li = q; en = cs::kListEng[(li + dx + 4) % 4]; e.sound = (uint8_t)cs::soundStep(en, -1, 1); }
                    else e.sound = (uint8_t)cs::soundStep(en, e.sound < cs::soundCount() ? e.sound : -1, dx);
                    for (float& k : e.k) k = 0.5f; cs::easyApply(e, synth->bank[sCh]); synth->touch(sCh); }
                else if (dx && e.sound < cs::soundCount()) { float& k = e.k[eRow - 3]; k = std::min(1.f, std::max(0.f, k + dx * (ks.shift ? 0.2f : 0.05f))); if (fabsf(k - 0.5f) < 0.01f) k = 0.5f; cs::easyApply(e, synth->bank[sCh], true); synth->touch(sCh); }
                continue;
            }
            char l = lowerc(c); if (l >= '0' && l <= '9') sCh = l - '0'; else if (l >= 'a' && l <= 'f') sCh = 10 + l - 'a';
        }
        return true;
    }
    for (auto c : ks.word) {
        int dx, dy;
        if (ks.fn && arrowOf(c, dx, dy)) {
            if (dy) sRow = clampi(sRow - dy, 0, cs::N_ROWS - 1);
            if (dx) { cs::Instrument& in = synth->bank[sCh]; float st = rowStep(sRow, ks.shift); float v = cs::rowGet(in, sRow) + dx * st;
                      if (sRow == 1 && in.engine != cs::E_FM) v = (floorf(cs::rowGet(in, sRow) / st + 0.001f) + dx) * st + st * 0.5f;
                      cs::rowSet(in, sRow, v); synth->touch(sCh); if (!((sRow >= 21 && sRow <= 23) || sRow >= 25)) easy[sCh].sound = 255; if (sRow >= 34) saveLock(); }   /* changed by hand: the easy knobs rest until a sound is picked again (the LFO rows and the shared effects keep them) */
            continue;
        }
        char l = lowerc(c); if (l >= '0' && l <= '9') sCh = l - '0'; else if (l >= 'a' && l <= 'f') sCh = 10 + l - 'a';
    }
    return true;
}

// ---------- keys ----------
// Cardputer: fn + ; . , / are the arrows. fn+shift (Aa) = scale selection, fn+alt = drag, fn+ctrl = leap by the grid.
// ctrl gives the shifted character, so ctrl+z arrives as 'Z' and ctrl+/ as '?'.
static int arrowOf(char c, int& dx, int& dy) {
    dx = dy = 0;
    if (c == ';' || c == ':') dy = 1;
    else if (c == '.' || c == '>') dy = -1;
    else if (c == ',' || c == '<') dx = -1;
    else if (c == '/' || c == '?') dx = 1;
    else return 0;
    return 1;
}
static void onArrow(int dx, int dy, bool shift, bool alt, bool ctrl) {
    if (filesOpen) { fileSel = clampi(fileSel - dy, 0, std::max(0, (int)files.size() - 1)); return; }
    if (alt) ed.drag(dx, dy);
    else if (shift) ed.scale(dx, dy);
    else if (ctrl) ed.move(dx * gridW, dy * gridH);
    else ed.move(dx, dy);
}
static void onCtrl(char c) {
    c = lowerc(c);
    switch (c) {
        case 'z': ed.undo(); break;
        case 'y': ed.redo(); break;
        case 'c': clip = ed.selection(); toast("copied"); break;
        case 'x': clip = ed.selection(); ed.erase(); break;
        case 'v': ed.paste(clip); break;
        case 'a': ed.selectAll(); break;
        case 'k': cmdActive = !cmdActive; cmdQuery.clear(); ed.ins = false; break;
        case 'f': runFrame(); break;
        case 's': saveFile(fileName); break;
        case 'o': listFiles(); filesOpen = true; break;
        case 'n': newGrid(VW, VH); toast("new " + std::to_string(VW) + "x" + std::to_string(VH)); break;
        case '+': case '_': {
            int ni = sizeIdx + (c == '+' ? 1 : -1); if (ni < 0 || ni >= NSIZE) break;
            applySize(ni); Preferences p; p.begin("ncorca", false); p.putInt("size2", sizeIdx); p.end();
            toast(std::string("zoom ") + SIZE_NAME[sizeIdx] + "  " + std::to_string(VW) + "x" + std::to_string(VH)); break; }
        case 'g': { applySize(sizeIdx + 1); Preferences p; p.begin("ncorca", false); p.putInt("size2", sizeIdx); p.end(); toast(std::string("text ") + SIZE_NAME[sizeIdx] + "  " + std::to_string(VW) + "x" + std::to_string(VH)); break; }
        case 'u': ed.toUpperCase(); break;
        case 'l': ed.toLowerCase(); break;
        case 'r': stopClock(); eng.f = 0; break;
        case '?': ed.comment(); break;
        default: break;
    }
}
static bool heldRepeatable = false;
static void onKeys(const Keyboard_Class::KeysState& ks) {
    bool esc = false; for (auto c : ks.word) if (c == '`' || c == '~') esc = true;
    if (synthOpen) { synthKeys(ks, esc); dirty = true; return; }
    if (ks.tab && !cmdActive && !filesOpen) { synthOpen = true; dirty = true; return; }
    if (filesOpen) {
        if (esc) filesOpen = false;
        else if (ks.enter && !files.empty()) { filesOpen = false; openFile(files[fileSel]); }
        else if (ks.fn) for (auto c : ks.word) { int dx, dy; if (arrowOf(c, dx, dy)) onArrow(dx, dy, false, false, false); }
        dirty = true; return;
    }
    if (cmdActive) {
        if (esc) { cmdActive = false; cmdQuery.clear(); }
        else if (ks.enter) { std::string q = cmdQuery; cmdActive = false; cmdQuery.clear(); runCommand(q); }
        else if (ks.del) { if (!cmdQuery.empty()) cmdQuery.pop_back(); }
        else { if (ks.space) cmdQuery += ' '; for (auto c : ks.word) cmdQuery += c; }
        dirty = true; return;
    }
    if (esc) { heldRepeatable = false; ed.reset(); cmdActive = false; dirty = true; return; }   /* ESC always wins, even with fn held */
    if (ks.fn) {
        for (auto c : ks.word) { int dx, dy; if (arrowOf(c, dx, dy)) onArrow(dx, dy, ks.shift, ks.alt || ks.opt, ks.ctrl); }
        dirty = true; return;
    }
    if (esc) { ed.reset(); cmdActive = false; dirty = true; return; }
    if (ks.ctrl) { for (auto c : ks.word) onCtrl(c); dirty = true; return; }
    if (ks.enter) { ed.ins = !ed.ins; dirty = true; return; }
    if (ks.del) { ed.backspace(); dirty = true; return; }
    if (ks.space) { if (ed.ins) ed.move(1, 0); else if (paused) play(); else stopClock(); dirty = true; return; }
    for (auto c : ks.word) {
        if (c == '[') { if (vol > 0) vol = vol - 1; Preferences p; p.begin("ncorca", false); p.putInt("vol", vol); p.end(); toast("volume " + std::to_string(vol)); continue; }
        if (c == ']') { if (vol < 10) vol = vol + 1; Preferences p; p.begin("ncorca", false); p.putInt("vol", vol); p.end(); toast("volume " + std::to_string(vol)); continue; }
        if (c == '>') modSpeed(1);
        else if (c == '<') modSpeed(-1);
        else ed.write(c);
    }
    dirty = true;
}

// ---------- serial (testing from the Mac): "key <chars>" types, "k:<name>" special keys, "cmd <query>", "dump", "status" ----------
static void serialLine(const std::string& l) {
    Keyboard_Class::KeysState ks;
    if (l.rfind("type ", 0) == 0) { for (char c : l.substr(5)) { ks.reset(); ks.word.push_back(c); onKeys(ks); } }
    else if (l.rfind("k ", 0) == 0) {
        // k fn ; | k ctrl Z | k enter | k del | k space | k esc | k fn shift / | k fn alt .
        ks.reset(); std::string rest = l.substr(2); size_t p = 0;
        while (p < rest.size()) {
            size_t e = rest.find(' ', p); std::string t = rest.substr(p, e == std::string::npos ? std::string::npos : e - p);
            if (t == "fn") ks.fn = true; else if (t == "ctrl") ks.ctrl = true; else if (t == "shift") ks.shift = true;
            else if (t == "alt") ks.alt = true; else if (t == "enter") ks.enter = true; else if (t == "del") ks.del = true;
            else if (t == "space") ks.space = true; else if (t == "tab") ks.tab = true; else if (t == "esc") ks.word.push_back('`');
            else for (char c : t) ks.word.push_back(c);
            if (e == std::string::npos) break; p = e + 1;
        }
        onKeys(ks);
    }
    else if (l.rfind("cmd ", 0) == 0) runCommand(l.substr(4));
    else if (l.rfind("sound", 0) == 0 && synth) {
        int ch = l.size() > 6 ? atoi(l.c_str() + 6) & 15 : sCh; char v[32]; Serial.printf("SOUND ch %d open=%d row=%d |", ch, synthOpen, sRow);
        for (int r = 0; r < cs::N_ROWS; r++) { cs::rowText(synth->bank[ch], r, v, sizeof v); Serial.printf(" %s=%s", cs::rowName(synth->bank[ch], r), v); } Serial.println();
    }
    else if (l == "clklog") { for (int i = 0; i < evN; i++) Serial.printf("EV %lu %02X\n", (unsigned long)evT[i], (unsigned)evB[i]); Serial.println("END"); evN = 0; }
    else if (l == "clk") { Serial.printf("CLK packets %u ticks %u gap min %u max %u us\n", (unsigned)tkPk, (unsigned)tkN, (unsigned)tkMin, (unsigned)tkMax); tkN = tkPk = tkPrev = tkMax = 0; tkMin = 0xFFFFFFFF; }
    else if (l == "lsorca") {   /* every patch on the card with its size: ORCAFILE name WxH */
        DIR* d = opendir(ORCA_DIR); if (d) { struct dirent* e; while ((e = readdir(d))) { std::string n = e->d_name; if (n.size() < 6 || n.substr(n.size() - 5) != ".orca") continue;
            FILE* f = fopen((std::string(ORCA_DIR) + "/" + n).c_str(), "r"); int w = 0, h = 0, cur = 0, ch; if (f) { while ((ch = fgetc(f)) != EOF) { if (ch == '\r') continue; if (ch == '\n') { w = std::max(w, cur); cur = 0; h++; } else cur++; } if (cur) { w = std::max(w, cur); h++; } fclose(f); }
            Serial.printf("ORCAFILE %s %dx%d\n", n.substr(0, n.size() - 5).c_str(), w, h); } closedir(d); }
        Serial.println("END"); }
    else if (l.rfind("rmorca ", 0) == 0) { std::string n = l.substr(7); Serial.printf("RM %s %s\n", n.c_str(), unlink(pathOf(n).c_str()) == 0 ? "ok" : "failed"); }
    else if (l.rfind("putorca ", 0) == 0) {
        /* putorca NAME LEN, then LEN bytes of patch text: saved as /sd/orca/NAME.orca (patches copied from the Mac) */
        std::string rest = l.substr(8); size_t sp = rest.find(' '); std::string nm = rest.substr(0, sp); int len = sp == std::string::npos ? 0 : atoi(rest.c_str() + sp + 1);
        if (!sdOk || nm.empty() || len <= 0 || len > 60000) { Serial.println("PUT refused"); return; }
        std::string body; body.reserve(len); uint32_t t0 = millis();
        while ((int)body.size() < len && millis() - t0 < 5000) { while (Serial.available() && (int)body.size() < len) body += (char)Serial.read(); delay(1); }
        if ((int)body.size() < len) { Serial.printf("PUT short %d/%d\n", (int)body.size(), len); return; }
        FILE* f = fopen(pathOf(nm).c_str(), "w"); if (!f) { Serial.println("PUT cannot write"); return; }
        fwrite(body.data(), 1, body.size(), f); fclose(f); Serial.printf("PUT ok %s %d\n", nm.c_str(), len);
    }
    else if (l == "shot") {
        /* the screen as it is now, row by row as RGB565 (the canvas is 8-bit RGB332: converted here), for checking layouts on the Mac */
        render(); Serial.printf("SHOT 240 135\n");
        static uint16_t row[240];
        for (int y = 0; y < 135; y++) { for (int x = 0; x < 240; x++) row[x] = canvas.readPixel(x, y); Serial.write((const uint8_t*)row, sizeof row); }
        Serial.printf("\nSHOTEND\n");
    }
    else if (l == "mem") Serial.printf("MEM boot %u  after synth %u  after screen %u  after card %u  now %u  fx %d  Synth %u\n", (unsigned)bootHeap[0], (unsigned)bootHeap[1], (unsigned)bootHeap[2], (unsigned)bootHeap[3], (unsigned)ESP.getFreeHeap(), synth ? (int)synth->fx.ok : -1, (unsigned)sizeof(cs::Synth));
    else if (l == "dump") { for (int y = 0; y < eng.h; y++) Serial.printf("%.*s\n", eng.w, &eng.cells[y * eng.w]); }
    else if (l == "status") Serial.printf("STATUS file=%s grid=%dx%d f=%d bpm=%d paused=%d cur=%d,%d sel=%d:%d ins=%d midi=%d voices=%d audio=%.0f%% steals=%u vol=%d heap=%u largest=%u inspect=%s\n",
        fileName.c_str(), eng.w, eng.h, eng.f, bpm, paused, ed.x, ed.y, ed.w, ed.h, ed.ins, midiSent, synth ? synth->active() : 0, audioBlocks ? 100.f * audioUs / audioBlocks / (1e6f * ABLK / SR) : 0.f, (unsigned)steals, vol,
        (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), inspectCursor().c_str());
    else if (l.rfind("synthbench", 0) == 0) {
        // cost of each engine on the chip: n voices of one engine for 0.25 s at 32 kHz, in microseconds per output sample
        /* uses the card's own synth: its 16 sounds are kept aside and put back after */
        cs::Synth* sy = synth; if (!sy) { Serial.println("SYNTHBENCH no synth"); return; }
        cs::Instrument* keep = (cs::Instrument*)malloc(sizeof(cs::Instrument) * 16); if (!keep) { Serial.println("SYNTHBENCH no memory"); return; }
        memcpy(keep, sy->bank, sizeof(cs::Instrument) * 16); vTaskSuspend(audioTaskH);
        static float buf[2 * 256]; const char* en[4] = {"MACRO", "FM4", "HYPER", "DRUM"}; uint8_t et[4] = {cs::E_MACRO, cs::E_FM, cs::E_HYPER, cs::E_DRUM};
        Serial.printf("SYNTHBENCH Synth %u B  Voice %u B  heap %u\n", (unsigned)sizeof(cs::Synth), (unsigned)sizeof(cs::Voice), (unsigned)ESP.getFreeHeap());
        {   for (int c = 0; c < 16; c++) { sy->bank[c] = cs::Instrument(); sy->bank[c].engine = cs::E_MACRO; sy->bank[c].p[0] = 0.01f; }
            for (auto& v : sy->voices) v.on = false; sy->noteOn(0, 48, 100); cs::Voice& v = sy->voices[0]; float l, r;
            uint32_t t0 = micros(); for (int i = 0; i < 2000; i++) { sy->controlUpdate(v); } uint32_t tc = micros() - t0;
            v.ctl = 1 << 30; t0 = micros(); for (int i = 0; i < 8000; i++) sy->renderVoice(v, l, r); uint32_t tr = micros() - t0;
            v.filtOn = false; v.in.cutoff = 1; t0 = micros(); for (int i = 0; i < 8000; i++) { v.ctl = 1 << 30; v.filtOn = false; sy->renderVoice(v, l, r); } uint32_t tn = micros() - t0;
            volatile float a = 1.f; t0 = micros(); for (int i = 0; i < 8000; i++) a = a * 1.0001f + 0.5f; uint32_t tm = micros() - t0;
            Serial.printf("PARTS controlUpdate %.2f us each (%.2f per sample)  sample no control %.2f us  no filter %.2f us  mul-add %.3f us  cpu %d MHz\n", tc / 2000.f, tc / 2000.f / 16, tr / 8000.f, tn / 8000.f, tm / 8000.f, getCpuFrequencyMhz());
            { float x = 1.f, y = 0.f; t0 = micros(); for (int i = 0; i < 100000; i++) { y += x * 1.0001f; x = y * 0.5f + 0.25f; } uint32_t tf = micros() - t0;
              float q = 1.f; t0 = micros(); for (int i = 0; i < 10000; i++) { q = 1.f / (q + 1.5f); } uint32_t td = micros() - t0;
              Serial.printf("FLOAT 2 mul-add %.1f ns  div %.1f ns  (%f %f)\n", tf * 1000.f / 100000, td * 1000.f / 10000, y, q); }
        }
        { for (auto& v : sy->voices) v.on = false; uint32_t t0 = micros(); for (int b = 0; b < 32; b++) sy->render(buf, 256); uint32_t dt = micros() - t0;
          bool ok = sy->fx.ok; sy->fx.ok = false; t0 = micros(); for (int b = 0; b < 32; b++) sy->render(buf, 256); uint32_t d2 = micros() - t0; sy->fx.ok = ok;
          Serial.printf("EMPTY render with fx %.2f us per sample, without fx %.2f us\n", dt / (32.f * 256.f), d2 / (32.f * 256.f)); }
        for (int e = 0; e < 4; e++) {   /* the bare engine (no envelope, filter, mixing): one voice, 4000 samples */
            for (int c = 0; c < 16; c++) { sy->bank[c] = cs::Instrument(); sy->bank[c].engine = et[e]; sy->bank[c].p[0] = 0.01f; }
            for (auto& v : sy->voices) v.on = false; sy->noteOn(0, 48, 100); cs::Voice& v = sy->voices[0]; sy->controlUpdate(v); float l, r;
            uint32_t t0 = micros(); for (int i = 0; i < 4000; i++) { v.on = true; sy->engineSample(v, l, r); } uint32_t dt = micros() - t0;
            Serial.printf("CORE %s %.2f us per sample\n", en[e], dt / 4000.f); }
        for (int e = 0; e < 4; e++) for (int model = 0; model < (et[e] == cs::E_MACRO ? 50 : 1); model += (et[e] == cs::E_MACRO ? 7 : 1)) {
            for (int c = 0; c < 16; c++) { sy->bank[c] = cs::Instrument(); sy->bank[c].engine = et[e]; sy->bank[c].p[0] = (model + 0.5f) / 50.f; if (et[e] == cs::E_HYPER) { sy->bank[c].hyNote[1] = 4; sy->bank[c].hyNote[2] = 7; sy->bank[c].p[3] = 0.5f; } }
            for (auto& v : sy->voices) v.on = false;
            for (int k = 0; k < 4; k++) sy->noteOn(k, 48 + k * 3, 100);
            uint32_t t0 = micros(); for (int b = 0; b < 32; b++) sy->render(buf, 256); uint32_t dt = micros() - t0;
            float perVoice = dt / (32.f * 256.f) / std::max(1, sy->active());
            Serial.printf("  %s model %d: %d voices, %.2f us per voice-sample -> about %d voices fit in 70%% of a core at 32 kHz\n", en[e], model, sy->active(), perVoice, (int)(0.7f * 1e6f / 32000.f / perVoice));
        }
        for (auto& v : sy->voices) v.on = false; memcpy(sy->bank, keep, sizeof(cs::Instrument) * 16); free(keep); vTaskResume(audioTaskH);
    }
    else if (l == "bench") {
        uint32_t t0 = micros(); for (int i = 0; i < 100; i++) eng.step(); uint32_t t1 = micros();
        computeMarks(); uint32_t t2 = micros(); render(); uint32_t t3 = micros();
        Serial.printf("BENCH step %.1f us  marks %u us  render %u us\n", (t1 - t0) / 100.0, (unsigned)(t2 - t1), (unsigned)(t3 - t2));
    }
    dirty = true;
}

void setup() {
    auto cfg = M5.config(); cfg.internal_mic = false; cfg.internal_spk = false;
    M5Cardputer.begin(cfg, true);
    { Preferences p; p.begin("ncorca", true); vol = p.getInt("vol", 3); p.end(); }
    bootHeap[0] = ESP.getFreeHeap(); synthBegin(); bootHeap[1] = ESP.getFreeHeap();
    Serial.begin(115200);
#ifdef NC_USBMIDI
    usbMidi.begin(); USB.begin();   /* the device name comes from USB_PRODUCT in platformio.ini (USB starts before setup) */
#endif
    std::string last;
    { Preferences p; p.begin("ncorca", true); rot = p.getInt("rot4", 0); bpm = bpmTarget = clampi(p.getInt("bpm", 120), 60, 300); cs::gLockKey = (uint8_t)(p.getUChar("lkey", 9) % 12); cs::gLockScale = (uint8_t)(p.getUChar("lscl", 0) % cs::N_SCALE);
      char b[48] = {0}; p.getString("file", b, sizeof b); last = b; p.end(); }
    auto& d = M5Cardputer.Display; d.setRotation(rot);
    while (d.width() < d.height()) { rot = (rot + 1) % 4; d.setRotation(rot); }
    canvas.setColorDepth(8); canvas.createSprite(240, 135);   /* 8-bit colour: 32 KB instead of 65 (Orca uses a handful of colours) */ bootHeap[2] = ESP.getFreeHeap();
    { Preferences p; p.begin("ncorca", true); applySize(p.getInt("size2", 4)); p.end(); }
    theme();
    SPI.begin(40, 39, 14, 12); sdOk = SD.begin(12, SPI, 20000000, "/sd", 5);
    if (sdOk) { mkdir(ORCA_DIR, 0777); loadSynth(); } bootHeap[3] = ESP.getFreeHeap();
    eng.snapshotOps = true; eng.reset(VW, VH);
    edp = new Editor(eng);
    (void)last;   /* every power-on starts blank (the user asked, 2026-12-05): a screen-size empty grid, cursor top-left; saved patches open with ctrl+k open */
    { std::string g; for (int y = 0; y < VH; y++) g += std::string(VW, '.') + "\n"; ed.open(g); } ed.moveTo(0, 0); fileName = "untitled";
    computeMarks();
    toast(sdOk ? "ORCAPUTER  ctrl+k cmd  space play" : "ORCAPUTER  (no card)");
    { Preferences p; p.begin("ncorca", true); countIn = clampi(p.getInt("cin", 0), 0, 4); p.end(); }
    engMx = xSemaphoreCreateRecursiveMutex();
    xTaskCreatePinnedToCore(clockTask, "clock", 8192, nullptr, 3, nullptr, 1);
    Serial.printf("ORCAPUTER ready heap=%u\n", (unsigned)ESP.getFreeHeap());
}

static std::string serialBuf;
alignas(EngLock) static uint8_t lockBuf[sizeof(EngLock)];
/* the clock: host MIDI clock and Orca's own clock both run here, every millisecond, apart from the screen */
static void clockTask(void*) {
    for (;;) {
        pollHost();
        if (!paused && !extSync) {
            uint32_t us = micros();
            if ((int32_t)(us - nextFrameUs) >= 0) {
                EngLock lk; runFrame();
                nextFrameUs += frameUs();
                if ((int32_t)(us - nextFrameUs) > 500000) nextFrameUs = us + frameUs();
            }
        }
        vTaskDelay(1);
    }
}
static uint32_t heldSince = 0, lastRepeat = 0;
static Keyboard_Class::KeysState heldKs;


void loop() {
    M5Cardputer.update();
    uint32_t now = millis();
    EngLock* lk = new (lockBuf) EngLock();
    if (M5Cardputer.Keyboard.isChange()) {
        if (M5Cardputer.Keyboard.isPressed()) {
            auto ks = M5Cardputer.Keyboard.keysState();
            onKeys(ks);
            heldKs = ks; heldSince = now; lastRepeat = now;
            // only arrows and backspace repeat while held
            heldRepeatable = ks.del || ks.fn;
        } else heldRepeatable = false;
    } else if (heldRepeatable && M5Cardputer.Keyboard.isPressed() && now - heldSince > 380 && now - lastRepeat > 70) {
        /* repeat only while exactly the same keys are still down (a missed release must not keep growing the selection) */
        auto cur = M5Cardputer.Keyboard.keysState();
        bool same = cur.fn == heldKs.fn && cur.shift == heldKs.shift && cur.ctrl == heldKs.ctrl && cur.alt == heldKs.alt && cur.opt == heldKs.opt && cur.del == heldKs.del && cur.word == heldKs.word;
        if (same) { lastRepeat = now; onKeys(heldKs); } else heldRepeatable = false;
    }
    while (Serial.available()) {
        char c = Serial.read();
        if (c == '\n' || c == '\r') { if (!serialBuf.empty()) serialLine(serialBuf); serialBuf.clear(); }
        else if (serialBuf.size() < 300) serialBuf += c;
    }
    lk->~EngLock();
    if (toastUntil && now > toastUntil) { toastUntil = 0; dirty = true; }
    if (auditionCh >= 0 && (int32_t)(now - auditionOff) >= 0) { Midi off{{uint8_t(0x80 | auditionCh), 60, 0}}; if (midiQ) xQueueSend(midiQ, &off, 0); auditionCh = -1; }
    if (dirty) render();
    delay(1);
}
