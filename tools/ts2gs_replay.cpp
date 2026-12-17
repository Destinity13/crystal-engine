// TS2 own renderer, step 2: replay a GS recording (TS2_GSREC) on the GPU renderer (gs_raster.comp / gs_ops.comp)
// and compare every frame with the reference picture the runtime's GS produced while recording.
//   ts2gs_replay <recording> <shader dir> [--cpu] [--out <dir>] [--frames n]
//   --cpu: also replay on a CPU GSCpuBackend and compare its VRAM with the GPU VRAM after every frame (finds the first
//          diverging frame) and its picture with the reference (checks the recording itself).
// Headless: EGL (surfaceless / default display) + OpenGL 4.5 core (runtime/gs/ts2gs_core.h).

#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ts2gs_core.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
using namespace ts2gs;
void writePpm(const std::string &path, const std::vector<uint8_t> &px, uint32_t w, uint32_t h)
{
    std::FILE *f = std::fopen(path.c_str(), "wb"); if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) std::fwrite(&px[(y * 640u + x) * 4u], 1, 3, f);
    std::fclose(f);
}
} // namespace
using namespace ts2gs;

int main(int argc, char **argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: ts2gs_replay <recording> <shader dir> [--cpu] [--out dir] [--frames n]\n"); return 1; }
    bool cpuToo = false, bench = false; std::string out; uint64_t maxFrames = ~0ull, checkFrom = ~0ull, recNo = 0, feedbackResyncs = 0;
    for (int i = 3; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a == "--cpu") cpuToo = true;
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--frames" && i + 1 < argc) maxFrames = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--bench") bench = true;
        else if (a == "--check" && i + 1 < argc) { checkFrom = std::strtoull(argv[++i], nullptr, 10); cpuToo = true; }
    }
    const std::string d = readFile(argv[1]);
    if (d.size() < 9 || d.compare(0, 9, "TS2GSREC1") != 0) { std::fprintf(stderr, "not a TS2 GS recording\n"); return 1; }
    if (!initGpu()) return 1;
    GpuGs gpu; if (!gpu.init(argv[2])) return 2;

    std::vector<uint8_t> cpuVram(4u << 20, 0u), gpuVram, presVram;
    GSCpuBackend cpu, presenter;
    std::map<uint64_t, uint64_t> fbpHist;
    uint64_t frame = 0, sumDiff = 0, worstDiff = 0, worstFrame = 0, identical = 0, cpuRefBad = 0;
    double gpuMs = 0;
    auto t0 = std::chrono::steady_clock::now();
    size_t i = 9;
    while (i + 5 <= d.size() && frame < maxFrames)
    {
        const uint8_t type = uint8_t(d[i]); uint32_t n; std::memcpy(&n, d.data() + i + 1, 4);
        const uint8_t *p = reinterpret_cast<const uint8_t *>(d.data() + i + 5);
        i += 5 + n;
        if (i > d.size()) break;
        switch (type)
        {
        case 13: // VRAM snapshot: start state
            gpu.setVram(p);
            std::memcpy(cpuVram.data(), p, std::min<size_t>(n, cpuVram.size()));
            if (cpuToo) cpu.Initialize(cpuVram.data(), uint32_t(cpuVram.size()));
            break;
        case 2:
        {
            GSPrimitiveBatch b; std::memcpy(&b, p, sizeof b);
            ++fbpHist[(uint64_t(b.state.context.frame.fbp) << 16) | (uint64_t(b.state.context.frame.psm) << 8) | b.state.prim.type];
            gpu.lastWasFeedback = false; gpu.submit(b);
            if (cpuToo)
            {
                if (gpu.lastWasFeedback && checkFrom == ~0ull)
                {   // the CPU renderer reads its own fresh output here; take the GPU result (hardware behaviour) instead
                    gpu.flush(); gpu.readVram(gpuVram); std::memcpy(cpuVram.data(), gpuVram.data(), cpuVram.size()); ++feedbackResyncs;
                }
                else cpu.Submit(b);
            }
            break;
        }
        case 3: { GSTex0Reg t; GSTexClutReg c; std::memcpy(&t, p, sizeof t); std::memcpy(&c, p + sizeof t, sizeof c); gpu.loadClut(t, c); if (cpuToo) cpu.LoadClut(t, c); break; }
        case 4: { GSTransferCommand c; std::memcpy(&c, p, sizeof c); gpu.beginTransfer(c); if (cpuToo) cpu.BeginTransfer(c); break; }
        case 5: gpu.upload(p, n); if (cpuToo) cpu.UploadImage(p, n); break;
        case 10: { GSContext c; uint32_t rgba; std::memcpy(&c, p, sizeof c); std::memcpy(&rgba, p + sizeof c, 4); gpu.clear(c, rgba); if (cpuToo) cpu.ClearFramebuffer(c, rgba); break; }
        case 11: { uint32_t a[6]; std::memcpy(a, p, sizeof a); gpu.writeVram(a); if (cpuToo) cpu.WriteVram(a[0], a[1], a[2], a[3], a[4], a[5]); break; }
        case 12: gpu.reset(); if (cpuToo) cpu.Reset(); break;
        case 9:
        {
            GSPresentationRequest q; std::memcpy(&q, p, sizeof q);
            uint32_t w, h; std::memcpy(&w, p + sizeof q, 4); std::memcpy(&h, p + sizeof q + 4, 4);
            const uint8_t *ref = p + sizeof q + 8; size_t refBytes = n - sizeof q - 8;
            PresentationFrame cf;
            if (cpuToo) cf = cpu.Present(q);
            const bool noRef = w == 0u;   // headless marker: the CPU replay is the reference
            if (noRef && cpuToo) { ref = cf.pixels.data(); refBytes = cf.pixels.size(); w = cf.width; h = cf.height; }
            auto g0 = std::chrono::steady_clock::now();
            gpu.flush(); if (gpu.vk) gpu.vk->finish(); else glFinish();
            gpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g0).count();
            gpu.collectQueries();
            if (bench) { ++frame; ++identical; break; }   // --bench: GPU work only, no picture readback or comparison
            gpu.readVram(gpuVram);
            presVram = gpuVram;
            presenter.Initialize(presVram.data(), uint32_t(presVram.size()));
            PresentationFrame f = presenter.Present(q);
            uint64_t diff = 0;
            const uint32_t cw = std::min(w, 640u), ch = std::min(h, 512u);
            if (f.pixels.size() >= size_t(640) * ch * 4 && refBytes >= size_t(640) * ch * 4)
                for (uint32_t y = 0; y < ch; ++y) for (uint32_t x = 0; x < cw; ++x)
                {
                    const size_t o = (size_t(y) * 640u + x) * 4u;
                    if (f.pixels[o] != ref[o] || f.pixels[o + 1] != ref[o + 1] || f.pixels[o + 2] != ref[o + 2]) ++diff;
                }
            else diff = uint64_t(cw) * ch;
            uint64_t vdiff = 0, cdiff = 0;
            if (cpuToo)
            {
                for (size_t k = 0; k < gpuVram.size(); ++k) vdiff += gpuVram[k] != cpuVram[k];
                if (!noRef && cf.pixels.size() >= size_t(640) * ch * 4)
                    for (uint32_t y = 0; y < ch; ++y) for (uint32_t x = 0; x < cw; ++x)
                    { const size_t o = (size_t(y) * 640u + x) * 4u; if (cf.pixels[o] != ref[o] || cf.pixels[o + 1] != ref[o + 1] || cf.pixels[o + 2] != ref[o + 2]) ++cdiff; }
                if (cdiff) ++cpuRefBad;
            }
            sumDiff += diff; if (diff == 0) ++identical;
            if (diff > worstDiff || frame == 0) { if (diff >= worstDiff) { worstDiff = diff; worstFrame = frame; } }
            std::printf("frame %llu %ux%u: gpu differs %llu px (%.4f %%)", (unsigned long long)frame, cw, ch, (unsigned long long)diff, 100.0 * double(diff) / double(std::max<uint64_t>(1, uint64_t(cw) * ch)));
            if (cpuToo) std::printf(" | vram gpu/cpu %llu bytes | cpu vs reference %llu px", (unsigned long long)vdiff, (unsigned long long)cdiff);
            std::printf("\n");
            if (!out.empty() && frame % 30 == 0)
            {   // the two frame buffers straight from GS memory (fbp 0 and 112, 512x448 CT32), independent of the display registers
                for (uint32_t fbp : {0u, 112u})
                {
                    std::vector<uint8_t> img(size_t(640) * 512 * 4, 0);
                    for (uint32_t y = 0; y < 448; ++y) for (uint32_t x = 0; x < 512; ++x)
                    { const uint32_t c = presenter.ReadVram(GS_PSM_CT32, fbp << 5, 8, x, y); std::memcpy(&img[(size_t(y) * 640 + x) * 4], &c, 4); }
                    char nm[64]; std::snprintf(nm, sizeof nm, "/f%04llu_fbp%u.ppm", (unsigned long long)frame, fbp); writePpm(out + nm, img, 512, 448);
                    std::vector<uint8_t> aa; gpu.presentFrame(GS_PSM_CT32, fbp << 5, 8, 0, 0, 512, 448, aa);   // GPU read-out (anti-aliased with TS2_GS_MSAA)
                    std::vector<uint8_t> aimg(size_t(640) * 512 * 4, 0);
                    for (uint32_t y = 0; y < 448; ++y) std::memcpy(&aimg[size_t(y) * 640 * 4], &aa[size_t(y) * 512 * 4], 512 * 4);
                    std::snprintf(nm, sizeof nm, "/f%04llu_aa%u.ppm", (unsigned long long)frame, fbp); writePpm(out + nm, aimg, 512, 448);
                }
                std::printf("  display: pmode %llx dispfb1 %llx display1 %llx dispfb2 %llx display2 %llx\n", (unsigned long long)q.pmode, (unsigned long long)q.dispfb1, (unsigned long long)q.display1, (unsigned long long)q.dispfb2, (unsigned long long)q.display2);
            }
            if (!out.empty() && (frame == 0 || frame % 30 == 0 || diff == worstDiff))
            {
                char nm[64];
                std::snprintf(nm, sizeof nm, "/f%04llu_gpu.ppm", (unsigned long long)frame); writePpm(out + nm, f.pixels, cw, ch);
                std::vector<uint8_t> r(ref, ref + std::min<size_t>(refBytes, size_t(640) * 512 * 4)); r.resize(size_t(640) * 512 * 4);
                std::snprintf(nm, sizeof nm, "/f%04llu_ref.ppm", (unsigned long long)frame); writePpm(out + nm, r, cw, ch);
            }
            ++frame;
            break;
        }
        default: break; // flush, texflush, sync: nothing to do
        }
        ++recNo;
        if (frame >= checkFrom && (type == 2 || type == 3 || type == 4 || type == 5 || type == 10 || type == 11 || type == 12))
        {
            gpu.singlePass = true;
            gpu.flush(); gpu.readVram(gpuVram);
            size_t first = SIZE_MAX, cnt = 0;
            for (size_t k = 0; k < gpuVram.size(); ++k) if (gpuVram[k] != cpuVram[k]) { if (first == SIZE_MAX) first = k; ++cnt; }
            if (cnt && type == 2 && gpu.lastWasFeedback)
            {   // intended difference (CPU renderer reads its own fresh output); continue from the GPU state
                ++feedbackResyncs; std::memcpy(cpuVram.data(), gpuVram.data(), cpuVram.size()); cnt = 0;
            }
            if (cnt)
            {
                std::printf("FIRST DIVERGENCE frame %llu record %llu type %u: %zu bytes differ, first at byte 0x%zx (word 0x%zx)\n",
                            (unsigned long long)frame, (unsigned long long)recNo, type, cnt, first, first / 4);
                const size_t w0 = first & ~size_t(15);
                for (size_t k = w0; k < w0 + 32 && k + 4 <= gpuVram.size(); k += 4)
                { uint32_t a, b; std::memcpy(&a, &gpuVram[k], 4); std::memcpy(&b, &cpuVram[k], 4); std::printf("  0x%06zx gpu %08x cpu %08x%s\n", k, a, b, a != b ? "  <" : ""); }
                if (type == 2)
                {
                    GSPrimitiveBatch b; std::memcpy(&b, p, sizeof b);
                    const auto &st = b.state; const auto &c = st.context;
                    std::printf("  prim type %u n %u iip %u tme %u fge %u abe %u fst %u ctxt %u pabe %u linear %u\n", st.prim.type, b.vertexCount, st.prim.iip, st.prim.tme, st.prim.fge, st.prim.abe, st.prim.fst, st.prim.ctxt, st.pabe, st.linearFilter);
                    std::printf("  frame fbp %u fbw %u psm %u fbmsk %08x | zbp %u zpsm %u zmask %u | scissor %u-%u x %u-%u ofs %u,%u\n", c.frame.fbp, c.frame.fbw, c.frame.psm, c.frame.fbmsk, c.zbuf.zbp, c.zbuf.psm, c.zbuf.zmask,
                                c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1, c.xyoffset.ofx >> 4, c.xyoffset.ofy >> 4);
                    std::printf("  test %05llx alpha %llx fba %llu | tex tbp %u tbw %u psm %u tw %u th %u tcc %u tfx %u cbp %u cpsm %u csm %u csa %u | clamp %llx texW %u texH %u texa %u/%u/%u\n",
                                (unsigned long long)(c.test & 0x7FFFF), (unsigned long long)c.alpha, (unsigned long long)c.fba, c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, c.tex0.tw, c.tex0.th, c.tex0.tcc, c.tex0.tfx, c.tex0.cbp, c.tex0.cpsm, c.tex0.csm, c.tex0.csa,
                                (unsigned long long)c.clamp, st.textureWidth, st.textureHeight, st.texa.ta0, st.texa.aem, st.texa.ta1);
                    for (int v = 0; v < 3; ++v)
                    { const auto &x = b.vertices[v]; std::printf("  v%d x %.4f y %.4f z %.1f rgba %u,%u,%u,%u q %g s %g t %g u %u v %u fog %u\n", v, x.x, x.y, x.z, x.r, x.g, x.b, x.a, x.q, x.s, x.t, x.u, x.v, x.fog); }
                }
                else if (type == 4) { GSTransferCommand c; std::memcpy(&c, p, sizeof c); std::printf("  transfer dir %u sbp %u sbw %u spsm %u dbp %u dbw %u dpsm %u ss %u,%u ds %u,%u rr %ux%u\n", c.direction, c.bitbltbuf.sbp, c.bitbltbuf.sbw, c.bitbltbuf.spsm, c.bitbltbuf.dbp, c.bitbltbuf.dbw, c.bitbltbuf.dpsm, c.trxpos.ssax, c.trxpos.ssay, c.trxpos.dsax, c.trxpos.dsay, c.trxreg.rrw, c.trxreg.rrh); }
                else if (type == 5) std::printf("  upload %u bytes\n", n);
                else if (type == 3) { GSTex0Reg t; std::memcpy(&t, p, sizeof t); std::printf("  clut psm %u cbp %u cpsm %u csm %u csa %u cld %u\n", t.psm, t.cbp, t.cpsm, t.csm, t.csa, t.cld); }
                return 3;
            }
        }
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("SUMMARY frames %llu identical %llu (%.1f %%) mean differing px %.1f worst %llu (frame %llu) | passes %llu prims %llu tiles %llu | gpu flush+finish %.2f ms/frame, wall %.1f s",
                (unsigned long long)frame, (unsigned long long)identical, 100.0 * double(identical) / double(std::max<uint64_t>(1, frame)),
                double(sumDiff) / double(std::max<uint64_t>(1, frame)), (unsigned long long)worstDiff, (unsigned long long)worstFrame,
                (unsigned long long)gpu.passes, (unsigned long long)gpu.prims, (unsigned long long)gpu.dispatchedTiles, gpuMs / double(std::max<uint64_t>(1, frame)), wall);
    if (cpuToo) std::printf(" | cpu replay frames differing from reference %llu", (unsigned long long)cpuRefBad);
    std::printf(" | cpu submit %.1f ms, cpu flush %.1f ms, gpu raster %.1f ms total (feedback passes %.1f ms, %llu tiles)", gpu.cpuSubmitMs, gpu.cpuFlushMs, gpu.gpuRasterMs, gpu.gpuFeedbackMs, (unsigned long long)gpu.feedbackTiles);
    std::printf(" | prims %llu (cache path %llu, full path %llu = %.1f ms, binning %.1f ms, tile entries %llu)", (unsigned long long)gpu.prims, (unsigned long long)gpu.cachePrims, (unsigned long long)gpu.fullPrims, gpu.fullMs, gpu.binMs, (unsigned long long)gpu.tileEntries);
    std::printf(" | pass breaks: tex-after-draw %llu, draw-over-read %llu, alias %llu, memory ops %llu", (unsigned long long)gpu.flushWhy[0], (unsigned long long)gpu.flushWhy[1], (unsigned long long)gpu.flushWhy[2], (unsigned long long)gpu.flushWhy[3]);
    std::printf(" | feedback prims %llu (resynced in --check: %llu)", (unsigned long long)gpu.feedbackPrims, (unsigned long long)feedbackResyncs);
    std::printf("\n");
    for (auto &kv : fbpHist) std::printf("draws to fbp %llu psm %llu prim %llu: %llu\n", (unsigned long long)(kv.first >> 16), (unsigned long long)((kv.first >> 8) & 0xFF), (unsigned long long)(kv.first & 0xFF), (unsigned long long)kv.second);
    return 0;
}
