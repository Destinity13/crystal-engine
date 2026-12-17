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

// matching: for every primitive of 'to', the index of the same primitive in 'from' (or -1)
inline std::vector<int> match(const std::vector<GSPrimitiveBatch> &fromP, const std::vector<GSPrimitiveBatch> &toP, uint64_t &matched, uint64_t *runInfo = nullptr, uint32_t fbpA = ~0u, uint32_t fbpC = ~0u)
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
    auto tryPair = [&](size_t j, const Run &b) {
        const size_t na = ra[j].count, nb = b.count;
        std::vector<std::pair<size_t, size_t>> pairs;
        size_t x = 0, y = 0;
        auto coh = [&](size_t i, size_t k) { return i < na && k < nb && coherent(fromP[ra[j].first + i], toP[b.first + k]); };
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
    for (size_t bi = 0; bi < rb.size(); ++bi)
    {
        const auto &b = rb[bi];
        for (size_t j = pa; j < ra.size() && j < pa + 96; ++j)
        {
            if (ra[j].key != b.key) continue;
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
struct InterpPlan { std::vector<std::array<float, 6>> dxy; std::vector<std::array<double, 3>> dz; std::vector<int> m; };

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
// the primitive k of C at blend factor t
inline GSPrimitiveBatch inBetweenPrim(const InterpPlan &p, const GSPrimitiveBatch &c, size_t k, float t)
{
    GSPrimitiveBatch r = c;
    const float s = 2.f * (1.f - t);
    for (int v = 0; v < c.vertexCount; ++v)
    {
        r.vertices[v].x = c.vertices[v].x + p.dxy[k][v * 2] * s;
        r.vertices[v].y = c.vertices[v].y + p.dxy[k][v * 2 + 1] * s;
        r.vertices[v].z = c.vertices[v].z + p.dz[k][v] * double(s);
    }
    return r;
}
}
