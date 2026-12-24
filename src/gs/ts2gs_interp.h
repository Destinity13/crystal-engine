// TS2 own renderer: in-between frames for 120/144 Hz (shared by the game and tools/ts2gs/ts2gs_interp.cpp).
// The primitives of the newer logic frame C are matched to the older frame A (runs of equal draw state, aligned
// primitive by primitive, corners that move together); everything that has no partner follows moved corners, its
// mesh neighbours or the motion field. The result is a displacement per corner, linear in the blend factor, so one
// plan gives in-between frames for any t (0 = A, 1 = C).
#pragma once
#include "runtime/gs/gs_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ts2gs
{
// own / other: the frame's display buffer and the other one (double buffering): drawing into or sampling them is
// keyed by role, so a frame drawn into buffer 0 matches the previous one drawn into buffer 112
inline uint64_t stateKey(const GSDrawState &st, uint32_t own = ~0u, uint32_t other = ~0u)
{
    // field by field (the struct has padding bytes that are not the same from frame to frame in the game)
    uint64_t h = 1469598103934665603ull;
    auto H = [&h](uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; };
    const auto &c = st.context;
    auto role = [&](uint32_t fbp) -> uint64_t { return fbp == own ? 0xF0000001ull : fbp == other ? 0xF0000002ull : fbp; };
    H(role(c.frame.fbp)); H(c.frame.fbw); H(c.frame.psm); H(c.frame.fbmsk);
    H(c.scissor.x0); H(c.scissor.x1); H(c.scissor.y0); H(c.scissor.y1);
    H((c.tex0.tbp0 & 31u) == 0u ? role(c.tex0.tbp0 >> 5) : uint64_t(c.tex0.tbp0)); H(c.tex0.tbw); H(c.tex0.psm); H(c.tex0.tw); H(c.tex0.th); H(c.tex0.tcc); H(c.tex0.tfx);
    H(c.tex0.cbp); H(c.tex0.cpsm); H(c.tex0.csm); H(c.tex0.csa);
    H(c.xyoffset.ofx); H(c.xyoffset.ofy); H(c.zbuf.zbp); H(c.zbuf.psm); H(c.zbuf.zmask);
    H(c.tex1); H(c.clamp); H(c.alpha & ~(0xFFull << 32)); H(c.test); H(c.fba);   // (alpha FIX: fades change it every frame)
    H(uint64_t(st.prim.type)); H(st.prim.iip); H(st.prim.tme); H(st.prim.fge); H(st.prim.abe); H(st.prim.aa1); H(st.prim.fst); H(st.prim.ctxt);
    H(st.texa.ta0); H(st.texa.aem); H(st.texa.ta1); H(st.pabe); H(st.fogR); H(st.fogG); H(st.fogB);
    H(st.textureWidth); H(st.textureHeight); H(st.linearFilter); H(st.colclamp); H(st.dimx); H(st.dthe);
    return h;
}

// the same primitive in two frames: its corners move (nearly) together; a different primitive paired by mistake does not
inline bool coherent(const GSPrimitiveBatch &a, const GSPrimitiveBatch &b)
{
    if (a.vertexCount != b.vertexCount || a.vertexCount == 0) return false;
    float mx = 0, my = 0;
    for (int v = 0; v < b.vertexCount; ++v) { mx += b.vertices[v].x - a.vertices[v].x; my += b.vertices[v].y - a.vertices[v].y; }
    mx /= b.vertexCount; my /= b.vertexCount;
    const float tol = 3.f + 0.35f * std::sqrt(mx * mx + my * my);
    if (std::fabs(mx) > 64.f || std::fabs(my) > 64.f) return false;
    for (int v = 0; v < b.vertexCount; ++v)
        if (std::fabs(b.vertices[v].x - a.vertices[v].x - mx) > tol || std::fabs(b.vertices[v].y - a.vertices[v].y - my) > tol) return false;
    return true;
}

// 23 Dec 2026 (p57): the same corner of a mesh keeps its texture coordinates from frame to frame, whatever the camera does
inline bool sameTexture(const GSPrimitiveBatch &a, const GSPrimitiveBatch &b)
{
    if (!b.state.prim.tme) return true;
    for (int v = 0; v < b.vertexCount; ++v)
    {
        const auto &p = a.vertices[v], &q = b.vertices[v];
        if (b.state.prim.fst) { if (std::abs(int(p.u) - int(q.u)) > 1 || std::abs(int(p.v) - int(q.v)) > 1) return false; }
        else
        {
            if (p.q == 0.f || q.q == 0.f) return false;
            const float s0 = p.s / p.q, s1 = q.s / q.q, t0 = p.t / p.q, t1 = q.t / q.q;
            if (std::fabs(s0 - s1) > 0.002f * (1.f + std::fabs(s1)) || std::fabs(t0 - t1) > 0.002f * (1.f + std::fabs(t1))) return false;
        }
    }
    return true;
}
// matching: for every primitive of 'to', the index of the same primitive in 'from' (or -1)
inline std::vector<int> match(const std::vector<GSPrimitiveBatch> &fromP, const std::vector<GSPrimitiveBatch> &toP, uint64_t &matched, uint64_t *runInfo = nullptr, uint32_t fbpA = ~0u, uint32_t fbpC = ~0u, bool uv = false)
{
    struct Run { uint64_t key; size_t first, count; };
    auto runs = [](const std::vector<GSPrimitiveBatch> &f, uint32_t own, uint32_t other) {
        std::vector<Run> v;
        uint64_t k = 0;
        for (size_t i = 0; i < f.size(); ++i)
        {
            // same draw state as the primitive before (the usual case): no new key
            if (i == 0 || std::memcmp(&f[i].state.context, &f[i - 1].state.context, sizeof(GSContext)) != 0 || f[i].state.prim.type != f[i - 1].state.prim.type ||
                f[i].state.prim.abe != f[i - 1].state.prim.abe || f[i].state.prim.tme != f[i - 1].state.prim.tme || f[i].state.textureWidth != f[i - 1].state.textureWidth)
                k = stateKey(f[i].state, own, other);
            if (!v.empty() && v.back().key == k) ++v.back().count; else v.push_back({k, i, 1});
        }
        return v;
    };
    const auto ra = runs(fromP, fbpA, fbpC), rb = runs(toP, fbpC, fbpA);
    if (runInfo)
    {   // runs in A, runs in C, runs of C whose state key exists in A
        runInfo[0] += ra.size(); runInfo[1] += rb.size();
        std::unordered_map<uint64_t, int> ka; for (auto &r : ra) ka[r.key] = 1;
        for (auto &r : rb) runInfo[2] += ka.count(r.key);
        // diagnosis (TS2_GS_HZ_WHY): for runs of C without a partner key, which state field differs from the A run
        // at the same position in the run list
        static int shown = 0;
        if (std::getenv("TS2_GS_HZ_WHY") && shown < 40 && ra.size() == rb.size())
            for (size_t i = 0; i < rb.size() && shown < 40; ++i)
            {
                if (ka.count(rb[i].key)) continue;
                const GSDrawState &x = fromP[ra[i].first].state, &y = toP[rb[i].first].state;
                const auto &a = x.context, &c = y.context;
                std::fprintf(stderr, "[ts2gs] why run %zu (n %zu/%zu): fbp %u/%u tbp %u/%u cbp %u/%u xyoff %u,%u/%u,%u scis %u-%u/%u-%u zbp %u/%u tex1 %llx/%llx clamp %llx/%llx alpha %llx/%llx test %llx/%llx fog %u/%u tw %u/%u\n",
                             i, ra[i].count, rb[i].count, a.frame.fbp, c.frame.fbp, a.tex0.tbp0, c.tex0.tbp0, a.tex0.cbp, c.tex0.cbp, a.xyoffset.ofx, a.xyoffset.ofy, c.xyoffset.ofx, c.xyoffset.ofy,
                             a.scissor.x0, a.scissor.x1, c.scissor.x0, c.scissor.x1, a.zbuf.zbp, c.zbuf.zbp, (unsigned long long)a.tex1, (unsigned long long)c.tex1, (unsigned long long)a.clamp, (unsigned long long)c.clamp,
                             (unsigned long long)a.alpha, (unsigned long long)c.alpha, (unsigned long long)a.test, (unsigned long long)c.test, unsigned(x.fogR), unsigned(y.fogR), unsigned(x.textureWidth), unsigned(y.textureWidth));
                ++shown;
            }
    }
    std::vector<int> m(toP.size(), -1);
    size_t pa = 0;
    std::vector<uint8_t> usedA(ra.size(), 0);
    // align run j of A with run b of C primitive by primitive. Meshes lose or gain a few triangles between frames
    // (back faces, clipping), so a pair that does not move together is skipped on either side.
    auto tryPair = [&](size_t j, const Run &b, bool strict = false) {
        const size_t na = ra[j].count, nb = b.count;
        std::vector<std::pair<size_t, size_t>> pairs;
        size_t x = 0, y = 0;
        auto coh = [&](size_t i, size_t k) { return i < na && k < nb && (!strict || sameTexture(fromP[ra[j].first + i], toP[b.first + k])) && coherent(fromP[ra[j].first + i], toP[b.first + k]); };
        while (x < na && y < nb)
        {
            if (coh(x, y)) { pairs.push_back({x, y}); ++x; ++y; continue; }
            bool found = false;
            for (size_t d = 1; d <= 8 && !found; ++d)
            {
                if (coh(x + d, y)) { x += d; found = true; }
                else if (coh(x, y + d)) { y += d; found = true; }
            }
            if (!found) { ++x; ++y; }
        }
        if (pairs.empty() || pairs.size() * 2 < std::min(na, nb)) return false;   // not the same mesh
        for (auto &pr : pairs) m[b.first + pr.second] = int(ra[j].first + pr.first);
        matched += pairs.size(); usedA[j] = 1;
        return true;
    };
    std::vector<uint8_t> doneC(rb.size(), 0);
    if (uv)
    {   // p57: first with the texture coordinates as proof, near the same place in the list of runs
        size_t pu = 0;
        for (size_t bi = 0; bi < rb.size(); ++bi)
        {
            const auto &b = rb[bi];
            for (size_t j = pu; j < ra.size() && j < pu + 96; ++j)
            {
                if (ra[j].key != b.key || usedA[j]) continue;
                if (!tryPair(j, b, true)) continue;
                pu = j + 1; doneC[bi] = 1;
                break;
            }
        }
    }
    for (size_t bi = 0; bi < rb.size(); ++bi)
    {
        if (doneC[bi]) continue;
        const auto &b = rb[bi];
        for (size_t j = pa; j < ra.size() && j < pa + 96; ++j)
        {
            if (ra[j].key != b.key || (uv && usedA[j])) continue;
            if (!tryPair(j, b)) continue;
            pa = j + 1; doneC[bi] = 1;
            break;
        }
    }
    // second pass: runs whose state differs in something that does not move them (blend factors, texture or palette
    // animation, a changed clamp): same primitive kind into the same buffer, near the same place in the frame, and
    // the primitives must still move together
    auto loose = [&](const GSPrimitiveBatch &q, uint32_t own, uint32_t other) {
        const auto &c = q.state.context;
        const uint64_t f = c.frame.fbp == own ? 0xF0000001ull : c.frame.fbp == other ? 0xF0000002ull : c.frame.fbp;
        return (f << 24) ^ (uint64_t(q.state.prim.type) << 8) ^ (uint64_t(q.state.prim.tme) << 12) ^ (uint64_t(q.state.prim.abe) << 13) ^
               (uint64_t(c.zbuf.zbp) << 40) ^ (uint64_t(c.scissor.x0) << 14) ^ (uint64_t(c.scissor.y1) << 52);
    };
    for (size_t bi = 0; bi < rb.size(); ++bi)
    {
        if (doneC[bi]) continue;
        const auto &b = rb[bi];
        const uint64_t lk = loose(toP[b.first], fbpC, fbpA);
        const size_t centre = ra.empty() ? 0 : std::min(ra.size() - 1, bi * ra.size() / std::max<size_t>(1, rb.size()));
        for (size_t d = 0; d <= 64; ++d)
        {
            bool done = false;
            for (int sg = -1; sg <= 1 && !done; sg += 2)
            {
                if (d == 0 && sg > 0) break;
                const int64_t j = int64_t(centre) + sg * int64_t(d);
                if (j < 0 || j >= int64_t(ra.size()) || usedA[size_t(j)]) continue;
                if (loose(fromP[ra[size_t(j)].first], fbpA, fbpC) != lk) continue;
                done = tryPair(size_t(j), b);
            }
            if (done) break;
        }
    }
    return m;
}

inline GSPrimitiveBatch blend(const GSPrimitiveBatch &a, const GSPrimitiveBatch &b, float t, bool &ok)
{
    GSPrimitiveBatch r = b; ok = a.vertexCount == b.vertexCount;
    for (int v = 0; ok && v < b.vertexCount; ++v)
        if (std::fabs(a.vertices[v].x - b.vertices[v].x) > 96.f || std::fabs(a.vertices[v].y - b.vertices[v].y) > 96.f) ok = false;
    if (!ok) return b;
    for (int v = 0; v < b.vertexCount; ++v)
    {
        auto &o = r.vertices[v]; const auto &x = a.vertices[v], &y = b.vertices[v];
        o.x = x.x + (y.x - x.x) * t; o.y = x.y + (y.y - x.y) * t; o.z = x.z + (y.z - x.z) * double(t);
    }
    return r;
}

struct InterpStats { uint64_t matched = 0, blended = 0, followed = 0, fielded = 0; uint64_t runs[3] = {0, 0, 0}; };
// per primitive and corner: where it goes at t = 0.5, minus where it is in C (z as a double)
// p57: how a whole camera view (or a rigid object) moved: C -> A as one projective map of the screen position and the depth. All
// parts of the world use the same one, so no gap can open between them, whatever was matched and whatever was not.
struct InterpModel
{
    double ox = 2048, oy = 2048, oz = 0, sx = 1.0 / 256, sz = 1;   // normalisation: ((x - ox) * sx, (y - oy) * sx, (z - oz) * sz)
    double a[4] = {1, 0, 0, 0}, b[4] = {0, 1, 0, 0}, c[3] = {0, 0, 0}, d[4] = {0, 0, 1, 0};
    // the way back: numbers of the map from A to C (rows x, y, z, w; normalised positions)
    bool zurueck(double (&I)[16]) const
    {
        double M[4][8] = {{a[0], a[1], a[2], a[3], 1, 0, 0, 0}, {b[0], b[1], b[2], b[3], 0, 1, 0, 0}, {d[0], d[1], d[2], d[3], 0, 0, 1, 0}, {c[0], c[1], c[2], 1, 0, 0, 0, 1}};
        for (int k = 0; k < 4; ++k)
        {
            int p = k; for (int r = k + 1; r < 4; ++r) if (std::fabs(M[r][k]) > std::fabs(M[p][k])) p = r;
            if (std::fabs(M[p][k]) < 1e-12) return false;
            if (p != k) for (int i = 0; i < 8; ++i) std::swap(M[p][i], M[k][i]);
            const double q = 1.0 / M[k][k]; for (int i = 0; i < 8; ++i) M[k][i] *= q;
            for (int r = 0; r < 4; ++r) if (r != k) { const double f = M[r][k]; if (f != 0) for (int i = 0; i < 8; ++i) M[r][i] -= f * M[k][i]; }
        }
        for (int r = 0; r < 4; ++r) for (int i = 0; i < 4; ++i) I[r * 4 + i] = M[r][4 + i];
        return true;
    }
    // the position at the fraction f of the way from C (0) to A (1); false: behind the picture plane. W: how much farther away the point is then
    bool at(double x, double y, double z, double f, double &X, double &Y, double &Z) const { double W; return at(x, y, z, f, X, Y, Z, W); }
    bool at(double x, double y, double z, double f, double &X, double &Y, double &Z, double &W) const
    {
        const double px = (x - ox) * sx, py = (y - oy) * sx, pz = (z - oz) * sz;
        const double w = 1.0 + f * (c[0] * px + c[1] * py + c[2] * pz); if (!(w > 0.1)) return false;
        const double e = 1.0 - f;
        W = w; X = (e * px + f * (a[0] * px + a[1] * py + a[2] * pz + a[3])) / w / sx + ox;
        Y = (e * py + f * (b[0] * px + b[1] * py + b[2] * pz + b[3])) / w / sx + oy;
        Z = (e * pz + f * (d[0] * px + d[1] * py + d[2] * pz + d[3])) / w / sz + oz;
        return true;
    }
};
struct InterpPlan { std::vector<std::array<float, 6>> dxy; std::vector<std::array<double, 3>> dz; std::vector<int> m;
                    bool ok = true; std::vector<int8_t> model; std::vector<InterpModel> models; float known = 1.f; int kam = 0, kamVon = 0; int parts[5] = {0, 0, 0, 0, 0};
                    std::vector<uint16_t> win; std::vector<GSScissorReg> wins;   // windows (scissor) made larger by the motion, 0 = as it is
                    std::vector<GSPrimitiveBatch> rand; std::vector<uint32_t> randVor;   // p60/p70: what A shows beside the picture of C (the game cuts it off there), at its place in C; piece i is drawn before primitive randVor[i] of C
                    std::vector<uint8_t> kante;   // p66: a layer of its own (sky, glow) that the game cut at the picture edge: that edge stays
                    std::vector<uint8_t> uvf;   // p64: this primitive shows a piece of the picture itself (glass, heat): the piece moves along
                    double bx0 = -1e9, by0 = -1e9, bx1 = 1e9, by1 = 1e9; };

inline InterpPlan planInBetween(const std::vector<GSPrimitiveBatch> &AP, const std::vector<GSPrimitiveBatch> &CP, uint32_t dispFbp, InterpStats &st, uint32_t fbpA = ~0u)
{
        if (fbpA == ~0u) fbpA = dispFbp;
        std::vector<uint64_t> keyC(CP.size());
        for (size_t k = 0; k < CP.size(); ++k)
            keyC[k] = (k > 0 && std::memcmp(&CP[k].state.context, &CP[k - 1].state.context, sizeof(GSContext)) == 0 && CP[k].state.prim.type == CP[k - 1].state.prim.type &&
                       CP[k].state.prim.abe == CP[k - 1].state.prim.abe && CP[k].state.prim.tme == CP[k - 1].state.prim.tme) ? keyC[k - 1] : stateKey(CP[k].state);
        auto m = match(AP, CP, st.matched, st.runs, fbpA, dispFbp);
        // blended primitives first; every corner they move is remembered, so other passes over the same geometry
        // (lighting, decals, depth-equal passes) that were not matched themselves move the same way
        std::vector<GSPrimitiveBatch> outPrims(CP);
        std::unordered_map<uint64_t, std::pair<double, GSVertex>> moved;   // corner -> (its depth in the newer frame, where it went)
        auto vkey = [](const GSVertex &v) { uint32_t a, b; std::memcpy(&a, &v.x, 4); std::memcpy(&b, &v.y, 4); return (uint64_t(a) << 32) | b; };
        std::vector<uint8_t> frozen(CP.size(), 0);
        auto blendOne = [&](size_t k) {
            bool ok; outPrims[k] = blend(AP[size_t(m[k])], CP[k], 0.5f, ok);
            if (!ok) return;
            ++st.blended;
            for (int v = 0; v < CP[k].vertexCount; ++v) moved.emplace(vkey(CP[k].vertices[v]), std::make_pair(CP[k].vertices[v].z, outPrims[k].vertices[v]));
        };
        for (size_t k = 0; k < CP.size(); ++k) if (m[k] >= 0 && !CP[k].state.prim.abe) blendOne(k);
        // blended runs: a pass over moved geometry (lighting, decals: its corners are corners of moved triangles) moves
        // with it, even in parts. A free effect (glow, beam, smoke) changes shape freely: it moves only if every piece
        // was found, otherwise it stays as in the newer frame, whole (half moved, half not, its pieces overlap and light up)
        for (size_t k = 0; k < CP.size();)
        {
            const uint64_t key = keyC[k]; size_t e = k;
            while (e < CP.size() && keyC[e] == key) ++e;
            if (CP[k].state.prim.abe)
            {
                size_t corners = 0, onMoved = 0, paired = 0;
                for (size_t q = k; q < e; ++q)
                {
                    if (m[q] >= 0) ++paired;
                    for (int v = 0; v < CP[q].vertexCount; ++v) { ++corners; onMoved += moved.count(vkey(CP[q].vertices[v])); }
                }
                // (a pass over geometry repeats its corners, but skinned passes are not bit identical: the run kind decides,
                // fans are effect shapes (light cones, glows), lists and strips are surfaces)
                if (paired != e - k && (onMoved * 2 < corners && CP[k].state.prim.type == 5)) for (size_t q = k; q < e; ++q) { m[q] = -1; frozen[q] = 1; }
                else for (size_t q = k; q < e; ++q) if (m[q] >= 0) blendOne(q);
            }
            k = e;
        }
        // motion field of the display buffer (16 px cells) from the blended triangles, for what has nothing else to follow
        constexpr int GW = 33, GH = 29;
        std::vector<float> fdx(GW * GH, 0.f), fdy(GW * GH, 0.f), fw(GW * GH, 0.f);
        auto cellOf = [&](const GSPrimitiveBatch &pr, const GSVertex &v, int &cx, int &cy) {
            cx = int((v.x - float(pr.state.context.xyoffset.ofx >> 4)) / 16.f); cy = int((v.y - float(pr.state.context.xyoffset.ofy >> 4)) / 16.f);
            return cx >= 0 && cy >= 0 && cx < GW && cy < GH;
        };
        for (size_t k = 0; k < CP.size(); ++k)
        {
            const auto &b = CP[k];
            if (m[k] < 0 || b.state.prim.type == 6 || b.state.context.frame.fbp != dispFbp) continue;
            for (int v = 0; v < b.vertexCount; ++v)
            {
                int cx, cy; if (!cellOf(b, b.vertices[v], cx, cy)) continue;
                fdx[cy * GW + cx] += outPrims[k].vertices[v].x - b.vertices[v].x; fdy[cy * GW + cx] += outPrims[k].vertices[v].y - b.vertices[v].y; fw[cy * GW + cx] += 1.f;
            }
        }
        auto field = [&](const GSPrimitiveBatch &pr, const GSVertex &v, float &dx, float &dy) {
            int cx, cy; dx = dy = 0; if (!cellOf(pr, v, cx, cy)) return false;
            float sx = 0, sy = 0, w = 0;
            for (int yy = std::max(0, cy - 1); yy <= std::min(GH - 1, cy + 1); ++yy)
                for (int xx = std::max(0, cx - 1); xx <= std::min(GW - 1, cx + 1); ++xx) { sx += fdx[yy * GW + xx]; sy += fdy[yy * GW + xx]; w += fw[yy * GW + xx]; }
            if (w < 3.f) return false;
            dx = sx / w; dy = sy / w; return true;
        };
        uint64_t &followed = st.followed, &fielded = st.fielded;
        for (size_t k = 0; k < CP.size(); ++k)
        {
            if (m[k] >= 0 || frozen[k]) continue;
            const auto &b = CP[k];
            int known = 0; float dx = 0, dy = 0; double dz = 0;
            for (int v = 0; v < b.vertexCount; ++v)
            {
                auto it = moved.find(vkey(b.vertices[v])); if (it == moved.end()) continue;
                ++known; dx += it->second.second.x - b.vertices[v].x; dy += it->second.second.y - b.vertices[v].y; dz += it->second.second.z - it->second.first;
            }
            if (!known)
            {   // no shared corner: move like the nearest blended neighbour of the same mesh (same state, close in order)
                const uint64_t key = keyC[k];
                for (size_t d = 1; d <= 16 && !known; ++d)
                    for (int sgn = -1; sgn <= 1 && !known; sgn += 2)
                    {
                        const int64_t n = int64_t(k) + sgn * int64_t(d);
                        if (n < 0 || n >= int64_t(CP.size()) || m[size_t(n)] < 0) continue;
                        const auto &nb = CP[size_t(n)];
                        if (keyC[size_t(n)] != key) continue;
                        for (int v = 0; v < nb.vertexCount; ++v) { dx += outPrims[size_t(n)].vertices[v].x - nb.vertices[v].x; dy += outPrims[size_t(n)].vertices[v].y - nb.vertices[v].y; dz += outPrims[size_t(n)].vertices[v].z - nb.vertices[v].z; }
                        known = nb.vertexCount;
                    }
            }
            if (!known)
            {
                if (b.state.prim.type == 6 || b.state.context.frame.fbp != dispFbp) continue;
                bool any = false;
                for (int v = 0; v < b.vertexCount; ++v)
                {
                    float ddx, ddy;
                    if (field(b, b.vertices[v], ddx, ddy)) { outPrims[k].vertices[v].x = b.vertices[v].x + ddx; outPrims[k].vertices[v].y = b.vertices[v].y + ddy; any = true; }
                }
                if (any) { ++fielded; for (int v = 0; v < b.vertexCount; ++v) moved.emplace(vkey(b.vertices[v]), std::make_pair(b.vertices[v].z, outPrims[k].vertices[v])); }
                continue;
            }
            dx /= known; dy /= known; dz /= known;
            for (int v = 0; v < b.vertexCount; ++v)
            {   // corners shared with a moved primitive go where it went, the others move by the mean of those
                auto it = moved.find(vkey(b.vertices[v]));
                if (it != moved.end()) { outPrims[k].vertices[v].x = it->second.second.x; outPrims[k].vertices[v].y = it->second.second.y; outPrims[k].vertices[v].z = b.vertices[v].z + (it->second.second.z - it->second.first); }
                else { outPrims[k].vertices[v].x = b.vertices[v].x + dx; outPrims[k].vertices[v].y = b.vertices[v].y + dy; outPrims[k].vertices[v].z = b.vertices[v].z + dz; }
            }
            for (int v = 0; v < b.vertexCount; ++v) moved.emplace(vkey(b.vertices[v]), std::make_pair(b.vertices[v].z, outPrims[k].vertices[v]));
            ++followed;
        }
        // watertight: a corner shared by several primitives in the newer frame goes to one place for all of them
        for (size_t k = 0; k < CP.size(); ++k)
        {
            if (frozen[k]) continue;
            for (int v = 0; v < CP[k].vertexCount; ++v)
            {
                auto it = moved.find(vkey(CP[k].vertices[v])); if (it == moved.end()) continue;
                auto &o = outPrims[k].vertices[v];
                o.x = it->second.second.x; o.y = it->second.second.y; o.z = CP[k].vertices[v].z + (it->second.second.z - it->second.first);
            }
        }
        InterpPlan plan; plan.m = m; plan.dxy.resize(CP.size()); plan.dz.resize(CP.size());
        for (size_t k = 0; k < CP.size(); ++k)
            for (int v = 0; v < 3; ++v)
            {
                plan.dxy[k][v * 2] = outPrims[k].vertices[v].x - CP[k].vertices[v].x;
                plan.dxy[k][v * 2 + 1] = outPrims[k].vertices[v].y - CP[k].vertices[v].y;
                plan.dz[k][v] = outPrims[k].vertices[v].z - CP[k].vertices[v].z;
            }
        return plan;
}
#include "runtime/gs/ts2gs_interp2.h"
// p70: the texture of a moved triangle: s, t and q belong to the distance of the corner, and that changes with the camera (a wall seen at an angle: its
// picture slid along it by some pixels in every second frame)
inline void ferne(GSPrimitiveBatch &r, const double *W)
{
    if (r.state.prim.fst || !r.state.prim.tme || r.vertexCount != 3) return;
    for (int v = 0; v < 3; ++v) if (W[v] > 0) { auto &q = r.vertices[v]; q.s = float(q.s / W[v]); q.t = float(q.t / W[v]); q.q = float(q.q / W[v]); }
}
// the edge pieces that belong before primitive k of C; cur = how many are drawn already (0 at the start of the picture)
template <class G> void inBetweenEdge(G &g, const InterpPlan &p, const GSPrimitiveBatch &next, size_t k, size_t &cur, float t)
{
    if (cur >= p.rand.size() || size_t(p.randVor[cur]) != k) return;
    const GSTex0Reg *last = nullptr; auto palette = [&g](const GSPrimitiveBatch &b) { GSTex0Reg x = b.state.context.tex0; const uint32_t f = uint32_t(x.psm); if (f != 0x13u && f != 0x14u && f != 0x1Bu && f != 0x24u && f != 0x2Cu) return; /* 8 or 4 bits with a palette */ x.cld = 1; g.loadClut(x, b.state.texclut); };
    for (; cur < p.rand.size() && size_t(p.randVor[cur]) == k; ++cur)
    {
        const auto &e = p.rand[cur]; GSPrimitiveBatch r = e; bool ja = true; double W[3];
        for (int v = 0; v < 3 && ja; ++v) { double X, Y, Z; ja = p.models[0].at(e.vertices[v].x, e.vertices[v].y, e.vertices[v].z, 1.0 - double(t), X, Y, Z, W[v]); r.vertices[v].x = float(X); r.vertices[v].y = float(Y); r.vertices[v].z = std::max(0.0, Z); }
        if (!ja) continue;
        ferne(r, W);
        if (e.state.prim.tme && (!last || std::memcmp(last, &e.state.context.tex0, sizeof *last) != 0)) { palette(e); last = &e.state.context.tex0; }
        g.submit(r);
    }
    if (last) palette(next);   // the palette C had loaded here
}
// p68: a corner that is put back onto the picture edge: the triangle is made longer in its own plane, so its depth and its texture go on in a
// straight line (a bullet hole cut off at the edge was tilted before and vanished behind its wall)
inline void zumRand(GSPrimitiveBatch &r, const double *X, const double *Y, const double *Z, const double *NX, const double *NY)
{
    const double d = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]); const GSVertex o[3] = {r.vertices[0], r.vertices[1], r.vertices[2]};
    for (int v = 0; v < 3; ++v)
    {
        auto &q = r.vertices[v]; q.x = float(NX[v]); q.y = float(NY[v]); q.z = std::max(0.0, Z[v]);
        if ((NX[v] == X[v] && NY[v] == Y[v]) || std::fabs(d) < 1e-3) continue;
        const double a = ((NX[v] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (NY[v] - Y[0])) / d, b = ((X[1] - X[0]) * (NY[v] - Y[0]) - (NX[v] - X[0]) * (Y[1] - Y[0])) / d;
        if (!(std::fabs(a) < 4 && std::fabs(b) < 4)) continue;
        auto mix = [&](double k0, double k1, double k2) { return k0 + a * (k1 - k0) + b * (k2 - k0); };
        q.z = std::max(0.0, mix(Z[0], Z[1], Z[2]));
        if (r.state.prim.fst) { q.u = uint16_t(std::clamp(mix(o[0].u, o[1].u, o[2].u), 0.0, 65535.0)); q.v = uint16_t(std::clamp(mix(o[0].v, o[1].v, o[2].v), 0.0, 65535.0)); }
        else if (const double nq = mix(o[0].q, o[1].q, o[2].q); nq * o[v].q > 0) { q.s = float(mix(o[0].s, o[1].s, o[2].s)); q.t = float(mix(o[0].t, o[1].t, o[2].t)); q.q = float(nq); }
    }
}
inline GSPrimitiveBatch inBetweenPrimXY(const InterpPlan &p, const GSPrimitiveBatch &c, size_t k, float t)
{
    GSPrimitiveBatch r = c;
    if (!p.win.empty() && p.win[k]) r.state.context.scissor = p.wins[p.win[k]];
    if (!p.model.empty() && p.model[k] >= 0)
    {   // p57: moves with the view (or a rigid part): the exact projective way, edges stay straight and closed
        const InterpModel &q = p.models[size_t(p.model[k])]; double X[3], Y[3], Z[3], W[3];
        for (int v = 0; v < c.vertexCount; ++v) if (!q.at(c.vertices[v].x, c.vertices[v].y, c.vertices[v].z, 1.0 - double(t), X[v], Y[v], Z[v], W[v])) return r;
        ferne(r, W);
        if (p.kante.empty() || !p.kante[k] || c.vertexCount != 3) { for (int v = 0; v < c.vertexCount; ++v) { r.vertices[v].x = float(X[v]); r.vertices[v].y = float(Y[v]); r.vertices[v].z = std::max(0.0, Z[v]); } return r; }
        // p60: the game cuts some layers (sky, glow, bullet holes) exactly at the picture edge: such a corner stays at the edge, or a strip of the edge
        // would be bare. plan.kante: not a solid wall (that would open a crack to its neighbour), and not the light or shadow on a wall: it has to
        // stay exactly on that wall, or the depth test throws it away and the wall is bright for one picture (23 Dec 2026, Chicago)
        double NX[3], NY[3];
        for (int v = 0; v < 3; ++v)
        {
            const double cx = c.vertices[v].x, cy = c.vertices[v].y; NX[v] = X[v]; NY[v] = Y[v];
            if ((std::fabs(cx - p.bx0) < 1.2 && X[v] > cx) || (std::fabs(cx - p.bx1 - 1) < 1.3 && X[v] < cx)) NX[v] = cx;
            if ((std::fabs(cy - p.by0) < 1.2 && Y[v] > cy) || (std::fabs(cy - p.by1 - 1) < 1.3 && Y[v] < cy)) NY[v] = cy;
        }
        zumRand(r, X, Y, Z, NX, NY);
        return r;
    }
    const float s = 2.f * (1.f - t); double X[3] = {}, Y[3] = {}, Z[3] = {}, NX[3] = {}, NY[3] = {};
    const bool kante = c.vertexCount == 3 && !p.kante.empty() && p.kante[k];
    for (int v = 0; v < c.vertexCount; ++v)
    {
        const double cx = c.vertices[v].x, cy = c.vertices[v].y, x = cx + p.dxy[k][v * 2] * s, y = cy + p.dxy[k][v * 2 + 1] * s, z = c.vertices[v].z + p.dz[k][v] * double(s);
        if (!kante) { r.vertices[v].x = float(x); r.vertices[v].y = float(y); r.vertices[v].z = z; continue; }
        X[v] = NX[v] = x; Y[v] = NY[v] = y; Z[v] = z;
        if ((std::fabs(cx - p.bx0) < 1.2 && x > cx) || (std::fabs(cx - p.bx1 - 1) < 1.3 && x < cx)) NX[v] = cx;
        if ((std::fabs(cy - p.by0) < 1.2 && y > cy) || (std::fabs(cy - p.by1 - 1) < 1.3 && y < cy)) NY[v] = cy;
    }
    if (kante) zumRand(r, X, Y, Z, NX, NY);
    return r;
}
inline GSPrimitiveBatch inBetweenPrim(const InterpPlan &p, const GSPrimitiveBatch &c, size_t k, float t)
{
    GSPrimitiveBatch r = inBetweenPrimXY(p, c, k, t);
    if (p.uvf.empty() || !p.uvf[k]) return r;
    const auto &x = c.state.context; const double ofx = double(x.xyoffset.ofx) / 16.0, ofy = double(x.xyoffset.ofy) / 16.0;
    const double tw = double(1u << std::min<uint32_t>(10u, uint32_t(x.tex0.tw))), th = double(1u << std::min<uint32_t>(10u, uint32_t(x.tex0.th)));
    double u[3], v[3];
    for (int i = 0; i < c.vertexCount && i < 3; ++i)
    {   // only what shows the picture about where it stands (a mirror or a copy in another size keeps its own piece)
        const auto &q = c.vertices[i]; const double w = q.q != 0.f ? double(q.q) : 1.0;
        u[i] = c.state.prim.fst ? q.u / 16.0 : double(q.s) / w * tw; v[i] = c.state.prim.fst ? q.v / 16.0 : double(q.t) / w * th;
        if (!(std::fabs(u[i] - (q.x - ofx)) < 48.0 && std::fabs(v[i] - (q.y - ofy)) < 48.0)) return r;
    }
    for (int i = 0; i < c.vertexCount && i < 3; ++i)
    {
        auto &q = r.vertices[i]; const double dx = double(q.x) - c.vertices[i].x, dy = double(q.y) - c.vertices[i].y;
        if (c.state.prim.fst) { q.u = uint16_t(std::clamp(std::lround((u[i] + dx) * 16.0), 0l, 65535l)); q.v = uint16_t(std::clamp(std::lround((v[i] + dy) * 16.0), 0l, 65535l)); }
        else { const double w = q.q != 0.f ? double(q.q) : 1.0; q.s = float((u[i] + dx) / tw * w); q.t = float((v[i] + dy) / th * w); }
    }
    return r;
}
}
