// Reference runner: drives the melonDS core headless with the same command-line
// conventions as ph-native (--frames, --dump, --dump-every, --press, --save), so a
// scripted run can be compared frame-by-frame with the recompiled port.
//   ref rom.nds bios7.bin bios9.bin [--frames N] [--dump DIR] [--dump-every K]
//       [--press KEY@a-b | TOUCH=x,y@a-b] [--save file] [--ramdump FRAME:path]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <memory>
#define private public   // debug access to SPU internals (dev tool only)
#include "SPU.h"
#undef private
#include "NDS.h"
#include "NDSCart.h"
#include "Platform.h"
#include "GPU.h"
#include "Args.h"
#include "GPU3D.h"

using namespace melonDS;
static unsigned g_serial3d;

namespace melonDS::Platform {
struct FileHandle { FILE *f; };
void SignalStop(StopReason, void*) {}
std::string GetLocalFilePath(const std::string& f) { return f; }
FileHandle* OpenFile(const std::string& path, FileMode mode) {
    const char *m;
    if ((mode & ReadWrite) == ReadWrite) m = (mode & Preserve) ? "r+b" : "w+b";
    else if (mode & Write) m = (mode & Append) ? "ab" : "wb";
    else m = "rb";
    if ((mode & Preserve) && (mode & Write)) { FILE *t = fopen(path.c_str(), "rb"); if (!t) { if (mode & NoCreate) return nullptr; t = fopen(path.c_str(), "wb"); } if (t) fclose(t); }
    FILE *f = fopen(path.c_str(), m);
    if (!f) return nullptr;
    return new FileHandle{f};
}
FileHandle* OpenLocalFile(const std::string& path, FileMode mode) { return OpenFile(path, mode); }
bool FileExists(const std::string& n) { FILE *f = fopen(n.c_str(), "rb"); if (f) fclose(f); return f; }
bool LocalFileExists(const std::string& n) { return FileExists(n); }
bool CheckFileWritable(const std::string&) { return true; }
bool CheckLocalFileWritable(const std::string&) { return true; }
bool CloseFile(FileHandle* h) { fclose(h->f); delete h; return true; }
bool IsEndOfFile(FileHandle* h) { return feof(h->f); }
bool FileReadLine(char* s, int n, FileHandle* h) { return fgets(s, n, h->f); }
u64 FilePosition(FileHandle* h) { return ftell(h->f); }
bool FileSeek(FileHandle* h, s64 o, FileSeekOrigin w) { return fseek(h->f, o, w == FileSeekOrigin::Start ? SEEK_SET : w == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END) == 0; }
void FileRewind(FileHandle* h) { rewind(h->f); }
u64 FileRead(void* d, u64 s, u64 c, FileHandle* h) { return fread(d, s, c, h->f); }
bool FileFlush(FileHandle* h) { return fflush(h->f) == 0; }
u64 FileWrite(const void* d, u64 s, u64 c, FileHandle* h) { return fwrite(d, s, c, h->f); }
u64 FileWriteFormatted(FileHandle* h, const char* fmt, ...) { va_list a; va_start(a, fmt); int r = vfprintf(h->f, fmt, a); va_end(a); return r; }
u64 FileLength(FileHandle* h) { long p = ftell(h->f); fseek(h->f, 0, SEEK_END); long l = ftell(h->f); fseek(h->f, p, SEEK_SET); return l; }
static int g_loglevel = 2;
void Log(LogLevel level, const char* fmt, ...) { if ((int)level < g_loglevel) return; va_list a; va_start(a, fmt); vfprintf(stderr, fmt, a); va_end(a); }
struct Thread { std::thread t; };
Thread* Thread_Create(std::function<void()> func) { return new Thread{std::thread(func)}; }
void Thread_Free(Thread* t) { if (t->t.joinable()) t->t.detach(); delete t; }
void Thread_Wait(Thread* t) { if (t->t.joinable()) t->t.join(); }
struct Semaphore { std::mutex m; std::condition_variable cv; int n = 0; };
Semaphore* Semaphore_Create() { return new Semaphore; }
void Semaphore_Free(Semaphore* s) { delete s; }
void Semaphore_Reset(Semaphore* s) { std::lock_guard<std::mutex> l(s->m); s->n = 0; }
void Semaphore_Wait(Semaphore* s) { std::unique_lock<std::mutex> l(s->m); s->cv.wait(l, [&] { return s->n > 0; }); s->n--; }
bool Semaphore_TryWait(Semaphore* s, int ms) {
    std::unique_lock<std::mutex> l(s->m);
    if (!s->cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return s->n > 0; })) return false;
    s->n--; return true;
}
void Semaphore_Post(Semaphore* s, int c) { { std::lock_guard<std::mutex> l(s->m); s->n += c; } s->cv.notify_all(); }
struct Mutex { std::mutex m; };
Mutex* Mutex_Create() { return new Mutex; }
void Mutex_Free(Mutex* m) { delete m; }
void Mutex_Lock(Mutex* m) { m->m.lock(); }
void Mutex_Unlock(Mutex* m) { m->m.unlock(); }
bool Mutex_TryLock(Mutex* m) { return m->m.try_lock(); }
void Sleep(u64 us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
u64 GetMSCount() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
u64 GetUSCount() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static std::string g_savepath;
void WriteNDSSave(const u8* data, u32 len, u32, u32, void*) {
    if (g_savepath.empty()) return;
    FILE *f = fopen(g_savepath.c_str(), "wb"); if (f) { fwrite(data, 1, len, f); fclose(f); }
}
void WriteGBASave(const u8*, u32, u32, u32, void*) {}
void WriteFirmware(const Firmware&, u32, u32, void*) {}
void WriteDateTime(int, int, int, int, int, int, void*) {}
void MP_Begin(void*) {}
void MP_End(void*) {}
int MP_SendPacket(u8*, int, u64, void*) { return 0; }
int MP_RecvPacket(u8*, u64*, void*) { return 0; }
int MP_SendCmd(u8*, int, u64, void*) { return 0; }
int MP_SendReply(u8*, int, u64, u16, void*) { return 0; }
int MP_SendAck(u8*, int, u64, void*) { return 0; }
int MP_RecvHostPacket(u8*, u64*, void*) { return 0; }
u16 MP_RecvReplies(u8*, u64, u16, void*) { return 0; }
int Net_SendPacket(u8*, int, void*) { return 0; }
int Net_RecvPacket(u8*, void*) { return 0; }
void Camera_Start(int, void*) {}
void Camera_Stop(int, void*) {}
void Camera_CaptureFrame(int, u32*, int, int, bool, void*) {}
void Mic_Start(void*) {}
void Mic_Stop(void*) {}
int Mic_ReadInput(s16*, int, void*) { return 0; }
AACDecoder* AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder*) {}
bool AAC_Configure(AACDecoder*, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder*, const void*, int, void*, int) { return false; }
bool Addon_KeyDown(KeyType, void*) { return false; }
void Addon_RumbleStart(u32, void*) {}
void Addon_RumbleStop(void*) {}
float Addon_MotionQuery(MotionQueryType, void*) { return 0; }
DynamicLibrary* DynamicLibrary_Load(const char*) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary*) {}
void* DynamicLibrary_LoadFunction(DynamicLibrary*, const char*) { return nullptr; }
}

static std::vector<u8> readfile(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) { fprintf(stderr, "cannot open %s\n", p); exit(1); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    std::vector<u8> v(n); if (fread(v.data(), 1, n, f) != (size_t)n) exit(1); fclose(f); return v;
}

// minimal PNG writer (stored deflate blocks)
static u32 crc_tab[256];
static u32 crc(const u8 *d, size_t n, u32 c = 0xFFFFFFFF) {
    if (!crc_tab[1]) for (u32 i = 0; i < 256; i++) { u32 k = i; for (int j = 0; j < 8; j++) k = k & 1 ? 0xEDB88320 ^ (k >> 1) : k >> 1; crc_tab[i] = k; }
    for (size_t i = 0; i < n; i++) c = crc_tab[(c ^ d[i]) & 255] ^ (c >> 8);
    return c;
}
static void be32(std::vector<u8> &v, u32 x) { v.push_back(x >> 24); v.push_back(x >> 16); v.push_back(x >> 8); v.push_back(x); }
static void chunk(FILE *f, const char *t, const std::vector<u8> &d) {
    std::vector<u8> b; be32(b, d.size()); b.insert(b.end(), t, t + 4); b.insert(b.end(), d.begin(), d.end());
    u32 c = crc(b.data() + 4, b.size() - 4) ^ 0xFFFFFFFF; be32(b, c); fwrite(b.data(), 1, b.size(), f);
}
static void write_png(const char *path, const u32 *px, int w, int h) {
    std::vector<u8> raw; for (int y = 0; y < h; y++) { raw.push_back(0); for (int x = 0; x < w; x++) { u32 c = px[y * w + x]; raw.push_back(c >> 16); raw.push_back(c >> 8); raw.push_back(c); } }
    std::vector<u8> z = {0x78, 0x01}; size_t i = 0;
    while (i < raw.size()) { size_t n = std::min<size_t>(65535, raw.size() - i); z.push_back(i + n == raw.size()); z.push_back(n); z.push_back(n >> 8); z.push_back(~n); z.push_back(~n >> 8); z.insert(z.end(), raw.begin() + i, raw.begin() + i + n); i += n; }
    u32 a = 1, b = 0; for (u8 c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; } be32(z, (b << 16) | a);
    FILE *f = fopen(path, "wb"); if (!f) return;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    std::vector<u8> hd; be32(hd, w); be32(hd, h); hd.push_back(8); hd.push_back(2); hd.push_back(0); hd.push_back(0); hd.push_back(0);
    chunk(f, "IHDR", hd); chunk(f, "IDAT", z); chunk(f, "IEND", {}); fclose(f);
}

struct Press { int key; int x, y; long a, b; };

// --control: the same line protocol as ph-native --control (runtime/src/control.c)
static void reply(const char *fmt, ...) { va_list a; va_start(a, fmt); vfprintf(stdout, fmt, a); va_end(a); fputc('\n', stdout); fflush(stdout); }
static u8 peek8(NDS *nds, u32 ad) {
    if (ad - nds->ARM9.DTCMBase < 0x4000) return nds->ARM9.DTCM[(ad - nds->ARM9.DTCMBase) & 0x3FFF];
    return nds->ARM9Read8(ad);
}
static void poke8(NDS *nds, u32 ad, u8 v) {
    if (ad - nds->ARM9.DTCMBase < 0x4000) { nds->ARM9.DTCM[(ad - nds->ARM9.DTCMBase) & 0x3FFF] = v; return; }
    nds->ARM9Write8(ad, v);
}
static void shot(NDS *nds, const char *path) {
    static std::vector<u32> img(256 * 392);
    void *top, *bot;
    for (int i = 0; i < 256 * 392; i++) img[i] = 0x202020;
    if (nds->GPU.GetFramebuffers(&top, &bot)) { memcpy(&img[0], top, 256 * 192 * 4); memcpy(&img[256 * 200], bot, 256 * 192 * 4); }
    write_png(path, img.data(), 256, 392);
}
static int keybit(const char *k) {
    static const char *names[] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};
    for (int i = 0; i < 12; i++) if (!strcmp(k, names[i])) return i;
    return -1;
}
static void polylog(NDS *nds, long fr) {
    {
            auto &g = nds->GPU.GPU3D;
            fprintf(stderr, "[refpoly] frame %ld: %u polys\n", fr, g.RenderNumPolygons);
            for (u32 i = 0; i < g.RenderNumPolygons; i++) {
                Polygon *p = g.RenderPolygonRAM[i];
                int x0 = 9999, x1 = -9999, y0 = 9999, y1 = -9999;
                for (u32 k = 0; k < p->NumVertices; k++) { Vertex *v = p->Vertices[k];
                    x0 = std::min(x0, v->FinalPosition[0]); x1 = std::max(x1, v->FinalPosition[0]); y0 = std::min(y0, v->FinalPosition[1]); y1 = std::max(y1, v->FinalPosition[1]); }
                fprintf(stderr, "  #%u nv %u x %d..%d y %d..%d z %d attr %08x tex %08x (fmt %d %dx%d @%05x) pltt %04x col %d,%d,%d\n", i, p->NumVertices, x0, x1, y0, y1,
                        p->FinalZ[0], p->Attr, p->TexParam, (p->TexParam >> 26) & 7, 8 << ((p->TexParam >> 20) & 7), 8 << ((p->TexParam >> 23) & 7),
                        (p->TexParam & 0xFFFF) << 3, p->TexPalette, p->Vertices[0]->FinalColor[0] >> 3, p->Vertices[0]->FinalColor[1] >> 3, p->Vertices[0]->FinalColor[2] >> 3);
            }
        }
}
static long g_polylog_at = -1;
static FILE *g_cwav; static u32 g_cwav_frames;
static void control_loop(NDS *nds) {
    u32 mask = 0xFFF; bool touch = false; int tx = 0, ty = 0; long fr = 0;
    // warp: the loading mode reads its destination record at 0x021b2e54 a few frames
    // after the game writes it; rewrite it in between (ph-native hooks the read instead)
    bool warp = false, warp_exit = false; u8 warprec[20]; u32 warp_seen = 0; int warp_w12 = -1;
    auto rd32 = [&](u32 a) { u32 v = 0; for (int i = 0; i < 4; i++) v |= peek8(nds, a + i) << (8 * i); return v; };
    reply("ok %ld", fr + 1);
    char line[1024];
    while (fgets(line, sizeof line, stdin)) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        char cmd[32] = {0}, a1[512] = {0}, a2[512] = {0};
        sscanf(line, "%31s %511s %511s", cmd, a1, a2);
        std::string c = cmd;
        if (c == "run") {
            long n = atol(a1);
            for (long k = 0; k < n; k++) {
                nds->SetKeyMask(mask);
                if (touch) nds->TouchScreen(tx, ty); else nds->ReleaseScreen();
                nds->RunFrame(); fr++;
                { static u32 lastbank = 0; u32 b = nds->GPU.GPU3D.CurRAMBank; if (b != lastbank) { g_serial3d++; lastbank = b; } }
                if (warp && rd32(0x021b2e54) != warp_seen && rd32(0x021b2e54) < 71 && rd32(0x021b2e60) == 0xFFFFFFFEu) {   // the file-load record
                    if (warp_exit) {   // like a door: course, dest map/entrance; the rest stays the game's
                        for (int i = 0; i < 4; i++) poke8(nds, 0x021b2e54 + i, warprec[i]);
                        poke8(nds, 0x021b2e54 + 18, warprec[18]); poke8(nds, 0x021b2e54 + 19, warprec[19]);
                        if (warp_w12 >= 0) for (int i = 0; i < 4; i++) poke8(nds, 0x021b2e54 + 12 + i, (u8)(warp_w12 >> (8 * i)));
                    } else for (int i = 0; i < 20; i++) poke8(nds, 0x021b2e54 + i, warprec[i]);
                    warp = false;
                }
                if (g_polylog_at >= 0 && fr - 1 >= g_polylog_at && fr - 1 < g_polylog_at + 3) polylog(nds, fr - 1);
                { static s16 abuf[4096 * 2]; int n;
                  while ((n = nds->SPU.ReadOutput(abuf, 4096)) > 0) { if (g_cwav) { fwrite(abuf, 4, n, g_cwav); g_cwav_frames += n; } if (n < 4096) break; } }
            }
            reply("ok %ld", fr + 1);
        } else if (c == "keys") {
            mask = 0xFFF;
            for (char *t = strtok(line + 4, ", \t"); t; t = strtok(nullptr, ", \t")) { int b = keybit(t); if (b >= 0) mask &= ~(1u << b); }
            reply("ok");
        } else if (c == "touch") { touch = true; tx = atoi(a1); ty = atoi(a2); reply("ok"); }
        else if (c == "untouch") { touch = false; reply("ok"); }
        else if (c == "peek") {
            u32 a = strtoul(a1, 0, 16), n = strtoul(a2, 0, 0); if (n > 4096) n = 4096;
            std::string h; char b[3];
            for (u32 i = 0; i < n; i++) { snprintf(b, 3, "%02x", peek8(nds, a + i)); h += b; }
            reply("hex %s", h.c_str());
        } else if (c == "poke") {
            u32 a = strtoul(a1, 0, 16);
            for (int i = 0; a2[i * 2] && a2[i * 2 + 1]; i++) { unsigned v; sscanf(a2 + i * 2, "%2x", &v); poke8(nds, a + i, v); }
            reply("ok");
        } else if (c == "shot" || c == "shotw") { shot(nds, a1); reply("ok"); }
        else if (c == "warp2") {
            int cc = 0, mm = 0, ee = 0; warp_w12 = -1; sscanf(line + 5, "%d %d %d %d", &cc, &mm, &ee, &warp_w12);
            memset(warprec, 0, 20); memcpy(warprec, &cc, 4); warprec[18] = (u8)mm; warprec[19] = (u8)ee;
            warp = true; warp_exit = true; warp_seen = rd32(0x021b2e54); reply("ok");
        }
        else if (c == "warp") { warp_exit = false;
            int cc = 0, mm = 0, ee = 0; sscanf(line + 4, "%d %d %d", &cc, &mm, &ee);
            memset(warprec, 0, 20); memcpy(warprec, &cc, 4); memcpy(warprec + 4, &mm, 4); memcpy(warprec + 12, &ee, 4);
            warp = true; warp_seen = rd32(0x021b2e54); reply("ok");
        }
        else if (c == "ram") { FILE *f = fopen(a1, "wb"); if (f) { fwrite(nds->MainRAM, 1, 0x400000, f); fclose(f); } reply(f ? "ok" : "err"); }
        else if (c == "frame") reply("ok %ld", fr + 1);
        else if (c == "serial") reply("ok %u %ld", g_serial3d, fr + 1);
        else if (c == "spudbg") {   // debug: internal state of channel 1 and capture 0
            auto &ch = nds->SPU.Channels[1]; auto &cp = nds->SPU.Capture[0];
            reply("ok ch1 src %07x len %u pos %d fifo_off %u vol %u shift %u pan %u tmr %u | cap0 dst %07x len %u pos %d wroff %u",
                  ch.SrcAddr, ch.Length, ch.Pos, ch.FIFOReadOffset, ch.Volume, ch.VolumeShift, ch.Pan, ch.Timer,
                  cp.DstAddr, cp.Length, cp.Pos, cp.FIFOWriteOffset);
        }
        else if (c == "io7") {   // ARM7 I/O words (debug): io7 ADDR N
            u32 a = strtoul(a1, 0, 16), n = a2[0] ? strtoul(a2, 0, 0) : 1; std::string h; char b[12];
            for (u32 i = 0; i < n && i < 64; i++) { snprintf(b, sizeof b, "%08x ", nds->ARM7IORead32(a + 4 * i)); h += b; }
            reply("ok %s", h.c_str());
        }
        else if (c == "quit") { reply("ok"); return; }
        else reply("err unknown command");
    }
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: ref rom bios7 bios9 [options]\n"); return 1; }
    long frames = 600, every = 60; const char *dump = nullptr; std::string save;
    std::vector<Press> presses; long ramdump_at = -1; std::string ramdump_path;
    long iodump_at = -1; std::string iodump_path; long polylog_at = -1; FILE *wav = nullptr; u32 wav_frames = 0;
    std::vector<u32> peek; long peek_a = -1, peek_b = -1; bool control = false; int rtc[6] = {-1};
    for (int i = 4; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--frames") frames = atol(argv[++i]);
        else if (a == "--dump") dump = argv[++i];
        else if (a == "--dump-every") every = atol(argv[++i]);
        else if (a == "--save") save = argv[++i];
        else if (a == "--log") Platform::g_loglevel = 0, i++;
        else if (a == "--ramdump") { std::string s = argv[++i]; size_t c = s.find(':'); ramdump_at = atol(s.substr(0, c).c_str()); ramdump_path = s.substr(c + 1); }
        else if (a == "--iodump") { std::string s = argv[++i]; size_t c = s.find(':'); iodump_at = atol(s.substr(0, c).c_str()); iodump_path = s.substr(c + 1); }
        else if (a == "--peek") {   // --peek ADDR,ADDR,...@first-last : print words each frame
            std::string s = argv[++i]; size_t at = s.find('@'); std::string l = s.substr(0, at), r = s.substr(at + 1);
            size_t d = r.find('-'); peek_a = atol(r.substr(0, d).c_str()); peek_b = atol(r.substr(d + 1).c_str());
            size_t p0 = 0; while (p0 < l.size()) { size_t c = l.find(',', p0); if (c == std::string::npos) c = l.size(); peek.push_back(strtoul(l.substr(p0, c - p0).c_str(), 0, 16)); p0 = c + 1; }
        }
        else if (a == "--polylog") polylog_at = atol(argv[++i]);
        else if (a == "--control") control = true;
        else if (a == "--rtc") sscanf(argv[++i], "%d-%d-%d %d:%d:%d", &rtc[0], &rtc[1], &rtc[2], &rtc[3], &rtc[4], &rtc[5]);
        else if (a == "--wav") { wav = fopen(argv[++i], "wb"); static u8 z[44]; fwrite(z, 1, 44, wav); }
        else if (a == "--press") {
            std::string s = argv[++i]; size_t at = s.find('@'); std::string k = s.substr(0, at), r = s.substr(at + 1);
            Press p{}; size_t d = r.find('-'); p.a = atol(r.substr(0, d).c_str()); p.b = atol(r.substr(d + 1).c_str());
            if (k.rfind("TOUCH=", 0) == 0) { p.key = -2; sscanf(k.c_str() + 6, "%d,%d", &p.x, &p.y); }
            else p.key = keybit(k.c_str());
            presses.push_back(p);
        }
    }
    auto rom = readfile(argv[1]); auto b7 = readfile(argv[2]); auto b9 = readfile(argv[3]);
    NDSArgs args;
    args.ARM9BIOS = std::make_unique<ARM9BIOSImage>(); memcpy(args.ARM9BIOS->data(), b9.data(), std::min(b9.size(), args.ARM9BIOS->size()));
    args.ARM7BIOS = std::make_unique<ARM7BIOSImage>(); memcpy(args.ARM7BIOS->data(), b7.data(), std::min(b7.size(), args.ARM7BIOS->size()));
    args.JIT = std::nullopt;   // interpreter: slower but deterministic
    args.OutputSampleRate = 32728.5;
    auto nds = std::make_unique<NDS>(std::move(args), nullptr);
    NDSCart::NDSCartArgs cargs{};
    if (!save.empty()) {
        Platform::g_savepath = save;
        FILE *f = fopen(save.c_str(), "rb");
        if (f) { fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); cargs.SRAM = std::make_unique<u8[]>(n); cargs.SRAMLength = n; if (fread(cargs.SRAM.get(), 1, n, f) != (size_t)n) return 1; fclose(f); }
    }
    auto romcopy = std::make_unique<u8[]>(rom.size()); memcpy(romcopy.get(), rom.data(), rom.size());
    auto cart = NDSCart::ParseROM(std::move(romcopy), rom.size(), nullptr, std::move(cargs));
    if (!cart) { fprintf(stderr, "bad rom\n"); return 1; }
    nds->SetNDSCart(std::move(cart));
    nds->Reset();
    nds->SetupDirectBoot("rom.nds");
    if (rtc[0] >= 0) nds->RTC.SetDateTime(rtc[0], rtc[1], rtc[2], rtc[3], rtc[4], rtc[5]);
    nds->Start();
    if (control) { g_polylog_at = polylog_at; g_cwav = wav; control_loop(nds.get()); wav_frames = g_cwav_frames; frames = 0; }
    std::vector<u32> img(256 * 392);
    for (long fr = 0; fr < frames; fr++) {
        u32 mask = 0xFFF; bool touch = false; int tx = 0, ty = 0;
        for (auto &p : presses) if (fr >= p.a && fr <= p.b) { if (p.key == -2) { touch = true; tx = p.x; ty = p.y; } else if (p.key >= 0) mask &= ~(1u << p.key); }
        nds->SetKeyMask(mask);
        if (touch) nds->TouchScreen(tx, ty); else nds->ReleaseScreen();
        nds->RunFrame();
        { static s16 abuf[4096 * 2]; int n;
          while ((n = nds->SPU.ReadOutput(abuf, 4096)) > 0) { if (wav) { fwrite(abuf, 4, n, wav); wav_frames += n; } if (n < 4096) break; } }
        if (fr >= peek_a && fr <= peek_b) {
            fprintf(stderr, "peek f%ld vc %d:", fr, (int)nds->GPU.VCount);
            for (u32 ad : peek) {
                u32 v;
                if (ad - nds->ARM9.DTCMBase < 0x4000) memcpy(&v, &nds->ARM9.DTCM[(ad - nds->ARM9.DTCMBase) & 0x3FFC], 4);
                else v = nds->ARM9Read32(ad & ~3u);
                fprintf(stderr, " %08x", v);
            }
            fprintf(stderr, "\n");
        }
        if (fr == ramdump_at) {
            FILE *f = fopen(ramdump_path.c_str(), "wb"); fwrite(nds->MainRAM, 1, 0x400000, f); fclose(f);
        }
        if (fr == iodump_at) {   // same layout as ph-native's io9.bin: [0,0x400) = 0x04000000.., [0x400,0x800) = 0x04001000..
            static u8 io[0x800];
            for (u32 o = 0; o < 0x400; o += 2) {
                if (o >= 0x180 && o < 0x1C0) continue;   // IPC / card: reads have side effects
                u16 v = nds->ARM9IORead16(0x04000000 + o); memcpy(&io[o], &v, 2);
                v = nds->ARM9IORead16(0x04001000 + o); memcpy(&io[0x400 + o], &v, 2);
            }
            for (int k = 0; k < 7; k++) io[0x240 + k] = nds->GPU.VRAMCNT[k];
            io[0x248] = nds->GPU.VRAMCNT[7]; io[0x249] = nds->GPU.VRAMCNT[8];
            FILE *f = fopen(iodump_path.c_str(), "wb"); fwrite(io, 1, sizeof io, f); fclose(f);
        }
        if (polylog_at >= 0 && fr >= polylog_at && fr < polylog_at + 3) polylog(nds.get(), fr);
        if (dump && fr % every == 0) {
            void *top, *bot;
            if (!nds->GPU.GetFramebuffers(&top, &bot)) continue;
            for (int i = 0; i < 256 * 392; i++) img[i] = 0x202020;
            memcpy(&img[0], top, 256 * 192 * 4);
            memcpy(&img[256 * 200], bot, 256 * 192 * 4);
            char path[512]; snprintf(path, sizeof path, "%s/frame_%05ld.png", dump, fr);
            write_png(path, img.data(), 256, 392);
        }
    }
    if (wav) {
        u32 rate = 32728, bytes = wav_frames * 4, x; u16 h;
        fseek(wav, 0, SEEK_SET); fwrite("RIFF", 1, 4, wav); x = 36 + bytes; fwrite(&x, 4, 1, wav); fwrite("WAVEfmt ", 1, 8, wav);
        x = 16; fwrite(&x, 4, 1, wav); h = 1; fwrite(&h, 2, 1, wav); h = 2; fwrite(&h, 2, 1, wav); fwrite(&rate, 4, 1, wav);
        x = rate * 4; fwrite(&x, 4, 1, wav); h = 4; fwrite(&h, 2, 1, wav); h = 16; fwrite(&h, 2, 1, wav); fwrite("data", 1, 4, wav); fwrite(&bytes, 4, 1, wav);
        fclose(wav);
    }
    fprintf(stderr, "ref: ran %ld frames\n", frames);
    return 0;
}
