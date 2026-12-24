// TS2 own renderer: the planner of the in-between frames, second version (p57, 23 Dec 2026). Included by ts2gs_interp.h.
//
// Why: the first one (planInBetween) moved every primitive the way its partner in the frame before had moved, and guessed for
// the ones without a partner. On a turning view up to half of a scene had none (user videos, 23 Dec: bright cracks along the tunnel
// rings of Siberia, walls in pieces for one picture in Chicago, a face in shreds at a camera cut, parts of the frame around the
// level pictures missing).
//
// Now: everything that belongs to the world moves by ONE map, the motion of the camera, fitted to the corners that were
// found in both frames. It is projective (the exact form of a camera motion for screen position + depth), so straight edges stay
// straight and neighbouring parts stay closed, also where the game cut a triangle at the picture edge and no partner exists.
// What does not follow the camera (weapon, people) moves by its own corners or its own map; what stands still in the picture
// (HUD, menus) stays; when the two frames do not show the same scene (camera cut) there is no in-between picture at all (ok = false).
#pragma once

namespace interp2
{
// small open-addressing table: 64-bit key -> int (first entry of a chain)
struct Tab
{
    std::vector<uint64_t> k; std::vector<int> v; size_t mask = 0;
    explicit Tab(size_t n) { size_t c = 64; while (c < n * 2) c <<= 1; k.assign(c, ~0ull); v.assign(c, -1); mask = c - 1; }
    static uint64_t mix(uint64_t h) { h ^= h >> 32; h *= 0xD6E8FEB86659FD93ull; h ^= h >> 32; h *= 0xD6E8FEB86659FD93ull; return h ^ (h >> 32); }
    int *find(uint64_t key) { size_t i = size_t(mix(key)) & mask; while (k[i] != ~0ull) { if (k[i] == key) return &v[i]; i = (i + 1) & mask; } return nullptr; }
    int &at(uint64_t key) { size_t i = size_t(mix(key)) & mask; while (k[i] != ~0ull) { if (k[i] == key) return v[i]; i = (i + 1) & mask; } k[i] = key; return v[i]; }
};
struct Pt { double x, y, z, X, Y, Z; int comp; };   // corner in C, the same corner in A

// least squares for the 11 numbers of the x and y rows; w = weights 0/1. A small pull towards "no motion" keeps flat scenes solvable.
inline bool fit(const std::vector<Pt> &p, const std::vector<int> &idx, InterpModel &m)
{
    constexpr int N = 11; double M[N][N + 1] = {};
    for (int i : idx)
    {
        const Pt &q = p[size_t(i)];
        const double x = (q.x - m.ox) * m.sx, y = (q.y - m.oy) * m.sx, z = (q.z - m.oz) * m.sz, X = (q.X - m.ox) * m.sx, Y = (q.Y - m.oy) * m.sx;
        const double u[N] = {x, y, z, 1, 0, 0, 0, 0, -X * x, -X * y, -X * z}, v[N] = {0, 0, 0, 0, x, y, z, 1, -Y * x, -Y * y, -Y * z};
        for (int r = 0; r < N; ++r) { for (int c = r; c < N; ++c) M[r][c] += u[r] * u[c] + v[r] * v[c]; M[r][N] += u[r] * (X - x) + v[r] * (Y - y); }
    }
    const double ridge = 1e-7 * double(idx.size()) + 1e-12;
    for (int r = 0; r < N; ++r) { M[r][r] += ridge; for (int c = 0; c < r; ++c) M[r][c] = M[c][r]; }
    for (int c = 0; c < N; ++c)
    {
        int b = c; for (int r = c + 1; r < N; ++r) if (std::fabs(M[r][c]) > std::fabs(M[b][c])) b = r;
        if (std::fabs(M[b][c]) < 1e-18) return false;
        if (b != c) for (int k = c; k <= N; ++k) std::swap(M[b][k], M[c][k]);
        for (int r = 0; r < N; ++r) if (r != c) { const double f = M[r][c] / M[c][c]; if (f != 0) for (int k = c; k <= N; ++k) M[r][k] -= f * M[c][k]; }
    }
    double t[N]; for (int r = 0; r < N; ++r) t[r] = M[r][N] / M[r][r];
    for (int i = 0; i < 4; ++i) { m.a[i] = t[i] + (i == 0); m.b[i] = t[4 + i] + (i == 1); }
    for (int i = 0; i < 3; ++i) m.c[i] = t[8 + i];
    return true;
}
inline double err2(const InterpModel &m, const Pt &q)
{
    const double x = (q.x - m.ox) * m.sx, y = (q.y - m.oy) * m.sx, z = (q.z - m.oz) * m.sz, w = 1.0 + m.c[0] * x + m.c[1] * y + m.c[2] * z;
    if (!(w > 0.1)) return 1e9;
    const double X = (m.a[0] * x + m.a[1] * y + m.a[2] * z + m.a[3]) / w / m.sx + m.ox - q.X, Y = (m.b[0] * x + m.b[1] * y + m.b[2] * z + m.b[3]) / w / m.sx + m.oy - q.Y;
    return X * X + Y * Y;
}
// the depth row, from the corners the map fits
inline void fitDepth(const std::vector<Pt> &p, const std::vector<int> &idx, InterpModel &m)
{
    double M[4][5] = {};
    for (int i : idx)
    {
        const Pt &q = p[size_t(i)];
        const double u[4] = {(q.x - m.ox) * m.sx, (q.y - m.oy) * m.sx, (q.z - m.oz) * m.sz, 1}, w = 1.0 + m.c[0] * u[0] + m.c[1] * u[1] + m.c[2] * u[2];
        const double R = (q.Z - m.oz) * m.sz * w - u[2];
        for (int r = 0; r < 4; ++r) { for (int c = 0; c < 4; ++c) M[r][c] += u[r] * u[c]; M[r][4] += u[r] * R; }
    }
    for (int r = 0; r < 4; ++r) M[r][r] += 1e-9 * double(idx.size()) + 1e-12;
    for (int c = 0; c < 4; ++c)
    {
        int b = c; for (int r = c + 1; r < 4; ++r) if (std::fabs(M[r][c]) > std::fabs(M[b][c])) b = r;
        if (std::fabs(M[b][c]) < 1e-18) return;
        if (b != c) for (int k = c; k < 5; ++k) std::swap(M[b][k], M[c][k]);
        for (int r = 0; r < 4; ++r) if (r != c) { const double f = M[r][c] / M[c][c]; for (int k = c; k < 5; ++k) M[r][k] -= f * M[c][k]; }
    }
    for (int r = 0; r < 4; ++r) m.d[r] = M[r][4] / M[r][r] + (r == 2);
}
// the map most of these corners agree on (random picks, then least squares over everybody who agrees); returns how many agree
inline size_t search(const std::vector<Pt> &p, InterpModel &best, uint32_t &rng, int tries)
{
    if (p.size() < 24) return 0;
    std::vector<int> test; const size_t step = std::max<size_t>(1, p.size() / 500u);
    for (size_t i = 0; i < p.size(); i += step) test.push_back(int(i));
    auto next = [&rng] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; };
    size_t top = 0; InterpModel m = best; std::vector<int> pick(7);
    for (int k = 0; k < tries; ++k)
    {
        if (k == 0) { m = best; }   // "no motion" first
        else { for (int &i : pick) i = int(next() % p.size()); if (!fit(p, pick, m)) continue; }
        size_t n = 0; for (int i : test) n += err2(m, p[size_t(i)]) < 0.36;
        if (n > top) { top = n; best = m; if (k > 6 && n * 10 > test.size() * 8) break; }
    }
    if (top < 8) return 0;
    std::vector<int> in; size_t cnt = 0;
    for (int pass = 0; pass < 4; ++pass)
    {
        const double lim = pass == 0 ? 0.36 : 0.16; in.clear();
        for (size_t i = 0; i < p.size(); ++i) if (err2(best, p[i]) < lim) in.push_back(int(i));
        if (in.size() < 12) return 0;
        InterpModel n = best; if (!fit(p, in, n)) break;
        size_t c = 0; for (size_t i = 0; i < p.size(); ++i) c += err2(n, p[i]) < 0.16;
        if (c + 2 < cnt) break;
        best = n; cnt = c;
    }
    fitDepth(p, in, best);
    return cnt;
}

// ---- the camera itself (p58, 23 Dec 2026, user: "a general render problem, not single spots"). Every corner the game draws carries its exact
// distance: Q is 1/w, and the depth value is linear in it, with the same two numbers in every level (checked on 9 recordings, every textured
// corner of the world fits to 1 part in 1000; the weapon in the hand has its own depth range above kWaffe). So the real 3D position
// of every corner is known, and the motion between two frames is one rotation and one translation: 6 numbers, found from hundreds of corners,
// and still exact with a single wall in the picture. 36 pairs of frames from 5 recordings: 0.02 to 0.1 pixels off.
constexpr double kQa = 4.00433e-07, kQb = 9.998e-04, kWaffe = 8323062.0;
struct Pose { double R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, t[3] = {0, 0, 0}, zoom = 1; };   // C -> A; zoom = field of view of A against C
struct P3 { double x, y, q, X, Y; double u[3], U[3]; double w = 0, s2 = 1; };                                   // picture positions (from the centre), 1/w, 3D in C and in A
inline void rot(const double *w, double *R)
{
    const double th = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), s = th < 1e-9 ? 1.0 : std::sin(th) / th, c = th < 1e-9 ? 0.5 : (1.0 - std::cos(th)) / (th * th);
    const double x = w[0], y = w[1], z = w[2];
    R[0] = 1 - c * (y * y + z * z); R[1] = -s * z + c * x * y; R[2] = s * y + c * x * z; R[3] = s * z + c * x * y; R[4] = 1 - c * (x * x + z * z); R[5] = -s * x + c * y * z;
    R[6] = -s * y + c * x * z; R[7] = s * x + c * y * z; R[8] = 1 - c * (x * x + y * y);
}
inline void mul(const double *A, const double *B, double *C) { double o[9]; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) o[i * 3 + j] = A[i * 3] * B[j] + A[i * 3 + 1] * B[3 + j] + A[i * 3 + 2] * B[6 + j]; std::memcpy(C, o, sizeof o); }
// picture position in A of a corner of C
inline bool proj(const Pose &p, const P3 &c, double fx, double fy, double &X, double &Y, double *V = nullptr)
{
    double v[3]; for (int i = 0; i < 3; ++i) v[i] = p.R[i * 3] * c.u[0] + p.R[i * 3 + 1] * c.u[1] + p.R[i * 3 + 2] * c.u[2] + p.t[i];
    if (V) std::memcpy(V, v, sizeof v);
    if (!(v[2] > 0.02)) return false;
    X = v[0] / v[2] * fx * p.zoom; Y = v[1] / v[2] * fy * p.zoom; return true;
}
inline double err2(const Pose &p, const P3 &c, double fx, double fy) { double X, Y; if (!proj(p, c, fx, fy, X, Y)) return 1e9; X -= c.X; Y -= c.Y; return X * X + Y * Y; }
// rotation + translation that lays three 3D points on their partners: the two triangles' own axes (exact for a rigid motion)
inline bool ausDrei(const P3 &a, const P3 &b, const P3 &c, Pose &p)
{
    auto achsen = [](const double *o, const double *e, const double *f, double *M) {
        double x[3], y[3], z[3]; for (int i = 0; i < 3; ++i) { x[i] = e[i] - o[i]; y[i] = f[i] - o[i]; }
        const double lx = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]); if (!(lx > 1e-4)) return false; for (double &v : x) v /= lx;
        z[0] = x[1] * y[2] - x[2] * y[1]; z[1] = x[2] * y[0] - x[0] * y[2]; z[2] = x[0] * y[1] - x[1] * y[0];
        const double lz = std::sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]); if (!(lz > 1e-4)) return false; for (double &v : z) v /= lz;
        y[0] = z[1] * x[2] - z[2] * x[1]; y[1] = z[2] * x[0] - z[0] * x[2]; y[2] = z[0] * x[1] - z[1] * x[0];
        for (int i = 0; i < 3; ++i) { M[i * 3] = x[i]; M[i * 3 + 1] = y[i]; M[i * 3 + 2] = z[i]; }
        return true; };
    double A[9], B[9], At[9]; if (!achsen(a.u, b.u, c.u, A) || !achsen(a.U, b.U, c.U, B)) return false;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) At[i * 3 + j] = A[j * 3 + i];
    mul(B, At, p.R); for (int i = 0; i < 3; ++i) p.t[i] = a.U[i] - (p.R[i * 3] * a.u[0] + p.R[i * 3 + 1] * a.u[1] + p.R[i * 3 + 2] * a.u[2]);
    return true;
}
// least squares on the picture positions; zoomFrei: the field of view may change between the two frames (scope)
inline bool feiner(const std::vector<P3> &P, Pose &p, double fx, double fy, double lim, bool zoomFrei)
{
    constexpr int N = 7; double M[N][N + 1] = {}; size_t n = 0;
    for (const P3 &c : P)
    {
        double X, Y, v[3]; if (!proj(p, c, fx, fy, X, Y, v)) continue;
        const double ex = X - c.X, ey = Y - c.Y; if (ex * ex + ey * ey > lim * lim * c.s2) continue;
        ++n; const double gew = 1.0 / c.s2; const double gx = fx * p.zoom, gy = fy * p.zoom, x = v[0] / v[2], y = v[1] / v[2], iz = 1.0 / v[2];
        const double a[N] = {-gx * x * y, gx * (1 + x * x), -gx * y, gx * iz, 0, -gx * x * iz, zoomFrei ? X : 0.0}, b[N] = {-gy * (1 + y * y), gy * x * y, gy * x, 0, gy * iz, -gy * y * iz, zoomFrei ? Y : 0.0};
        for (int r = 0; r < N; ++r) { for (int k = r; k < N; ++k) M[r][k] += gew * (a[r] * a[k] + b[r] * b[k]); M[r][N] -= gew * (a[r] * ex + b[r] * ey); }
    }
    if (n < 4) return false;
    double tr = 0; for (int r = 0; r < N; ++r) tr += M[r][r];
    for (int r = 0; r < N; ++r) { M[r][r] += 1e-10 * tr + 1e-12; for (int k = 0; k < r; ++k) M[r][k] = M[k][r]; }
    if (!zoomFrei) M[6][6] += 1.0; else M[6][6] += 1e4;   // (a weak pull to "no zoom")
    for (int c = 0; c < N; ++c)
    {
        int b = c; for (int r = c + 1; r < N; ++r) if (std::fabs(M[r][c]) > std::fabs(M[b][c])) b = r;
        if (std::fabs(M[b][c]) < 1e-18) return false;
        if (b != c) for (int k = c; k <= N; ++k) std::swap(M[b][k], M[c][k]);
        for (int r = 0; r < N; ++r) if (r != c) { const double f = M[r][c] / M[c][c]; if (f != 0) for (int k = c; k <= N; ++k) M[r][k] -= f * M[c][k]; }
    }
    double d[N]; for (int r = 0; r < N; ++r) d[r] = M[r][N] / M[r][r];
    double R[9]; rot(d, R); mul(R, p.R, p.R);
    double t[3]; for (int i = 0; i < 3; ++i) t[i] = R[i * 3] * p.t[0] + R[i * 3 + 1] * p.t[1] + R[i * 3 + 2] * p.t[2] + d[3 + i];
    std::memcpy(p.t, t, sizeof t); if (zoomFrei) p.zoom *= std::exp(std::clamp(d[6], -0.2, 0.2));
    return true;
}
// the lens: half the picture height over tan(30 degrees); the width follows from the picture shape. Learned again when it does not fit
// (4:3, ultrawide, wider field of view, scope).
struct Linse { double fx = 256.0 / (0.57735026919 * 16.0 / 9.0), fy = 224.0 / 0.57735026919; double hw = 256, hh = 224; int pause = 0, fein = 0; };
inline size_t kamera(std::vector<P3> &P, double fx, double fy, Pose &best, uint32_t &rng, int tries, bool zoomFrei, const std::function<double(const Pose &)> &wahr = {})
{
    for (P3 &c : P) { c.u[0] = c.x / fx / c.q; c.u[1] = c.y / fy / c.q; c.u[2] = 1.0 / c.q; }
    // (U: the third coordinate of the partner is its own 1/w, kept in U[2] by the caller; X, Y from the picture)
    for (P3 &c : P) { c.U[0] = c.X / fx * c.U[2]; c.U[1] = c.Y / fy * c.U[2]; }
    auto next = [&rng] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; };
    std::vector<P3> T; const size_t step = std::max<size_t>(1, P.size() / 400u); for (size_t i = 0; i < P.size(); i += step) T.push_back(P[i]);
    const Pose zuvor = best; size_t top = 0; double topW = 0, alleW = 0; for (const P3 &c : T) alleW += c.w;
    for (int k = 0; k < tries; ++k)
    {
        Pose p; if (k == 1) p = best; if (k > 1 && !ausDrei(P[next() % P.size()], P[next() % P.size()], P[next() % P.size()], p)) continue;
        if (k > 0) feiner(T, p, fx, fy, 6.0, zoomFrei);
        if (k > 0) feiner(T, p, fx, fy, 2.0, zoomFrei);
        // p68: the corners count by the area of the picture they stand for, not one by one: a figure of 75 corners that turns in front of a wall
        // of three big triangles is not the camera (bot match close to a wall: every second picture shifted by up to 30 lines)
        double g = 0; size_t n = 0; for (const P3 &c : T) if (const double e = err2(p, c, fx, fy); e < c.s2) { ++n; g += c.w * (1.0 - 0.6 * e / c.s2); }   // the closer the better
        if (n >= 4 && g > topW) { top = n; topW = g; best = p; }
        if (topW > 0.92 * alleW || (k >= 1 && topW > 0.70 * alleW) || (k >= 15 && topW > 0.50 * alleW)) break;
    }
    if (top < 4) return 0;
    // p68: refined with everything within two pixels, slow things in the scene pull at the result as well (a bot that breathes in front of a still
    // camera). So several starts (the best guess, the motion of the frame before, no motion) go down to half a pixel, and the one that
    // explains most corners exactly wins.
    {
        auto genau = [&](const Pose &p) { double g = 0; for (const P3 &c : T) if (const double e = err2(p, c, fx, fy); e < 0.25 * c.s2) g += c.w * (1.0 - e / (0.25 * c.s2)); return g; };
        const Pose start[3] = {best, zuvor, Pose{}}; std::vector<std::pair<double, Pose>> alle;
        for (int k = 0; k < 3; ++k)
        {
            Pose p = start[k]; alle.push_back({genau(p), p});
            for (double lim : {2.0, 1.2, 0.8, 0.6, 0.5}) if (!feiner(T, p, fx, fy, lim, zoomFrei)) break;
            alle.push_back({genau(p), p});
            p = start[k]; for (double lim : {0.7, 0.5, 0.4}) if (!feiner(T, p, fx, fy, lim, zoomFrei)) break;
            alle.push_back({genau(p), p});
        }
        double gb = -1; for (const auto &a : alle) if (a.first > gb) { gb = a.first; best = a.second; }
        // p70 (bot match close to a wall, bullet holes gone in every tenth picture): few pairs, and two motions explain about as many of them. The
        // corners without a partner decide: how many of them stand in the older frame where this motion says?
        if (wahr && gb < 0.9 * alleW)
        {
            double sb = -1; const Pose *w = nullptr; for (const auto &a : alle) if (a.first > 0.6 * gb) if (const double s = a.first / alleW + wahr(a.second); s > sb) { sb = s; w = &a.second; }
            if (w) { const Pose q = *w; best = q; }
        }
    }
    for (double lim : {0.6, 0.5, 0.4}) if (!feiner(P, best, fx, fy, lim, zoomFrei)) break;
    size_t n = 0; double g = 0, all = 0; for (const P3 &c : P) { all += c.w; if (err2(best, c, fx, fy) < 0.16 * c.s2) { ++n; g += c.w; } }
    return n < 4 || !(all > 0) ? n : std::max<size_t>(4, size_t(g / all * double(P.size()) + 0.5));   // how many of them agree, by area
}
// pose and lens together (8 numbers), from a pose and a lens that are roughly right; needs a turning view
inline void linse(const std::vector<P3> &P, Pose &p, double &fx, double &fy)
{
    std::vector<P3> T; const size_t step = std::max<size_t>(1, P.size() / 600u); for (size_t i = 0; i < P.size(); i += step) T.push_back(P[i]);
    auto lage = [](const P3 &c, const Pose &q, double gx, double gy, double &X, double &Y, double *v) {
        P3 d = c; d.u[0] = c.x / gx / c.q; d.u[1] = c.y / gy / c.q; d.u[2] = 1.0 / c.q; return proj(q, d, gx, gy, X, Y, v); };
    for (double lim : {8.0, 6.0, 4.0, 3.0, 2.0, 1.5, 1.0, 0.8, 0.6, 0.6})
    {
        constexpr int N = 8; double M[N][N + 1] = {}; size_t n = 0; const double e = 1e-4;
        for (const P3 &c : T)
        {
            double X, Y, v[3], X1, Y1, X2, Y2, h[3]; if (!lage(c, p, fx, fy, X, Y, v)) continue;
            const double ex = X - c.X, ey = Y - c.Y; if (ex * ex + ey * ey > lim * lim) continue;
            if (!lage(c, p, fx * (1 + e), fy, X1, Y1, h) || !lage(c, p, fx, fy * (1 + e), X2, Y2, h)) continue;
            ++n; const double gx = fx * p.zoom, gy = fy * p.zoom, x = v[0] / v[2], y = v[1] / v[2], iz = 1.0 / v[2];
            const double a[N] = {-gx * x * y, gx * (1 + x * x), -gx * y, gx * iz, 0, -gx * x * iz, (X1 - X) / e, (X2 - X) / e}, b[N] = {-gy * (1 + y * y), gy * x * y, gy * x, 0, gy * iz, -gy * y * iz, (Y1 - Y) / e, (Y2 - Y) / e};
            for (int r = 0; r < N; ++r) { for (int k = r; k < N; ++k) M[r][k] += a[r] * a[k] + b[r] * b[k]; M[r][N] -= a[r] * ex + b[r] * ey; }
        }
        if (n < 20) return;
        double tr = 0; for (int r = 0; r < 6; ++r) tr += M[r][r];
        for (int r = 0; r < N; ++r) { M[r][r] += 1e-10 * tr + (r >= 6 ? 0.02 * double(n) : 1e-12); for (int k = 0; k < r; ++k) M[r][k] = M[k][r]; }
        for (int c = 0; c < N; ++c)
        {
            int b = c; for (int r = c + 1; r < N; ++r) if (std::fabs(M[r][c]) > std::fabs(M[b][c])) b = r;
            if (std::fabs(M[b][c]) < 1e-18) return;
            if (b != c) for (int k = c; k <= N; ++k) std::swap(M[b][k], M[c][k]);
            for (int r = 0; r < N; ++r) if (r != c) { const double f = M[r][c] / M[c][c]; if (f != 0) for (int k = c; k <= N; ++k) M[r][k] -= f * M[c][k]; }
        }
        double d[N]; for (int r = 0; r < N; ++r) d[r] = M[r][N] / M[r][r];
        double R[9]; rot(d, R); mul(R, p.R, p.R); double t[3]; for (int i = 0; i < 3; ++i) t[i] = R[i * 3] * p.t[0] + R[i * 3 + 1] * p.t[1] + R[i * 3 + 2] * p.t[2] + d[3 + i];
        std::memcpy(p.t, t, sizeof t); fx *= std::exp(std::clamp(d[6], -0.15, 0.15)); fy *= std::exp(std::clamp(d[7], -0.15, 0.15));
    }
}
// the same map for InterpModel (position and depth in the picture, projective)
inline bool alsModell(const Pose &p, double fx, double fy, double cx, double cy, InterpModel &m)
{
    m.ox = cx; m.oy = cy; m.oz = 0; m.sx = 1.0 / 256; m.sz = 1.0 / 1048576.0;
    // with d = (x / fx, y / fy, 1) and q = a z + b: w' = R3 d + t3 q, x' = zoom fx (R1 d + t1 q) / w', q' = q / w', z' = (q' - b) / a
    const double e = 1.0 / m.sx, g = 1.0 / m.sz; auto zeile = [&](int r, double *o) { o[0] = p.R[r * 3] * e / fx; o[1] = p.R[r * 3 + 1] * e / fy; o[2] = p.t[r] * kQa * g; o[3] = p.R[r * 3 + 2] + p.t[r] * kQb; };
    double A[4], B[4], W[4]; zeile(0, A); zeile(1, B); zeile(2, W); if (!(W[3] > 0.05)) return false;
    for (int i = 0; i < 4; ++i) { m.a[i] = A[i] * fx * p.zoom * m.sx / W[3]; m.b[i] = B[i] * fy * p.zoom * m.sx / W[3]; }
    for (int i = 0; i < 3; ++i) m.c[i] = W[i] / W[3];
    const double Q[4] = {0, 0, kQa * g, kQb}; for (int i = 0; i < 4; ++i) m.d[i] = (Q[i] - kQb * W[i]) / kQa * m.sz / W[3];
    return true;
}

// partners by texture: a triangle of a mesh has the same texture and the same three texture coordinates in every frame, however far it
// moved (the order of the draws and small motion, which the first matcher needs, both fail on a fast turn). Where the same piece
// of texture is there several times, the n-th belongs to the n-th if both frames have the same number of them.
inline void byTexture(const std::vector<GSPrimitiveBatch> &AP, const std::vector<GSPrimitiveBatch> &CP, uint32_t fbpC, uint32_t fbpA, std::vector<int> &m)
{
    auto id = [](const GSPrimitiveBatch &b, uint32_t own) -> uint64_t {
        if (b.vertexCount != 3 || !b.state.prim.tme || b.state.context.frame.fbp != own) return 0;
        const auto &c = b.state.context;
        uint64_t h = (uint64_t(c.tex0.tbp0) << 32) ^ (uint64_t(c.tex0.cbp) << 8) ^ (uint64_t(c.tex0.psm) << 50) ^ (uint64_t(b.state.prim.type) << 60) ^ (uint64_t(b.state.prim.abe) << 59);
        for (int v = 0; v < 3; ++v)
        {
            const auto &q = b.vertices[v]; int64_t s, t;
            if (b.state.prim.fst) { s = q.u; t = q.v; }
            else { if (!(std::fabs(q.q) > 1e-20f)) return 0; const double S = double(q.s) / q.q, T = double(q.t) / q.q; if (!(std::fabs(S) < 1e6 && std::fabs(T) < 1e6)) return 0; s = int64_t(std::floor(S * 4096.0 + 0.37)); t = int64_t(std::floor(T * 4096.0 + 0.37)); }
            h = Tab::mix(h ^ (uint64_t(s) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(t) * 0xC2B2AE3D27D4EB4Full + v));
        }
        return h ? h : 1; };
    struct E { int nA = 0, nC = 0, a = -1; };
    std::vector<E> e; Tab t(AP.size() + CP.size() + 8); std::vector<int> nextA(AP.size(), -1), last; std::vector<uint64_t> hC(CP.size(), 0);
    for (size_t i = 0; i < AP.size(); ++i)
    {
        const uint64_t h = id(AP[i], fbpA); if (!h) continue;
        int &k = t.at(h); if (k < 0) { k = int(e.size()); e.push_back({}); last.push_back(-1); }
        E &x = e[size_t(k)]; if (x.nA++ == 0) x.a = int(i); else nextA[size_t(last[size_t(k)])] = int(i);
        last[size_t(k)] = int(i);
    }
    for (size_t i = 0; i < CP.size(); ++i) { hC[i] = id(CP[i], fbpC); if (hC[i]) if (const int *k = t.find(hC[i])) ++e[size_t(*k)].nC; }
    for (size_t i = 0; i < CP.size(); ++i)
    {
        if (!hC[i]) continue;
        const int *k = t.find(hC[i]); if (!k) { m[i] = -1; continue; }   // this piece of texture was not in the older frame: a pair by order is wrong
        E &x = e[size_t(*k)]; if (x.nA != x.nC || x.a < 0) { if (m[i] >= 0 && id(AP[size_t(m[i])], fbpA) != hC[i]) m[i] = -1; continue; }
        m[i] = x.a; x.a = nextA[size_t(x.a)];
    }
}
}

namespace interp2
{
// p60: shining things (dark glass of the pause menu, chrome of a weapon): their texture is a reflection, so its coordinates are other ones in every
// frame and no triangle finds itself by them. The mesh is still drawn as the same run of triangles: same texture, same length, the
// n-th of its kind in both frames, and close to where it was.
inline void byRun(const std::vector<GSPrimitiveBatch> &AP, const std::vector<GSPrimitiveBatch> &CP, uint32_t fbpC, uint32_t fbpA, std::vector<int> &m)
{
    struct R { uint64_t key; size_t at, n; int next; };
    auto runs = [](const std::vector<GSPrimitiveBatch> &P, uint32_t own, std::vector<R> &out) {
        uint64_t last = 0;
        for (size_t i = 0; i < P.size(); ++i)
        {
            const auto &b = P[i]; const auto &c = b.state.context; uint64_t k = 0;
            if (b.vertexCount == 3 && b.state.prim.tme && c.frame.fbp == own && b.vertices[0].z >= kWaffe)
                k = Tab::mix((uint64_t(c.tex0.tbp0) << 32) ^ (uint64_t(c.tex0.cbp) << 8) ^ (uint64_t(c.tex0.psm) << 50) ^ (uint64_t(b.state.prim.type) << 60) ^ uint64_t(b.state.prim.abe)) | 1;
            if (k && k == last) ++out.back().n; else if (k) out.push_back({k, i, 1, -1});
            last = k;
        } };
    std::vector<R> a, c; runs(CP, fbpC, c); if (c.empty()) return; runs(AP, fbpA, a); if (a.empty()) return;
    struct E { int nA = 0, nC = 0, a = -1, last = -1; }; std::vector<E> e; Tab t(a.size() + c.size() + 8);
    auto of = [&](const R &r) -> E & { int &i = t.at(Tab::mix(r.key ^ (uint64_t(r.n) * 0x9E3779B97F4A7C15ull))); if (i < 0) { i = int(e.size()); e.push_back({}); } return e[size_t(i)]; };
    for (size_t i = 0; i < a.size(); ++i) { E &x = of(a[i]); ++x.nA; if (x.a < 0) x.a = int(i); else a[size_t(x.last)].next = int(i); x.last = int(i); }
    for (const R &r : c) ++of(r).nC;
    for (const R &r : c)
    {
        E &x = of(r); const int ia = x.a; if (ia < 0) continue; x.a = a[size_t(ia)].next; if (x.nA != x.nC) continue;
        size_t ohne = 0; for (size_t i = 0; i < r.n; ++i) ohne += m[r.at + i] < 0; if (ohne * 2 < r.n) continue;
        const R &q = a[size_t(ia)]; float dx0 = 1e9f, dx1 = -1e9f, dy0 = 1e9f, dy1 = -1e9f;
        for (size_t i = 0; i < r.n; ++i) for (int v = 0; v < 3; ++v)
        { const auto &A = AP[q.at + i].vertices[v], &C = CP[r.at + i].vertices[v]; dx0 = std::min(dx0, A.x - C.x); dx1 = std::max(dx1, A.x - C.x); dy0 = std::min(dy0, A.y - C.y); dy1 = std::max(dy1, A.y - C.y); }
        if (dx0 < -48 || dx1 > 48 || dy0 < -48 || dy1 > 48 || dx1 - dx0 > 24 || dy1 - dy0 > 24) continue;
        for (size_t i = 0; i < r.n; ++i) m[r.at + i] = int(q.at + i);
    }
}
}

inline InterpPlan planInBetween2(const std::vector<GSPrimitiveBatch> &AP, const std::vector<GSPrimitiveBatch> &CP, uint32_t dispFbp, InterpStats &st, uint32_t fbpA = ~0u)
{
    using namespace interp2;
    if (fbpA == ~0u) fbpA = dispFbp;
    InterpPlan plan; plan.dxy.assign(CP.size(), {}); plan.dz.assign(CP.size(), {}); plan.model.assign(CP.size(), int8_t(-1));
    if (CP.empty() || AP.empty()) { plan.ok = false; return plan; }
    plan.m = match(AP, CP, st.matched, st.runs, fbpA, dispFbp, true);
    byTexture(AP, CP, dispFbp, fbpA, plan.m);
    byRun(AP, CP, dispFbp, fbpA, plan.m);
    const auto &m = plan.m;
    auto zTest = [](const GSPrimitiveBatch &b) { const uint64_t t = b.state.context.test; return ((t >> 16) & 1u) != 0u && ((t >> 17) & 3u) >= 2u; };
    auto isTri = [](const GSPrimitiveBatch &b) { return b.vertexCount == 3; };
    // ---- corners of C: one number per distinct corner (display buffer, triangles), and the parts they hang together in
    std::vector<int> disp; disp.reserve(CP.size());
    for (size_t k = 0; k < CP.size(); ++k) if (CP[k].state.context.frame.fbp == dispFbp) disp.push_back(int(k));
    auto bits = [](float x, float y) { uint32_t a, b; std::memcpy(&a, &x, 4); std::memcpy(&b, &y, 4); return (uint64_t(a) << 32) | b; };
    auto ckey = [&](const GSVertex &v) { uint64_t z; std::memcpy(&z, &v.z, 8); return Tab::mix(bits(v.x, v.y)) ^ (Tab::mix(z) * 3u); };
    struct Corner { double x, y, z; int comp; float dx = 0, dy = 0; double dz = 0; bool moved = false; };
    std::vector<Corner> cor; cor.reserve(disp.size() * 2);
    std::vector<std::array<int, 3>> cid(CP.size(), {-1, -1, -1});
    std::vector<int> up;   // union-find over corners
    auto root = [&up](int i) { while (up[size_t(i)] != i) { up[size_t(i)] = up[size_t(up[size_t(i)])]; i = up[size_t(i)]; } return i; };
    {
        Tab t(disp.size() * 3 + 8);
        for (int k : disp)
        {
            const auto &b = CP[size_t(k)]; if (!isTri(b)) continue;
            for (int v = 0; v < 3; ++v)
            {
                int &e = t.at(ckey(b.vertices[v]));
                if (e < 0) { e = int(cor.size()); cor.push_back({b.vertices[v].x, b.vertices[v].y, b.vertices[v].z, 0}); up.push_back(e); }
                cid[size_t(k)][size_t(v)] = e;
            }
            const int r0 = root(cid[size_t(k)][0]); for (int v = 1; v < 3; ++v) up[size_t(root(cid[size_t(k)][size_t(v)]))] = r0;
        }
    }
    for (size_t i = 0; i < cor.size(); ++i) cor[i].comp = root(int(i));
    // ---- corners of A in a grid (1 pixel), to ask "is there a corner of the older frame at this place?"
    struct AC { float x, y; double z; int next; };
    std::vector<AC> ac; ac.reserve(AP.size() * 2); Tab grid(AP.size() * 3 + 8);
    auto cell = [](int x, int y) { return (uint64_t(uint32_t(x)) << 32) | uint32_t(y); };
    for (const auto &b : AP)
    {
        if (b.state.context.frame.fbp != fbpA || !isTri(b)) continue;
        for (int v = 0; v < 3; ++v)
        {
            const float x = b.vertices[v].x, y = b.vertices[v].y; int &h = grid.at(cell(int(std::floor(x)), int(std::floor(y))));
            bool da = false; for (int i = h; i >= 0 && !da; i = ac[size_t(i)].next) da = ac[size_t(i)].x == x && ac[size_t(i)].y == y && ac[size_t(i)].z == b.vertices[v].z;
            if (!da) { ac.push_back({x, y, b.vertices[v].z, h}); h = int(ac.size()) - 1; }
        }
    }
    double zSpan = 1; { std::vector<double> z; for (size_t i = 0; i < cor.size(); i += 7) z.push_back(cor[i].z); if (z.size() > 8) { std::sort(z.begin(), z.end()); zSpan = std::max(1.0, z[z.size() * 95 / 100] - z[z.size() / 20]); } }
    auto present = [&](double x, double y, double z, double tol) {
        const int x0 = int(std::floor(x - tol)), x1 = int(std::floor(x + tol)), y0 = int(std::floor(y - tol)), y1 = int(std::floor(y + tol));
        for (int yy = y0; yy <= y1; ++yy) for (int xx = x0; xx <= x1; ++xx)
        {
            const int *h = grid.find(cell(xx, yy)); if (!h) continue;
            for (int i = *h; i >= 0; i = ac[size_t(i)].next)
                if (std::fabs(ac[size_t(i)].x - x) <= tol && std::fabs(ac[size_t(i)].y - y) <= tol && std::fabs(ac[size_t(i)].z - z) <= 0.02 * std::fabs(z) + 0.01 * zSpan) return true;
        }
        return false; };
    // visible part of the display buffer in primitive coordinates
    double vx0 = 1e9, vy0 = 1e9, vx1 = -1e9, vy1 = -1e9;
    for (int k : disp)
    {
        const auto &c = CP[size_t(k)].state.context; const double ox = double(c.xyoffset.ofx) / 16.0, oy = double(c.xyoffset.ofy) / 16.0;
        vx0 = std::min(vx0, ox + c.scissor.x0); vy0 = std::min(vy0, oy + c.scissor.y0); vx1 = std::max(vx1, ox + c.scissor.x1); vy1 = std::max(vy1, oy + c.scissor.y1);
    }
    plan.bx0 = vx0; plan.by0 = vy0; plan.bx1 = vx1; plan.by1 = vy1;
    // ---- parts: what each of them does. -2 = open, -1 = own corners, 0 = stands still, 1.. = map (index + 1)
    struct Part { bool bau = false; bool fern = false; bool tief = false; bool welt = true; int n = 0; std::array<int, 6> hit{}; std::array<int, 6> asked{}; int what = -2; int prims = 0, still = 0, paired = 0; double sx = 0, sy = 0, sz = 0; int mv = 0; bool z = false; };
    std::vector<Part> part(cor.size());
        // the weapon has all of its corners in the near range. A wall the player stands right at reaches into it with one or two corners (below his
    // feet, beside him), that does not make it a thing in the hand (p68: it moved by its own corners then and tore off the next wall)
    for (size_t i = 0; i < cor.size(); ++i) { Part &p = part[size_t(cor[i].comp)]; ++p.n; if (cor[i].z < kWaffe) p.fern = true; }
    for (Part &p : part) p.welt = p.fern || p.n == 0;
    // stands still: the same primitive at the same place in A
    {
        Tab at(AP.size() + 8);
        auto pkey = [&](const GSPrimitiveBatch &b) { uint64_t h = uint64_t(b.state.prim.type) * 1315423911u ^ (uint64_t(b.state.context.tex0.tbp0) << 20); for (int v = 0; v < b.vertexCount; ++v) h = Tab::mix(h ^ bits(b.vertices[v].x, b.vertices[v].y)); return h; };
        for (size_t i = 0; i < AP.size(); ++i) if (AP[i].state.context.frame.fbp == fbpA) at.at(pkey(AP[i])) = 1;
        for (int k : disp)
        {
            const auto &b = CP[size_t(k)]; const bool same = at.find(pkey(b)) != nullptr;
            if (isTri(b)) { Part &p = part[size_t(cor[size_t(cid[size_t(k)][0])].comp)]; ++p.prims; p.still += same; p.paired += m[size_t(k)] >= 0; p.z = p.z || zTest(b); p.bau = p.bau || (b.state.prim.tme && !b.state.prim.fst); p.tief = p.tief || !b.state.context.zbuf.zmask; }
            else if (!same) plan.model[size_t(k)] = -2;   // a sprite that is not at its place: looked at below
        }
    }
    for (auto &p : part) if (p.prims && p.still * 10 >= p.prims * 9) p.what = 0;
    // ---- the maps: first the one most corners agree on (the camera), then those of what is left (sky, second view, rigid things)
    uint32_t rng = 0x2545F491u;
    std::vector<Pt> pts, fest;   // fest (p68): corners of the world that did not move. They were left out, so with a still camera only moving things told where it went
    // the area of the picture each corner stands for (a third of each of its triangles, as far as it is in the picture)
    std::vector<float> flaeche(cor.size(), 0.f);
    for (int k : disp)
    {
        const auto &b = CP[size_t(k)]; if (!isTri(b) || !zTest(b) || !b.state.prim.tme || b.state.prim.fst || std::min({b.vertices[0].z, b.vertices[1].z, b.vertices[2].z}) >= kWaffe) continue;
        double px[9], py[9]; int n = 3; bool in = true; for (int v = 0; v < 3; ++v) { px[v] = b.vertices[v].x; py[v] = b.vertices[v].y; in = in && px[v] >= vx0 && px[v] <= vx1 && py[v] >= vy0 && py[v] <= vy1; }
        for (int e = 0; e < 4 && !in && n > 2; ++e)
        {
            double qx[9], qy[9]; int q = 0; auto d = [&](double x, double y) { return e == 0 ? x - vx0 : e == 1 ? vx1 - x : e == 2 ? y - vy0 : vy1 - y; };
            for (int i = 0; i < n && q < 8; ++i)
            {
                const int j = (i + 1) % n; const double a = d(px[i], py[i]), c = d(px[j], py[j]);
                if (a >= 0) { qx[q] = px[i]; qy[q++] = py[i]; }
                if ((a >= 0) != (c >= 0) && q < 9) { const double t = a / (a - c); qx[q] = px[i] + t * (px[j] - px[i]); qy[q++] = py[i] + t * (py[j] - py[i]); }
            }
            n = q; for (int i = 0; i < n; ++i) { px[i] = qx[i]; py[i] = qy[i]; }
        }
        double f = 0; for (int i = 0; i < n; ++i) { const int j = (i + 1) % n; f += px[i] * py[j] - px[j] * py[i]; }
        f = n > 2 ? std::fabs(f) / 6.0 : 0.0; for (int v = 0; v < 3; ++v) flaeche[size_t(cid[size_t(k)][size_t(v)])] += float(f);
    }
    {
        std::vector<uint8_t> seen(cor.size(), 0);
        for (int k : disp)
        {
            const auto &b = CP[size_t(k)]; const int a = m[size_t(k)]; if (!isTri(b) || a < 0) continue;
            const auto &o = AP[size_t(a)];
            for (int v = 0; v < 3; ++v)
            {
                const int c = cid[size_t(k)][size_t(v)]; if (seen[size_t(c)]) continue; seen[size_t(c)] = 1;
                if (part[size_t(cor[size_t(c)].comp)].what == 0) { if (const Part &pt = part[size_t(cor[size_t(c)].comp)]; pt.z && pt.bau && b.vertices[v].z < kWaffe) fest.push_back({b.vertices[v].x, b.vertices[v].y, b.vertices[v].z, o.vertices[v].x, o.vertices[v].y, o.vertices[v].z, c}); continue; }
                pts.push_back({b.vertices[v].x, b.vertices[v].y, b.vertices[v].z, o.vertices[v].x, o.vertices[v].y, o.vertices[v].z, cor[size_t(c)].comp});
            }
        }
    }
    // p60 (23 Dec 2026, NeoTokyo, standing in front of a wall): the picture was three big triangles, cut off at the picture edge in another way
    // in every frame, so hardly a whole triangle had a partner. Its single corners do: same texture, same place in it, and that place
    // only once in each frame.
    auto weltTri = [&](const GSPrimitiveBatch &b) { return isTri(b) && zTest(b) && b.state.prim.tme && !b.state.prim.fst && std::min({b.vertices[0].z, b.vertices[1].z, b.vertices[2].z}) < kWaffe; };
    {
        size_t da = 0; for (const Pt &q : pts) da += q.z < kWaffe && part[size_t(q.comp)].z;
        if (da < 120)
        {
            struct E { double x, y, z; bool two; }; std::vector<E> e; Tab ta(AP.size() * 3 + 8), tc(CP.size() * 3 + 8);
            auto ck = [](const GSPrimitiveBatch &b, int v) -> uint64_t {
                const auto &q = b.vertices[v]; if (!(std::fabs(q.q) > 1e-20f)) return 0; const double S = double(q.s) / q.q, T = double(q.t) / q.q; if (!(std::fabs(S) < 1e5 && std::fabs(T) < 1e5)) return 0;
                const auto &c = b.state.context; const uint64_t h = Tab::mix((uint64_t(c.tex0.tbp0) << 32) ^ (uint64_t(c.tex0.cbp) << 8) ^ c.tex0.psm ^ (uint64_t(int64_t(std::floor(S * 2048.0 + 0.37))) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(int64_t(std::floor(T * 2048.0 + 0.37))) * 0xC2B2AE3D27D4EB4Full));
                return h == ~0ull ? 1 : h; };
            auto add = [&](Tab &t, uint64_t h, const GSVertex &v) { int &i = t.at(h); if (i < 0) { i = int(e.size()); e.push_back({v.x, v.y, double(v.z), false}); } else if (std::fabs(e[size_t(i)].x - v.x) > 0.13 || std::fabs(e[size_t(i)].y - v.y) > 0.13 || std::fabs(e[size_t(i)].z - v.z) > 64 + 1e-4 * v.z) e[size_t(i)].two = true; };
            for (const auto &b : AP) if (b.state.context.frame.fbp == fbpA && weltTri(b)) for (int v = 0; v < 3; ++v) if (const uint64_t h = ck(b, v)) add(ta, h, b.vertices[v]);
            for (int k : disp) if (const auto &b = CP[size_t(k)]; weltTri(b)) for (int v = 0; v < 3; ++v) if (const uint64_t h = ck(b, v)) add(tc, h, b.vertices[v]);
            std::vector<uint8_t> hat(cor.size(), 0); for (int k : disp) if (isTri(CP[size_t(k)]) && m[size_t(k)] >= 0) for (int v = 0; v < 3; ++v) hat[size_t(cid[size_t(k)][size_t(v)])] = 1;
            for (int k : disp)
            {
                const auto &b = CP[size_t(k)]; if (!weltTri(b)) continue;
                for (int v = 0; v < 3; ++v)
                {
                    const int c = cid[size_t(k)][size_t(v)]; if (hat[size_t(c)] || part[size_t(cor[size_t(c)].comp)].what == 0) continue;
                    const uint64_t h = ck(b, v); const int *i = h ? tc.find(h) : nullptr, *j = h ? ta.find(h) : nullptr; if (!i || !j || e[size_t(*i)].two || e[size_t(*j)].two) continue;
                    hat[size_t(c)] = 1; const E &o = e[size_t(*j)]; pts.push_back({b.vertices[v].x, b.vertices[v].y, b.vertices[v].z, o.x, o.y, o.z, cor[size_t(c)].comp});
                }
            }
        }
    }
    // ---- the camera, exactly (see kamera above)
    static Linse L; static Pose vorher; bool exakt = false; std::vector<P3> P;
    const double mx0 = (vx0 + vx1 + 1.0) / 2.0, my0 = (vy0 + vy1 + 1.0) / 2.0, hw = std::max(32.0, (vx1 - vx0 + 1.0) / 2.0), hh = std::max(32.0, (vy1 - vy0 + 1.0) / 2.0);   // middle and half size of the picture (PAL has more lines)
    if (std::fabs(hw - L.hw) > 1.5 || std::fabs(hh - L.hh) > 1.5) { L.fx *= hw / L.hw; L.fy *= hh / L.hh; L.hw = hw; L.hh = hh; vorher = Pose{}; }
    std::vector<int> eck; {   // which corner a pair belongs to (for its area)
        Tab t(cor.size() + 8); for (size_t i = 0; i < cor.size(); ++i) t.at(Tab::mix(bits(float(cor[i].x), float(cor[i].y))) ^ uint64_t(int64_t(cor[i].z))) = int(i);
        eck.reserve(pts.size()); for (const Pt &q : pts) { const int *i = t.find(Tab::mix(bits(float(q.x), float(q.y))) ^ uint64_t(int64_t(q.z))); eck.push_back(i ? *i : -1); } }
    const double ganz = std::max(1.0, (vx1 - vx0) * (vy1 - vy0));
    auto gewicht = [&](int c) { return c >= 0 ? double(flaeche[size_t(c)]) / ganz : 0.0; };
    for (const Pt &q : fest)
    { P3 c{}; c.x = q.x - mx0; c.y = q.y - my0; c.q = kQa * q.z + kQb; c.X = q.X - mx0; c.Y = q.Y - my0; c.U[2] = 1.0 / (kQa * q.Z + kQb); c.w = gewicht(q.comp); if (std::fabs(c.x) < 2000 && std::fabs(c.y) < 2000) P.push_back(c); }
    for (size_t qi = 0; qi < pts.size(); ++qi)
        if (const Pt &q = pts[qi]; q.z < kWaffe && q.Z < kWaffe && part[size_t(q.comp)].z && part[size_t(q.comp)].bau)
        { P3 c{}; c.w = gewicht(eck[qi]); c.x = q.x - mx0; c.y = q.y - my0; c.q = kQa * q.z + kQb; c.X = q.X - mx0; c.Y = q.Y - my0; c.U[2] = 1.0 / (kQa * q.Z + kQb); if (std::fabs(c.x) < 2000 && std::fabs(c.y) < 2000) P.push_back(c); }
    // a corner far outside the picture (a wall right in front of the player) is only as exact as its distance: its error counts by that measure
    // some thousand corners outdoors say no more than every fourth of them (Siberia: 2.2 ms of the plan's time, 0.7 now)
    if (P.size() > 1600) { const size_t st = (P.size() + 1199) / 1200; size_t n = 0; for (size_t i = 0; i < P.size(); i += st) P[n++] = P[i]; P.resize(n); }
    // half by area, half by number: walls cut off right in front of the eyes get new corners in every frame, area alone would trust those too much
    { double a = 0; for (const P3 &c : P) a += c.w; for (P3 &c : P) c.w = (a > 0 ? 0.5 * c.w / a : 0.0) + 0.5 / double(P.size()); }
    for (P3 &c : P) { const double m1 = std::max({1.0, std::fabs(c.x) / hw, std::fabs(c.X) / hw, std::fabs(c.y) / hh, std::fabs(c.Y) / hh}); c.s2 = m1 * m1; }
    size_t welt = 0; for (int k : disp) welt += isTri(CP[size_t(k)]) && zTest(CP[size_t(k)]) && CP[size_t(k)].vertices[0].z < kWaffe;
    if (P.size() >= 4)
    {
        // few corners are enough: each of them gives its place in the picture and its distance, and three of them fix the whole motion
        auto gut = [&](size_t n) { return P.size() < 12 ? n >= 4 && n * 100 >= P.size() * 55 : n >= 6 && n * 100 >= P.size() * (P.size() < 60 ? 50u : 40u); };
        Pose po = vorher; po.zoom = 1;
        const auto da = [&](const Pose &q, double gx, double gy) {   // the share of the corners of the scene that the older frame has at the place this motion gives them
            InterpModel mo; if (!alsModell(q, gx, gy, mx0, my0, mo)) return 0.0;
            const size_t st = std::max<size_t>(1, cor.size() / 500u); int as = 0, hi = 0;
            for (size_t i = 0; i < cor.size(); i += st)
            {
                const Part &t = part[size_t(cor[i].comp)]; if (!t.z || !t.welt || !t.bau) continue;
                double X, Y, Z; if (!mo.at(cor[i].x, cor[i].y, cor[i].z, 1.0, X, Y, Z) || X < vx0 + 3 || Y < vy0 + 3 || X > vx1 - 3 || Y > vy1 - 3) continue;
                ++as; hi += present(X, Y, Z, 0.6);
            }
            return as < 4 ? 0.0 : double(hi) / as; };
        size_t n = kamera(P, L.fx, L.fy, po, rng, 90, false, [&](const Pose &q) { return da(q, L.fx, L.fy); }); double fx = L.fx, fy = L.fy;
        const double dreh = std::acos(std::clamp((po.R[0] + po.R[4] + po.R[8] - 1.0) / 2.0, -1.0, 1.0));
        if (n * 100 < P.size() * 75 && P.size() >= 30)
        {   // the field of view is changing (scope): the lens of the older frame is known, the one of the newer follows
            Pose z = po; size_t a = kamera(P, L.fx, L.fy, z, rng, 40, true);
            if (std::fabs(z.zoom - 1.0) > 0.002 && z.zoom > 0.3 && z.zoom < 3.0)
            { const double gx = L.fx / z.zoom, gy = L.fy / z.zoom; Pose w = z; a = kamera(P, gx, gy, w, rng, 40, true); if (a > n + P.size() / 20 && da(w, gx, gy) >= da(po, fx, fy) - 0.02) { n = a; po = w; fx = gx; fy = gy; } }
        }
        if (!gut(n) && P.size() >= 60 && L.pause-- <= 0)
        {   // another lens: picture shapes and fields of view
            L.pause = 45; const double t30 = 0.57735026919;
            for (double as : {16.0 / 9.0, 4.0 / 3.0, 16.0 / 10.0, 21.0 / 9.0, 43.0 / 18.0, 32.0 / 9.0}) for (double f : {1.0, 0.85, 0.7, 0.55, 1.2, 1.5, 2.0, 3.0, 4.5, 7.0, 10.0})
            { const double gx = f * hw / (t30 * as), gy = f * hh / t30; Pose z; const size_t a = kamera(P, gx, gy, z, rng, 12, false); if (a > n + P.size() / 20 && da(z, gx, gy) >= da(po, fx, fy) - 0.02) { n = a; po = z; fx = gx; fy = gy; } }
        }
        if (L.fein > 0) --L.fein;
        else if (n >= 40 && n * 100 < P.size() * 85 && dreh > 0.004)
        {
            L.fein = 12;
            for (int w = 0; w < 2; ++w)
            { double gx = fx, gy = fy; Pose z = po; linse(P, z, gx, gy); if (!(gx > 20 && gx < 20000 && gy > 20 && gy < 20000)) break; const size_t a = kamera(P, gx, gy, z, rng, 2, false); if (a > n + P.size() / 50) { n = a; po = z; fx = gx; fy = gy; L.fein = 0; } else break; }
        }
        plan.kam = int(n); plan.kamVon = int(P.size());
        if (static const bool dg = std::getenv("TS2_IB_DIAG") != nullptr; dg)
        {
            auto pr = [&](const Pose &q) { InterpModel mo; if (!alsModell(q, fx, fy, mx0, my0, mo)) return -1.0; int as = 0, hi = 0; for (size_t i = 0; i < cor.size(); ++i) { const Part &t = part[size_t(cor[i].comp)]; if (!t.z || !t.welt || !t.bau) continue; double X, Y, Z; if (!mo.at(cor[i].x, cor[i].y, cor[i].z, 1.0, X, Y, Z) || X < vx0 + 3 || Y < vy0 + 3 || X > vx1 - 3 || Y > vy1 - 3) continue; ++as; hi += present(X, Y, Z, 0.6); } return as ? double(hi) / as : 0.0; };
            std::fprintf(stderr, "[ibd] pairs %zu fit %zu gut %d | t %.4f %.4f %.4f turn %.4f | corners found: this pose %.2f, before %.2f, none %.2f\n", P.size(), n, int(gut(n)), po.t[0], po.t[1], po.t[2], std::acos(std::clamp((po.R[0] + po.R[4] + po.R[8] - 1.0) / 2.0, -1.0, 1.0)), pr(po), pr(vorher), pr(Pose{}));
        }
        if (gut(n))
        {
            L.fx = fx; L.fy = fy; L.pause = 0; vorher = po;
            const double weg = std::sqrt(po.t[0] * po.t[0] + po.t[1] * po.t[1] + po.t[2] * po.t[2]), winkel = std::acos(std::clamp((po.R[0] + po.R[4] + po.R[8] - 1.0) / 2.0, -1.0, 1.0));
            if (winkel > 0.35 || weg > 4.0) { plan.ok = false; return plan; }   // a jump of the camera: nothing to fill in
            InterpModel a, b; Pose himmel = po; himmel.t[0] = himmel.t[1] = himmel.t[2] = 0;   // the sky turns with the camera and never comes closer
            if (alsModell(po, fx, fy, mx0, my0, a) && alsModell(himmel, fx, fy, mx0, my0, b)) { exakt = true; plan.models.push_back(a); plan.models.push_back(b); }
        }
        else if (P.size() >= 60) { vorher = Pose{}; plan.ok = false; return plan; }       // many corners and no common motion: another scene
    }
    else if (welt >= 200) { vorher = Pose{}; plan.ok = false; return plan; }              // a scene, but nothing of it was in the older frame: camera cut
    if (exakt)
    {
        std::vector<std::array<int, 3>> wahl(part.size(), {0, 0, 0});
        for (const Pt &q : pts) { auto &w = wahl[size_t(q.comp)]; ++w[0]; w[1] += err2(plan.models[0], q) < 0.5; w[2] += err2(plan.models[1], q) < 0.5; }
        for (size_t c = 0; c < part.size(); ++c)
        {
            Part &p = part[c]; if (!p.prims || !p.welt || !p.z) continue; const auto &w = wahl[c];
            if (p.what == 0)
            {   // looks still: part of the world as well if the camera leaves it there
                double X, Y, Z; if (plan.models[0].at(cor[c].x, cor[c].y, cor[c].z, 1.0, X, Y, Z) && std::fabs(X - cor[c].x) < 0.3 && std::fabs(Y - cor[c].y) < 0.3) p.what = 1;
                continue;
            }
            if (w[0] < 3 || w[1] * 10 >= w[0] * 6) p.what = 1; else if (w[2] * 10 >= w[0] * 6) p.what = 2;
        }
        // p68 (bullet holes gone in every second picture, dotted cracks along a wall corner): partners can be wrong. Four holes with the same texture
        // were paired crosswise, and a wall right in front of the eyes is cut off anew in every frame. The camera is known now, so ask it: does
        // this part stand in the older frame where the camera says? If so, or if none of its corners is in the picture at all, it is a piece of
        // the building.
        std::vector<std::array<int, 3>> da(part.size(), {0, 0, 0});
        for (size_t i = 0; i < cor.size(); ++i)
        {
            const size_t c = size_t(cor[i].comp); const Part &p = part[c]; if (p.what != -2 || !p.prims || !p.z || !p.bau) continue;
            if (cor[i].x > vx0 && cor[i].x < vx1 && cor[i].y > vy0 && cor[i].y < vy1) ++da[c][2];
            double X, Y, Z; if (!plan.models[0].at(cor[i].x, cor[i].y, cor[i].z, 1.0, X, Y, Z) || X < vx0 + 1 || Y < vy0 + 1 || X > vx1 - 1 || Y > vy1 - 1) continue;
            ++da[c][0]; da[c][1] += present(X, Y, Z, 0.6);
        }
        for (size_t c = 0; c < part.size(); ++c)
            if (Part &p = part[c]; p.what == -2 && p.prims && p.welt && p.z && p.bau && ((da[c][0] > 0 && da[c][1] * 10 >= da[c][0] * 6) || (da[c][0] == 0 && da[c][2] == 0))) p.what = 1;
            // a bullet hole on a wall at arm's length lies in the range of the weapon with all of its corners, but it stands where the camera says (it writes no depth, the weapon does)
            else if (p.what == -2 && p.prims && !p.welt && p.z && p.bau && !p.tief && da[c][0] >= 3 && da[c][1] * 10 >= da[c][0] * 9) p.what = 1;
    }
    InterpModel norm;
    if (pts.size() >= 24)
    {
        std::vector<double> z; for (size_t i = 0; i < pts.size(); i += std::max<size_t>(1, pts.size() / 999u)) z.push_back(pts[i].z);
        std::sort(z.begin(), z.end()); norm.oz = z[z.size() / 2]; norm.sz = 1.0 / std::max(1.0, z[z.size() * 9 / 10] - z[z.size() / 10]);
    }
    norm.ox = (vx0 + vx1) / 2; norm.oy = (vy0 + vy1) / 2;
    // what the camera does not explain (a second view in a split picture; everything if there is no exact camera). p60: only from the building and
    // only for the building: a map learned from the weapon says nothing about the walls (NeoTokyo in front of a wall: the walls followed
    // the swing of the thing in the hand, a quarter of the picture off). The things right in front (weapon, menu objects) go by their own corners.
    std::vector<uint8_t> mapWelt(plan.models.size(), 1);
    {
    const bool kWelt = true; std::vector<Pt> rest;
    for (const Pt &q : pts) if (part[size_t(q.comp)].what == -2 && part[size_t(q.comp)].welt == kWelt) rest.push_back(q);
    for (int k = 0; k < (exakt ? 2 : 3) && plan.models.size() < 6 && rest.size() >= (exakt ? 240u : 24u); ++k)
    {
        InterpModel mo = norm; const size_t n = search(rest, mo, rng, exakt ? 50 : k == 0 ? 200 : 60);
        if (n < (exakt ? 200u : k == 0 ? 24u : 18u)) break;
        const int id = int(plan.models.size()); plan.models.push_back(mo); mapWelt.push_back(kWelt);
        // who follows it? every corner that lands inside the picture has to have a corner of A there
        for (size_t i = 0; i < cor.size(); ++i)
        {
            Part &p = part[size_t(cor[i].comp)]; if (p.what != -2 || p.welt != kWelt) continue;
            double X, Y, Z; if (!mo.at(cor[i].x, cor[i].y, cor[i].z, 1.0, X, Y, Z)) continue;
            if (X < vx0 + 2 || Y < vy0 + 2 || X > vx1 - 2 || Y > vy1 - 2) continue;
            ++p.asked[size_t(id)]; p.hit[size_t(id)] += present(X, Y, Z, 0.75);
        }
        for (auto &p : part) if (p.prims && p.what == -2 && p.asked[size_t(id)] >= 3 && p.hit[size_t(id)] * 10 >= p.asked[size_t(id)] * 7) p.what = id + 1;
        std::vector<Pt> r2; for (const Pt &q : rest) if (part[size_t(q.comp)].what == -2 && err2(mo, q) >= 0.16) r2.push_back(q);
        rest.swap(r2);
    }
    }
    const bool cam = !plan.models.empty();
    // still open: does a map fit the partners that were found (parts that are mostly outside the picture, or cut off in one frame)?
    if (cam)
    {
        std::vector<std::array<int, 6>> ja(part.size()); std::vector<int> all(part.size(), 0);
        for (const Pt &q : pts)
        {
            if (part[size_t(q.comp)].what != -2 || (exakt && !part[size_t(q.comp)].welt)) continue;
            ++all[size_t(q.comp)]; for (size_t k = 0; k < plan.models.size(); ++k) if (bool(mapWelt[k]) == part[size_t(q.comp)].welt) ja[size_t(q.comp)][k] += err2(plan.models[k], q) < (exakt ? 0.36 : 1.0);
        }
        for (size_t c = 0; c < part.size(); ++c)
            if (part[c].what == -2 && all[c] >= 3)
                for (size_t k = 0; k < plan.models.size(); ++k) if (ja[c][k] * 10 >= all[c] * 8) { part[c].what = int(k) + 1; break; }
    }
    // ---- own corners: the parts with partners that follow no map (people, bent things)
    for (int k : disp)
    {
        const auto &b = CP[size_t(k)]; const int a = m[size_t(k)]; if (!isTri(b) || a < 0) continue;
        Part &p = part[size_t(cor[size_t(cid[size_t(k)][0])].comp)]; if (p.what != -2) continue;
        for (int v = 0; v < 3; ++v)
        {
            Corner &c = cor[size_t(cid[size_t(k)][size_t(v)])]; if (c.moved) continue;
            c.moved = true; c.dx = AP[size_t(a)].vertices[v].x - b.vertices[v].x; c.dy = AP[size_t(a)].vertices[v].y - b.vertices[v].y; c.dz = AP[size_t(a)].vertices[v].z - b.vertices[v].z;
            p.sx += c.dx; p.sy += c.dy; p.sz += c.dz; ++p.mv;
        }
    }
    // things without a partner go with the camera of the place they are at: with a split picture there is one per view
    std::vector<size_t> menge(plan.models.size(), 0); std::vector<std::array<uint32_t, 6>> feld(32); size_t mengeAlle = 0;
    auto feldAt = [&](double x, double y) { const int cx = std::clamp(int((x - vx0) / std::max(1.0, vx1 - vx0) * 8.0), 0, 7), cy = std::clamp(int((y - vy0) / std::max(1.0, vy1 - vy0) * 4.0), 0, 3); return size_t(cy * 8 + cx); };
    if (cam)
        for (size_t i = 0; i < cor.size(); ++i)
        {
            const Part &p = part[size_t(cor[i].comp)]; if (p.what <= 0 || !p.z) continue;
            ++menge[size_t(p.what - 1)]; ++mengeAlle; if (cor[i].x > vx0 && cor[i].x < vx1 && cor[i].y > vy0 && cor[i].y < vy1) ++feld[feldAt(cor[i].x, cor[i].y)][size_t(p.what - 1)];
        }
    int haupt = 0, erste[2] = {-1, -1};   // the main map of the things in front [0] and of the building [1]
    for (size_t k = 0; k < menge.size(); ++k) { int &h = erste[mapWelt[k] ? 1 : 0]; if (h < 0 || menge[k] > menge[size_t(h)]) h = int(k); if (menge[k] > menge[size_t(haupt)]) haupt = int(k); }
    auto camAt = [&](double x, double y, bool w) {   // -1 = there is no map for this kind
        const int h = erste[w ? 1 : 0]; if (h < 0 || !(x > vx0 && x < vx1 && y > vy0 && y < vy1)) return h;
        const auto &f = feld[feldAt(x, y)]; int b = h; uint32_t n = 0; for (size_t k = 0; k < menge.size(); ++k) if (bool(mapWelt[k]) == w && menge[k] * 5 >= mengeAlle && f[k] > n) { n = f[k]; b = int(k); }
        return b; };
    double wx = 0, wy = 0, wn = 0; for (const Part &p : part) if (!p.welt && p.z && p.what == -2 && p.mv >= 3) { wx += p.sx; wy += p.sy; wn += p.mv; }
    for (const Part &p : part) if (!p.welt && p.z && p.what == 0) wn += p.n;
    if (exakt) haupt = erste[1] = 0;
    // building in the picture that moves, but no camera and no partner to tell how: no in-between picture
    if (!exakt)
    {
        double offen = 0; const double alles = std::max(1.0, (vx1 - vx0) * (vy1 - vy0));
        for (int k : disp)
        {
            const auto &b = CP[size_t(k)]; if (!weltTri(b) || m[size_t(k)] >= 0) continue; const Part &p = part[size_t(cor[size_t(cid[size_t(k)][0])].comp)]; if (p.what != -2 || p.paired * 2 >= p.prims) continue;
            double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9; for (int v = 0; v < 3; ++v) { x0 = std::min(x0, double(b.vertices[v].x)); x1 = std::max(x1, double(b.vertices[v].x)); y0 = std::min(y0, double(b.vertices[v].y)); y1 = std::max(y1, double(b.vertices[v].y)); }
            offen += 0.5 * std::max(0.0, std::min(x1, vx1) - std::max(x0, vx0)) * std::max(0.0, std::min(y1, vy1) - std::max(y0, vy0));
        }
        if (offen > 0.02 * alles && erste[1] < 0) { plan.ok = false; return plan; }
    }
    size_t known = 0, open = 0;
    for (size_t pi = 0; pi < part.size(); ++pi)
    {
        Part &p = part[pi];
        if (!p.prims) continue;
        if (p.what == -2)
        {
            if (p.paired * 2 >= p.prims && p.mv >= 3) p.what = -1;                     // most of it found: by its own corners
            else if (exakt && !p.welt && p.z && wn) { p.what = -1; if (p.mv < 3) { p.sx = wx / wn; p.sy = wy / wn; p.sz = 0; p.mv = 1; } }   // part of the weapon: with the weapon
            else if (const int kk = p.z && cam ? camAt(cor[pi].x, cor[pi].y, p.welt) : -1; kk >= 0) { p.what = kk + 1; open += size_t(p.prims); plan.parts[4] += p.prims; continue; }   // not found, but in the scene: with the camera
            else { p.what = 0; if (!p.z) known += size_t(p.prims); else open += size_t(p.prims); plan.parts[4] += p.prims; continue; }
        }
        known += size_t(p.prims); plan.parts[p.what == 0 ? 0 : p.what == haupt + 1 ? 1 : p.what > 0 ? 2 : 3] += p.prims;
    }
    plan.known = float(double(known) / double(std::max<size_t>(1, known + open)));
    if (known + open >= 300 && plan.known < 0.6f) { plan.ok = false; return plan; }   // not the same scene (camera cut): no in-between picture
    // a jump of the camera inside the same scene (cut to another angle, teleport): more than about 18 degrees or a fifth of the picture from
    // one frame to the next is no motion to fill in
    for (size_t k = 0; k < plan.models.size(); ++k)
    {
        if (menge[k] * 5 < mengeAlle) continue;
        double X, Y, Z; const double cx = (vx0 + vx1) / 2, cy = (vy0 + vy1) / 2;
        if (!plan.models[k].at(cx, cy, plan.models[k].oz, 1.0, X, Y, Z) || std::fabs(X - cx) > 0.21 * (vx1 - vx0) || std::fabs(Y - cy) > 0.21 * (vy1 - vy0)) { plan.ok = false; return plan; }
    }
    // ---- the picture edge: the game cuts off big and near triangles exactly there. What A shows beside the picture of C is not in C at all, but at the
    // in-between time a strip of it is still to be seen (Notre Dame, turning: a 12 pixels wide slit of sky at the left edge; p70: a fence that
    // ended 40 pixels beside the edge, holes around a near wall). It is taken from A: every triangle of the scene is cut to what lies beside
    // the picture of C, so nothing is drawn twice, and it is drawn right before the first triangle of C with the same texture and drawing mode.
    if (exakt)
    {
        double I[16]; const InterpModel &q = plan.models[0]; const double kSaum = 128.0;   // no camera turns farther than that in half a frame (see the jumps above)
        int erstes = -1; for (int k : disp) if (weltTri(CP[size_t(k)])) { erstes = k; break; }
        if (erstes >= 0 && q.zurueck(I))
        {
            GSScissorReg voll = CP[size_t(erstes)].state.context.scissor;
            for (int k : disp) { const auto &c = CP[size_t(k)].state.context.scissor; voll.x0 = std::min(voll.x0, c.x0); voll.y0 = std::min(voll.y0, c.y0); voll.x1 = std::max(voll.x1, c.x1); voll.y1 = std::max(voll.y1, c.y1); }
            const double rx0 = vx0, ry0 = vy0, rx1 = vx1 + 1.0, ry1 = vy1 + 1.0;
            auto texKey = [](const GSPrimitiveBatch &b) { const auto &t = b.state.context.tex0; uint64_t h = b.state.prim.tme ? 7u : 3u; if (b.state.prim.tme) for (uint64_t v : {uint64_t(t.tbp0), uint64_t(t.tbw), uint64_t(t.psm), uint64_t(t.tw), uint64_t(t.th), uint64_t(t.cbp), uint64_t(t.cpsm), uint64_t(t.csa)}) h = Tab::mix(h ^ (v + 0x9E37u)); return h == ~0ull ? 1 : h; };
            auto artKey = [&](const GSPrimitiveBatch &b) { const auto &c = b.state.context; uint64_t h = texKey(b); for (uint64_t v : {uint64_t(c.alpha & ~(0xFFull << 32)), uint64_t(c.test), uint64_t(c.zbuf.zmask), uint64_t(b.state.prim.abe), uint64_t(b.state.prim.tme), uint64_t(c.tex0.tfx), uint64_t(c.clamp)}) h = Tab::mix(h ^ (v + 0x51u)); return h == ~0ull ? 1 : h; };
            // where each kind of C begins, and its corners beside the picture
            struct Lauf { uint64_t art, tex, ort; int k; bool z; int nA = -1, nT = -1; }; std::vector<Lauf> lauf; struct Ecke { float x, y; int next; }; std::vector<Ecke> re;
            auto zelle = [](double x, double y) { return Tab::mix((uint64_t(uint32_t(int32_t(std::floor(x / 4.0)))) << 32) ^ uint32_t(int32_t(std::floor(y / 4.0)))) & ~(1ull << 63); };
            struct CTri { float x[3], y[3]; int lauf, next; }; std::vector<CTri> ct;   // triangles of C that reach beside its picture
            const GSPrimitiveBatch *lb = nullptr;
            for (int k : disp)
            {
                const auto &b = CP[size_t(k)]; if (!isTri(b)) continue;
                if (!lb || std::memcmp(&lb->state.context, &b.state.context, sizeof(GSContext)) != 0 || lb->state.prim.abe != b.state.prim.abe || lb->state.prim.tme != b.state.prim.tme)
                {
                    lb = &b; lauf.push_back({artKey(b), texKey(b), b.state.prim.tme ? Tab::mix(uint64_t(b.state.context.tex0.tbp0) + 1u) : 0, k, zTest(b)});
                }
                bool raus = false;
                for (int v = 0; v < 3; ++v)
                {
                    const auto &w = b.vertices[v]; if (w.x > rx0 && w.x < rx1 && w.y > ry0 && w.y < ry1) continue;
                    re.push_back({w.x, w.y, -1}); raus = raus || w.x < rx0 - 1 || w.x > rx1 + 1 || w.y < ry0 - 1 || w.y > ry1 + 1;
                }
                if (raus && zTest(b)) ct.push_back({{b.vertices[0].x, b.vertices[1].x, b.vertices[2].x}, {b.vertices[0].y, b.vertices[1].y, b.vertices[2].y}, int(lauf.size()) - 1, -1});
            }
            Tab art(lauf.size() + 8), tex(lauf.size() + 8), ort(lauf.size() + 8), rg(re.size() + 8);
            for (size_t i = 0; i < re.size(); ++i) { int &h = rg.at(zelle(re[i].x, re[i].y)); re[i].next = h; h = int(i); }
            for (size_t i = 0; i < lauf.size(); ++i)
            { Lauf &l = lauf[i]; if (l.ort) ort.at(l.ort) = 1; if (!l.z) continue; int &x = art.at(l.art); l.nA = x; x = int(i); int &y = tex.at(l.tex); l.nT = y; y = int(i); }
            Tab artT(lauf.size() + 8); for (size_t i = 0; i < ct.size(); ++i) { int &h = artT.at(lauf[size_t(ct[i].lauf)].art); ct[i].next = h; h = int(i); }
            // is there a triangle of the same kind of C at this place beside its picture? Then the game did not cut that one off
            auto deckt = [&](int h, double x, double y) {
                for (int i = h; i >= 0; i = ct[size_t(i)].next)
                {
                    const CTri &t = ct[size_t(i)]; double e[3]; for (int v = 0; v < 3; ++v) { const int n = (v + 1) % 3; e[v] = (double(t.x[n]) - t.x[v]) * (y - t.y[v]) - (double(t.y[n]) - t.y[v]) * (x - t.x[v]); }
                    if ((e[0] >= 0 && e[1] >= 0 && e[2] >= 0) || (e[0] <= 0 && e[1] <= 0 && e[2] <= 0)) return true;
                }
                return false; };
            // of several places with the same kind of drawing the one at about the same time in the picture (what can be seen through comes after what lies behind it)
            auto wo = [&](const int *h, bool a, double t) { int best = -1; double d = 1e9; for (int i = h ? *h : -1; i >= 0; i = a ? lauf[size_t(i)].nA : lauf[size_t(i)].nT) if (const double e = std::fabs(double(lauf[size_t(i)].k) / double(CP.size()) - t); e < d) { d = e; best = lauf[size_t(i)].k; } return best; };
            auto inC = [&](double x, double y) {
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) if (const int *h = rg.find(zelle(x + 4.0 * dx, y + 4.0 * dy))) for (int i = *h; i >= 0; i = re[size_t(i)].next) if (std::fabs(re[size_t(i)].x - x) < 1.5 && std::fabs(re[size_t(i)].y - y) < 1.5) return true;
                return false; };
            struct EP { double o[4], a[12]; };   // place in C (homogeneous) and s t q r g b a u v fog x y (in A) of a corner; all of it runs in a straight line over the triangle
            std::vector<std::pair<uint32_t, GSPrimitiveBatch>> neu; std::vector<EP> poly, tmp;
            const GSPrimitiveBatch *la = nullptr; int vor = -1, artC = -1;
            for (size_t i = 0; i < AP.size() && neu.size() < 6000; ++i)
            {
                const auto &b = AP[i]; if (b.state.context.frame.fbp != fbpA || !isTri(b) || !zTest(b) || std::min({b.vertices[0].z, b.vertices[1].z, b.vertices[2].z}) >= kWaffe) continue;
                if (b.state.prim.tme && ((b.state.context.tex0.tbp0 >> 5) == fbpA || (b.state.context.tex0.tbp0 >> 5) == dispFbp) && (b.state.context.tex0.tbp0 & 31u) == 0u) continue;   // shows the picture itself
                EP e[3]; bool drin = true, alle = true; double hx0 = 1e9, hx1 = -1e9, hy0 = 1e9, hy1 = -1e9; bool nah = false;
                for (int v = 0; v < 3; ++v)
                {
                    const auto &w = b.vertices[v]; const double u[4] = {(w.x - q.ox) * q.sx, (w.y - q.oy) * q.sx, (double(w.z) - q.oz) * q.sz, 1}; double *o = e[v].o;
                    for (int r = 0; r < 4; ++r) o[r] = I[r * 4] * u[0] + I[r * 4 + 1] * u[1] + I[r * 4 + 2] * u[2] + I[r * 4 + 3];
                    if (!(o[3] > 0.05)) { nah = true; drin = false; alle = false; continue; }
                    const double X = o[0] / o[3] / q.sx + q.ox, Y = o[1] / o[3] / q.sx + q.oy; hx0 = std::min(hx0, X); hx1 = std::max(hx1, X); hy0 = std::min(hy0, Y); hy1 = std::max(hy1, Y);
                    const bool aussen = X < rx0 - 0.3 || X > rx1 + 0.3 || Y < ry0 - 0.3 || Y > ry1 + 0.3;
                    if (aussen) { drin = false; if (alle && !inC(X, Y)) alle = false; }
                }
                if (drin || alle) continue;   // all of it is in the picture of C, or C has the whole triangle itself
                if (!nah && (hx1 < rx0 - kSaum || hx0 > rx1 + kSaum || hy1 < ry0 - kSaum || hy0 > ry1 + kSaum)) continue;
                if (!la || std::memcmp(&la->state.context, &b.state.context, sizeof(GSContext)) != 0 || la->state.prim.abe != b.state.prim.abe || la->state.prim.tme != b.state.prim.tme)
                {   // where in C? the same kind; else the same texture; else at the start, if nothing else took the place of its texture in the memory
                    la = &b; const double t = double(i) / double(AP.size()); const uint64_t ak = artKey(b); vor = wo(art.find(ak), true, t); { const int *h = artT.find(ak); artC = h ? *h : -1; }
                    if (vor < 0 && !b.state.context.zbuf.zmask) vor = wo(tex.find(texKey(b)), false, t);
                    if (vor < 0 && !b.state.context.zbuf.zmask && b.state.prim.tme && !ort.find(Tab::mix(uint64_t(b.state.context.tex0.tbp0) + 1u))) vor = erstes;
                }
                if (vor < 0) continue;
                for (int v = 0; v < 3; ++v) { const auto &w = b.vertices[v]; const double n[12] = {w.s, w.t, w.q, double(w.r), double(w.g), double(w.b), double(w.a), double(w.u), double(w.v), double(w.fog), w.x, w.y}; std::memcpy(e[v].a, n, sizeof n); }
                const double ue = b.state.context.zbuf.zmask ? 0.0 : 0.5;   // a solid piece reaches a little into the picture (no crack), a layer of light does not (no bright line)
                const double box[4][4] = {{rx0 - kSaum, rx0 + ue, ry0 - kSaum, ry1 + kSaum}, {rx1 - ue, rx1 + kSaum, ry0 - kSaum, ry1 + kSaum}, {rx0, rx1, ry0 - kSaum, ry0 + ue}, {rx0, rx1, ry1 - ue, ry1 + kSaum}};
                for (const auto &c : box)
                {
                    if (!nah && (hx1 <= c[0] || hx0 >= c[1] || hy1 <= c[2] || hy0 >= c[3])) continue;
                    poly.assign(e, e + 3);
                    // (what lies beside the picture of A as well is never seen in between)
                    const double pa[4][3] = {{1, 0, -(rx0 - 1)}, {-1, 0, rx1 + 1}, {0, 1, -(ry0 - 1)}, {0, -1, ry1 + 1}};
                    const double pl[5][4] = {{0, 0, 1, -0.05}, {1, 0, -(c[0] - q.ox) * q.sx, 0}, {-1, 0, (c[1] - q.ox) * q.sx, 0}, {0, 1, -(c[2] - q.oy) * q.sx, 0}, {0, -1, (c[3] - q.oy) * q.sx, 0}};
                    for (int ei = 0; ei < 9; ++ei)
                    {
                        auto d = [&](const EP &p) { if (ei >= 5) { const auto &h = pa[ei - 5]; return h[0] * p.a[10] + h[1] * p.a[11] + h[2]; } const auto &h = pl[ei]; return h[0] * p.o[0] + h[1] * p.o[1] + h[2] * p.o[3] + h[3]; };
                        tmp.clear();
                        for (size_t j = 0; j < poly.size(); ++j)
                        {
                            const EP &p = poly[j], &r = poly[(j + 1) % poly.size()]; const double dp = d(p), dr = d(r);
                            if (dp >= 0) tmp.push_back(p);
                            if ((dp >= 0) != (dr >= 0)) { const double f = dp / (dp - dr); EP n; for (int z = 0; z < 4; ++z) n.o[z] = p.o[z] + f * (r.o[z] - p.o[z]); for (int z = 0; z < 12; ++z) n.a[z] = p.a[z] + f * (r.a[z] - p.a[z]); tmp.push_back(n); }
                        }
                        poly.swap(tmp); if (poly.size() < 3) break;
                    }
                    if (poly.size() < 3) continue;
                    if (artC >= 0)
                    {
                        double mx = 0, my = 0; std::vector<std::array<double, 2>> ec; for (const EP &p : poly) { const double x = p.o[0] / p.o[3] / q.sx + q.ox, y = p.o[1] / p.o[3] / q.sx + q.oy; ec.push_back({x, y}); mx += x; my += y; }
                        mx /= double(ec.size()); my /= double(ec.size()); size_t ja = deckt(artC, mx, my); for (const auto &v : ec) ja += deckt(artC, 0.35 * mx + 0.65 * v[0], 0.35 * my + 0.65 * v[1]);
                        if (ja * 2 > ec.size() + 1) continue;
                    }
                    GSPrimitiveBatch s = b; const auto &cc = CP[size_t(vor)].state.context; auto &sc = s.state.context;
                    const auto msk = sc.frame.fbmsk; const auto zm = sc.zbuf.zmask; sc.frame = cc.frame; sc.frame.fbmsk = msk; sc.zbuf = cc.zbuf; sc.zbuf.zmask = zm; sc.xyoffset = cc.xyoffset; sc.scissor = voll;
                    auto setz = [&](GSVertex &w, const EP &p) {
                        w.x = float(p.o[0] / p.o[3] / q.sx + q.ox); w.y = float(p.o[1] / p.o[3] / q.sx + q.oy); w.z = std::max(0.0, p.o[2] / p.o[3] / q.sz + q.oz);
                        w.s = float(p.a[0] / p.o[3]); w.t = float(p.a[1] / p.o[3]); w.q = float(p.a[2] / p.o[3]);
                        auto by = [](double x) { return uint8_t(std::clamp(std::lround(x), 0l, 255l)); }; w.r = by(p.a[3]); w.g = by(p.a[4]); w.b = by(p.a[5]); w.a = by(p.a[6]); w.fog = by(p.a[9]);
                        w.u = uint16_t(std::clamp(std::lround(p.a[7]), 0l, 65535l)); w.v = uint16_t(std::clamp(std::lround(p.a[8]), 0l, 65535l)); };
                    for (size_t j = 1; j + 1 < poly.size(); ++j) { setz(s.vertices[0], poly[0]); setz(s.vertices[1], poly[j]); setz(s.vertices[2], poly[j + 1]); neu.emplace_back(uint32_t(vor), s); }
                }
            }
            std::stable_sort(neu.begin(), neu.end(), [](const auto &x, const auto &y) { return x.first < y.first; });
            plan.rand.reserve(neu.size()); plan.randVor.reserve(neu.size()); for (auto &n : neu) { plan.randVor.push_back(n.first); plan.rand.push_back(n.second); }
        }
    }
    // ---- windows: the game draws the room behind a door only inside the box around that door (scissor). In an in-between picture the
    // door is somewhere else than in C, so the box is made larger by that way; the walls around it are in front (depth test). The
    // edges of the picture and of the split views stay where they are.
    if (cam)
    {
        Tab t(64); plan.win.assign(CP.size(), 0); plan.wins.assign(1, GSScissorReg{}); std::vector<std::array<double, 2>> way(1); std::vector<std::array<double, 5>> tief(1, {1e18, -1, 0, 0, 0});   // nearest and farthest depth in the window, its offset, its map
        auto pack = [](const GSScissorReg &c) { return uint64_t(c.x0) | (uint64_t(c.x1) << 16) | (uint64_t(c.y0) << 32) | (uint64_t(c.y1) << 48); };
        uint64_t lastKey = ~0ull; int last = 0; int bx0 = 1 << 20, by0 = 1 << 20, bx1 = 0, by1 = 0;
        for (int k : disp) { const auto &c = CP[size_t(k)].state.context.scissor; bx0 = std::min(bx0, int(c.x0)); by0 = std::min(by0, int(c.y0)); bx1 = std::max(bx1, int(c.x1)); by1 = std::max(by1, int(c.y1)); }
        for (int k : disp)
        {
            const auto &b = CP[size_t(k)]; const auto &c = b.state.context.scissor; if (!zTest(b)) continue;
            const uint64_t key = pack(c);
            if (key != lastKey) { int &e = t.at(key); if (e < 0) { e = int(plan.wins.size()); if (e > 65000) { e = 0; } else { plan.wins.push_back(c); way.push_back({0, 0}); tief.push_back({1e18, -1, double(b.state.context.xyoffset.ofx) / 16.0, double(b.state.context.xyoffset.ofy) / 16.0, 0}); } } last = e; lastKey = key; }
            plan.win[size_t(k)] = uint16_t(last);
            if (cid[size_t(k)][0] < 0) continue;
            const Part &p = part[size_t(cor[size_t(cid[size_t(k)][0])].comp)]; if (p.what <= 0) continue;
            const double ox = double(b.state.context.xyoffset.ofx) / 16.0, oy = double(b.state.context.xyoffset.ofy) / 16.0;
            for (int v = 0; v < 3; ++v) { auto &t2 = tief[size_t(last)]; const double z = b.vertices[v].z; t2[0] = std::min(t2[0], z); if (z > t2[1]) { t2[1] = z; t2[4] = p.what - 1; } }
            const GSVertex &v = b.vertices[0]; if (v.x < ox + c.x0 || v.x > ox + c.x1 || v.y < oy + c.y0 || v.y > oy + c.y1) continue;
            double X, Y, Z; if (!plan.models[size_t(p.what - 1)].at(v.x, v.y, v.z, 1.0, X, Y, Z)) continue;
            way[size_t(last)][0] = std::max(way[size_t(last)][0], std::fabs(X - v.x)); way[size_t(last)][1] = std::max(way[size_t(last)][1], std::fabs(Y - v.y));
        }
        // p60: a narrow window (a slit of a door at the picture edge) has no corner of the room inside: how its own edges move, at the nearest
        // and the farthest depth seen through it
        for (size_t i = 1; i < plan.wins.size(); ++i)
        {
            const auto &t2 = tief[i]; const auto &c = plan.wins[i]; if (t2[1] < 0) continue;
            for (double z : {t2[0], t2[1]}) for (double x : {double(c.x0), double(c.x1)}) for (double y : {std::max(double(c.y0), 0.25 * c.y1), 0.75 * c.y1})
            { double X, Y, Z; if (plan.models[size_t(t2[4])].at(t2[2] + x, t2[3] + y, z, 1.0, X, Y, Z)) { way[i][0] = std::max(way[i][0], std::fabs(X - t2[2] - x)); way[i][1] = std::max(way[i][1], std::fabs(Y - t2[3] - y)); } }
        }
        for (size_t i = 1; i < plan.wins.size(); ++i)
        {
            auto &c = plan.wins[i]; const int gx = way[i][0] < 0.05 ? 0 : int(std::min(96.0, way[i][0])) + 2, gy = way[i][1] < 0.05 ? 0 : int(std::min(96.0, way[i][1])) + 2;
            const int mx = (bx0 + bx1 + 1) / 2, my = (by0 + by1 + 1) / 2; auto fix = [](int e, int m) { return std::abs(e - m) <= 2; };
            const int x0 = c.x0, x1 = c.x1, y0 = c.y0, y1 = c.y1;
            if (!fix(x0, mx)) c.x0 = decltype(c.x0)(std::max(bx0, x0 - gx));
            if (!fix(x1, mx)) c.x1 = decltype(c.x1)(std::min(bx1, x1 + gx));
            if (!fix(y0, my)) c.y0 = decltype(c.y0)(std::max(by0, y0 - gy));
            if (!fix(y1, my)) c.y1 = decltype(c.y1)(std::min(by1, y1 + gy));
        }
    }
    // ---- the result per primitive (dxy: half of the way, see inBetweenPrim)
    for (size_t k = 0; k < CP.size(); ++k)
    {
        const auto &b = CP[k];
        if (cid[k][0] >= 0)
        {
            const Part &p = part[size_t(cor[size_t(cid[k][0])].comp)];
            if (p.what > 0) { plan.model[k] = int8_t(p.what - 1); continue; }
            if (p.what == 0) continue;
            const float ax = float(p.sx / p.mv), ay = float(p.sy / p.mv); const double az = p.sz / p.mv;
            for (int v = 0; v < 3; ++v)
            {
                const Corner &c = cor[size_t(cid[k][size_t(v)])]; const bool own = c.moved && std::fabs(c.dx - ax) < 80.f && std::fabs(c.dy - ay) < 80.f;
                plan.dxy[k][size_t(v) * 2] = 0.5f * (own ? c.dx : ax); plan.dxy[k][size_t(v) * 2 + 1] = 0.5f * (own ? c.dy : ay); plan.dz[k][size_t(v)] = 0.5 * (own ? c.dz : az);
            }
            ++st.blended; continue;
        }
        if (plan.model[k] != -2) continue;   // stands still, or draws into another buffer
        plan.model[k] = -1;
        // a sprite (or line, point) that was somewhere else before: with its partner, or as a thing in the scene with the camera
        const int a = m[k]; float dx = 0, dy = 0; double dz = 0; bool ja = false;
        if (a >= 0 && sameTexture(AP[size_t(a)], b))
        {
            const auto &o = AP[size_t(a)]; const int e = b.vertexCount - 1;
            const float w0 = std::fabs(o.vertices[e].x - o.vertices[0].x), w1 = std::fabs(b.vertices[e].x - b.vertices[0].x);
            if (std::fabs(w0 - w1) <= 0.25f * std::max(w0, w1) + 1.f)
            {
                ja = true;
                for (int v = 0; v < b.vertexCount; ++v) { plan.dxy[k][size_t(v) * 2] = 0.5f * (o.vertices[v].x - b.vertices[v].x); plan.dxy[k][size_t(v) * 2 + 1] = 0.5f * (o.vertices[v].y - b.vertices[v].y); plan.dz[k][size_t(v)] = 0.5 * (o.vertices[v].z - b.vertices[v].z); }
            }
        }
        if (!ja && cam && zTest(b))
        {
            double cx = 0, cy = 0, X, Y, Z; for (int v = 0; v < b.vertexCount; ++v) { cx += b.vertices[v].x; cy += b.vertices[v].y; } cx /= b.vertexCount; cy /= b.vertexCount;
            const double cz = b.vertices[b.vertexCount - 1].z;
            if (const int kk = camAt(cx, cy, cz < kWaffe); kk >= 0 && plan.models[size_t(kk)].at(cx, cy, cz, 1.0, X, Y, Z) && std::fabs(X - cx) < 96 && std::fabs(Y - cy) < 96) { dx = float(X - cx); dy = float(Y - cy); dz = Z - cz; }
            for (int v = 0; v < b.vertexCount; ++v) { plan.dxy[k][size_t(v) * 2] = 0.5f * dx; plan.dxy[k][size_t(v) * 2 + 1] = 0.5f * dy; plan.dz[k][size_t(v)] = 0.5 * dz; }
        }
    }
    // ---- p66: which layers are cut at the picture edge and belong to nothing else (see inBetweenPrim). A corner at the edge that a primitive with
    // depth has as well is a corner of that wall: its light and shadow layers move with it.
    {
        auto amRand = [&](const GSVertex &v) { return std::fabs(v.x - plan.bx0) < 1.3 || std::fabs(v.x - plan.bx1 - 1) < 1.3 || std::fabs(v.y - plan.by0) < 1.3 || std::fabs(v.y - plan.by1 - 1) < 1.3; };
        auto ort = [](const GSVertex &v) { uint32_t a, b; std::memcpy(&a, &v.x, 4); std::memcpy(&b, &v.y, 4); return (uint64_t(a) << 32) | b; };
        std::vector<uint64_t> wand;
        for (const auto &b : CP) if (b.vertexCount == 3 && !b.state.context.zbuf.zmask && b.state.context.frame.fbp == dispFbp) for (int v = 0; v < 3; ++v) if (amRand(b.vertices[v])) wand.push_back(ort(b.vertices[v]));
        std::sort(wand.begin(), wand.end());
        for (size_t k = 0; k < CP.size(); ++k)
        {
            const auto &b = CP[k]; if (b.vertexCount != 3 || !b.state.context.zbuf.zmask || b.state.context.frame.fbp != dispFbp) continue;
            bool rand = false, frei = true;
            for (int v = 0; v < 3; ++v) if (amRand(b.vertices[v])) { rand = true; if (std::binary_search(wand.begin(), wand.end(), ort(b.vertices[v]))) frei = false; }
            if (rand && frei) { if (plan.kante.empty()) plan.kante.assign(CP.size(), 0); plan.kante[k] = 1; }
        }
    }
    // ---- p64 (23 Dec 2026, NeoTokyo above 60 Hz: every real picture sharp, every in-between one with three shadows): the game lays the finished
    // picture over itself (haze in the distance, blur, glass). Those triangles take their colours from the very place they are drawn at. Moved
    // with the camera like a piece of the level they showed the picture beside itself. So: what covers the whole picture stands still; a smaller
    // piece (glass, heat over a flame) goes with its object and takes its place in the picture along (plan.uvf, see inBetweenPrim).
    {
        auto frameTex = [&](const GSPrimitiveBatch &b) {
            if (!b.state.prim.tme) return false;
            const auto &t = b.state.context.tex0; const uint32_t ps = uint32_t(t.psm);
            return (t.tbp0 == (uint32_t(dispFbp) << 5) || t.tbp0 == (uint32_t(fbpA) << 5)) && (ps == 0u || ps == 1u || ps == 2u || ps == 0x0Au);
        };
        const double bw = plan.bx1 - plan.bx0, bh = plan.by1 - plan.by0;
        for (size_t k = 0; k < CP.size();)
        {
            if (!frameTex(CP[k])) { ++k; continue; }
            size_t e = k; double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
            while (e < CP.size() && frameTex(CP[e]) && CP[e].state.prim.type == CP[k].state.prim.type && std::memcmp(&CP[e].state.context, &CP[k].state.context, sizeof(GSContext)) == 0)
            {
                for (int v = 0; v < CP[e].vertexCount; ++v) { x0 = std::min(x0, double(CP[e].vertices[v].x)); x1 = std::max(x1, double(CP[e].vertices[v].x)); y0 = std::min(y0, double(CP[e].vertices[v].y)); y1 = std::max(y1, double(CP[e].vertices[v].y)); }
                ++e;
            }
            const bool ganz = bw > 1 && bh > 1 && std::min(x1, plan.bx1) - std::max(x0, plan.bx0) >= 0.9 * bw && std::min(y1, plan.by1) - std::max(y0, plan.by0) >= 0.9 * bh;
            for (size_t q = k; q < e; ++q)
            {
                if (ganz)
                {
                    if (!plan.model.empty()) plan.model[q] = -1;
                    for (float &f : plan.dxy[q]) f = 0.f;
                    for (double &f : plan.dz[q]) f = 0.0;
                    if (!plan.win.empty()) plan.win[q] = 0;
                }
                else { if (plan.uvf.empty()) plan.uvf.assign(CP.size(), 0); plan.uvf[q] = 1; }
            }
            k = e;
        }
    }
    return plan;
}
