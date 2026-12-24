#pragma once
// Own TS2 renderer, step 1 (10 Dec): GS command recorder. Wraps the real raster backend, forwards every call unchanged
// and writes the whole command stream the frontend produces (primitives with their full draw state, CLUT loads,
// transfers with their data, flushes, clears, presentations) into one file, plus the picture the reference backend
// presents for every frame. Input and reference for the native GPU renderer (tools/ts2gs), developed and checked
// offline frame by frame against the reference picture.
//   TS2_GSREC=<file>            record
//   TS2_GSREC_FROM=<n>          first presentation to record (default 0); the VRAM is snapshotted there
//   TS2_GSREC_FRAMES=<n>        number of presentations (default 300), afterwards it only forwards
#include "runtime/gs/gs_backend.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <atomic>
#include <vector>
#include <type_traits>

extern std::atomic<uint64_t> g_ps2xDetVsync;   // EeScheduler.cpp: the game's VBlank counter
class GSRecordingBackend final : public GSRasterBackend
{
public:
    enum Rec : uint8_t { R_INIT = 1, R_SUBMIT, R_CLUT, R_TRANSFER, R_UPLOAD, R_FLUSH, R_TEXFLUSH, R_SYNC, R_PRESENT, R_CLEAR, R_WRITEVRAM, R_RESET, R_VRAM };
    GSRecordingBackend(std::unique_ptr<GSRasterBackend> inner, const char *path)
        : m_inner(std::move(inner))
    {
        static_assert(std::is_trivially_copyable_v<GSPrimitiveBatch>, "batch must be raw-copyable");
        // one recording per process: a second GS instance (there can be more than one) must not truncate the file
        static bool s_opened = false;
        if (s_opened) { std::fprintf(stderr, "[gsrec] second GS instance, not recording there\n"); return; }
        s_opened = true;
        m_file = std::fopen(path, "wb");
        std::fprintf(stderr, "[gsrec] recording to %s: %s\n", path, m_file ? "open" : "FAILED");
        if (const char *e = std::getenv("TS2_GSREC_FROM")) m_from = std::strtoull(e, nullptr, 10);
        if (const char *e = std::getenv("TS2_GSREC_FRAMES")) m_frames = std::strtoull(e, nullptr, 10);
        if (m_file) { std::fwrite("TS2GSREC1", 1, 9, m_file); }
    }
    // Frame markers without presenting (headless runs): another thread hands in the display registers, the next GS
    // call on the GS thread writes them as a present record with no reference picture (width 0); the replay then
    // compares GPU memory against a CPU replay at these points.
    static void requestMarker(const GSPresentationRequest &q)
    {
        std::lock_guard<std::mutex> l(markerMutex()); markerReq() = q; markerFlag().store(true, std::memory_order_release);
    }
    static std::mutex &markerMutex() { static std::mutex m; return m; }
    static GSPresentationRequest &markerReq() { static GSPresentationRequest q{}; return q; }
    static std::atomic<bool> &markerFlag() { static std::atomic<bool> f{false}; return f; }
    void marker()
    {
        if (!m_file || m_ended || !markerFlag().exchange(false, std::memory_order_acq_rel)) return;
        GSPresentationRequest q; { std::lock_guard<std::mutex> l(markerMutex()); q = markerReq(); }
        // 23 Dec 2026: TS2_GSREC_TICK=<VBlank> (tests with inputs by VBlank): starts there and ends TS2_GSREC_FRAMES VBlanks later
        static const uint64_t tick = [] { const char *e = std::getenv("TS2_GSREC_TICK"); return e ? std::strtoull(e, nullptr, 10) : 0ull; }();
        const uint64_t vs = g_ps2xDetVsync.load(std::memory_order_acquire);
        if (!m_started && (tick ? vs >= tick : m_presents >= m_from))
        {
            m_inner->Sync(GSSyncReason::DebugReadback);
            std::vector<uint8_t> v; m_inner->SnapshotVram(v);
            m_started = true; put(R_VRAM, v.data(), static_cast<uint32_t>(v.size()));
        }
        if (on())
        {
            std::vector<uint8_t> buf(sizeof q + 8, 0); std::memcpy(buf.data(), &q, sizeof q);
            put(R_PRESENT, buf.data(), static_cast<uint32_t>(buf.size()));
            std::fflush(m_file);
            ++m_recorded; if (tick ? vs >= tick + m_frames : m_recorded >= m_frames) { m_ended = true; /* not closed here: another thread can be writing (Deck job 0210, pause menu) */ std::fprintf(stderr, "[gsrec] %llu frames recorded\n", (unsigned long long)m_recorded); }
        }
        if (m_file && (m_presents % 600u) == 0u) std::fprintf(stderr, "[gsrec] marker %llu\n", (unsigned long long)m_presents);
        ++m_presents;
    }

    ~GSRecordingBackend() override { if (m_file) std::fclose(m_file); }

    void Initialize(uint8_t *vram, uint32_t vramSize) override { m_vram = vram; m_vramSize = vramSize; m_inner->Initialize(vram, vramSize); }
    void Reset() override { put(R_RESET, nullptr, 0); m_inner->Reset(); }
    void Submit(const GSPrimitiveBatch &b) override { marker(); put(R_SUBMIT, &b, sizeof b); m_inner->Submit(b); }
    void LoadClut(const GSTex0Reg &t, const GSTexClutReg &c) override
    {
        if (on()) { unsigned char buf[sizeof t + sizeof c]; std::memcpy(buf, &t, sizeof t); std::memcpy(buf + sizeof t, &c, sizeof c); put(R_CLUT, buf, sizeof buf); }
        m_inner->LoadClut(t, c);
    }
    void BeginTransfer(const GSTransferCommand &c) override { marker(); put(R_TRANSFER, &c, sizeof c); m_inner->BeginTransfer(c); }
    void UploadImage(const uint8_t *d, uint32_t n) override { marker(); put(R_UPLOAD, d, n); m_inner->UploadImage(d, n); }
    void Flush() override { put(R_FLUSH, nullptr, 0); m_inner->Flush(); }
    void TextureFlush() override { put(R_TEXFLUSH, nullptr, 0); m_inner->TextureFlush(); }
    void Sync(GSSyncReason r) override { put(R_SYNC, &r, sizeof r); m_inner->Sync(r); }
    PresentationFrame Present(const GSPresentationRequest &q) override
    {
        static const bool byTick = std::getenv("TS2_GSREC_TICK") != nullptr; if (byTick) return m_inner->Present(q);   // (the markers of the GS calls start and end it)
        if (m_file && !m_ended && !m_started && m_presents >= m_from)
        {   // start: the whole VRAM as it is now (the backend finished everything before)
            m_inner->Sync(GSSyncReason::DebugReadback);
            std::vector<uint8_t> v; m_inner->SnapshotVram(v);
            m_started = true; put(R_VRAM, v.data(), static_cast<uint32_t>(v.size()));
        }
        PresentationFrame f = m_inner->Present(q);
        if (on())
        {   // request, then the reference picture (w, h, rgba)
            std::vector<uint8_t> buf(sizeof q + 8 + f.pixels.size());
            std::memcpy(buf.data(), &q, sizeof q); std::memcpy(buf.data() + sizeof q, &f.width, 4); std::memcpy(buf.data() + sizeof q + 4, &f.height, 4);
            if (!f.pixels.empty()) std::memcpy(buf.data() + sizeof q + 8, f.pixels.data(), f.pixels.size());
            put(R_PRESENT, buf.data(), static_cast<uint32_t>(buf.size()));
            std::fflush(m_file);
            if (++m_recorded >= m_frames) { m_ended = true; std::fprintf(stderr, "[gsrec] %llu frames recorded\n", (unsigned long long)m_recorded); }
        }
        if (m_file && (m_presents % 600u) == 0u) std::fprintf(stderr, "[gsrec] present %llu\n", (unsigned long long)m_presents);
        ++m_presents;
        return f;
    }
    bool ClearFramebuffer(const GSContext &c, uint32_t rgba) override
    {
        if (on()) { unsigned char buf[sizeof c + 4]; std::memcpy(buf, &c, sizeof c); std::memcpy(buf + sizeof c, &rgba, 4); put(R_CLEAR, buf, sizeof buf); }
        return m_inner->ClearFramebuffer(c, rgba);
    }
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override { return m_inner->ConsumeLocalToHostBytes(dst, maxBytes); }
    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override { return m_inner->ReadVram(psm, base, bw, x, y); }
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
    {
        if (on()) { const uint32_t a[6] = {psm, base, bw, x, y, value}; put(R_WRITEVRAM, a, sizeof a); }
        m_inner->WriteVram(psm, base, bw, x, y, value);
    }
    void SnapshotVram(std::vector<uint8_t> &out) const override { m_inner->SnapshotVram(out); }
    GSTransferSnapshot GetTransferSnapshot() const override { return m_inner->GetTransferSnapshot(); }

private:
    bool on() const { return m_file && m_started && !m_ended; }
    void put(uint8_t type, const void *p, uint32_t n)
    {
        if (!on()) return;
        std::fwrite(&type, 1, 1, m_file); std::fwrite(&n, 4, 1, m_file);
        if (n) std::fwrite(p, 1, n, m_file);
    }
    std::unique_ptr<GSRasterBackend> m_inner;
    std::FILE *m_file = nullptr;
    uint8_t *m_vram = nullptr; uint32_t m_vramSize = 0;
    unsigned long long m_from = 0, m_frames = 300, m_presents = 0, m_recorded = 0;
    bool m_started = false; std::atomic<bool> m_ended{false};
};
