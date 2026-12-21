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
                    m_hz = std::max(60u, hzWanted()); interpOn().store(true);
                    std::fprintf(stderr, "[ts2gs] in-between frames: %u Hz (%u per logic frame)\n", m_hz, inBetweens());
                    m_pacer = std::thread([this] { pace(); });
                }
                else std::fprintf(stderr, "[ts2gs] in-between frames: second renderer did not start, off\n");
            }
            started.set_value(good);
            if (good) run();
        });
        m_ok = ok.get();
        if (!m_ok) { m_thread.join(); std::fprintf(stderr, "[ts2gs] GPU renderer did not start\n"); }
        else { std::fprintf(stderr, "[ts2gs] GPU renderer running\n"); s_stageInst.store(this, std::memory_order_release); }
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
    // primitives are collected in blocks (one queue entry per 1024, not one heap object per primitive)
    void Submit(const GSPrimitiveBatch &b) override
    {
        // 12 Dec 2026 (user: "why do we still render player 1 hidden on player 2's PC"): in online co-op the other players'
        // views must still run on the game side (drawing them changes game state: j3588 desynced without), but what they
        // send to the GS only ever reaches the one pixel corner scissor 511,447 (ps2xKoopSciFix). Those primitives are
        // dropped here, before the renderer sorts or draws them: the game computes the same, the renderer does only the
        // own view. TS2_KOOP_GSDROP=0 = draw them as before.
        {
            extern std::atomic<uint64_t> g_ps2xKoopVersteckTick;
            static const bool drop = [] { const char *e = std::getenv("TS2_KOOP_GSDROP"); return !(e && *e == '0'); }();
            const auto &sc = b.state.context.scissor;
            if (drop && sc.x0 == 511 && sc.x1 == 511 && sc.y0 == 447 && sc.y1 == 447 && g_ps2xKoopVersteckTick.load(std::memory_order_relaxed) != 0u)
            { ++m_koopDropped; return; }
        }
        // 16 Dec 2026 (profiler j4680: lock and unlock per primitive were ~9 % of the parse thread): primitives are collected
        // in a buffer only the parse thread touches and handed over under the lock in blocks of 128 (and before every
        // other command, so the order stays the same). TS2_GS_STAGE=0 = one lock per primitive as before.
        bool wake = false;
        if (t_stageThread)
        {
            if (m_stage.capacity() < 128u) m_stage.reserve(128u);
            m_stage.push_back(b);
            m_dirty = true;
            if (m_stage.size() < 128u) return;
            std::lock_guard<std::mutex> l(m_mx);
            moveStageLocked();
            if (m_batchBuf.size() >= 1024u) { enqueueBatchesLocked(); wake = m_waiting; }
            else wake = m_waiting && m_q.empty();   // an idle GL thread takes what is there
        }
        else
        {
            std::lock_guard<std::mutex> l(m_mx);
            m_batchBuf.push_back(b);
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
        if (!g || !t_stageThread || g->m_stage.empty()) return;
        bool wake;
        { std::lock_guard<std::mutex> l(g->m_mx); g->moveStageLocked(); wake = g->m_waiting; }
        if (wake) g->m_cv.notify_one();
    }
    // the parse thread's collected primitives into the shared block (m_mx held)
    void moveStageLocked()
    {
        if (m_stage.empty()) return;
        if (m_batchBuf.empty()) { m_batchBuf.swap(m_stage); }
        else { m_batchBuf.insert(m_batchBuf.end(), m_stage.begin(), m_stage.end()); }
        m_stage.clear();
    }
    void LoadClut(const GSTex0Reg &t, const GSTexClutReg &c) override { push([this, t, c] { if (m_hz) { m_ifCur.note(3, uint32_t(m_ifCur.cluts.size())); m_ifCur.cluts.push_back({t, c}); } m_gpu.loadClut(t, c); }); }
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
                    if (k == -2) { entry->fast = true; done->set_value(); return; }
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
                                ts2gs::sharedReadyFn()(m_shSlot, int(sw), int(sh));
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
            if (!e) e = m_dlHist.back();
            const auto w0 = std::chrono::steady_clock::now();
            e->ready.wait();
            m_waitMs = m_waitMs.load() + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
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
    void enqueueBatchesLocked()
    {
        if (m_batchBuf.empty()) return;
        // 16 Dec 2026 (CPU study): a block of 1024 primitives is ~350 KB, above malloc's mmap threshold, so every block was a
        // fresh mmap (page faults while the parse thread filled it) and a munmap on the GL thread. Blocks are recycled now.
        static const bool pool = [] { const char *e = std::getenv("TS2_GS_BATCHPOOL"); return e && *e == '1'; }();   // measured 16 Dec (j4647): no gain, off by default
        std::shared_ptr<std::vector<GSPrimitiveBatch>> v;
        if (pool && !m_batchPool.empty()) { v = std::move(m_batchPool.back()); m_batchPool.pop_back(); }
        else v = std::make_shared<std::vector<GSPrimitiveBatch>>();
        v->swap(m_batchBuf);   // m_batchBuf gets the recycled block's capacity
        if (m_batchBuf.capacity() < 1024) m_batchBuf.reserve(1024);
        m_q.push_back([this, v] {
            for (const auto &b : *v) { if (m_hz) interpPrim(b); m_gpu.lastWasFeedback = false; m_gpu.submit(b); }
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
                    m_cv.wait_for(l, std::chrono::microseconds(500), [this] { return m_quit || !m_q.empty(); });
                    const bool ready = m_job.plan.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                    const bool late = ready && std::chrono::steady_clock::now() - m_job.t0 > std::chrono::milliseconds(3);
                    if ((m_q.empty() && ready) || late) { l.unlock(); finishJob(); continue; }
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
                        m_cv.wait_for(l, std::chrono::microseconds(us), [this] { return m_quit || m_urgent || m_q.size() >= 32u; });
                    }
                    else
                    { ++m_thIdle; m_cv.wait_for(l, std::chrono::milliseconds(1), [this] { return m_quit || m_urgent || m_q.size() >= 32u; }); }
                    m_waiting = false;
                    if (m_q.empty()) enqueueBatchesLocked();   // primitives that came in meanwhile
                }
                m_urgent = false;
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
    std::vector<uint8_t> m_bigBuf;
    const uint8_t *m_presPtr = nullptr, *m_bigPtr = nullptr; size_t m_presBytes = 0, m_bigBytes = 0;   // 16 Dec: shown pictures (mapped ring slot or the vectors)
    int m_shSlot = -1;   // zero copy: shared slot filled last frame, handed to the bridge when done
    int m_pres[2] = {-1, -1}; uint32_t m_presDim[4] = {0, 0, 0, 0}; int m_pres1 = -1; uint32_t m_pres1Dim[2] = {0, 0}, m_last1Dim[2] = {0, 0};   // 17 Dec: the 1x picture's ring slot (no effects, no upscaling)   // pending read-backs of the shown picture (1x, real size)
    double m_cadence = 0, m_drawEma = 0; uint64_t m_statBounds = 0, m_statShortBounds = 0, m_statNoJob = 0, m_statIb = 0, m_statThrottled = 0; std::atomic<uint64_t> m_statDropped{0}; std::atomic<uint64_t> m_shownCount{0}; std::chrono::steady_clock::time_point m_statSince = std::chrono::steady_clock::now();
public:
    static std::atomic<bool> &interpOn() { static std::atomic<bool> b{false}; return b; }
    // the in-between pacing showed a picture within the last 100 ms (otherwise the normal 60 Hz picture is shown)
    static bool interpShowing()
    {
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return (interpOn().load() || directOn().load()) && now - lastShownMs().load() < 100;
    }
    static std::atomic<bool> &directOn() { static std::atomic<bool> b{false}; return b; }   // 2x / FSR pictures sent at the latch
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
    void replay(ts2gs::GpuGs &g, const IFrame &f, const ts2gs::InterpPlan *plan, float t)
    {
        for (const auto &o : f.order)
            switch (o.first)
            {
            case 2: if (plan) g.submit(ts2gs::inBetweenPrim(*plan, f.prims[o.second], o.second, t)); else g.submit(f.prims[o.second]); break;
            case 3: g.loadClut(f.cluts[o.second].first, f.cluts[o.second].second); break;
            case 4: g.beginTransfer(f.transfers[o.second]); break;
            case 5: g.upload(f.uploads[o.second].data(), uint32_t(f.uploads[o.second].size())); break;
            case 10: g.clear(f.clears[o.second].first, f.clears[o.second].second); break;
            case 11: { const uint32_t a[6] = {f.writes[o.second][0], f.writes[o.second][1], f.writes[o.second][2], f.writes[o.second][3], f.writes[o.second][4], f.writes[o.second][5]}; g.writeVram(a); break; }
            case 12: g.reset(); break;
            default: break;
            }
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
        if (m_job.active) finishJob();   // (its memory states are about to be reused)
        const int endSlot = m_snapCur ^ 1;
        m_snapBuf[endSlot].copyStateFrom(m_gpu);
        auto cur = std::make_shared<IFrame>(std::move(m_ifCur)); m_ifCur = IFrame{};
        if (m_hz > 60u && m_haveSnap && m_ifPrev && !m_ifPrev->prims.empty() && !cur->prims.empty() && m_ifPrev->fbp != ~0u)
        {
            m_job.A = m_ifPrev; m_job.C = cur; m_job.snapStart = m_snapCur; m_job.snapEnd = endSlot; m_job.t0 = now;
            m_job.st = std::make_shared<ts2gs::InterpStats>();
            auto A = m_job.A, C = cur; auto st = m_job.st;
            m_job.plan = std::async(std::launch::async, [A, C, st] {
                const auto p0 = std::chrono::steady_clock::now();
                ts2gs::InterpPlan p = ts2gs::planInBetween(A->prims, C->prims, C->fbp, *st, A->fbp);
                st->blended = uint64_t(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - p0).count());   // (reused: plan time in us)
                return p; });
            m_job.active = true;
        }
        else
        {   // nothing to blend with yet: the real picture right away
            ++m_statNoJob;
            Shown real; readOut(m_snapBuf[endSlot], *cur, real.px, real.w, real.h); real.due = now;
            { std::lock_guard<std::mutex> l(m_showMx); m_show.clear(); m_show.push_back(std::move(real)); }
            m_showCv.notify_one();
        }
        m_ifPrev = cur; m_snapCur = endSlot; m_haveSnap = true;
        m_statStepMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - now).count();
    }
    void finishJob()
    {
        m_job.active = false;
        const auto j0 = std::chrono::steady_clock::now();
        const ts2gs::InterpPlan plan = m_job.plan.get();
        const ts2gs::InterpStats &st = *m_job.st;
        const IFrame &C = *m_job.C;
        std::vector<Shown> batch;
        // pictures per logic frame: hz / 60 on average (144 Hz: 2, 2, 3, 2, 3 ... = 2.4), all but the last in between
        m_cadence += double(m_hz) * m_period;
        uint32_t pics = std::max(2u, std::min(4u, uint32_t(m_cadence)));
        m_cadence = std::min(1.0, std::max(0.0, m_cadence - double(pics)));
        // the in-between pictures must not take the GPU from the game: if drawing them takes too much of a logic frame
        // (high anti-aliasing on a weaker card), fewer per frame, down to none
        const double load = m_drawEma / std::max(1e-3, m_period * 1000.0);
        // what counts is the game: when its frames get longer than 1/60 s (and the drawing is a real part of it),
        // fewer in-between pictures; the drawing time alone is no reason (it includes waiting for the game's own work)
        const bool slow = m_period > 0.0174, slower = m_period > 0.0185;
        if ((slow && load > 0.3) || load > 0.9) pics = std::min(pics, 2u);
        if (slower && load > 0.3) pics = 1u;
        const uint32_t n = pics - 1u;
        m_statIb += n; if (pics < uint32_t(std::max(2.0, double(m_hz) * m_period))) ++m_statThrottled;
        // interpolation (default): F(n-1) -> F(n), the real F(n) last (one logic frame behind).
        // extrapolation (TS2_GS_HZ_MODE=extra): the real F(n) first, then its motion carried on (no added delay,
        // wrong for a moment where the motion changes)
        static const bool extra = [] { const char *e = std::getenv("TS2_GS_HZ_MODE"); return e && std::strcmp(e, "extra") == 0; }();
        Shown real; readOut(m_snapBuf[m_job.snapEnd], C, real.px, real.w, real.h);
        if (extra) batch.push_back(std::move(real));
        for (uint32_t k = 1; k <= n; ++k)
        {
            const float t = extra ? 1.f + float(k) / float(n + 1u) : float(k) / float(n + 1u);
            m_mid.copyStateFrom(m_snapBuf[m_job.snapStart]);
            replay(m_mid, C, &plan, t);
            Shown sh; readOut(m_mid, C, sh.px, sh.w, sh.h); batch.push_back(std::move(sh));
        }
        if (!extra) batch.push_back(std::move(real));
        // spread evenly over one logic frame, the real one last (late: from now on)
        const auto now = std::chrono::steady_clock::now();
        // fixed delay after the logic frame (60 % of one) so every batch starts at the same point of its frame;
        // a batch that is drawn later than that starts at once
        const auto lat = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(extra ? 0.0 : m_period * 0.6));
        const auto base = std::max(m_job.t0 + lat, now);
        {
            std::lock_guard<std::mutex> l(m_showMx);
            const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(m_period / double(batch.size())));
            m_statDropped += m_show.size();
            m_show.clear();
            for (size_t i = 0; i < batch.size(); ++i) { batch[i].due = base + step * int(i); m_show.push_back(std::move(batch[i])); }
        }
        m_showCv.notify_one();
        m_statPlans++; m_statMatched += st.matched; m_statPrims += C.prims.size(); m_statPlanMs += double(st.blended) / 1000.0;
        const double drawMs = std::chrono::duration<double, std::milli>(now - j0).count();
        m_statDrawMs += drawMs;
        if (n) m_drawEma = m_drawEma * 0.95 + drawMs * double(std::max(2u, uint32_t(m_hz * m_period + 0.5)) - 1u) / double(n) * 0.05;   // as if at full rate
        else m_drawEma *= 0.995;   // none drawn: try again now and then
        m_statLateMs += std::chrono::duration<double, std::milli>(j0 - m_job.t0).count();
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
            m_statPlanMs = m_statStepMs = m_statDrawMs = m_statLateMs = 0; m_statMatched = m_statPrims = 0;
        }
        m_job.A.reset(); m_job.st.reset();
    }
    struct Job
    {
        bool active = false; std::shared_ptr<IFrame> A, C; std::shared_ptr<ts2gs::InterpStats> st; std::future<ts2gs::InterpPlan> plan;
        int snapStart = 0, snapEnd = 1; std::chrono::steady_clock::time_point t0;
    };
    struct Shown { std::vector<uint8_t> px; uint32_t w = 0, h = 0; std::chrono::steady_clock::time_point due; };
    void pace()
    {
        
#if !defined(_WIN32)
            pthread_setname_np(pthread_self(), "ts2gs-hz");
#endif

        for (;;)
        {
            Shown sh;
            {
                std::unique_lock<std::mutex> l(m_showMx);
                m_showCv.wait(l, [this] { return m_showQuit || !m_show.empty(); });
                if (m_showQuit) return;
                const auto due = m_show.front().due;
                if (m_showCv.wait_until(l, due, [this] { return m_showQuit; })) return;
                if (m_show.empty() || m_show.front().due != due) continue;   // replaced by a newer batch meanwhile
                sh = std::move(m_show.front()); m_show.pop_front();
            }
            static const char *dump = std::getenv("TS2_GS_HZ_DUMP");   // tests: 12 shown pictures from TS2_GS_HZ_DUMP_FROM (3000) as PPM
            if (dump && sh.w)
            {
                static uint64_t n = 0; ++n;
                static const uint64_t from = [] { const char *e = std::getenv("TS2_GS_HZ_DUMP_FROM"); return e ? std::strtoull(e, nullptr, 10) : 3000ull; }();
                if (n >= from && n < from + 12)
                {
                    char nm[512]; std::snprintf(nm, sizeof nm, "%s/hz_%05llu.ppm", dump, (unsigned long long)n);
                    if (std::FILE *o = std::fopen(nm, "wb"))
                    {
                        std::fprintf(o, "P6\n%u %u\n255\n", sh.w, sh.h);
                        for (size_t i = 0; i < size_t(sh.w) * sh.h; ++i) std::fwrite(&sh.px[i * 4], 1, 3, o);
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
    uint32_t m_hz = 0;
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
    bool m_quit = false, m_ok = false, m_waiting = false, m_urgent = false;
    mutable std::recursive_mutex m_mirrorMx;
    std::atomic<double> m_waitMs{0.0}; double m_statSub = 0, m_statFl = 0; uint64_t m_statPr = 0, m_statTe = 0; double m_statRaster = 0, m_statWait = 0; uint64_t m_statN = 0, m_statPasses = 0, m_statFills = 0;
    bool m_ownXfer = false; GSTransferSnapshot m_xfer{}; GSTransferCommand m_xferCmd{};
    struct DlEntry { std::shared_future<void> ready; std::vector<uint8_t> bytes; bool fast = false; uint64_t key = 0; };
    struct DlAsync { int slot; std::shared_ptr<DlEntry> entry; std::shared_ptr<std::promise<void>> done; };
    std::deque<DlAsync> m_dlAsync;   // GL thread only
    void pollDownloads(bool wait)
    {
        while (!m_dlAsync.empty())
        {
            DlAsync &a = m_dlAsync.front();
            if (!m_gpu.downloadPoll(a.slot, a.entry->bytes, wait)) return;
            a.entry->fast = true; a.done->set_value();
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
