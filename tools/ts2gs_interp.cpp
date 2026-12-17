// TS2 own renderer, research for 120/144 Hz: build an in-between frame from two logic frames of a GS recording.
// The primitives of the newer frame are matched to the older one (runs of equal draw state, in order) and their
// screen positions blended. Check: blend frames f-1 and f+1 at t = 0.5 and compare with the real frame f.
//   ts2gs_interp <recording> <shader dir> <out dir> [first frame] [count]
#include "runtime/gs/ts2gs_core.h"
#include "runtime/gs/ts2gs_interp.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <string>
#include <vector>

using namespace ts2gs;
namespace
{
struct Rec { uint8_t type; const uint8_t *p; uint32_t n; };
struct Frame { size_t begin, end; uint32_t fbp = 0, fbw = 8, psm = 0; std::vector<GSPrimitiveBatch> prims; };

void apply(GpuGs &g, const Rec &r, const GSPrimitiveBatch *override = nullptr)
{
    const uint8_t *p = r.p;
    switch (r.type)
    {
    case 13: g.setVram(p); break;
    case 2: { GSPrimitiveBatch b; if (override) b = *override; else std::memcpy(&b, p, sizeof b); g.submit(b); break; }
    case 3: { GSTex0Reg t; GSTexClutReg c; std::memcpy(&t, p, sizeof t); std::memcpy(&c, p + sizeof t, sizeof c); g.loadClut(t, c); break; }
    case 4: { GSTransferCommand c; std::memcpy(&c, p, sizeof c); g.beginTransfer(c); break; }
    case 5: g.upload(p, r.n); break;
    case 10: { GSContext c; uint32_t rgba; std::memcpy(&c, p, sizeof c); std::memcpy(&rgba, p + sizeof c, 4); g.clear(c, rgba); break; }
    case 11: { uint32_t a[6]; std::memcpy(a, p, sizeof a); g.writeVram(a); break; }
    case 12: g.reset(); break;
    default: break;
    }
}

void display(GpuGs &g, const Frame &f, std::vector<uint8_t> &out) { g.presentFrame(f.psm, f.fbp << 5, f.fbw ? f.fbw : 8u, 0, 0, 512, 448, out); }
void ppm(const std::string &f, const std::vector<uint8_t> &px)
{
    std::FILE *o = std::fopen(f.c_str(), "wb"); if (!o) return;
    std::fprintf(o, "P6\n512 448\n255\n");
    for (size_t i = 0; i < size_t(512) * 448; ++i) std::fwrite(&px[i * 4], 1, 3, o);
    std::fclose(o);
}
void diff(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, double &mae, double &bad)
{
    uint64_t s = 0, n = 0;
    for (size_t i = 0; i < size_t(512) * 448; ++i)
    {
        int m = 0;
        for (int c = 0; c < 3; ++c) { const int d = std::abs(int(a[i * 4 + c]) - int(b[i * 4 + c])); s += d; m = std::max(m, d); }
        if (m > 24) ++n;
    }
    mae = double(s) / (512.0 * 448 * 3); bad = 100.0 * double(n) / (512.0 * 448);
}
}

int main(int argc, char **argv)
{
    if (argc < 4) { std::fprintf(stderr, "usage: ts2gs_interp <recording> <shader dir> <out dir> [first] [count]\n"); return 1; }
    const std::string d = readFile(argv[1]); const std::string out = argv[3];
    const size_t first = argc > 4 ? std::strtoul(argv[4], nullptr, 10) : 20, count = argc > 5 ? std::strtoul(argv[5], nullptr, 10) : 10;
    if (d.size() < 9 || d.compare(0, 9, "TS2GSREC1") != 0) return 1;
    // logic frames: the game draws a frame into one of its two display buffers, then swaps. A frame ends after its
    // last draw into the buffer; the next frame starts there (its uploads and off-screen passes included).
    std::vector<Rec> recs;
    for (size_t i = 9; i + 5 <= d.size();)
    {
        Rec r{uint8_t(d[i]), reinterpret_cast<const uint8_t *>(d.data() + i + 5), 0}; std::memcpy(&r.n, d.data() + i + 1, 4);
        i += 5 + r.n; if (i > d.size()) break;
        recs.push_back(r);
    }
    std::vector<Frame> frames;
    {
        int64_t cur = -1; size_t lastDraw = 0, begin = 0; Frame fr;
        for (size_t k = 0; k < recs.size(); ++k)
        {
            if (recs[k].type != 2) continue;
            GSPrimitiveBatch b; std::memcpy(&b, recs[k].p, sizeof b);
            const uint32_t fbp = b.state.context.frame.fbp;
            if (fbp != 0u && fbp != 112u) continue;
            if (cur >= 0 && int64_t(fbp) != cur)
            {
                fr.begin = begin; fr.end = lastDraw + 1; frames.push_back(fr); begin = lastDraw + 1; fr = Frame{};
            }
            cur = fbp; lastDraw = k; fr.fbp = fbp; fr.fbw = b.state.context.frame.fbw; fr.psm = b.state.context.frame.psm;
        }
        for (auto &f : frames)
            for (size_t k = f.begin; k < f.end; ++k)
                if (recs[k].type == 2) { GSPrimitiveBatch b; std::memcpy(&b, recs[k].p, sizeof b); f.prims.push_back(b); }
    }
    if (!initGpu()) return 1;
    GpuGs real, mid; if (!real.init(argv[2]) || !mid.init(argv[2])) return 2;
    real.timing = mid.timing = false;
    std::printf("%zu frames\n", frames.size());
    std::map<size_t, std::vector<uint8_t>> shown;
    double sumI = 0, sumA = 0, sumC = 0; int tests = 0;
    for (size_t f = 0; f < frames.size() && f <= first + count + 1; ++f)
    {
        const bool test = f >= first && f + 1 < frames.size() && f < first + count && f >= 1;
        if (test) mid.copyStateFrom(real);   // state after frame f-1
        for (size_t r = frames[f].begin; r < frames[f].end; ++r) apply(real, recs[r]);
        real.flush(); display(real, frames[f], shown[f]);
        if (!test) continue;
        // in-between of f-1 and f+1 at t = 0.5, drawn with the commands of f+1
        const Frame &A = frames[f - 1], &C = frames[f + 1];
        InterpStats ist; const InterpPlan plan = planInBetween(A.prims, C.prims, C.fbp, ist);
        const uint64_t matched = ist.matched, blended = ist.blended;
        std::vector<GSPrimitiveBatch> outPrims(C.prims.size());
        for (size_t k = 0; k < C.prims.size(); ++k) outPrims[k] = inBetweenPrim(plan, C.prims[k], k, 0.5f);
        size_t pi = 0;
        for (size_t r = C.begin; r < C.end; ++r)
        {
            if (recs[r].type != 2) { apply(mid, recs[r]); continue; }
            apply(mid, recs[r], &outPrims[pi]);
            ++pi;
        }
        std::printf("  followed %llu unmatched primitives over moved corners, %llu over the motion field\n", (unsigned long long)ist.followed, (unsigned long long)ist.fielded);
        mid.flush(); std::vector<uint8_t> im; display(mid, C, im);
        // reference images: f-1 (shown), f (real), and f+1 computed later -> store the in-between now
        shown[100000 + f] = im;
        std::printf("frame %zu: prims A %zu C %zu matched %llu (%.1f %%) blended %llu\n", f, A.prims.size(), C.prims.size(),
                    (unsigned long long)matched, 100.0 * double(matched) / double(std::max<size_t>(1, C.prims.size())), (unsigned long long)blended);
    }
    for (size_t f = first; f < first + count && f + 1 < frames.size(); ++f)
    {
        if (!shown.count(100000 + f) || !shown.count(f + 1) || !shown.count(f - 1)) continue;
        double mI, bI, mA, bA, mC, bC;
        diff(shown[100000 + f], shown[f], mI, bI); diff(shown[f - 1], shown[f], mA, bA); diff(shown[f + 1], shown[f], mC, bC);
        std::printf("frame %zu vs real: in-between mean err %.2f, %.1f %% px off | repeat f-1: %.2f, %.1f %% | f+1: %.2f, %.1f %%\n", f, mI, bI, mA, bA, mC, bC);
        sumI += bI; sumA += bA; sumC += bC; ++tests;
        char nm[64];
        std::snprintf(nm, sizeof nm, "/f%03zu_a.ppm", f); ppm(out + nm, shown[f - 1]);
        std::snprintf(nm, sizeof nm, "/f%03zu_mid.ppm", f); ppm(out + nm, shown[100000 + f]);
        std::snprintf(nm, sizeof nm, "/f%03zu_real.ppm", f); ppm(out + nm, shown[f]);
        std::snprintf(nm, sizeof nm, "/f%03zu_c.ppm", f); ppm(out + nm, shown[f + 1]);
    }
    if (tests) std::printf("SUMMARY %d frames: px off vs real frame: in-between %.1f %%, repeating the older frame %.1f %%, the newer %.1f %%\n", tests, sumI / tests, sumA / tests, sumC / tests);
    return 0;
}
