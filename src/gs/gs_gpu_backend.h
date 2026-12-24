#pragma once
// TS2 own renderer, live: GS raster backend on the GPU (runtime/gs/ts2gs_core.h). All GL work runs on one thread of
// its own with a headless context; the game side only queues commands. Everything that returns data (Present,
// local->host transfers, VRAM reads, snapshots) waits for the queue and reads the GPU memory back into a mirror.
// Presentation and local->host use the CPU backend's own code on that mirror, so they are exactly what the CPU
// renderer would give for the same memory.
//   PS2X_GS_GPU=1        use it (gs_frontend.cpp makeGsBackend); falls back to the CPU backend if the GPU does not start
//   TS2_GS_SHADERS=dir   shader directory (default: gs_shaders next to the game binary)
//   TS2_GS_HZ=120|144|.. in-between frames: every logic frame is replayed once or twice more with its geometry moved
//                        part of the way back to the previous frame (ts2gs_interp.h); the window is presented once per
//                        picture, one logic frame behind (interpolation); TS2_GS_HZ_MODE=extra carries the motion of
//                        the newest frame on instead (no added delay)
#include "runtime/ts2_prof.h"
#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ts2gs_core.h"
#include "runtime/gs/ts2gs_interp.h"

#include <map>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#if !defined(_WIN32)
#include <unistd.h>
#include <pthread.h>
#endif
#include <variant>
#include <atomic>
#include <cmath>
#include <memory>
#include <array>
#include <chrono>

extern std::atomic<uint64_t> g_ps2xDetVsync;   // EeScheduler.cpp: the game's VBlank counter
class GSGpuBackend final : public GSRasterBackend
{
public:
    GSGpuBackend()
    {
        std::promise<bool> started;
        auto ok = started.get_future();
        m_thread = std::thread([this, &started] {
            
#if !defined(_WIN32)
            pthread_setname_np(pthread_self(), "ts2gs-gpu"); ts2ProfThread("ts2gs-gpu");
#endif

            { const char *e = std::getenv("TS2_GS_STATS"); m_gpu.timing = e && e[0] == '2'; }   // GPU timer queries only with TS2_GS_STATS=2 (reading them waits for the GPU)
            bool good = ts2gs::initGpu() && m_gpu.init(shaderDir());
            // in-between frames only above 60 Hz. Real 2x and FSR at 60 Hz come straight from this renderer at the latch
            // (no second renderer drawing every frame again: half the GPU work, 10 Dec)
            if (good && hzWanted() > 60u)
            {
                if (m_snapBuf[0].init(shaderDir()) && m_snapBuf[1].init(shaderDir()) && m_mid.init(shaderDir()))
                {
                    m_snapBuf[0].timing = m_snapBuf[1].timing = m_mid.timing = false;
                    m_hz = std::max(60u, hzWanted()); m_hzWant = m_hz.load(); hzState().store(1); interpOn().store(true);
                    std::fprintf(stderr, "[ts2gs] in-between frames: %u Hz (%u per logic frame)\n", m_hz.load(), inBetweens());
                    m_pacer = std::thread([this] { pace(); });
                }
                else std::fprintf(stderr, "[ts2gs] in-between frames: second renderer did not start, off\n");
            }
            started.set_value(good);
            if (good) run();
        });
        m_ok = ok.get();
        if (!m_ok)
        {
            m_thread.join(); std::fprintf(stderr, "[ts2gs] GPU renderer did not start\n");
            // 22 Dec 2026 (code review, j5229: the fallback drew 0.5-0.9 pictures/s for 7.5 minutes with no word on screen, and
            // the resolution guard stored a limit for this card from it): the fallback is not this renderer at a resolution
            // step, so nothing is learned from it (scale back to 1 = guard off), and the player gets a line on screen once
            // the window is there (gs_frontend.cpp).
            ts2gs::GpuGs::scaleNow().store(1); failed().store(true);
        }
        else
        {
            std::fprintf(stderr, "[ts2gs] GPU renderer running\n"); s_stageInst.store(this, std::memory_order_release);
            {   // 22 Dec 2026: one block with what a bug report needs (version, edition, the settings that change the renderer's path)
                const char *v = std::getenv("TS2_VERSION"), *ed = std::getenv("PS2XGS_EDITION"), *ser = std::getenv("PS2XGS_SERIAL"), *ws = std::getenv("TS2_WIDESCREEN");
                std::fprintf(stderr, "[diag] Crystal Cut %s | edition %s | serial %s | widescreen %s\n", v && *v ? v : "?", ed && *ed ? ed : "?", ser && *ser ? ser : "?", ws && *ws ? ws : "?");
                static const char *keys[][2] = {{"eigene_aufloesung", "render_scale"}, {"aufloesung", "resolution"}, {"texturqualitaet", "texture_quality"}, {"kantenglaettung", "anti_aliasing"},
                    {"fenster_hz", "display_rate"}, {"zwischenbilder", "frame_generation"}, {"fsr", "fsr"}, {"vsync", "vsync"}, {"texturfilter", "texture_filter"}, {"anisotrop", "anisotropic"},
                    {"trilinear", "trilinear"}, {"alles_frei", "unlock_all"}, {"fxaa", "fxaa"}, {"cas", "cas"}};
                std::string z = "[diag] settings (-1 = not set):";
                for (const auto &k : keys) { z += " "; z += k[1]; z += "="; z += std::to_string(ts2gs::GpuGs::einstellung(k[0], k[1])); }
                std::fprintf(stderr, "%s\n", z.c_str());
                std::string sw;   // research switches set from outside change the path: a report must show them
                for (const char *e : {"TS2_GS_HWSPEC", "TS2_GS_FBCOPY", "TS2_GS_DTC1", "TS2_GS_DTCMENU", "TS2_GS_CLUTSTREAM", "TS2_GS_PRESENT_WAIT", "TS2_GS_DL_NOWAIT", "TS2_GS_HWVARY", "TS2_GS_SCALE", "TS2_GS_HZ", "TS2_GS_FSR", "TS2_GS_MSAA"})
                    if (const char *x = std::getenv(e); x && *x) { sw += " "; sw += e; sw += "="; sw += x; }
                std::fprintf(stderr, "[diag] switches set:%s\n", sw.empty() ? " none" : sw.c_str());
            }
        }
    }
    ~GSGpuBackend() override
    {
        { GSGpuBackend *me = this; s_stageInst.compare_exchange_strong(me, nullptr); }
        if (!m_ok) return;
        { std::lock_guard<std::mutex> l(m_mx); m_quit = true; }
        m_cv.notify_all();
        m_thread.join();
        if (m_pacer.joinable()) { { std::lock_guard<std::mutex> l(m_showMx); m_showQuit = true; } m_showCv.notify_all(); m_pacer.join(); }
    }
    bool ok() const { return m_ok; }
    static std::atomic<bool> &failed() { static std::atomic<bool> f{false}; return f; }   // the GPU renderer did not start (fallback draws)
#if !defined(__ANDROID__)
    // 22 Dec 2026: TS2_GS_PREPARE=1 (main.cpp): only the renderer core, no game, no window: builds the specialised draw
    // shaders that are not on disk yet (ts2gs_core.h hwSpecPrepare) and returns its result
    static int prepareShaders()
    {
        auto *g = new ts2gs::GpuGs();   // (lives until the process ends a moment later)
        if (!ts2gs::initGpu() || !g->init(shaderDir())) { std::fprintf(stderr, "[ts2gs] shader preparation: the renderer did not start\n"); std::printf("PREP failed\n"); std::fflush(nullptr); return 3; }
        return g->hwSpecPrepare();
    }
#endif

    void Initialize(uint8_t *vram, uint32_t vramSize) override
    {
        m_host = vram; m_hostSize = vramSize;
        m_mirror.assign(4u << 20, 0u);
        if (vram) std::memcpy(m_mirror.data(), vram, std::min<size_t>(vramSize, m_mirror.size()));
        m_helper.Initialize(m_mirror.data(), static_cast<uint32_t>(m_mirror.size()));
        std::vector<uint8_t> copy = m_mirror;
        call([this, copy] { m_gpu.setVram(copy.data()); });
        m_dirty = false;
    }
    void Reset() override { push([this] { if (m_hz) m_ifCur.note(12, 0); m_gpu.reset(); }); m_helper.Reset(); }
    // 23 Dec 2026 (code check): the low stimulus settings "muzzle flash" (bridge option 46) and "explosions" (option 63) lived in
    // PCSX2's GSState. That one draws nothing since the own renderer is the only one, so both sliders did nothing any more.
    // Same rule as there: a texture is recognised by the FNV-1a hash of its finished upload, wherever a level puts it, and its
    // sprites are faded. With both at 100 % (the default) nothing is hashed and nothing is looked up.
    // TS2_GS_DIMM="<hash>:<percent>,..." = more textures (research), TS2_GS_DIMM_LOG=1 = every finished upload in the log.
    struct Dimm
    {
        struct Regel { uint64_t h; int opt, pct; mutable uint32_t n = 0u; };
        struct Bild { uint64_t h; uint32_t ende; };
        std::vector<Regel> regeln; std::map<uint32_t, Bild> stand;   // GS address of an upload -> hash of its bytes, first address after it
        uint64_t h = 0u; uint32_t rest = 0u, dbp = 0u, ende = 0u, n = 0u, gezaehlt = 0u; bool an = false, log = false;
        Dimm()
        {
            log = std::getenv("TS2_GS_DIMM_LOG") != nullptr;
            if (const char *e = std::getenv("TS2_GS_DIMM"))
                for (const char *p = e; *p;)
                {
                    char *z = nullptr; const uint64_t v = std::strtoull(p, &z, 16); int pct = 100;
                    if (z && *z == ':') { pct = std::atoi(z + 1); while (*z && *z != ',') ++z; }
                    if (v) regeln.push_back({v, -1, std::clamp(pct, 0, 100)});
                    p = z && *z == ',' ? z + 1 : "";
                }
            // muzzle flashes: dual pistols, story start weapon, shotgun, rifle / SMG, plasma pistol; the last three are tracers
            for (const uint64_t v : {0xefd007cd778ef1b1ull, 0xbe236604a0063f3eull, 0x5ebdfdccd74b2e9full, 0xf3598cef6f08eabcull, 0x0b81789e47133198ull,
                                     0x74241806e3fdfbd9ull, 0x4b85e317882e2683ull, 0x45aeff58c8e19090ull}) regeln.push_back({v, 46, 100});
            // explosions: the full-screen flash, the fireball and the smoke clouds
            for (const uint64_t v : {0x548d568eeb00ea82ull, 0x3d1d039ce90ae5c3ull, 0x96093c7bd618b32cull, 0xd85513b8f6d1a82bull, 0x51dc455dbc467edfull,
                                     0x87993a6f849552f0ull, 0xd45e886e2c865792ull, 0xa720b0844efd241dull, 0x3bacdc9f38875fb9ull}) regeln.push_back({v, 63, 100});
        }
        void start(const GSTransferCommand &c)   // host -> local transfer begins
        {
            if ((n++ & 255u) == 0u)
            {   // the settings, every 256 uploads (a few frames)
                bool a = log; auto *opt = ts2gs::repl::Manager::optFn(); int alt[2] = {-1, -1};
                for (auto &x : regeln)
                {
                    if (x.opt >= 0 && opt) { int &w = alt[x.opt == 46 ? 0 : 1]; if (w < 0) { w = std::clamp(opt(x.opt, 100), 0, 100); if (w != x.pct) std::fprintf(stderr, "[ts2gs] low stimulus: %s %d %%\n", x.opt == 46 ? "muzzle flash" : "explosions", w); } x.pct = w; }
                    a = a || x.pct < 100;
                }
                if (an && !a) stand.clear();
                an = a;
            }
            rest = 0u; if (!an) return;
            const uint32_t psm = c.bitbltbuf.dpsm;
            const uint32_t bpp = psm == GS_PSM_CT32 || psm == GS_PSM_Z32 ? 32u : psm == GS_PSM_CT24 || psm == GS_PSM_Z24 ? 24u : psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S ? 16u
                               : psm == GS_PSM_T8 || psm == GS_PSM_T8H ? 8u : psm == GS_PSM_T4 || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH ? 4u : 0u;
            rest = std::min<uint32_t>(((uint32_t(c.trxreg.rrw) * bpp) >> 3) * uint32_t(c.trxreg.rrh), 4u << 20);
            dbp = c.bitbltbuf.dbp; h = 1469598103934665603ull; ende = dbp + std::max(1u, (rest + 255u) / 256u);
        }
        void daten(const uint8_t *d, uint32_t len)
        {
            if (!rest) return;
            const uint32_t k = std::min(rest, len);
            for (uint32_t i = 0; i < k; ++i) { h ^= d[i]; h *= 1099511628211ull; }
            rest -= k; if (rest) return;
            // what lay there before is gone (whole or in part): its hash must not count any more
            for (auto it = stand.begin(); it != stand.end() && it->first < ende;) { if (it->second.ende > dbp) it = stand.erase(it); else ++it; }
            stand[dbp] = {h, ende};
            if (log) std::fprintf(stderr, "[ts2gs] upload to %05x: hash %016llx\n", dbp, static_cast<unsigned long long>(h));
        }
        int prozent(uint32_t tbp) const
        {
            const auto it = stand.find(tbp); if (it == stand.end()) return 100;
            for (const auto &x : regeln) if (x.h == it->second.h) { ++x.n; return x.pct; }
            return 100;
        }
        std::string bericht() const
        {
            std::string z; char b[48];
            for (const auto &x : regeln) if (x.n) { std::snprintf(b, sizeof b, " %s %08x:%u", x.opt == 46 ? "muzzle" : x.opt == 63 ? "explosion" : "test", unsigned(x.h >> 32), x.n); z += b; }
            return z;
        }
    } m_dimm;   // (only the thread that parses the GS packets touches it)
    void Submit(const GSPrimitiveBatch &b) override
    {
        if (m_dimm.an && b.state.prim.tme)
            if (const int pz = m_dimm.prozent(b.state.context.tex0.tbp0); pz < 100)
            {
                GSPrimitiveBatch d = b;
                // blended with the source alpha: fade through alpha, the sprite becomes see-through (scaling the colour would turn it
                // into a dark star). Otherwise (added with a fixed factor) scale the colour.
                const bool as = b.state.prim.abe && ((b.state.context.alpha >> 4) & 3u) == 0u;
                for (uint32_t i = 0; i < std::min<uint32_t>(b.vertexCount & 0x7Fu, uint32_t(d.vertices.size())); ++i)
                {
                    auto &v = d.vertices[i];
                    if (as) v.a = uint8_t(v.a * pz / 100);
                    else { v.r = uint8_t(v.r * pz / 100); v.g = uint8_t(v.g * pz / 100); v.b = uint8_t(v.b * pz / 100); }
                }
                if (m_dimm.gezaehlt++ % 3000u == 0u) std::fprintf(stderr, "[ts2gs] low stimulus: %u sprites faded so far, by texture:%s\n", m_dimm.gezaehlt, m_dimm.bericht().c_str());
                submitEins(d); return;
            }
        submitEins(b);
    }
    // primitives are collected in blocks (one queue entry per 1024, not one heap object per primitive)
    void submitEins(const GSPrimitiveBatch &b)
    {
        // 12 Dec 2026 (user: "why do we still render player 1 hidden on player 2's PC"): in online co-op the other players'
        // views must still run on the game side (drawing them changes game state: j3588 desynced without), but what they
        // send to the GS only ever reaches the one pixel scissor 511,447 (ps2xKoopMarkenFix). Those primitives are
        // dropped here, before the renderer sorts or draws them: the game computes the same, the renderer does only the
        // own view. TS2_KOOP_GSDROP=0 = draw them as before.
        {
            extern std::atomic<uint64_t> g_ps2xKoopVersteckTick;
            static const bool drop = [] { const char *e = std::getenv("TS2_KOOP_GSDROP"); return !(e && *e == '0'); }();
            const auto &sc = b.state.context.scissor;
            if (drop && sc.x0 == 511 && sc.x1 == 511 && sc.y0 == 447 && sc.y1 == 447 && g_ps2xKoopVersteckTick.load(std::memory_order_relaxed) != 0u)
            { ++m_koopDropped; m_runBreak = true; return; }   // (draw-state runs: the batch after a dropped one must not count as "same as the one before")
        }
        // 16 Dec 2026 (profiler j4680: lock and unlock per primitive were ~9 % of the parse thread): primitives are collected
        // in a buffer only the parse thread touches and handed over under the lock in blocks of 128 (and before every
        // other command, so the order stays the same). TS2_GS_STAGE=0 = one lock per primitive as before.
        bool wake = false;
        if (t_stageThread)
        {
            if (m_stage.capacity() < 128u) m_stage.reserve(128u);
            m_stage.push_back(b);
            if (m_runBreak) { m_runBreak = false; m_stage.back().vertexCount &= 0x7Fu; }
            m_dirty = true;
            if (m_stage.size() + m_stageClut.size() < 128u) return;
            std::lock_guard<std::mutex> l(m_mx);
            moveStageLocked();
            if (m_batchBuf.size() >= 1024u) { enqueueBatchesLocked(); wake = m_waiting; }
            else { wake = (m_waiting || m_jobWait) && m_q.empty(); if (wake && clutStream()) m_kick = true; }   // an idle GL thread takes what is there
        }
        else
        {
            std::lock_guard<std::mutex> l(m_mx);
            m_batchBuf.push_back(b);
            if (m_runBreak) { m_runBreak = false; m_batchBuf.back().vertexCount &= 0x7Fu; }
            if (m_batchBuf.size() >= 1024u) { enqueueBatchesLocked(); wake = m_waiting; }
        }
        m_dirty = true;
        if (wake) m_cv.notify_one();
    }
    // the parse worker marks itself once (TS2_GS_STAGE=0 = it does not, one lock per primitive as before) and hands its
    // collected primitives over at the end of every packet batch, before it reports itself idle (ps2xOwnParseDrain)
    inline static thread_local bool t_stageThread = false;
    inline static std::atomic<GSGpuBackend *> s_stageInst{nullptr};
    static void markStageThread()
    {
        static const bool on = [] { const char *e = std::getenv("TS2_GS_STAGE"); return !(e && *e == '0'); }();
        t_stageThread = on;
    }
    static void flushStageThread()
    {
        GSGpuBackend *g = s_stageInst.load(std::memory_order_acquire);
        if (!g || !t_stageThread || (g->m_stage.empty() && g->m_stageClut.empty())) return;
        bool wake;
        // (21 Dec 2026: the palette loads no longer arrive as commands of their own, which used to wake the GL thread all the
        // time; without m_kick it only looked every 1 ms and the game waited 70 ms/s for its read-backs, j5172)
        { std::lock_guard<std::mutex> l(g->m_mx); g->moveStageLocked(); wake = g->m_waiting || g->m_jobWait; if (wake && clutStream()) g->m_kick = true; }
        if (wake) g->m_cv.notify_one();
    }
    // the parse thread's collected primitives into the shared block (m_mx held)
    void moveStageLocked()
    {
        if (m_stage.empty() && m_stageClut.empty()) return;
        // palette loads collected between the primitives keep their place: index into the shared block
        const uint32_t base = uint32_t(m_batchBuf.size());
        for (auto &e : m_stageClut) { e.at += base; m_batchClut.push_back(e); }
        m_stageClut.clear();
        if (m_stage.empty()) return;
        // (21 Dec 2026: swapping when m_batchBuf already holds a full-size buffer handed the small stage buffer over and
        // made the next cut reserve 350 KB again; with TS2_GS_SMALLBLOCK the entries are copied into the big buffer instead)
        static const bool small = [] { const char *e = std::getenv("TS2_GS_SMALLBLOCK"); return !(e && *e == '0'); }();
        if (m_batchBuf.empty() && !(small && m_batchBuf.capacity() >= 1024u)) { m_batchBuf.swap(m_stage); }
        else { m_batchBuf.insert(m_batchBuf.end(), m_stage.begin(), m_stage.end()); }
        m_stage.clear();
    }
    // 21 Dec 2026 (GTX 1050 laptop, menus 34-38 fps, levels 60): every TEX0 write came here and was handed to the GL thread
    // as a command of its own: a lock, a heap-allocated job and a cut of the open primitive block per write. The menus write
    // ~4500 palettes a frame (one per binary digit / glow sprite), so the parse thread was 90 % busy on a laptop CPU. Now
    // writes that cannot load anything (no indexed texture, CLD 0) are dropped here (the GL side ignored them already),
    // and on the parse thread the loads go into the primitive stream at their place (no lock, no job, no cut).
    // TS2_GS_CLUTSTREAM=0 = the old way.
    struct ClutCmd { uint32_t at; GSTex0Reg t; GSTexClutReg c; };
    static bool clutStream() { static const bool on = [] { const char *e = std::getenv("TS2_GS_CLUTSTREAM"); return !(e && *e == '0'); }(); return on; }
    void doClut(const GSTex0Reg &t, const GSTexClutReg &c) { if (m_hz) { m_ifCur.note(3, uint32_t(m_ifCur.cluts.size())); m_ifCur.cluts.push_back({t, c}); } m_gpu.loadClut(t, c); }
    void LoadClut(const GSTex0Reg &t, const GSTexClutReg &c) override
    {
        if (clutStream())
        {
            if (!ts2gs::isIndexed(t.psm) || t.cld == 0u || t.cld > 5u) return;   // ts2gs loadClut returns at once for these
            if (t_stageThread) { m_stageClut.push_back({uint32_t(m_stage.size()), t, c}); m_dirty = true; return; }
        }
        push([this, t, c] { doClut(t, c); });
    }
    void BeginTransfer(const GSTransferCommand &c) override
    {
        if (c.direction == 1u)
        {   // local -> host: the GPU memory as it is at this point of the command stream is read back on the GL thread
            // without waiting here; the bytes are made (CPU code on that copy) when the game consumes them
            // The byte conversion (CPU code, swizzled reads) runs on the GL thread too, so the game thread only copies.
            std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
            auto done = std::make_shared<std::promise<void>>();
            m_dlReady = done->get_future().share();
            m_dlPending = true;
            auto entry = std::make_shared<DlEntry>();
            entry->ready = m_dlReady;
            // 15 Dec 2026: what the download reads (address, width, format, rectangle), so a late result is only ever
            // taken from the same visibility test of the frame before (several tests per frame at 2x-4x: flares vanished)
            entry->key = (uint64_t(c.bitbltbuf.sbp) << 50) ^ (uint64_t(c.bitbltbuf.sbw) << 44) ^ (uint64_t(c.bitbltbuf.spsm) << 38) ^
                         (uint64_t(c.trxpos.ssax) << 27) ^ (uint64_t(c.trxpos.ssay) << 16) ^ (uint64_t(c.trxreg.rrw) << 8) ^ uint64_t(c.trxreg.rrh);
            {   // 22 Dec 2026 late: TS2_GS_DLLOG=n lists n read-backs (what they read, and whether the same one is in the history)
                static int left = [] { const char *e = std::getenv("TS2_GS_DLLOG"); return e ? std::atoi(e) : 0; }();
                if (left > 0)
                {
                    --left; bool same = false; for (const auto &h : m_dlHist) if (h->key == entry->key) same = true;
                    std::fprintf(stderr, "[dl] read-back: buffer %u width %u format %u at %u,%u size %ux%u | the same one in the last %zu: %s\n", unsigned(c.bitbltbuf.sbp), unsigned(c.bitbltbuf.sbw),
                                 unsigned(c.bitbltbuf.spsm), unsigned(c.trxpos.ssax), unsigned(c.trxpos.ssay), unsigned(c.trxreg.rrw), unsigned(c.trxreg.rrh), m_dlHist.size(), same ? "yes" : "no");
                }
            }
            if (dlLate()) { m_dlHist.push_back(entry); while (m_dlHist.size() > 8u) m_dlHist.pop_front(); }
            push([this, done, c, entry] {
                static const bool cpuPath = std::getenv("TS2_GS_DL_CPU") != nullptr;   // tests: the old way (whole memory + CPU)
                m_dlPos = 0;
                static const bool checkAll = std::getenv("TS2_GS_DL_CHECK") != nullptr;
                if (dlLate() && !cpuPath && !checkAll)
                {   // asynchronous: the GL thread goes on; pollDownloads() finishes the entry when the GPU is done
                    while (!m_dlAsync.empty() && m_dlAsync.size() + 1u >= ts2gs::GpuGs::kRb) pollDownloads(true);
                    const int k = m_gpu.downloadStart(c, entry->bytes);
                    if (k >= 0) { m_dlAsync.push_back({k, entry, done}); return; }
                    if (k == -2) { entry->fast = true; entry->tDone = std::chrono::steady_clock::now(); done->set_value(); return; }
                }
                m_dlFast = !cpuPath && m_gpu.downloadRect(c, m_dlBytes);
                static const bool check = std::getenv("TS2_GS_DL_CHECK") != nullptr;   // tests: GPU read-out == CPU path?
                if (check && m_dlFast)
                {
                    m_gpu.readVram(m_dlBack);
                    m_dlHelper.Initialize(m_dlBack.data(), static_cast<uint32_t>(m_dlBack.size()));
                    m_dlHelper.BeginTransfer(c);
                    std::vector<uint8_t> ref(m_dlBytes.size() + 16);
                    const uint32_t got = m_dlHelper.ConsumeLocalToHostBytes(ref.data(), uint32_t(ref.size()));
                    size_t d = got != m_dlBytes.size() ? 1u : 0u;
                    for (size_t k = 0; k < std::min<size_t>(got, m_dlBytes.size()); ++k) d += ref[k] != m_dlBytes[k];
                    static int n = 0;
                    if (n++ % 120 == 0) std::fprintf(stderr, "[ts2gs] download check: %zu of %zu bytes differ (psm %u, %ux%u)\n", d, m_dlBytes.size(), unsigned(c.bitbltbuf.spsm), unsigned(c.trxreg.rrw), unsigned(c.trxreg.rrh));
                }
                if (m_dlFast && dlLate()) { entry->bytes = m_dlBytes; entry->fast = true; }
                if (m_dlFast && dlNoWait())
                {   // the newest finished download, for a game thread that does not wait (TS2_GS_DL_NOWAIT)
                    std::lock_guard<std::mutex> g(m_dlLatestMx);
                    m_dlLatest = m_dlBytes; m_dlLatestSeq++;
                }
                if (!m_dlFast)
                {
                    m_gpu.flush(); m_gpu.readVram(m_dlBack);
                    m_dlHelper.Initialize(m_dlBack.data(), static_cast<uint32_t>(m_dlBack.size()));
                    m_dlHelper.BeginTransfer(c);
                }
                entry->tDone = std::chrono::steady_clock::now();
                done->set_value();
                static const uint32_t statN = [] { const char *e = std::getenv("TS2_GS_STATS_N"); return e && std::atoi(e) > 0 ? uint32_t(std::atoi(e)) : 300u; }();
                if (m_gpu.timing && ++m_statN % statN == 0u)
                {   // TS2_GS_STATS: GPU raster time and how long the game waited for read-backs, per download (about one per frame)
                    m_gpu.collectQueries();
                    std::fprintf(stderr, "[ts2gs] stats per download: gpu raster %.2f ms, game waited %.2f ms, passes %.1f, cpu submit %.2f ms, cpu flush %.2f ms, prims %.0f, tile entries %.0f\n",
                                 (m_gpu.gpuRasterMs - m_statRaster) / statN, (m_waitMs.load() - m_statWait) / statN,
                                 double(m_gpu.passes - m_statPasses) / statN, (m_gpu.cpuSubmitMs - m_statSub) / statN, (m_gpu.cpuFlushMs - m_statFl) / statN,
                                 double(m_gpu.prims - m_statPr) / statN, double(m_gpu.tileEntries - m_statTe) / statN);
                    m_statRaster = m_gpu.gpuRasterMs; m_statWait = m_waitMs.load(); m_statPasses = m_gpu.passes; m_statFills = m_gpu.planeFills;
                    m_statSub = m_gpu.cpuSubmitMs; m_statFl = m_gpu.cpuFlushMs; m_statPr = m_gpu.prims; m_statTe = m_gpu.tileEntries;
                }
            }, false, true);   // urgent: the game reads these bytes soon
            return;
        }
        if (c.direction == 0u) m_dimm.start(c);
        push([this, c] { if (m_hz) { m_ifCur.note(4, uint32_t(m_ifCur.transfers.size())); m_ifCur.transfers.push_back(c); } m_gpu.beginTransfer(c); });
        std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
        m_helper.BeginTransfer(c);   // keeps the transfer state (TRXDIR progress) the frontend asks for
        // host -> local: the progress is kept here (UploadImage), the CPU mirror is not written pixel by pixel (it is
        // read back from the GPU whenever it is needed); TS2 uploads textures every frame
        m_ownXfer = c.direction == 0u && !std::getenv("TS2_GS_MIRROR_UPLOADS");
        if (m_ownXfer) { m_xfer = m_helper.GetTransferSnapshot(); m_xferCmd = c; }
    }
    void UploadImage(const uint8_t *d, uint32_t n) override
    {
        m_dimm.daten(d, n);
        std::vector<uint8_t> v(d, d + n);
        {
            std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
            if (!m_ownXfer) m_helper.UploadImage(d, n);
            else if (m_xfer.direction == 0u && m_xfer.totalPixels && m_xferCmd.trxreg.rrw)
            {   // same progress as GSCpuBackend::UploadImage (whole pixels only)
                const uint32_t psm = m_xferCmd.bitbltbuf.dpsm;
                uint64_t px = 0;
                if (psm == GS_PSM_CT32 || psm == GS_PSM_Z32) px = n / 4u;
                else if (psm == GS_PSM_CT24 || psm == GS_PSM_Z24) px = n / 3u;
                else if (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S) px = n / 2u;
                else if (psm == GS_PSM_T8 || psm == GS_PSM_T8H) px = n;
                else if (psm == GS_PSM_T4 || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH) px = uint64_t(n) * 2u;
                const uint32_t total = m_xfer.totalPixels;
                m_xfer.copiedPixels = uint32_t(std::min<uint64_t>(total, m_xfer.copiedPixels + px));
                if (m_xfer.copiedPixels >= total) { m_xfer.direction = 3u; m_xfer.totalPixels = 0u; }
                else
                {
                    m_xfer.x = m_xferCmd.trxpos.dsax + (m_xfer.copiedPixels % m_xferCmd.trxreg.rrw);
                    m_xfer.y = m_xferCmd.trxpos.dsay + (m_xfer.copiedPixels / m_xferCmd.trxreg.rrw);
                }
            }
            static const bool check = std::getenv("TS2_GS_XFER_CHECK") != nullptr;   // tests: same progress as the CPU backend?
            if (check && m_ownXfer)
            {
                m_helper.UploadImage(d, n);
                const GSTransferSnapshot h = m_helper.GetTransferSnapshot();
                static uint64_t calls = 0, bad = 0; ++calls;
                if (h.copiedPixels != m_xfer.copiedPixels || h.direction != m_xfer.direction || h.totalPixels != m_xfer.totalPixels ||
                    (h.direction == 0u && (h.x != m_xfer.x || h.y != m_xfer.y))) ++bad;
                if (calls % 2000u == 0u) std::fprintf(stderr, "[ts2gs] upload progress check: %llu of %llu uploads differ\n", (unsigned long long)bad, (unsigned long long)calls);
            }
        }
        push([this, v = std::move(v)]() mutable {
            m_gpu.upload(v.data(), static_cast<uint32_t>(v.size()));
            if (m_hz) { m_ifCur.note(5, uint32_t(m_ifCur.uploads.size())); m_ifCur.uploads.push_back(std::move(v)); }
        });
    }
    void Flush() override {}
    void TextureFlush() override {}
    void Sync(GSSyncReason) override {}
    PresentationFrame Present(const GSPresentationRequest &q) override
    {
        // Common case on the GPU (one display circuit, no field mode, no preferred source): the frame buffer is read
        // out by a shader and only the picture comes back (not 4 MB of GS memory). Same rules as
        // GSCpuBackend::PresentFromLocalMemory; everything else takes the CPU path below.
        {
            const bool en1 = (q.pmode & 1ull) != 0ull, en2 = (q.pmode & 2ull) != 0ull;
            auto frameOf = [](uint64_t d, uint32_t &fbp, uint32_t &fbw, uint32_t &psm, uint32_t &ox, uint32_t &oy) {
                fbp = uint32_t(d & 0x1FFu); fbw = uint32_t((d >> 9) & 0x3Fu); psm = uint32_t((d >> 15) & 0x1Fu); ox = uint32_t((d >> 32) & 0x7FFu); oy = uint32_t((d >> 43) & 0x7FFu); };
            auto setup = [](uint64_t disp, uint32_t fbw) {
                const uint32_t dw = uint32_t((disp >> 32) & 0xFFFu), dh = uint32_t((disp >> 44) & 0x7FFu), magh = uint32_t((disp >> 23) & 0xFu);
                return fbw != 0u || dw != 0u || dh != 0u || magh != 0u; };
            auto size = [](uint64_t disp, uint32_t &w, uint32_t &h) {
                const uint32_t dw = uint32_t((disp >> 32) & 0xFFFu), dh = uint32_t((disp >> 44) & 0x7FFu), magh = uint32_t((disp >> 23) & 0xFu);
                w = (dw + 1u) / (magh + 1u); h = dh + 1u;
                if (w < 64u || h < 64u) { w = 640u; h = 448u; }
                w = std::min(w, 640u); h = std::min(h, 512u); };
            uint32_t f1, w1, p1, x1, y1, f2, w2, p2, x2, y2;
            frameOf(q.dispfb1, f1, w1, p1, x1, y1); frameOf(q.dispfb2, f2, w2, p2, x2, y2);
            const bool valid1 = en1 && setup(q.display1, w1), valid2 = en2 && setup(q.display2, w2);
            if (m_hz && valid1 != valid2)
            {   // in-between frames: which buffers the game shows, and how (read on the GL thread)
                uint32_t w, h; size(valid1 ? q.display1 : q.display2, w, h);
                const uint32_t fbp = valid1 ? f1 : f2;
                if (fbp != m_disp[0].load()) { m_disp[1].store(m_disp[0].load()); m_disp[0].store(fbp); }
                m_dispGeom.store((uint64_t(w) << 48) | (uint64_t(h) << 32) | (uint64_t(valid1 ? x1 : x2) << 16) | uint64_t(valid1 ? y1 : y2));
                m_dispFbw.store(valid1 ? w1 : w2);
            }
            {   // 12 Dec 2026: TS2_GS_STATS=1 also prints once a second per shown frame: GPU raster, passes, primitives, CPU
                // submit/flush, and the longest gap between two frames (finds the scenes that drop below 60)
                static const bool fst = std::getenv("TS2_GS_STATS") != nullptr;
                if (fst)
                {
                    using clk = std::chrono::steady_clock; static clk::time_point last = clk::now(), since = clk::now();
                    static double worst = 0, r0 = 0, s0 = 0, f0 = 0; static uint64_t n = 0, p0 = 0, pr0 = 0, w0[4] = {0, 0, 0, 0}, fb0 = 0, fj0 = 0, e10 = 0;
                    const clk::time_point now = clk::now(); const double gapMs = std::chrono::duration<double, std::milli>(now - last).count(); worst = std::max(worst, gapMs); last = now; ++n;
                    // 19 Dec 2026 (user: micro hitches, stuttering mouse): count the long frames themselves, not only the worst one
                    static uint64_t g18 = 0, g25 = 0, g34 = 0; if (gapMs > 17.5) ++g18; if (gapMs > 25.0) ++g25; if (gapMs > 34.0) ++g34;
                    if (now - since >= std::chrono::seconds(1))
                    {
                        static const bool gq = [] { const char *e = std::getenv("TS2_GS_STATS"); return e && e[0] == '2'; }();
                        if (gq) push([this] { m_gpu.collectQueries(); }, false);   // TS2_GS_STATS=2: GPU times too, read on the GL thread (13 Dec: was read here on the game thread, without the GL context: always 0)
                        static double o0 = 0; const double gOps = m_gpu.gpuOpsMs;
                        { static uint64_t c0 = 0, d0 = 0, b0 = 0, a0 = 0; const uint64_t c = m_gpu.opCount, d = m_gpu.dataUploads, by = m_gpu.dataBytes, al = m_gpu.bufAllocs;
                          std::fprintf(stderr, "[ts2gs]   per frame: memory ops %.0f, data uploads %.0f (%.1f KB), buffer (re)allocations %.0f\n", double(c - c0) / double(n), double(d - d0) / double(n), double(by - b0) / double(n) / 1024.0, double(al - a0) / double(n));
                          c0 = c; d0 = d; b0 = by; a0 = al;
                          static uint64_t h0[16] = {}; std::string hs; for (int k = 0; k < 16; ++k) { const uint64_t v = m_gpu.opHist[k]; if (v != h0[k]) hs += " op" + std::to_string(k) + "=" + std::to_string((v - h0[k]) / n); h0[k] = v; }
                          static uint64_t cs0 = 0, cr0 = 0; std::fprintf(stderr, "[ts2gs]   memory ops by kind per frame:%s | CLUT loads skipped %.0f, found again %.0f\n", hs.c_str(), double(m_gpu.clutSkip - cs0) / double(n), double(m_gpu.clutReuse - cr0) / double(n)); cs0 = m_gpu.clutSkip; cr0 = m_gpu.clutReuse; }
                        { static double w0 = 0, p0 = 0; static uint64_t j0 = 0, l0 = 0, i0 = 0;
                          std::fprintf(stderr, "[ts2gs]   GPU thread per frame: work %.2f ms in %.0f jobs, %.0f wake-ups with work, %.0f waits, download polls %.2f ms\n", (m_thWork - w0) / double(n), double(m_thJobs - j0) / double(n), double(m_thLoops - l0) / double(n), double(m_thIdle - i0) / double(n), (m_thPoll - p0) / double(n)); i0 = m_thIdle;
                          w0 = m_thWork; p0 = m_thPoll; j0 = m_thJobs; l0 = m_thLoops; }
                        { static double c0[14] = {}; std::string t; static const char *nm[14] = {"submit", "flush", "op", "upload", "transfer", "clear", "clut", "write", "download", "presentFrame", "presentStart", "presentPoll", "shared", "pollWait"};
                          for (int k = 0; k < 14; ++k) { char b[48]; std::snprintf(b, sizeof b, " %s %.2f", nm[k], (m_gpu.tcatMs[k] - c0[k]) / double(n)); t += b; c0[k] = m_gpu.tcatMs[k]; }
                          std::fprintf(stderr, "[ts2gs]   GPU thread ms per frame by kind (nested):%s\n", t.c_str());
                          static uint64_t a0 = 0, w0b = 0, b0 = 0; std::fprintf(stderr, "[ts2gs]   picture read-backs per frame: done already %.2f, waited %.2f, %.0f KB\n", double(m_gpu.m_pollAlready - a0) / double(n), double(m_gpu.m_pollWaited - w0b) / double(n), double(m_gpu.m_pollBytes - b0) / 1024.0 / double(n)); a0 = m_gpu.m_pollAlready; w0b = m_gpu.m_pollWaited; b0 = m_gpu.m_pollBytes; }
                        std::fprintf(stderr, "[ts2gs] frames %llu | per frame: gpu ops %.2f ms, gpu raster %.2f ms, passes %.1f, prims %.0f, cpu submit %.2f ms, cpu flush %.2f ms | worst gap %.1f ms\n",
                                     (unsigned long long)n, (gOps - o0) / double(n), (m_gpu.gpuRasterMs - r0) / double(n), double(m_gpu.passes - p0) / double(n), double(m_gpu.prims - pr0) / double(n),
                                     (m_gpu.cpuSubmitMs - s0) / double(n), (m_gpu.cpuFlushMs - f0) / double(n), worst);
                        {   // 21 Dec 2026: GPU time per frame of the hardware path (timer queries; the line above only times the compute raster)
                            static double hd0 = 0, hs0 = 0, hm0[3] = {0, 0, 0}, pp0 = 0;
                            std::fprintf(stderr, "[ts2gs]   GPU time per frame: hw draws %.2f ms, hw sync %.2f ms, hw misc %.2f/%.2f/%.2f ms, present %.2f ms\n",
                                         (m_gpu.gpuHwDrawMs - hd0) / double(n), (m_gpu.gpuHwSyncMs - hs0) / double(n), (m_gpu.gpuHwMiscMs[0] - hm0[0]) / double(n),
                                         (m_gpu.gpuHwMiscMs[1] - hm0[1]) / double(n), (m_gpu.gpuHwMiscMs[2] - hm0[2]) / double(n), (m_gpu.gpuPresMs - pp0) / double(n));
                            hd0 = m_gpu.gpuHwDrawMs; hs0 = m_gpu.gpuHwSyncMs; for (int k = 0; k < 3; ++k) hm0[k] = m_gpu.gpuHwMiscMs[k]; pp0 = m_gpu.gpuPresMs;
                            if (ts2gs::GpuGs::drawProf() && !m_gpu.drawBy.empty())
                            {   // the hardware draws by kind, most GPU time first (blend word, +afail/zread/zwrite/amask flags)
                                std::vector<std::pair<uint32_t, std::array<double, 4>>> v(m_gpu.drawBy.begin(), m_gpu.drawBy.end());
                                std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second[0] > b.second[0]; });
                                for (size_t k = 0; k < v.size() && k < 8; ++k)
                                    std::fprintf(stderr, "[ts2gs]     draws kind %05X: %.3f ms, %.0f draws, %.0f prims, %.2f Mpx per frame (%.1f ns/px)\n", v[k].first, v[k].second[0] / double(n),
                                                 v[k].second[3] / double(n), v[k].second[1] / double(n), v[k].second[2] / double(n), v[k].second[2] > 0 ? v[k].second[0] * 1e6 / (v[k].second[2] * 1e6) * 1e3 / 1e3 * 1.0 : 0.0);
                                m_gpu.drawBy.clear();
                            }
                        }
                        std::fprintf(stderr, "[ts2gs] frame gaps: >17.5 ms %llu, >25 ms %llu, >34 ms %llu\n", (unsigned long long)g18, (unsigned long long)g25, (unsigned long long)g34); g18 = g25 = g34 = 0;
                        { static uint64_t kd0 = 0; const uint64_t kd = m_koopDropped.load(); if (kd != kd0) std::fprintf(stderr, "[ts2gs]   hidden co-op view primitives dropped per frame: %.0f\n", double(kd - kd0) / double(n)); kd0 = kd; }
                        std::fprintf(stderr, "[ts2gs]   pass ends per frame: reads drawn %.1f, draws over read %.1f, alias %.1f, memory ops %.1f, feedback prims %.1f (batched %.1f), 1:1 redraws %.1f\n",
                                     double(m_gpu.flushWhy[0] - w0[0]) / double(n), double(m_gpu.flushWhy[1] - w0[1]) / double(n), double(m_gpu.flushWhy[2] - w0[2]) / double(n),
                                     double(m_gpu.flushWhy[3] - w0[3]) / double(n), double(m_gpu.feedbackPrims - fb0) / double(n), double(m_gpu.fbJoined - fj0) / double(n), double(m_gpu.einsPrims - e10) / double(n));
                        if (ts2gs::GpuGs::phasen())
                        {   // TS2_GS_PHASES=1: cache path / full path / binning per frame
                            static uint64_t c0 = 0, fp0 = 0; static double fm0 = 0, bm0 = 0;
                            std::fprintf(stderr, "[ts2gs]   phases per frame: cache path %.0f, full path %.0f (%.2f ms), binning %.2f ms\n",
                                         double(m_gpu.cachePrims - c0) / double(n), double(m_gpu.fullPrims - fp0) / double(n), (m_gpu.fullMs - fm0) / double(n), (m_gpu.binMs - bm0) / double(n));
                            c0 = m_gpu.cachePrims; fp0 = m_gpu.fullPrims; fm0 = m_gpu.fullMs; bm0 = m_gpu.binMs;
                        }
                        for (int i = 0; i < 4; ++i) w0[i] = m_gpu.flushWhy[i]; fb0 = m_gpu.feedbackPrims; fj0 = m_gpu.fbJoined; e10 = m_gpu.einsPrims;
                        r0 = m_gpu.gpuRasterMs; o0 = gOps; p0 = m_gpu.passes; pr0 = m_gpu.prims; s0 = m_gpu.cpuSubmitMs; f0 = m_gpu.cpuFlushMs; n = 0; worst = 0; since = now;
                    }
                }
            }
            const bool field = (q.smode2 & 1ull) != 0ull && ((q.smode2 >> 1) & 1ull) == 0ull;
            if (valid1 != valid2)
            {
                const uint32_t fbp = valid1 ? f1 : f2, fbwRaw = valid1 ? w1 : w2, psm = valid1 ? p1 : p2, ox = valid1 ? x1 : x2, oy = valid1 ? y1 : y2;
                uint32_t w, h; size(valid1 ? q.display1 : q.display2, w, h);
                const bool preferred = q.hasPreferredSource && q.preferredDestFbp == fbp && (q.preferredSource.fbw != 0u || q.preferredSource.fbp != fbp);
                const bool psmOk = psm == GS_PSM_CT32 || psm == GS_PSM_CT24 || psm == GS_PSM_CT16 || psm == GS_PSM_CT16S;
                if (!preferred && psmOk)
                {
                    const uint32_t fbw = fbwRaw ? fbwRaw : 10u;
                    // 11 Dec 2026 (Steam Deck 2x lost 28 %): with the real-size picture going straight to the window, both
                    // read-backs run one frame behind through a fenced ring: this frame is started, the previous one taken.
                    // The GPU gets a whole frame for it instead of the CPU waiting on it twice per frame.
                    // TS2_GS_PRESENT_SYNC=1 = the old waiting way.
                    static const bool presentSync = std::getenv("TS2_GS_PRESENT_SYNC") != nullptr;
                    const bool grossDirekt = (m_gpu.hires > 1u || m_gpu.fsrScale > 1u || m_gpu.nachbearbeitungAn()) && !m_hz && sink().load();   // 13 Dec: effects at 1x too
                    bool bigFertig = false, geteilt = false; uint32_t bigW = 0, bigH = 0;
                    if (grossDirekt && !presentSync)
                    {
                        m_pres1 = -1; m_last1Dim[0] = m_last1Dim[1] = 0;   // the 1x-only ring slot (below) is stale once this path runs
                        int t1 = -1, t2 = -1, ks = -1; uint32_t w1 = 0, h1 = 0, W2 = 0, H2 = 0;
                        // zero copy (M2): the real-size picture goes into a slot shared with the window; only the 1x picture
                        // still comes back (for the CPU side); the previous slot is handed to the bridge once the GPU is done
                        call([&] {
                            t1 = m_gpu.presentStart(psm, fbp << 5, fbw, ox, oy, w, h, false, w1, h1);
                            if (ts2gs::sharedReadyFn()) ks = m_gpu.sharedStart(psm, fbp << 5, fbw, ox, oy, w, h, W2, H2);
                            if (ks < 0) t2 = m_gpu.presentStart(psm, fbp << 5, fbw, ox, oy, w, h, true, W2, H2);
                        });
                        if (m_shSlot >= 0)
                        {
                            uint32_t sw = 0, sh = 0; bool da = false;
                            call([&] { da = m_gpu.sharedPoll(m_shSlot, true, sw, sh); });
                            if (da && sw && sh)
                            {
                                ts2gs::sharedReadyFn()(m_shSlot, int(sw), int(sh)); healthShown().fetch_add(1, std::memory_order_relaxed);
                                {   // 19 Dec 2026 (user: flicker, stuttering mouse on a 240 Hz screen): TS2_GS_STATS counts the hand-overs to the
                                    // window here (zero copy): gaps between them over 17.5 / 20 / 34 ms, and the spread around 16.67 ms
                                    static const bool pst = std::getenv("TS2_GS_STATS") != nullptr;
                                    if (pst)
                                    {
                                        using clk = std::chrono::steady_clock; static clk::time_point prev = clk::now(), since = clk::now();
                                        static uint64_t n = 0, g18 = 0, g20 = 0, g34 = 0, e1 = 0; static double mx = 0;
                                        const clk::time_point t = clk::now(); const double g = std::chrono::duration<double, std::milli>(t - prev).count(); prev = t;
                                        ++n; if (g > 17.5) ++g18; if (g > 20.0) ++g20; if (g > 34.0) ++g34; if (std::fabs(g - 16.667) > 1.0) ++e1; mx = std::max(mx, g);
                                        if (t - since >= std::chrono::seconds(1))
                                        { std::fprintf(stderr, "[present] shown %llu, identical to the previous 0, late wake-ups %llu (hand-over gaps >17.5 ms %llu, >34 ms %llu, off 16.7 by >1 ms %llu, max %.1f ms)\n", (unsigned long long)n, (unsigned long long)g20, (unsigned long long)g18, (unsigned long long)g34, (unsigned long long)e1, mx); n = g18 = g20 = g34 = e1 = 0; mx = 0; since = t; }
                                    }
                                }
                                directOn().store(true);
                                lastShownMs().store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
                            }
                        }
                        m_shSlot = ks;
                        geteilt = ks >= 0;
                        bool ok = false;
                        if (m_pres[0] >= 0 && (m_pres[1] >= 0 || geteilt))
                            call([&] { const bool a = m_gpu.presentPollPtr(m_pres[0], m_presentBuf, true, m_presPtr, m_presBytes); const bool b = geteilt || m_gpu.presentPollPtr(m_pres[1], m_bigBuf, true, m_bigPtr, m_bigBytes); ok = a && b; });
                        // 17 Dec 2026 evening (j4870, picture read-backs per frame: done already 0.00, waited 1.00, pollWait 4.2 ms at 6x):
                        // the ring never started: the first frame took its picture at once and left no slot pending, so every
                        // following frame did the same and the GL thread waited for the GPU each frame. Now a frame without a
                        // pending slot shows the last picture once more and leaves its own slots pending; from then on it runs one
                        // frame behind as meant. Only the very first picture is still taken at once.
                        static const bool ringFix = [] { const char *e = std::getenv("TS2_GS_RINGFIX"); return !(e && *e == '0'); }();   // TS2_GS_RINGFIX=0 = the old (stuck) way, for A/B
                        const bool haveLast = ringFix && !ok && m_presPtr && m_presDim[0] && m_presDim[1] && (geteilt || m_bigPtr);
                        if (!ok && !haveLast)   // very first frame: take this one now
                        {
                            call([&] { m_gpu.presentPollPtr(t1, m_presentBuf, true, m_presPtr, m_presBytes); if (t2 >= 0) m_gpu.presentPollPtr(t2, m_bigBuf, true, m_bigPtr, m_bigBytes); });
                            m_presDim[0] = w1; m_presDim[1] = h1; m_presDim[2] = W2; m_presDim[3] = H2;
                            t1 = t2 = -1;
                        }
                        // dimensions of the picture that was handed out (the previous frame's, or this one's)
                        w = m_presDim[0]; h = m_presDim[1]; bigW = m_presDim[2]; bigH = m_presDim[3];
                        if (t1 >= 0) { m_presDim[0] = w1; m_presDim[1] = h1; m_presDim[2] = W2; m_presDim[3] = H2; }
                        m_pres[0] = t1; m_pres[1] = t2;
                        bigFertig = m_presPtr && m_presBytes >= size_t(w) * h * 4u && (geteilt || (m_bigPtr && m_bigBytes >= size_t(bigW) * bigH * 4u)) && w && h;
                        if (!bigFertig) { call([&] { m_gpu.presentFrame(psm, fbp << 5, fbw, ox, oy, w, h, m_presentBuf); }); m_presPtr = m_presentBuf.data(); m_presBytes = m_presentBuf.size(); }
                    }
                    else if (presentSync)
                    { call([&] { m_gpu.presentFrame(psm, fbp << 5, fbw, ox, oy, w, h, m_presentBuf); }); m_presPtr = m_presentBuf.data(); m_presBytes = m_presentBuf.size(); }
                    else
                    {   // 17 Dec 2026 (Steam Deck, GPU timers: the GL thread waited 5.2-5.4 ms per frame, up to 13 ms, in presentFrame at 1x
                        // without effects, the Deck's default; the GPU then idled at 860-960 MHz): the 1x picture through the same fenced
                        // ring as above, one frame behind, so the CPU no longer waits for the GPU every frame. TS2_GS_PRESENT_SYNC=1 = old way.
                        int t = -1; uint32_t tw = 0, th = 0; bool ok = false;
                        call([&] {
                            t = m_gpu.presentStart(psm, fbp << 5, fbw, ox, oy, w, h, false, tw, th);
                            if (t >= 0 && m_pres1 >= 0) ok = m_gpu.presentPollPtr(m_pres1, m_presentBuf, true, m_presPtr, m_presBytes);
                        });
                        if (t < 0) { m_pres1 = -1; call([&] { m_gpu.presentFrame(psm, fbp << 5, fbw, ox, oy, w, h, m_presentBuf); }); m_presPtr = m_presentBuf.data(); m_presBytes = m_presentBuf.size(); }
                        else if (ok) { w = m_pres1Dim[0]; h = m_pres1Dim[1]; m_pres1 = t; m_pres1Dim[0] = tw; m_pres1Dim[1] = th; }
                        else if (std::getenv("TS2_GS_RINGFIX") == nullptr && m_presPtr && m_last1Dim[0] && m_last1Dim[1]) { w = m_last1Dim[0]; h = m_last1Dim[1]; m_pres1 = t; m_pres1Dim[0] = tw; m_pres1Dim[1] = th; }   // ring start (see the real-size path): the last picture once more
                        else { call([&] { m_gpu.presentPollPtr(t, m_presentBuf, true, m_presPtr, m_presBytes); }); w = tw; h = th; m_pres1 = -1; }
                        m_last1Dim[0] = w; m_last1Dim[1] = h;
                    }
                    // 21 Dec 2026 (Windows, AMD RX 7900 XTX, 1.6.4: crash in a memcpy right here at the first picture, mapped with a rebuilt
                    // exe + pdb): the rows below were copied with the picture size alone, never checked against the bytes actually read
                    // back (ring start / a poll that did not finish on that driver) or against the 640x512 frame. Now a picture that does
                    // not fit is not used: this frame goes the CPU way below, the next one tries again.
                    const bool passt = m_presPtr && w && h && w <= 640u && h <= 512u && m_presBytes >= size_t(w) * h * 4u;
                    if (!passt)
                    {
                        static int lg = 5; if (lg > 0) { --lg; std::fprintf(stderr, "[ts2gs] picture skipped: %ux%u, %zu bytes read back\n", w, h, m_presBytes); }
                    }
                    bool anyColour = passt && fbp != 0u;
                    for (size_t k = 0; passt && !anyColour && m_presPtr && k + 4 <= m_presBytes; k += 4)
                        anyColour = (m_presPtr[k] | m_presPtr[k + 1] | m_presPtr[k + 2]) != 0;
                    if (anyColour)   // (an all black frame at fbp 0 makes the CPU path look at the context frames)
                    {
                        PresentationFrame f{};
                        f.pixels.assign(size_t(640) * 512 * 4, 0u);
                        // field mode (interlaced, FFMD=0): every line pair shows the current field's line (applyFieldPresentation)
                        const uint32_t odd = (q.vsyncTick & 1ull) ? 1u : 0u;
                        for (uint32_t y = 0; y < h; ++y)
                        {
                            uint32_t sy = y;
                            if (field && h >= 2u) { sy = ((y >> 1u) << 1u) + odd; if (sy >= h) sy = h - 1u; }
                            std::memcpy(&f.pixels[size_t(y) * 640 * 4], m_presPtr + size_t(sy) * w * 4, size_t(w) * 4);
                        }
                        f.width = w; f.height = h; f.displayFbp = fbp; f.sourceFbp = fbp;
                        if (grossDirekt && !geteilt)
                        {   // the shown picture at its real size (2x sub-pixels, FSR), straight to the window
                            uint32_t W = w, H = h;
                            if (bigFertig) { W = bigW; H = bigH; }
                            else { call([&] { m_gpu.presentFrame(psm, fbp << 5, fbw, ox, oy, W, H, m_bigBuf, &W, &H); }); m_bigPtr = m_bigBuf.data(); m_bigBytes = m_bigBuf.size(); }
                            if (W && H && m_bigPtr && m_bigBytes >= size_t(W) * H * 4u)
                            {
                                sink().load()(m_bigPtr, int(W), int(H), int(W * 4u));
                                dumpShownPtr(m_bigPtr, W, H);
                                directOn().store(true);
                                lastShownMs().store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
                            }
                        }
                        static const bool check = std::getenv("TS2_GS_PRESENT_CHECK") != nullptr;
                        if (check)
                        {   // tests: the same picture the CPU path gives?
                            std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
                            m_dirty = true; readBack();
                            const PresentationFrame c = m_helper.Present(q);
                            uint64_t d = 0;
                            for (uint32_t y = 0; y < h && c.pixels.size() >= f.pixels.size(); ++y)
                                for (uint32_t x = 0; x < w; ++x) { const size_t o = (size_t(y) * 640 + x) * 4; d += std::memcmp(&c.pixels[o], &f.pixels[o], 3) != 0; }
                            static int n = 0;
                            if (n++ % 60 == 0) std::fprintf(stderr, "[ts2gs] GPU display read-out vs CPU path: %llu of %u pixels differ (%ux%u fbp %u)\n", (unsigned long long)d, w * h, w, h, fbp);
                        }
                        return f;
                    }
                }
            }
        }
        std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
        readBack();
        if (m_host && m_hostSize >= m_mirror.size()) std::memcpy(m_host, m_mirror.data(), m_mirror.size());
        return m_helper.Present(q);
    }
    bool ClearFramebuffer(const GSContext &c, uint32_t rgba) override
    {
        if (c.frame.fbw == 0u) return false;
        const bool handled = c.frame.psm == GS_PSM_CT32 || c.frame.psm == GS_PSM_CT24 || c.frame.psm == GS_PSM_CT16 || c.frame.psm == GS_PSM_CT16S;
        push([this, c, rgba] { if (m_hz) { m_ifCur.note(10, uint32_t(m_ifCur.clears.size())); m_ifCur.clears.push_back({c, rgba}); } m_gpu.clear(c, rgba); });
        return handled;
    }
public:
    // TS2_GS_DL_NOWAIT=1: a GS download (TS2: the lamp visibility test, once per frame) gets the newest picture the GPU
    // has finished instead of holding the game until the GPU is done with the current frame (that one lands a frame
    // later). The game thread never waits for the GPU; on slower GPUs (Steam Deck) the frame is no longer stretched.
    // TS2_GS_DL_LATE=1: a GS download gets the result of the download before it (finished long ago on the GPU), so the game
    // does not wait for the frame being drawn; deterministic (fixed one-frame delay), unlike TS2_GS_DL_NOWAIT
    // default on (Steam Deck 10 Dec: worst second 38 -> 58 fps, game identical); TS2_GS_DL_LATE=0 = wait for the GPU
    // 15 Dec 2026 (sun and lamp flares missing at 2x-4x; j4424/j4427/j4448): the one-frame-late result loses the flares at 2x-4x
    // even when it is the same test (key below), waiting for the GPU brings them back. Cost of waiting: OpenGL 0 % (1x-4x all
    // 61+ fps), Vulkan 4x 61.5 -> 57.1 fps. So OpenGL waits (correct picture), Vulkan and the Steam Deck stay late (speed).
    // TS2_GS_DL_LATE=0/1 forces either way.
    bool dlLate() const
    {
        static const int env = [] { const char *e = std::getenv("TS2_GS_DL_LATE"); return (e && *e) ? (*e != '0' ? 1 : 0) : -1; }();
        if (env >= 0) return env != 0;
        static const bool deck = [] { if (const char *d = std::getenv("SteamDeck"); d && *d == '1') return true;
#ifndef _WIN32
            if (std::FILE *f = std::fopen("/sys/devices/virtual/dmi/id/board_vendor", "r")) { char b[32] = {}; const size_t n = std::fread(b, 1, sizeof(b) - 1, f); std::fclose(f); return n >= 5 && std::strncmp(b, "Valve", 5) == 0; }
#endif
            return false; }();
        (void)deck; return true;   // j4453: waiting cost 4x + ultra 59.9 -> 48.6 fps on OpenGL too: late everywhere until a waiting-free flare fix
    }
    static bool dlNoWait() { static const bool on = [] { const char *e = std::getenv("TS2_GS_DL_NOWAIT"); return e && *e == '1'; }(); return on; }
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
    {
        std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
        if (dlLate() && dst && maxBytes && !m_dlHist.empty())
        {   // TS2_GS_DL_LATE: the download one before the newest (one frame late, always the same one: deterministic)
            // the newest OLDER download with the same key (the same visibility test one frame before); none = wait for this one
            std::shared_ptr<DlEntry> e;
            static const bool gleich = [] { const char *v = std::getenv("TS2_GS_DL_KEY"); return !(v && *v == '0'); }();
            const uint64_t k = m_dlHist.back()->key;
            for (size_t i = m_dlHist.size() - 1u; i-- > 0u;) if (!gleich || m_dlHist[i]->key == k) { e = m_dlHist[i]; break; }
            const bool own = !e;
            if (!e) e = m_dlHist.back();
            const auto w0 = std::chrono::steady_clock::now();
            e->ready.wait();
            { const double w = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count(); m_waitMs = m_waitMs.load() + w;
              dlNote(own, w, std::chrono::duration<double, std::milli>(w0 - e->t0).count(), std::chrono::duration<double, std::milli>(e->tDone - e->t0).count()); }
            if (e->fast)
            {
                const size_t n = std::min<size_t>(maxBytes, e->bytes.size());
                std::memcpy(dst, e->bytes.data(), n);
                m_dlPending = false; m_dlActive = false;
                return static_cast<uint32_t>(n);
            }
        }
        if (dlNoWait() && dst && maxBytes)
        {   // the newest finished download (the GL thread may already be filling the next one)
            std::lock_guard<std::mutex> g(m_dlLatestMx);
            if (!m_dlLatest.empty())
            {
                const size_t n = std::min<size_t>(maxBytes, m_dlLatest.size());
                std::memcpy(dst, m_dlLatest.data(), n);
                m_dlPending = false; m_dlActive = false;
                return static_cast<uint32_t>(n);
            }
        }
        if (m_dlPending)
        {
            const auto w0 = std::chrono::steady_clock::now();
            m_dlReady.wait();
            m_waitMs = m_waitMs.load() + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
            m_dlPending = false;
            m_dlActive = true;
        }
        if (m_dlActive && m_dlFast)
        {
            if (!dst || maxBytes == 0u || m_dlPos >= m_dlBytes.size()) return 0u;
            const size_t n = std::min<size_t>(maxBytes, m_dlBytes.size() - m_dlPos);
            std::memcpy(dst, m_dlBytes.data() + m_dlPos, n); m_dlPos += n;
            return static_cast<uint32_t>(n);
        }
        if (m_dlActive) return m_dlHelper.ConsumeLocalToHostBytes(dst, maxBytes);
        return m_helper.ConsumeLocalToHostBytes(dst, maxBytes);
    }
    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
    {
        std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
        const_cast<GSGpuBackend *>(this)->readBack();
        return m_helper.ReadVram(psm, base, bw, x, y);
    }
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
    {
        const uint32_t a[6] = {psm, base, bw, x, y, value};
        push([this, a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3], a4 = a[4], a5 = a[5]] { const uint32_t w[6] = {a0, a1, a2, a3, a4, a5}; if (m_hz) { m_ifCur.note(11, uint32_t(m_ifCur.writes.size())); m_ifCur.writes.push_back({a0, a1, a2, a3, a4, a5}); } m_gpu.writeVram(w); });
    }
    void SnapshotVram(std::vector<uint8_t> &out) const override
    {
        std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
        const_cast<GSGpuBackend *>(this)->readBack();
        out = m_mirror;
    }
    GSTransferSnapshot GetTransferSnapshot() const override
    {
        std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
        return m_ownXfer ? m_xfer : m_helper.GetTransferSnapshot();
    }

private:
    static std::string shaderDir()
    {
        if (const char *e = std::getenv("TS2_GS_SHADERS"); e && *e) return e;
        char buf[4096];
#if defined(_WIN32)
        const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf - 1);
        std::string dir = n > 0 ? std::string(buf, static_cast<size_t>(n)) : std::string(".");
        dir = dir.substr(0, dir.find_last_of("/\\"));
#else
        const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
        std::string dir = n > 0 ? std::string(buf, static_cast<size_t>(n)) : std::string(".");
        dir = dir.substr(0, dir.find_last_of('/'));
#endif
        return dir + "/gs_shaders";
    }
    // 22 Dec 2026, draw-state runs (gs_frontend.cpp, ps2xrun): bit 0x80 of vertexCount = "the same draw state as the batch
    // handed in before this one". The renderer then takes its cached state without comparing; everything else that looks
    // at a batch (in-between frames) gets the plain count.
    bool m_runBreak = false;   // parse thread only (Submit)
    void drawBatch(const GSPrimitiveBatch &b)
    {
        const bool same = (b.vertexCount & 0x80u) != 0u;
        if (m_hz)
        {
            if (same) { GSPrimitiveBatch c = b; c.vertexCount &= 0x7Fu; interpPrim(c); }
            else interpPrim(b);
        }
        m_gpu.lastWasFeedback = false; m_gpu.submit(b, same ? 2 : 1);
    }
    void enqueueBatchesLocked()
    {
        if (m_batchBuf.empty() && m_batchClut.empty()) return;
        std::shared_ptr<std::vector<ClutCmd>> cl;
        if (!m_batchClut.empty()) { cl = std::make_shared<std::vector<ClutCmd>>(); cl->swap(m_batchClut); }
        // 16 Dec 2026 (CPU study): a block of 1024 primitives is ~350 KB, above malloc's mmap threshold, so every block was a
        // fresh mmap (page faults while the parse thread filled it) and a munmap on the GL thread. Blocks are recycled now.
        static const bool pool = [] { const char *e = std::getenv("TS2_GS_BATCHPOOL"); return e && *e == '1'; }();   // measured 16 Dec (j4647): no gain, off by default
        std::shared_ptr<std::vector<GSPrimitiveBatch>> v;
        // 21 Dec 2026 (GTX 1050 laptop, menus at 34-38 fps while levels run at 60): every palette load, transfer or other
        // command cuts the open block, and the menus load ~4500 palettes a frame (the binary digits, the frame glow). Each
        // cut handed the whole 1024-entry block (~350 KB) to the GL thread and reserved a fresh one: ~4500 allocations of
        // 350 KB a frame (mmap and munmap on Linux, VirtualAlloc/VirtualFree on Windows, page faults, TLB flushes on all
        // cores). A short block is now copied out at its real size and the big buffer stays with the parse side.
        // TS2_GS_SMALLBLOCK=0 = the old way.
        static const bool small = [] { const char *e = std::getenv("TS2_GS_SMALLBLOCK"); return !(e && *e == '0'); }();
        if (small && !pool && m_batchBuf.size() < 256u)
        {
            v = std::make_shared<std::vector<GSPrimitiveBatch>>(m_batchBuf.begin(), m_batchBuf.end());
            m_batchBuf.clear();
            if (m_batchBuf.capacity() < 1024) m_batchBuf.reserve(1024);
        }
        else
        {
            if (pool && !m_batchPool.empty()) { v = std::move(m_batchPool.back()); m_batchPool.pop_back(); }
            else v = std::make_shared<std::vector<GSPrimitiveBatch>>();
            v->swap(m_batchBuf);   // m_batchBuf gets the recycled block's capacity
            if (m_batchBuf.capacity() < 1024) m_batchBuf.reserve(1024);
        }
        m_q.push_back([this, v, cl] {
            if (!cl) { for (const auto &b : *v) drawBatch(b); }
            else
            {   // palette loads at their place between the primitives
                size_t ci = 0; const size_t nc = cl->size(), np = v->size();
                for (size_t i = 0; i < np; ++i)
                {
                    while (ci < nc && (*cl)[ci].at <= i) { doClut((*cl)[ci].t, (*cl)[ci].c); ++ci; }
                    drawBatch((*v)[i]);
                }
                for (; ci < nc; ++ci) doClut((*cl)[ci].t, (*cl)[ci].c);
            }
            if (pool) { v->clear(); std::lock_guard<std::mutex> l(m_mx); if (m_batchPool.size() < 8) m_batchPool.push_back(v); }
        });
    }
    // Commands are handed to the GL thread in batches: it is woken when 32 are waiting, when someone waits for the
    // result (call, read-backs: urgent) or after 1 ms at the latest. One wake-up per command cost more CPU than the
    // commands themselves (Steam Deck 10 Dec: GL thread 0.120 cores at 1.0 ms submit per frame).
    void push(std::function<void()> f, bool changesMemory = true, bool urgent = false)
    {
        bool wake;
        {
            std::lock_guard<std::mutex> l(m_mx); if (t_stageThread) moveStageLocked(); enqueueBatchesLocked(); m_q.push_back(std::move(f));
            if (urgent) m_urgent = true;
            wake = urgent || (m_waiting && m_q.size() >= 32u);
        }
        if (changesMemory) m_dirty = true;
        if (wake) m_cv.notify_one();
    }
    void call(std::function<void()> f)
    {
        std::promise<void> done;
        auto fut = done.get_future();
        push([&f, &done] { f(); done.set_value(); }, false, true);
        fut.wait();
    }
    void readBack()
    {
        std::lock_guard<std::recursive_mutex> l(m_mirrorMx);
        if (!m_dirty.exchange(false)) return;
        call([this] { m_gpu.flush(); m_gpu.readVram(m_back); });
        std::memcpy(m_mirror.data(), m_back.data(), std::min(m_back.size(), m_mirror.size()));
    }
    void run()
    {
        std::deque<std::function<void()>> work;
        for (;;)
        {
            {
                std::unique_lock<std::mutex> l(m_mx);
                if (m_job.active)
                {   // in-between pictures waiting: draw them when the queue is idle, at the latest 6 ms after the frame
                    m_jobWait = true;   // 22 Dec 2026: waiting primitives wake this branch too (they used to arrive behind palette jobs)
                    m_cv.wait_for(l, std::chrono::microseconds(500), [this] { return m_quit || !m_q.empty() || m_kick; });
                    m_jobWait = false;
                    const bool ready = m_job.plan.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                    const bool late = ready && std::chrono::steady_clock::now() - m_job.t0 > std::chrono::milliseconds(3);
                    if ((m_q.empty() && ready) || late) { l.unlock(); finishJob(); continue; }
                    // 22 Dec 2026 (code review): with the palette loads travelling inside the primitive blocks nothing woke this
                    // branch for waiting primitives any more (the palette jobs used to); take them like the idle branch does
                    if (m_q.empty() && clutStream()) enqueueBatchesLocked();
                }
                else
                {
                    m_waiting = true;
                    if (!m_dlAsync.empty())
                    {   // a download is on its way: look at it often (the game may be waiting for it)
                        l.unlock(); pollDownloads(false); l.lock(); ++m_thIdle;
                        // 16 Dec 2026 (CPU study): with late downloads (default) the game never waits for this result, so the
                        // thread need not wake every 0.2 ms for it (5000 wake-ups and fence checks a second); 2 ms is plenty.
                        // TS2_GS_DLPOLL_US=200 = the old interval
                        static const int pollUs = [] { const char *e = std::getenv("TS2_GS_DLPOLL_US"); return e ? std::max(50, std::atoi(e)) : 0; }();
                        const int us = pollUs ? pollUs : (dlLate() ? 2000 : 200);
                        m_cv.wait_for(l, std::chrono::microseconds(us), [this] { return m_quit || m_urgent || m_kick || m_q.size() >= 32u; });
                    }
                    else
                    { ++m_thIdle; m_cv.wait_for(l, std::chrono::milliseconds(1), [this] { return m_quit || m_urgent || m_kick || m_q.size() >= 32u; }); }
                    m_waiting = false;
                    if (m_q.empty()) enqueueBatchesLocked();   // primitives that came in meanwhile
                }
                m_urgent = false; m_kick = false;
                if (m_quit && m_q.empty()) return;
                if (m_q.empty()) continue;
                work.swap(m_q);
            }
            {   // TS2_GS_STATS: where the GPU thread's time goes (16 Dec, CPU load study)
                static const bool st = std::getenv("TS2_GS_STATS") != nullptr;
                const auto t0 = st ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                for (auto &f : work) f();
                const auto t1 = st ? std::chrono::steady_clock::now() : t0;
                m_thWork += std::chrono::duration<double, std::milli>(t1 - t0).count(); m_thJobs += work.size(); ++m_thLoops;
                work.clear();
                if (m_hzWant && !m_hz.load(std::memory_order_relaxed)) hzMaybeResume();   // in-between frames paused: time for another try?
                if (!m_dlAsync.empty()) { pollDownloads(false); if (st) m_thPoll += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count(); }
            }
        }
    }
    std::vector<std::shared_ptr<std::vector<GSPrimitiveBatch>>> m_batchPool;   // recycled primitive blocks (guarded by m_mx)
    double m_thWork = 0, m_thPoll = 0; uint64_t m_thJobs = 0, m_thLoops = 0, m_thIdle = 0;

    // ---- in-between frames (TS2_GS_HZ) ----
    // one logic frame: its commands in order (type, index into the list of that type), replayable on m_mid
    struct IFrame
    {
        std::vector<std::pair<uint8_t, uint32_t>> order;
        std::vector<GSPrimitiveBatch> prims; std::vector<std::vector<uint8_t>> uploads;
        std::vector<std::pair<GSTex0Reg, GSTexClutReg>> cluts; std::vector<GSTransferCommand> transfers;
        std::vector<std::pair<GSContext, uint32_t>> clears; std::vector<std::array<uint32_t, 6>> writes;
        uint32_t fbp = ~0u, fbw = 8, psm = 0;
        void note(uint8_t t, uint32_t i) { order.push_back({t, i}); }
        void clear() { order.clear(); prims.clear(); uploads.clear(); cluts.clear(); transfers.clear(); clears.clear(); writes.clear(); fbp = ~0u; }
    };
    static uint32_t hzWanted() { const char *e = std::getenv("TS2_GS_HZ"); const int v = e ? std::atoi(e) : 0; return v > 60 ? uint32_t(std::min(v, 360)) : 0u; }
    uint32_t inBetweens() const { return std::max(1u, std::min(3u, (m_hz + 30u) / 60u - 1u)); }
    static double rasterMin(uint32_t hz)
    {   // the smallest part of the way the grid of this rate asks for (90 Hz: 1/3, 120: 1/2, 144: 1/12, 240: 1/4)
        static uint32_t f = 0; static double w = 0.5;   // (GL thread only)
        if (hz == f) return w;
        const double s = std::min(1.0, std::max(0.25, 60.0 / double(std::max(60u, hz)))); double p = s, m = 1.0;
        for (int i = 0; i < 400; ++i) { m = std::min(m, p); p += s; while (p > 1.0 + 1e-6) p -= 1.0; }
        f = hz; w = m; return w;
    }
    std::vector<uint8_t> m_bigBuf;
    const uint8_t *m_presPtr = nullptr, *m_bigPtr = nullptr; size_t m_presBytes = 0, m_bigBytes = 0;   // 16 Dec: shown pictures (mapped ring slot or the vectors)
    int m_shSlot = -1;   // zero copy: shared slot filled last frame, handed to the bridge when done
    int m_pres[2] = {-1, -1}; uint32_t m_presDim[4] = {0, 0, 0, 0}; int m_pres1 = -1; uint32_t m_pres1Dim[2] = {0, 0}, m_last1Dim[2] = {0, 0};   // 17 Dec: the 1x picture's ring slot (no effects, no upscaling)   // pending read-backs of the shown picture (1x, real size)
    double m_cadence = 0, m_drawEma = 0, m_drawRoh = 0, m_rasterPos = 0; std::chrono::steady_clock::time_point m_takt{}; std::atomic<double> m_latNeed{0.0}; uint64_t m_statBounds = 0, m_statShortBounds = 0, m_statNoJob = 0, m_statIb = 0, m_statThrottled = 0; std::atomic<uint64_t> m_statDropped{0}; std::atomic<uint64_t> m_shownCount{0}; std::chrono::steady_clock::time_point m_statSince = std::chrono::steady_clock::now();
public:
    static std::atomic<bool> &interpOn() { static std::atomic<bool> b{false}; return b; }
    // the in-between pacing showed a picture within the last 100 ms (otherwise the normal 60 Hz picture is shown)
    static bool interpShowing()
    {
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return (interpOn().load() || directOn().load()) && now - lastShownMs().load() < 100;
    }
    static std::atomic<bool> &directOn() { static std::atomic<bool> b{false}; return b; }   // 2x / FSR pictures sent at the latch
    static std::atomic<uint64_t> &healthShown() { static std::atomic<uint64_t> n{0}; return n; }   // 22 Dec 2026: pictures handed to the window, every path ([health] line)
    static std::atomic<int64_t> &lastShownMs() { static std::atomic<int64_t> t{0}; return t; }
    using FrameSink = void (*)(const uint8_t *, int, int, int);
    static std::atomic<FrameSink> &sink() { static std::atomic<FrameSink> s{nullptr}; return s; }
private:
    void interpPrim(const GSPrimitiveBatch &b)
    {
        // a draw into the other display buffer starts the next logic frame (the game swapped)
        const uint32_t fbp = b.state.context.frame.fbp;
        if (fbp == m_disp[0].load() || fbp == m_disp[1].load())
        {
            if (m_ifCur.fbp != ~0u && fbp != m_ifCur.fbp) interpBoundary();
            m_ifCur.fbp = fbp; m_ifCur.fbw = b.state.context.frame.fbw; m_ifCur.psm = b.state.context.frame.psm;
        }
        m_ifCur.note(2, uint32_t(m_ifCur.prims.size())); m_ifCur.prims.push_back(b);
    }
    static bool hzProf() { static const bool v = [] { const char *e = std::getenv("TS2_GS_HZ_PROF"); return e && *e == '1'; }(); return v; }
    double m_prof[5] = {0, 0, 0, 0, 0};
    void replay(ts2gs::GpuGs &g, const IFrame &f, const ts2gs::InterpPlan *plan, float t)
    {
        size_t edge = 0;   // edge pieces drawn so far (inBetweenEdge)
        uint32_t gezeichnet = 0;
        for (const auto &o : f.order)
        {
            // 24 Dec 2026 (p75, measured alone at 165 Hz 3x): the game asks for the read-back of the frame before (is a lamp hidden?), and the bytes
            // were often there already, but nobody looked while this thread drew two or three in-between pictures (9 ms): the game waited up to 24 ms
            // for them and its frames came unevenly. Look here too (a fence check, no GL state is touched).
            if ((++gezeichnet & 127u) == 0u && !m_dlAsync.empty()) pollDownloads(false);
            switch (o.first)
            {
            case 2: if (plan) ts2gs::inBetweenEdge(g, *plan, f.prims[o.second], o.second, edge, t);
                    if (!plan) g.submit(f.prims[o.second]);
                    else if (!hzProf()) g.submit(ts2gs::inBetweenPrim(*plan, f.prims[o.second], o.second, t));
                    else
                    {   // TS2_GS_HZ_PROF=1 (tests): where the time of an in-between picture goes
                        const auto p0 = std::chrono::steady_clock::now(); const GSPrimitiveBatch b = ts2gs::inBetweenPrim(*plan, f.prims[o.second], o.second, t);
                        const auto p1 = std::chrono::steady_clock::now(); g.submit(b); const auto p2 = std::chrono::steady_clock::now();
                        m_prof[0] += std::chrono::duration<double, std::milli>(p1 - p0).count(); m_prof[1] += std::chrono::duration<double, std::milli>(p2 - p1).count();
                    }
                    break;
            case 3: g.loadClut(f.cluts[o.second].first, f.cluts[o.second].second); break;
            case 4: g.beginTransfer(f.transfers[o.second]); break;
            case 5: g.upload(f.uploads[o.second].data(), uint32_t(f.uploads[o.second].size())); break;
            case 10: g.clear(f.clears[o.second].first, f.clears[o.second].second); break;
            case 11: { const uint32_t a[6] = {f.writes[o.second][0], f.writes[o.second][1], f.writes[o.second][2], f.writes[o.second][3], f.writes[o.second][4], f.writes[o.second][5]}; g.writeVram(a); break; }
            case 12: g.reset(); break;
            default: break;
            }
        }
        if (!m_dlAsync.empty()) pollDownloads(false);
    }
    // TS2_GS_DUMPAT=n1,n2,.. + TS2_GS_DUMPDIR (tests): the shown picture of these read-outs as PPM, at its real size
    static void dumpShown(const std::vector<uint8_t> &out, uint32_t w, uint32_t h) { if (out.size() >= size_t(w) * h * 4u) dumpShownPtr(out.data(), w, h); }
    static void dumpShownPtr(const uint8_t *outp, uint32_t w, uint32_t h)
    {
            static const std::vector<long> at = [] { std::vector<long> v; if (const char *e = std::getenv("TS2_GS_DUMPAT")) { std::string t(e); size_t a = 0;
                while (a < t.size()) { size_t b = t.find(',', a); if (b == std::string::npos) b = t.size(); v.push_back(std::atol(t.substr(a, b - a).c_str())); a = b + 1; } } return v; }();
            static long n = 0; ++n;
            if (!at.empty() && std::find(at.begin(), at.end(), n) != at.end() && outp)
                if (const char *d = std::getenv("TS2_GS_DUMPDIR"))
                {
                    char path[512]; std::snprintf(path, sizeof path, "%s/present_%06ld.ppm", d, n);
                    if (FILE *fp = std::fopen(path, "wb"))
                    {
                        std::fprintf(fp, "P6\n%u %u\n255\n", w, h);
                        for (size_t i = 0; i < size_t(w) * h; ++i) std::fwrite(outp + i * 4, 1, 3, fp);
                        std::fclose(fp);
                    }
                }
        }
    void readOut(ts2gs::GpuGs &g, const IFrame &f, std::vector<uint8_t> &out, uint32_t &w, uint32_t &h)
    {
        const uint64_t geo = m_dispGeom.load();
        w = uint32_t(geo >> 48); h = uint32_t((geo >> 32) & 0xFFFF);
        if (w < 64u || h < 64u) { w = 512u; h = 448u; }
        const uint32_t fbw = m_dispFbw.load() ? m_dispFbw.load() : (f.fbw ? f.fbw : 8u);
        g.presentFrame(f.psm, f.fbp << 5, fbw, uint32_t((geo >> 16) & 0xFFFF), uint32_t(geo & 0xFFFF), w, h, out, &w, &h);
        dumpShown(out, w, h);
    }
    // F(n) is complete (m_ifCur); the GPU memory is at its end. Here only what cannot wait: the memory state at the
    // start of F(n+1) is copied (a GPU copy) and the matching of F(n-1) -> F(n) starts on a worker. The in-between
    // pictures are drawn later on this thread when it has nothing else to do (finishJob), so the game's own commands
    // and read-backs are not held up.
    void interpBoundary()
    {
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - m_lastBoundary).count();
        m_lastBoundary = now;
        ++m_statBounds; if (dt < 0.010) ++m_statShortBounds;
        if (dt > 0.004 && dt < 0.1) m_period = m_period * 0.9 + dt * 0.1;   // logic frame time (about 1/60 s)
        // p72: the beat of the logic frames without its jitter (the game swaps a little earlier or later, depending on what it had to do)
        m_takt += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(std::fabs(m_period * 59.94 - 1.0) < 0.12 ? 1.0 / 59.94 : m_period));
        { const double ab = std::chrono::duration<double>(now - m_takt).count();
          if (std::fabs(ab) > 0.4 * m_period) m_takt = now; else m_takt += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(ab * 0.1)); }
        if (hzAuto() && dt > 0.004 && dt < 0.1)
        {   // 22 Dec 2026: the game cannot hold 60 with the in-between frames on (see m_hz): pause them
            if (m_period > 0.0185) ++m_hzSlowN; else if (m_hzSlowN > 0) --m_hzSlowN;
            // 24 Dec 2026 (p72, Steam Deck 2x at 90 Hz): around the limit the game lost 5 to 10 % of its pictures for many seconds, because fewer
            // in-between pictures under load let it recover just before the line above counted to its end. The time lost in two seconds decides too.
            m_verlMs += dt * 1000.0 - 1000.0 / 59.94;
            if (++m_verlN >= 120) { if (m_verlMs > 100.0 && m_drawEma > 0.5 * m_period * 1000.0) m_hzSlowN = 24; m_verlN = 0; m_verlMs = 0; }
            if (m_hzSlowN >= 24 || m_hzNutzlos) { hzPause(now); return; }
        }
        // (its memory states are about to be reused.) 24 Dec 2026 (p73, Steam Deck, Siberia: the plan took longer than a whole logic frame, the game
        // waited for it here and fell to half its speed): nobody waits for the plan any more. Not ready yet = only the real picture this time.
        // (p74, the same night: on a fast PC two frames now and then reach this thread shortly after one another; the plan of the first one, 2 ms of
        // work, had just begun then and was thrown away for nothing.) A plan that is nearly done is waited for: the usual time of a plan, 10 ms at most.
        if (m_job.active)
        {
            const double soll = m_planEma * 2.0 + 0.5, schon = std::chrono::duration<double, std::milli>(now - m_job.t0).count();
            const double rest = soll < 10.0 ? soll - schon : 0.0;
            finishJob(m_job.plan.wait_for(std::chrono::microseconds(rest > 0.0 ? long(rest * 1000.0) : 0l)) != std::future_status::ready);
        }
        for (size_t i = 0; i < m_planRest.size();) if (m_planRest[i].wait_for(std::chrono::seconds(0)) == std::future_status::ready) { m_planRest.erase(m_planRest.begin() + long(i)); } else ++i;
        if (++m_ueberF >= 120u)
        {   // a third of the plans came too late in two seconds: they only cost time here
            if (m_ueberN * 3u >= m_ueberF && hzAuto()) m_hzNutzlos = true;
            m_ueberF = m_ueberN = 0;
        }
        const int endSlot = m_snapCur ^ 1;
        m_snapBuf[endSlot].copyStateFrom(m_gpu);
        auto cur = std::make_shared<IFrame>(std::move(m_ifCur)); m_ifCur = IFrame{};
        if (m_hzSkipFirst) { m_hzSkipFirst = false; cur->prims.clear(); }   // (after a pause: incomplete frame, its real picture only)
        const bool paar = m_hz > 60u && m_haveSnap && m_ifPrev && !m_ifPrev->prims.empty() && !cur->prims.empty() && m_ifPrev->fbp != ~0u;
        if (paar && !m_planRest.empty())
        {   // p74: an older plan is still being made, so this frame gets none. Its real picture still waits for its normal moment: shown right away it
            // came a whole logic frame early, the pictures before it were dropped and the next ones left a gap of two logic frames.
            m_job.A = m_ifPrev; m_job.C = cur; m_job.snapStart = m_snapCur; m_job.snapEnd = endSlot; m_job.t0 = now; m_job.takt = m_takt;
            m_job.st = std::make_shared<ts2gs::InterpStats>(); m_job.leer = true;
            std::promise<ts2gs::InterpPlan> v; m_job.plan = v.get_future(); { ts2gs::InterpPlan p; p.ok = false; v.set_value(std::move(p)); }
            m_job.active = true;
        }
        else if (paar)
        {
            m_job.leer = false;
            m_job.A = m_ifPrev; m_job.C = cur; m_job.snapStart = m_snapCur; m_job.snapEnd = endSlot; m_job.t0 = now; m_job.takt = m_takt;
            m_job.st = std::make_shared<ts2gs::InterpStats>();
            auto A = m_job.A, C = cur; auto st = m_job.st;
            m_job.plan = std::async(std::launch::async, [A, C, st] {
                const auto p0 = std::chrono::steady_clock::now();
                // 23 Dec 2026 (p57): second planner (ts2gs_interp2.h: one map for the whole world); TS2_GS_HZ_PLAN=1 = the first one (tests)
                static const bool alt = [] { const char *e = std::getenv("TS2_GS_HZ_PLAN"); return e && *e == '1'; }();
                ts2gs::InterpPlan p = alt ? ts2gs::planInBetween(A->prims, C->prims, C->fbp, *st, A->fbp) : ts2gs::planInBetween2(A->prims, C->prims, C->fbp, *st, A->fbp);
                st->blended = uint64_t(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - p0).count());   // (reused: plan time in us)
                return p; });
            m_job.active = true;
        }
        else
        {   // nothing to blend with yet: the real picture right away
            ++m_statNoJob;
            Shown real; const bool da = pictureOut(m_snapBuf[endSlot], *cur, real); real.due = now;
            { std::lock_guard<std::mutex> l(m_showMx); for (Shown &x : m_show) dropShown(x); m_show.clear(); if (da) m_show.push_back(std::move(real)); }
            m_showCv.notify_one();
        }
        m_ifPrev = cur; m_snapCur = endSlot; m_haveSnap = true;
        m_statStepMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - now).count();
    }
    void finishJob(bool ohnePlan = false)
    {
        m_job.active = false;
        const auto j0 = std::chrono::steady_clock::now();
        ts2gs::InterpPlan plan;
        if (ohnePlan) { plan.ok = false; m_planRest.push_back(std::move(m_job.plan)); ++m_ueberN; }   // it ends by itself, nothing new is planned until then
        else plan = m_job.plan.get();
        const bool leerJob = m_job.leer; m_job.leer = false;
        if (!ohnePlan && !leerJob) m_planEma = m_planEma * 0.95 + double(m_job.st->blended) / 1000.0 * 0.05;   // (blended: the plan's time in us)
        else if (ohnePlan) m_planEma = std::max(m_planEma, std::chrono::duration<double, std::milli>(j0 - m_job.t0).count());
        static const ts2gs::InterpStats leer{}; const ts2gs::InterpStats &st = ohnePlan ? leer : *m_job.st;   // (the late plan still writes its own)
        const IFrame &C = *m_job.C;
        std::vector<Shown> batch;
        // interpolation (default): F(n-1) -> F(n), the real F(n) last (one logic frame behind).
        // extrapolation (TS2_GS_HZ_MODE=extra): the real F(n) first, then its motion carried on (no added delay,
        // wrong for a moment where the motion changes)
        static const bool extra = [] { const char *e = std::getenv("TS2_GS_HZ_MODE"); return e && std::strcmp(e, "extra") == 0; }();
        // 24 Dec 2026 (p72, Steam Deck OLED at 90 Hz: 119 pictures/s were made for a 90 Hz screen): the moments of the pictures lie on the
        // screen's own even grid. Before, a logic frame was cut into 2, 3 or 4 equal parts (90 Hz: always 2 = 120 a second; 144 Hz: 2, 2, 3, 2, 3), so
        // at 90, 144 and 165 Hz the steps of a motion were of different length and pictures were made that no screen could show.
        // t = part of the way F(n-1) -> F(n); 90 Hz: 2/3 | 1/3, 1 | 2/3 ... TS2_GS_HZ_RASTER=0 = equal parts as before.
        static const bool rasterAn = [] { const char *e = std::getenv("TS2_GS_HZ_RASTER"); return !(e && *e == '0'); }();
        const bool raster = rasterAn && !extra;
        const double pGitter = std::fabs(m_period * 59.94 - 1.0) < 0.12 ? 1.0 / 59.94 : m_period;   // a single late frame must not shift the grid
        // the in-between pictures must not take the GPU from the game: if drawing them takes too much of a logic frame
        // (high anti-aliasing on a weaker card), fewer per frame, down to none
        const double load = m_drawEma / std::max(1e-3, m_period * 1000.0);
        // what counts is the game: when its frames get longer than 1/60 s (and the drawing is a real part of it),
        // fewer in-between pictures; the drawing time alone is no reason (it includes waiting for the game's own work)
        const bool slow = m_period > 0.0174, slower = m_period > 0.0185, zuViel = (slow && load > 0.3) || load > 0.9;
        const double loadRoh = m_drawRoh / std::max(1e-3, m_period * 1000.0);   // at the rate of the moment, not "as if at full rate"
        if (raster)
        {   // too much for this card: every second or third picture of the screen, evenly, for at least ten seconds (240 -> 120, 165 -> 82) instead
            // of now and then one less, which makes the motion uneven. Where that would be below 75 (90 Hz): only the pause above.
            // What decides: the game gets slower, or a third of the pictures is ready after its moment. The drawing time alone says little:
            // a graphics card with little to do lowers its clock and then needs three times as long for the same picture.
            if (slow && loadRoh > 0.3) ++m_teilerN;
            if (++m_teilerF >= 60)
            {
                const uint64_t f = m_fertigAll.load(std::memory_order_relaxed), z = m_spaetAll.load(std::memory_order_relaxed), df = f - m_fertigStand, dz = z - m_spaetStand;
                m_fertigStand = f; m_spaetStand = z; m_teilerF = 0;
                const bool zuSpaet = df >= 30u && dz * 3u > df;
                m_teilerSchlecht = zuSpaet || m_teilerN >= 20 ? m_teilerSchlecht + 1 : 0; m_teilerN = 0;
                if (m_teilerSchlecht >= 2 && m_hz / (m_teiler + 1u) >= 75u)
                {
                    ++m_teiler; m_teilerSchlecht = 0; m_teilerRuhe = 0; m_rasterPos = 0;
                    std::fprintf(stderr, "[ts2gs] in-between frames: %u of %u pictures a second (%llu of the last %llu were late, logic frame %.1f ms)\n", m_hz.load() / m_teiler, m_hz.load(), (unsigned long long)dz, (unsigned long long)df, m_period * 1000.0);
                }
                else if (m_teiler > 1u)
                {
                    if (dz * 20u <= df && !slow) ++m_teilerRuhe; else m_teilerRuhe = 0;
                    if (m_teilerRuhe >= m_teilerWarte)
                    {   // ten quiet seconds: one step up again; when that does not hold, the next try comes later (20 s, 40 s, up to 5 minutes)
                        --m_teiler; m_teilerSchlecht = 0; m_teilerRuhe = 0; m_teilerWarte = std::min(300, m_teilerWarte * 2); m_rasterPos = 0;
                        std::fprintf(stderr, "[ts2gs] in-between frames: back to %u pictures a second\n", m_hz.load() / m_teiler);
                    }
                }
            }
        }
        const uint32_t hzE = std::max(61u, m_hz / (raster ? m_teiler : 1u));
        const double schritt = std::min(1.0, std::max(0.25, 1.0 / (double(hzE) * pGitter)));   // logic frames per shown picture
        float ts[5]; uint32_t nT = 0;
        if (raster)
        {
            if (!(m_rasterPos > 0.0 && m_rasterPos <= 1.0)) m_rasterPos = schritt;
            while (nT < 4u && m_rasterPos <= 1.02)
            {
                const bool voll = m_rasterPos >= 0.98;   // the real picture itself: nothing to draw again, and the grid starts from it
                ts[nT++] = voll ? 1.f : float(m_rasterPos);
                if (voll) { m_rasterPos = 1.0 + schritt; break; }
                m_rasterPos += schritt;
            }
            m_rasterPos -= 1.0;
        }
        // pictures per logic frame: hz / 60 on average (144 Hz: 2, 2, 3, 2, 3 ... = 2.4), all but the last in between
        m_cadence += double(m_hz) * m_period;
        uint32_t pics = raster ? nT : std::max(2u, std::min(4u, uint32_t(m_cadence)));
        if (!raster) m_cadence = std::min(1.0, std::max(0.0, m_cadence - double(pics)));
        bool nurEcht = false;
        if (!raster && zuViel) pics = std::min(pics, 2u);
        if (slower && load > 0.3) { pics = 1u; nurEcht = true; }
        if (!plan.ok)
        {
            pics = 1u; nurEcht = true; m_statCut += !ohnePlan && !leerJob;
            static int told = 0; if (!ohnePlan && !leerJob && told < 40) { ++told; std::fprintf(stderr, "[ts2gs] in-between frames: another scene or a jump of the camera at VBlank %llu (%.0f %% known), only the real picture\n", (unsigned long long)g_ps2xDetVsync.load(std::memory_order_relaxed), 100.0 * plan.known); }
        }   // p57: the two frames do not show the same scene (camera cut): only the real picture
        else for (int i = 0; i < 5; ++i) m_statParts[i] += uint64_t(plan.parts[i]);
        if (raster)
        {   // no in-between picture this time: the real one alone, and the grid starts from it
            if (nurEcht || !nT) { nT = 1u; ts[0] = 1.f; m_rasterPos = schritt; }
            pics = nT;
        }
        else { nT = 0; for (uint32_t k = 1; k < pics; ++k) ts[nT++] = extra ? 1.f + float(k) / float(pics) : float(k) / float(pics); }
        uint32_t n = 0; for (uint32_t k = 0; k < nT; ++k) n += ts[k] != 1.f;   // pictures to draw
        m_statIb += n; if (raster ? (nurEcht || m_teiler > 1u) : pics < uint32_t(std::max(2.0, double(m_hz) * m_period))) ++m_statThrottled;
        // grid (p72): every picture is due at its own moment and goes to the pacing thread as soon as it is drawn (with two in one logic frame the
        // first one used to wait for the second). The delay follows what the first picture of a frame needs on this machine (m_latNeed).
        const double rMin = rasterMin(hzE), latR = std::min(1.1 * m_period, std::max(0.5 * m_period, m_latNeed.load(std::memory_order_relaxed) + 0.001));
        const auto sek = [](double x) { return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(x)); };
        bool erstes = true;
        const auto raus = [&](Shown &&x)
        {
            x.due = m_job.takt + sek(latR + m_period * (double(x.t) - rMin)); x.inhalt = m_job.takt + sek(m_period * (double(x.t) - 1.0));
            x.nullpunkt = m_job.takt + sek(m_period * (double(x.t) - rMin));
            {
                std::lock_guard<std::mutex> l(m_showMx);
                if (erstes) while (!m_show.empty() && m_show.back().due >= x.due) { dropShown(m_show.back()); m_show.pop_back(); ++m_statDropped; ++m_dropAll; }
                m_show.push_back(std::move(x));
            }
            erstes = false; m_showCv.notify_one();
        };
        Shown real; real.sub = j0; const bool realDa = !raster && pictureOut(m_snapBuf[m_job.snapEnd], C, real); real.t = 1.f;
        if (extra && realDa) batch.push_back(std::move(real));
        uint32_t nr = 0;
        for (uint32_t k = 0; k < nT; ++k)
        {
            const float t = ts[k];
            if (raster && t == 1.f) { Shown sh; sh.sub = j0; sh.nr = int(++nr); if (pictureOut(m_snapBuf[m_job.snapEnd], C, sh)) raus(std::move(sh)); continue; }
            const auto q0 = std::chrono::steady_clock::now();
            m_mid.copyStateFrom(m_snapBuf[m_job.snapStart]);
            const auto q1 = std::chrono::steady_clock::now();
            replay(m_mid, C, &plan, t);
            const auto q2 = std::chrono::steady_clock::now();
            Shown sh; sh.sub = j0; sh.t = t; sh.nr = int(++nr) + (raster ? 0 : 1); if (pictureOut(m_mid, C, sh)) { if (raster) raus(std::move(sh)); else batch.push_back(std::move(sh)); }
            if (hzProf()) { m_prof[2] += std::chrono::duration<double, std::milli>(q1 - q0).count(); m_prof[3] += std::chrono::duration<double, std::milli>(q2 - q1).count(); m_prof[4] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - q2).count(); }
        }
        if (!extra && realDa) batch.push_back(std::move(real));
        // spread evenly over one logic frame, the real one last (late: from now on)
        const auto now = std::chrono::steady_clock::now();
        // fixed delay after the logic frame (60 % of one) so every batch starts at the same point of its frame;
        // a batch that is drawn later than that starts at once
        const auto lat = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(extra ? 0.0 : m_period * 0.6));
        const auto base = std::max(m_job.t0 + lat, now);
        if (!raster)
        {
            std::lock_guard<std::mutex> l(m_showMx);
            const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(m_period / double(std::max<size_t>(1, batch.size()))));
            // 22 Dec 2026 (code review + j5198: 144 Hz gave 119.9 pictures/s in a match, "dropped 241" per 10 s): a batch is spread
            // over one logic frame starting 60 % into it, so with three pictures the last one is due 27 % into the NEXT frame;
            // the next batch then threw it away although its time had not come yet. Pictures still due before the new batch
            // starts are kept and shown first (they are older, the order stays). TS2_GS_HZ_KEEP=0 = drop them as before.
            static const bool keep = [] { const char *e = std::getenv("TS2_GS_HZ_KEEP"); return !(e && *e == '0'); }();
            if (keep) { while (!m_show.empty() && m_show.back().due >= base) { dropShown(m_show.back()); m_show.pop_back(); ++m_statDropped; ++m_dropAll; } }
            else { m_statDropped += m_show.size(); for (Shown &x : m_show) dropShown(x); m_show.clear(); }
            for (size_t i = 0; i < batch.size(); ++i) { batch[i].inhalt = m_job.t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(m_period * (double(batch[i].t) - 1.0)));
                batch[i].due = base + step * int(i); m_show.push_back(std::move(batch[i])); }
        }
        m_showCv.notify_one();
        m_statPlans++; m_statMatched += st.matched; m_statPrims += C.prims.size(); m_statPlanMs += double(st.blended) / 1000.0;
        double drawMs = std::chrono::duration<double, std::milli>(now - j0).count();
        if (m_hzDirect.load(std::memory_order_relaxed) == 1) drawMs = std::max(drawMs, m_hzGpuMs.load(std::memory_order_relaxed) * double(pics));   // p56: nobody waits here any more, the GPU time counts
        m_statDrawMs += drawMs; m_drawRoh = m_drawRoh * 0.95 + drawMs * 0.05;
        if (n) m_drawEma = m_drawEma * 0.95 + drawMs * double(std::max(2u, uint32_t(m_hz * m_period + 0.5)) - 1u) / double(n) * 0.05;   // as if at full rate
        else m_drawEma *= 0.995;   // none drawn: try again now and then
        m_statLateMs += std::chrono::duration<double, std::milli>(j0 - m_job.t0).count();
        // 23 Dec 2026 (Steam Deck, 2x at 90 Hz: 581 of 585 in-between pictures came too late and were thrown away, the window got 58 pictures a
        // second instead of 60): when two thirds of them never reach the window for three seconds, they only cost time. Pause them like above.
        m_ibFenster += n;
        if (++m_fensterN >= 180u)
        {
            const uint64_t weg = m_dropAll.load(std::memory_order_relaxed) - m_dropStand;
            if (m_ibFenster >= 90u && weg * 3u >= uint64_t(m_ibFenster) * 2u && load > 0.95) m_hzNutzlos = true;
            m_fensterN = 0; m_ibFenster = 0; m_dropStand += weg;
        }
        for (int i = 0; i < 3; ++i) m_statRuns[i] += st.runs[i];
        if (m_statPlans % 600u == 0u)
        {
            const double secs = std::chrono::duration<double>(now - m_statSince).count(); m_statSince = now;
            const uint64_t shown = m_shownCount.exchange(0);
            std::fprintf(stderr, "[ts2gs] window: %.1f pictures/s, %.1f frame starts/s (%llu less than 10 ms apart), dropped %llu, no pair %llu, in-betweens %llu, throttled %llu (load %.2f)\n", secs > 0 ? double(shown) / secs : 0.0,
                         secs > 0 ? double(m_statBounds) / secs : 0.0, (unsigned long long)m_statShortBounds, (unsigned long long)m_statDropped.exchange(0),
                         (unsigned long long)m_statNoJob, (unsigned long long)m_statIb, (unsigned long long)m_statThrottled, m_drawEma / std::max(1e-3, m_period * 1000.0));
            m_statBounds = m_statShortBounds = m_statNoJob = m_statIb = m_statThrottled = 0;
            std::fprintf(stderr, "[ts2gs] in-between frames: %llu logic frames, %.1f %% of primitives matched, logic frame %.2f ms, plan %.2f ms (worker), "
                                 "boundary %.2f ms, drawn %.2f ms after it in %.2f ms, runs A %.0f C %.0f with partner key %.0f, prims %.0f\n",
                         (unsigned long long)m_statPlans, 100.0 * double(m_statMatched) / double(std::max<uint64_t>(1, m_statPrims)), m_period * 1000.0,
                         m_statPlanMs / 600.0, m_statStepMs / 600.0, m_statLateMs / 600.0, m_statDrawMs / 600.0, m_statRuns[0] / 600.0, m_statRuns[1] / 600.0, m_statRuns[2] / 600.0, double(m_statPrims) / 600.0);
            m_statRuns[0] = m_statRuns[1] = m_statRuns[2] = 0;
            if (hzProf()) { std::fprintf(stderr, "[ts2gs] in-between pictures, ms per logic frame: moving the primitives %.2f, drawing them %.2f, copy of the memory %.2f, whole replay %.2f, picture out %.2f\n", m_prof[0] / 600.0, m_prof[1] / 600.0, m_prof[2] / 600.0, m_prof[3] / 600.0, m_prof[4] / 600.0); for (double &v : m_prof) v = 0; }
            {
                uint64_t all = 0; for (uint64_t v : m_statParts) all += v; const double g = 100.0 / double(std::max<uint64_t>(1, all));
                std::fprintf(stderr, "[ts2gs] in-between plan: stands still %.1f %%, with the camera %.1f %%, rigid parts %.1f %%, own corners %.1f %%, no partner %.1f %%, camera cuts %llu\n",
                             g * double(m_statParts[0]), g * double(m_statParts[1]), g * double(m_statParts[2]), g * double(m_statParts[3]), g * double(m_statParts[4]), (unsigned long long)m_statCut);
                for (uint64_t &v : m_statParts) v = 0;
                m_statCut = 0;
            }
            m_statPlanMs = m_statStepMs = m_statDrawMs = m_statLateMs = 0; m_statMatched = m_statPrims = 0;
        }
        m_job.A.reset(); m_job.st.reset();
    }
    struct Job
    {
        bool active = false, leer = false; std::shared_ptr<IFrame> A, C; std::shared_ptr<ts2gs::InterpStats> st; std::future<ts2gs::InterpPlan> plan;
        int snapStart = 0, snapEnd = 1; std::chrono::steady_clock::time_point t0, takt;
    };
    struct Shown { std::vector<uint8_t> px; uint32_t w = 0, h = 0; std::chrono::steady_clock::time_point due; int ring = -1, nr = 1; float t = 1.f; std::chrono::steady_clock::time_point sub, inhalt{}, nullpunkt{}; };   // inhalt: the moment of the game the picture shows
    // p56: finished pictures wait here on the GPU until they are due. state: 0 free (drawing thread may fill it), 1 waiting or being shown
    struct HzOut { ts2gs::GpuGs::OutBuf b; std::atomic<int> state{0}; };
    HzOut m_hzOut[12]; std::atomic<int> m_hzDirect{0};   // 1 = the ring is in use (set by the pacing thread once it has its context)
    uint64_t m_statParts[5] = {0, 0, 0, 0, 0}, m_statCut = 0;   // p57
    std::atomic<double> m_hzGpuMs{0.0}; std::atomic<uint64_t> m_hzNoRing{0};
    void dropShown(Shown &x) { if (x.ring >= 0) { m_hzOut[x.ring].state.store(0, std::memory_order_release); x.ring = -1; } }
    bool pictureOut(ts2gs::GpuGs &g, const IFrame &f, Shown &sh)
    {
        if (m_hzDirect.load(std::memory_order_acquire) != 1) { readOut(g, f, sh.px, sh.w, sh.h); return true; }
        int k = -1; for (int i = 0; i < 12; ++i) if (m_hzOut[i].state.load(std::memory_order_acquire) == 0) { k = i; break; }
        if (k < 0) { m_hzNoRing.fetch_add(1, std::memory_order_relaxed); return false; }
        const uint64_t geo = m_dispGeom.load();
        uint32_t w = uint32_t(geo >> 48), h = uint32_t((geo >> 32) & 0xFFFF); if (w < 64u || h < 64u) { w = 512u; h = 448u; }
        const uint32_t fbw = m_dispFbw.load() ? m_dispFbw.load() : (f.fbw ? f.fbw : 8u);
        if (sh.sub == std::chrono::steady_clock::time_point{}) sh.sub = std::chrono::steady_clock::now();
        if (!g.presentToBuf(f.psm, f.fbp << 5, fbw, uint32_t((geo >> 16) & 0xFFFF), uint32_t(geo & 0xFFFF), w, h, m_hzOut[k].b)) return false;
        sh.w = m_hzOut[k].b.w; sh.h = m_hzOut[k].b.h; sh.ring = k; m_hzOut[k].state.store(1, std::memory_order_release);
        return true;
    }
    // pacing thread: the GPU is done with the picture (called as soon as it is the next one, so the wait is over before it is due)
    void waitRing(Shown &sh)
    {
        auto &b = m_hzOut[sh.ring].b;
        if (!b.fence) return;
        const auto st = ts2gs::glClientWaitSync(b.fence, 0, 0);
        if (st != 0x911A /* ALREADY_SIGNALED */) ts2gs::glClientWaitSync(b.fence, 0x1u, 100000000ull);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sh.sub).count() / double(std::max(1, sh.nr));   // GPU time per picture: it is the nr-th one handed over since sub
        ts2gs::glDeleteSync(b.fence); b.fence = nullptr;
        if (st != 0x911A) { const double a = m_hzGpuMs.load(std::memory_order_relaxed); m_hzGpuMs.store(a <= 0.0 ? ms : a * 0.95 + ms * 0.05, std::memory_order_relaxed); }
        else m_hzGpuMs.store(m_hzGpuMs.load(std::memory_order_relaxed) * 0.995, std::memory_order_relaxed);
    }
    void pace()
    {
        
#if !defined(_WIN32)
            pthread_setname_np(pthread_self(), "ts2gs-hz");
#endif
        if (ts2gs::glPaceCtx().makeCurrent && ts2gs::glPaceCtx().makeCurrent())
        { m_hzDirect.store(1, std::memory_order_release); std::fprintf(stderr, "[ts2gs] in-between frames: finished pictures stay on the GPU, own context for the pacing thread\n"); }
        else std::fprintf(stderr, "[ts2gs] in-between frames: no second context, pictures go through the CPU as before\n");

        for (;;)
        {
            Shown sh;
            {
                std::unique_lock<std::mutex> l(m_showMx);
                m_showCv.wait(l, [this] { return m_showQuit || !m_show.empty(); });
                if (m_showQuit) return;
                {   // p57: behind (the window or the way over the CPU is too slow for this rate): the picture that is due now, not the old ones
                    const auto t = std::chrono::steady_clock::now();
                    while (m_show.size() > 1 && m_show[1].due <= t) { dropShown(m_show.front()); m_show.pop_front(); ++m_statDropped; ++m_dropAll; m_fertigAll.fetch_add(1, std::memory_order_relaxed); m_spaetAll.fetch_add(1, std::memory_order_relaxed); }
                }
                const auto due = m_show.front().due;
                if (m_show.front().ring >= 0)
                {   // p56: taken out at once, so nobody drops it any more; the GPU's end is waited for here, then the due time
                    sh = std::move(m_show.front()); m_show.pop_front();
                    l.unlock(); waitRing(sh);
                    if (sh.nullpunkt != std::chrono::steady_clock::time_point{})
                    {
                        m_fertigAll.fetch_add(1, std::memory_order_relaxed); if (std::chrono::steady_clock::now() - due > std::chrono::microseconds(1500)) m_spaetAll.fetch_add(1, std::memory_order_relaxed);   // p72: the delay this picture would have needed to be in time; rises at once, falls slowly
                        const double d = std::chrono::duration<double>(std::chrono::steady_clock::now() - sh.nullpunkt).count(), a = m_latNeed.load(std::memory_order_relaxed);
                        if (d > 0.0 && d < 0.05) m_latNeed.store(d > a ? a + (d - a) * 0.3 : a - (a - d) * 0.003, std::memory_order_relaxed);
                    }
                    l.lock();
                    if (m_showCv.wait_until(l, due, [this] { return m_showQuit; })) return;
                }
                else
                {
                if (m_showCv.wait_until(l, due, [this] { return m_showQuit; })) return;
                if (m_show.empty() || m_show.front().due != due) continue;   // replaced by a newer batch meanwhile
                sh = std::move(m_show.front()); m_show.pop_front();
                }
            }
            {   // TS2_GS_HZ_LOG=n (tests): the first n pictures after TS2_GS_HZ_LOG_TICK: when shown and which moment of the game they show, in ms
                static std::atomic<long> rest{[] { const char *e = std::getenv("TS2_GS_HZ_LOG"); return e ? std::atol(e) : 0L; }()};
                static const uint64_t ab = [] { const char *e = std::getenv("TS2_GS_HZ_LOG_TICK"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }();
                if (rest.load(std::memory_order_relaxed) > 0 && g_ps2xDetVsync.load(std::memory_order_relaxed) >= ab && rest.fetch_sub(1) > 0)
                {
                    static const auto n0 = std::chrono::steady_clock::now(); const auto ms = [](std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
                    std::fprintf(stderr, "[hzlog] %.3f %.3f %.3f\n", ms(std::chrono::steady_clock::now() - n0), ms(sh.inhalt - n0), double(sh.t));
                }
            }
            if (sh.ring >= 0)
            {
                auto &b = m_hzOut[sh.ring].b; const size_t bytes = size_t(b.w) * b.h * 4u; int k = -1;
                static const bool dumpAn = std::getenv("TS2_GS_HZ_DUMP") != nullptr;
                if (ts2gs::sharedReadyFn() && !dumpAn) k = m_gpu.outToShared(b);
                if (k >= 0)
                {
                    ts2gs::sharedReadyFn()(k, int(b.w), int(b.h));
                    healthShown().fetch_add(1, std::memory_order_relaxed); m_shownCount.fetch_add(1, std::memory_order_relaxed);
                    lastShownMs().store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
                    dropShown(sh); continue;
                }
                sh.px.resize(bytes); ts2gs::glGetNamedBufferSubData(b.buf, 0, std::ptrdiff_t(bytes), sh.px.data());
                dropShown(sh);   // the way over the CPU from here on, on this thread
            }
            static const char *dump = std::getenv("TS2_GS_HZ_DUMP");   // tests: 12 shown pictures from TS2_GS_HZ_DUMP_FROM (3000) as PPM
            if (dump && sh.w)
            {
                static uint64_t n = 0;
                {   // TS2_GS_HZ_DUMP_TICK=<VBlank>: counted from there (tests with inputs by VBlank), then TS2_GS_HZ_DUMP_FROM is not used
                    static const uint64_t tick = [] { const char *e = std::getenv("TS2_GS_HZ_DUMP_TICK"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }();
                    if (tick) { static uint64_t c = 0; n = g_ps2xDetVsync.load(std::memory_order_relaxed) >= tick ? ++c : 0ull; } else ++n;
                }
                static const uint64_t from = [] { const char *e = std::getenv("TS2_GS_HZ_DUMP_FROM"); return e ? std::strtoull(e, nullptr, 10) : std::getenv("TS2_GS_HZ_DUMP_TICK") ? 1ull : 3000ull; }();
                static const uint64_t cnt = [] { const char *e = std::getenv("TS2_GS_HZ_DUMP_N"); return e ? std::strtoull(e, nullptr, 10) : 12ull; }();
                if (n >= from && n < from + cnt)
                {
                    char nm[512]; std::snprintf(nm, sizeof nm, "%s/hz_%05llu.ppm", dump, (unsigned long long)n);
                    if (std::FILE *o = std::fopen(nm, "wb"))
                    {
                        std::fprintf(o, "P6\n%u %u\n255\n", sh.w, sh.h);
                        static std::vector<uint8_t> rgb; rgb.resize(size_t(sh.w) * sh.h * 3u);
                        for (size_t i = 0, e = size_t(sh.w) * sh.h; i < e; ++i) { rgb[i * 3] = sh.px[i * 4]; rgb[i * 3 + 1] = sh.px[i * 4 + 1]; rgb[i * 3 + 2] = sh.px[i * 4 + 2]; }
                        std::fwrite(rgb.data(), 1, rgb.size(), o);
                        std::fclose(o);
                    }
                }
            }
            if (FrameSink f = sink().load(); f && sh.w)
            {
                f(sh.px.data(), int(sh.w), int(sh.h), int(sh.w * 4u));
                m_shownCount.fetch_add(1, std::memory_order_relaxed);
                lastShownMs().store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
            }
        }
    }
    // 22 Dec 2026 (GTX 1050 laptop, w035: 165 Hz in the menu gave 38.6 pictures/s and the game ran at 31 instead of 60
    // logic frames per second): fewer in-between pictures were already drawn under load, but the machinery itself (memory
    // state copy at every frame boundary 10 ms, read-out and plan 13 ms on that card) stayed on, so the game stayed slow.
    // Now the in-between frames PAUSE completely when the game cannot hold 60 with them: m_hz goes to 0 and the normal
    // 60 Hz path takes over (as if they were off). They are tried again 30 s, 90 s and 300 s later, and 10 s after a
    // change between menu and level; after three failed tries the pause holds until that changes. TS2_GS_HZ_AUTO=0 = off.
    std::atomic<uint32_t> m_hz{0};
    bool m_hzNutzlos = false; uint32_t m_fensterN = 0, m_ibFenster = 0; uint64_t m_dropStand = 0; std::atomic<uint64_t> m_dropAll{0};   // most in-between pictures come too late
    std::vector<std::future<ts2gs::InterpPlan>> m_planRest; uint32_t m_ueberN = 0, m_ueberF = 0; double m_planEma = 2.0;   // p73: plans that were not ready in time
    double m_verlMs = 0; int m_verlN = 0; uint32_t m_teiler = 1; int m_teilerN = 0, m_teilerF = 0, m_teilerSchlecht = 0, m_teilerRuhe = 0, m_teilerWarte = 10;   // p72
    std::atomic<uint64_t> m_fertigAll{0}, m_spaetAll{0}; uint64_t m_fertigStand = 0, m_spaetStand = 0;
    uint32_t m_hzWant = 0; int m_hzSlowN = 0, m_hzTries = 0; bool m_hzSkipFirst = false, m_hzMenuAt = false, m_hzTold = false;
    std::chrono::steady_clock::time_point m_hzRetryAt{}, m_hzSeit = std::chrono::steady_clock::now(); int m_hzVers[2] = {0, 0};
    static bool hzAuto() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HZ_AUTO"); return !(e && *e == '0'); }(); return on; }
    void hzPause(std::chrono::steady_clock::time_point now)
    {
        if (m_job.active) { if (m_job.plan.valid()) m_planRest.push_back(std::move(m_job.plan)); m_job.active = false; }   // (p73: not waited for)
        m_ifCur = IFrame{}; m_ifPrev.reset(); m_haveSnap = false;
        { std::lock_guard<std::mutex> l(m_showMx); for (Shown &x : m_show) dropShown(x); m_show.clear(); }
        const bool menu = ts2gs::GpuGs::menuHint().load(std::memory_order_relaxed);
        // 24 Dec 2026 (p73, GTX 1050: 20 tries in three minutes, every step between menu and level began a new count): menu and level each keep their own
        // count of failed tries; it starts again only after the in-between frames held for 30 seconds there.
        if (now - m_hzSeit > std::chrono::seconds(30)) m_hzVers[menu] = 0;
        m_hzMenuAt = menu; m_hzTries = m_hzVers[menu]++;
        static const int waitS[3] = {30, 90, 300};
        const int w = m_hzTries < 3 ? waitS[m_hzTries] : 0;
        m_hzRetryAt = w ? now + std::chrono::seconds(w) : std::chrono::steady_clock::time_point::max();
        ++m_hzTries;
        std::fprintf(stderr, "[ts2gs] in-between frames paused: %s (%.0f logic frames per second, %.1f ms each). %s\n",
                     m_hzNutzlos ? "most of them were ready too late to be shown" : "with them the game got slower", 1.0 / std::max(1e-3, m_period), m_period * 1000.0, w ? (w == 30 ? "Next try in 30 s." : w == 90 ? "Next try in 90 s." : "Next try in 300 s.") : "No more tries until the game changes between menu and level.");
        if (!m_hzTold && ts2gs::textFn()) { m_hzTold = true; ts2gs::textFn()(11, "In-between frames paused: this graphics card is too slow for them here."); }
        m_hzSlowN = 0; m_hzNutzlos = false; m_fensterN = 0; m_ibFenster = 0; m_hz = 0; hzState().store(2); interpOn().store(false);
    }
    void hzMaybeResume()
    {   // on the GL thread between jobs, only while paused
        const auto now = std::chrono::steady_clock::now();
        const bool menu = ts2gs::GpuGs::menuHint().load(std::memory_order_relaxed);
        if (menu != m_hzMenuAt)
        {
            m_hzMenuAt = menu; m_hzTries = m_hzVers[menu]; static const int warte[4] = {10, 30, 90, 300};
            m_hzRetryAt = now + std::chrono::seconds(warte[std::min(m_hzTries, 3)]);
        }
        if (now < m_hzRetryAt) return;
        m_ifCur = IFrame{}; m_ifPrev.reset(); m_haveSnap = false; m_job.active = false;
        m_cadence = 0; m_rasterPos = 0; m_period = 1.0 / 60.0; m_drawEma = 0; m_drawRoh = 0; m_hzSlowN = 0; m_verlN = 0; m_verlMs = 0; m_ueberN = m_ueberF = 0; m_teiler = 1; m_teilerN = 0; m_teilerF = 0; m_teilerSchlecht = 0; m_teilerRuhe = 0; m_lastBoundary = now; m_hzNutzlos = false; m_fensterN = 0; m_ibFenster = 0; m_dropStand = m_dropAll.load(std::memory_order_relaxed);
        // 22 Dec 2026 (code review): while paused the big direct path ran (2x and up, FSR, effects) and left a shared slot and
        // two read-back slots pending. The 1x branch that runs from now on never looks at them, so at the NEXT pause the direct
        // path found them again and handed a picture from before this retry to the window for one frame. Dropped here; the
        // direct path starts its ring from scratch (same state as at the very first frame).
        m_shSlot = -1; m_pres[0] = m_pres[1] = -1; m_presDim[0] = m_presDim[1] = m_presDim[2] = m_presDim[3] = 0; m_bigPtr = nullptr; m_bigBytes = 0;
        m_hzSkipFirst = true;   // recording starts in the middle of a logic frame: that first, incomplete one is not used for in-betweens
        m_hz = m_hzWant; hzState().store(1); interpOn().store(true); m_hzSeit = now;
        std::fprintf(stderr, "[ts2gs] in-between frames: trying again (try %d)\n", m_hzTries + 1);
    }
public:
    static std::atomic<int> &hzState() { static std::atomic<int> s{0}; return s; }   // 0 = off, 1 = on, 2 = paused (too slow)
private:
    IFrame m_ifCur; std::shared_ptr<IFrame> m_ifPrev;
    ts2gs::GpuGs m_snapBuf[2], m_mid;   // memory states at logic frame starts (ping-pong); scratch for in-between frames
    int m_snapCur = 0; bool m_haveSnap = false;
    Job m_job;
    std::atomic<uint32_t> m_disp[2] = {~0u, ~0u}; std::atomic<uint64_t> m_dispGeom{0}; std::atomic<uint32_t> m_dispFbw{0};
    std::chrono::steady_clock::time_point m_lastBoundary{}; double m_period = 1.0 / 60.0;
    uint64_t m_statPlans = 0, m_statMatched = 0, m_statPrims = 0; double m_statPlanMs = 0, m_statStepMs = 0, m_statDrawMs = 0, m_statLateMs = 0; double m_statRuns[3] = {0, 0, 0};
    std::mutex m_showMx; std::condition_variable m_showCv; std::deque<Shown> m_show; bool m_showQuit = false;
    std::thread m_pacer;

    ts2gs::GpuGs m_gpu;            // only touched on m_thread
    GSCpuBackend m_helper;         // presentation, local->host and transfer state on the mirror
    std::vector<uint8_t> m_mirror, m_back;
    uint8_t *m_host = nullptr; uint32_t m_hostSize = 0;
    std::thread m_thread;
    std::mutex m_mx; std::condition_variable m_cv; std::deque<std::function<void()>> m_q;
    std::atomic<uint64_t> m_koopDropped{0};   // primitives of hidden co-op views not drawn (Submit)
    std::vector<GSPrimitiveBatch> m_batchBuf;
    std::vector<GSPrimitiveBatch> m_stage;   // parse thread only (see Submit)
    std::vector<ClutCmd> m_stageClut;        // parse thread only: palette loads between the staged primitives
    std::vector<ClutCmd> m_batchClut;        // guarded by m_mx: palette loads between the primitives of m_batchBuf
    bool m_kick = false;                     // guarded by m_mx: new primitives for an idle GL thread
    bool m_jobWait = false;                  // guarded by m_mx: the GL thread waits with in-between pictures pending
    bool m_quit = false, m_ok = false, m_waiting = false, m_urgent = false;
    mutable std::recursive_mutex m_mirrorMx;
    std::atomic<double> m_waitMs{0.0}; double m_statSub = 0, m_statFl = 0; uint64_t m_statPr = 0, m_statTe = 0; double m_statRaster = 0, m_statWait = 0; uint64_t m_statN = 0, m_statPasses = 0, m_statFills = 0;
    bool m_ownXfer = false; GSTransferSnapshot m_xfer{}; GSTransferCommand m_xferCmd{};
    struct DlEntry { std::shared_future<void> ready; std::vector<uint8_t> bytes; bool fast = false; uint64_t key = 0;
                     std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now(), tDone = t0; };   // asked for / bytes there (written before the promise is set)
    // 22 Dec 2026 late (Steam Deck job 0168: at 2x the game waits 240 ms a second for 6 read-backs a second): every 10 s in which
    // the waits were more than 50 ms a second, how many read-backs took the result of the same one a frame before and how many
    // had none and waited for their own frame. Called with m_mirrorMx held.
    void dlNote(bool own, double waitMs, double ageMs, double tookMs)
    {
        m_dlnAge += ageMs; m_dlnTook += tookMs; m_dlnTookMax = std::max(m_dlnTookMax, tookMs);
        const auto now = std::chrono::steady_clock::now();
        if (own) { ++m_dlnOwn; m_dlnOwnMs += waitMs; } else { ++m_dlnOld; m_dlnOldMs += waitMs; }
        if (now - m_dlnT0 < std::chrono::seconds(10)) return;
        static const bool always = std::getenv("TS2_GS_DLLOG") != nullptr;
        if (m_dlnOwnMs + m_dlnOldMs > 500.0 || always)
        {
            const double n = double(std::max(1u, m_dlnOwn + m_dlnOld));
            std::fprintf(stderr, "[ts2gs] read-backs, last 10 s: %u took the result of the same one before (waited %.0f ms in all), %u had none before and waited for their own (%.0f ms in all) | "
                         "the one taken was %.1f ms old when the game asked, a read-back took %.1f ms from its start until its bytes were there (longest %.0f ms)\n",
                         m_dlnOld, m_dlnOldMs, m_dlnOwn, m_dlnOwnMs, m_dlnAge / n, m_dlnTook / n, m_dlnTookMax);
        }
        m_dlnT0 = now; m_dlnOwn = m_dlnOld = 0; m_dlnOwnMs = m_dlnOldMs = 0.0; m_dlnAge = m_dlnTook = m_dlnTookMax = 0.0;
    }
    std::chrono::steady_clock::time_point m_dlnT0 = std::chrono::steady_clock::now(); uint32_t m_dlnOwn = 0, m_dlnOld = 0; double m_dlnOwnMs = 0.0, m_dlnOldMs = 0.0, m_dlnAge = 0.0, m_dlnTook = 0.0, m_dlnTookMax = 0.0;
    struct DlAsync { int slot; std::shared_ptr<DlEntry> entry; std::shared_ptr<std::promise<void>> done; };
    std::deque<DlAsync> m_dlAsync;   // GL thread only
    void pollDownloads(bool wait)
    {
        while (!m_dlAsync.empty())
        {
            DlAsync &a = m_dlAsync.front();
            if (!m_gpu.downloadPoll(a.slot, a.entry->bytes, wait)) return;
            a.entry->fast = true; a.entry->tDone = std::chrono::steady_clock::now(); a.done->set_value();
            m_dlAsync.pop_front();
            wait = false;
        }
    }
    std::deque<std::shared_ptr<DlEntry>> m_dlHist;   // TS2_GS_DL_LATE: the last downloads (guarded by m_mirrorMx)
    std::mutex m_dlLatestMx; std::vector<uint8_t> m_dlLatest; uint64_t m_dlLatestSeq = 0;
    std::vector<uint8_t> m_dlBack, m_dlBytes; size_t m_dlPos = 0; bool m_dlFast = false; std::shared_future<void> m_dlReady; bool m_dlPending = false, m_dlActive = false;
    GSCpuBackend m_dlHelper;
    std::vector<uint8_t> m_presentBuf;   // local->host bytes, made on the GL thread from the read-back copy
    std::atomic<bool> m_dirty{false};
};
