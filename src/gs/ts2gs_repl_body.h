// ---- texture replacement for the own renderer (texture packs + HD text) ----
// The same files PCSX2 uses (<texture hash>-<palette hash>-<TEX0 bits>.dds/.png in the assembled replacements folder)
// are found with PCSX2's own hash (GSTextureCache::HashCacheKey::Create / HashTextureLevel, XXH3 64 over the
// texture's blocks or its expanded texels). For that a CPU copy of the GS memory follows every upload and local copy;
// pages that a draw wrote to are never hashed (PCSX2 does not replace render targets either).
// Loading runs on a worker (DDS BC1/BC3/BC7 decoded with bcdec, PNG with stb_image); each renderer instance keeps
// the decoded pictures it uses in its own GPU pool (binding 15) and the draw state names offset and size.
namespace repl
{
constexpr uint32_t P_CT32 = 0, P_CT24 = 1, P_CT16 = 2, P_CT16S = 10, P_T8 = 19, P_T4 = 20, P_T8H = 27, P_T4HL = 36, P_T4HH = 44,
                   P_Z32 = 48, P_Z24 = 49, P_Z16 = 50, P_Z16S = 58;

#include "ts2gs_repl_tables.inc"

// byte address, bit shift and size of one pixel (port of gsLocate in gs_common.glsl)
inline void locate(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t &ba, uint32_t &sh, uint32_t &sz)
{
    uint32_t pw, ph, ppb, ubits, boff = 0, blk, col;
    if (psm == P_CT16 || psm == P_CT16S || psm == P_Z16 || psm == P_Z16S)
    {
        pw = 64; ph = 64; ppb = 128; ubits = 16; sz = 2;
        const uint32_t bi = ((y / 8u) % 8u) * 4u + (x / 16u) % 4u;
        blk = psm == P_CT16 ? BT_C16[bi] : psm == P_CT16S ? BT_C16S[bi] : psm == P_Z16 ? BT_Z16[bi] : BT_Z16S[bi];
        col = CT16[(y % 8u) * 16u + x % 16u];
    }
    else if (psm == P_T8)
    {
        pw = 128; ph = 64; ppb = 256; ubits = 8; sz = 1;
        blk = BT_C32[((y / 16u) % 4u) * 8u + (x / 16u) % 8u];
        col = CT8[(y % 16u) * 16u + x % 16u];
    }
    else if (psm == P_T4)
    {
        pw = 128; ph = 128; ppb = 512; ubits = 4; sz = 1;
        blk = BT_C16[((y / 16u) % 8u) * 4u + (x / 32u) % 4u];
        col = CT4[(y % 16u) * 32u + x % 32u];
    }
    else
    {
        pw = 64; ph = 32; ppb = 64; ubits = 32; sz = 4;
        const uint32_t bi = ((y / 8u) % 4u) * 8u + (x / 8u) % 8u;
        blk = (psm == P_Z32 || psm == P_Z24) ? BT_Z32[bi] : BT_C32[bi];
        col = CT32[(y % 8u) * 8u + x % 8u];
        if (psm == P_T8H || psm == P_T4HL) { boff = 24; sz = 1; }
        else if (psm == P_T4HH) { boff = 28; sz = 1; }
    }
    const uint32_t bwp = std::max<uint32_t>(bw, 1u);
    const uint32_t page = bp / 32u + (y / ph) * ((bwp * 64u) / pw) + x / pw;
    const uint32_t addr = page * (pw * ph) + ((bp % 32u) + blk) * ppb + col;
    const uint64_t bits = uint64_t(addr) * ubits + boff;
    ba = uint32_t(bits / 8u) & (4194304u - sz);
    sh = uint32_t(bits % 8u);
}

inline bool isPal(uint32_t psm) { return psm == P_T8 || psm == P_T4 || psm == P_T8H || psm == P_T4HL || psm == P_T4HH; }
inline bool isFour(uint32_t psm) { return psm == P_T4 || psm == P_T4HL || psm == P_T4HH; }

// CPU copy of the GS memory, only as far as uploads and copies bring data in
struct Shadow
{
    std::vector<uint8_t> mem = std::vector<uint8_t>(4u << 20, 0u);
    uint32_t gen[512] = {}; uint8_t drawn[512] = {}; uint32_t counter = 1;
    uint16_t clut[512] = {}; uint32_t clutGen = 1;
    uint32_t rd(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) const
    {
        uint32_t ba, sh, sz; locate(psm, bp, bw, x, y, ba, sh, sz);
        const uint8_t *m = mem.data();
        if (sz == 4) { uint32_t v; std::memcpy(&v, m + ba, 4); return v; }
        if (sz == 2) return uint32_t(m[ba]) | (uint32_t(m[ba + 1]) << 8);
        if (isFour(psm)) return (m[ba] >> sh) & 0xFu;
        return m[ba];
    }
    void wr(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v, uint8_t drawFlag)
    {
        uint32_t ba, sh, sz; locate(psm, bp, bw, x, y, ba, sh, sz);
        uint8_t *m = mem.data();
        if (sz == 4)
        {
            if (psm == P_CT24 || psm == P_Z24) { m[ba] = uint8_t(v); m[ba + 1] = uint8_t(v >> 8); m[ba + 2] = uint8_t(v >> 16); }
            else std::memcpy(m + ba, &v, 4);
        }
        else if (sz == 2) { m[ba] = uint8_t(v); m[ba + 1] = uint8_t(v >> 8); }
        else if (isFour(psm)) m[ba] = uint8_t((m[ba] & ~(0xFu << sh)) | ((v & 0xFu) << sh));
        else m[ba] = uint8_t(v);
        const uint32_t pg = ba >> 13;
        gen[pg] = counter; drawn[pg] = drawFlag;
    }
    void bump() { ++counter; }
    void markDrawn(uint32_t lo, uint32_t hi)
    {
        ++counter;
        for (uint32_t p = lo; p < hi && p < 512u; ++p) { gen[p] = counter; drawn[p] = 1; }
    }
    bool pagesClean(uint32_t lo, uint32_t hi, uint32_t &maxGen) const
    {
        maxGen = 0;
        for (uint32_t p = lo; p < hi && p < 512u; ++p) { if (drawn[p]) return false; maxGen = std::max(maxGen, gen[p]); }
        return true;
    }
};

inline uint32_t expand16(uint32_t c, uint32_t texa)
{
    const uint32_t ta0 = texa & 0xFFu, aem = (texa >> 8) & 1u, ta1 = (texa >> 16) & 0xFFu;
    const uint32_t r = (c & 0x1Fu) << 3, g = ((c >> 5) & 0x1Fu) << 3, b = ((c >> 10) & 0x1Fu) << 3;
    const uint32_t a = (c & 0x8000u) ? ta1 : ((aem && (c & 0x7FFFu) == 0u) ? 0u : ta0);
    return r | (g << 8) | (b << 16) | (a << 24);
}

// PCSX2 HashTextureLevel (no region): base level of the texture
inline uint64_t hashTexture(const Shadow &sh, uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t tw, uint32_t th, uint32_t texa)
{
    uint32_t bsx = 8, bsy = 8; uint32_t fmskFull = 1;
    if (psm == P_CT16 || psm == P_CT16S || psm == P_Z16 || psm == P_Z16S) { bsx = 16; bsy = 8; fmskFull = 0; }
    else if (psm == P_T8) { bsx = 16; bsy = 16; }
    else if (psm == P_T4) { bsx = 32; bsy = 16; }
    else if (psm == P_CT24 || psm == P_Z24 || psm == P_T8H || psm == P_T4HL || psm == P_T4HH) fmskFull = 0;
    XXH3_state_t st; XXH3_64bits_reset(&st);
    if (tw < bsx || th < bsy || !fmskFull)
    {
        const bool pal = isPal(psm);
        std::vector<uint8_t> row(size_t(tw) * (pal ? 1u : 4u));
        for (uint32_t y = 0; y < th; ++y)
        {
            for (uint32_t x = 0; x < tw; ++x)
            {
                const uint32_t v = sh.rd(psm, tbp, tbw, x, y);
                if (pal) row[x] = uint8_t(v);
                else
                {
                    uint32_t c = v;
                    if (psm == P_CT24 || psm == P_Z24) { c = v & 0xFFFFFFu; const uint32_t aem = (texa >> 8) & 1u; c |= ((aem && c == 0u) ? 0u : (texa & 0xFFu)) << 24; }
                    else if (psm == P_CT16 || psm == P_CT16S || psm == P_Z16 || psm == P_Z16S) c = expand16(v, texa);
                    std::memcpy(&row[size_t(x) * 4u], &c, 4);
                }
            }
            XXH3_64bits_update(&st, row.data(), row.size());
        }
    }
    else
    {
        for (uint32_t by = 0; by < th / bsy; ++by)
            for (uint32_t bx = 0; bx < tw / bsx; ++bx)
            {
                uint32_t ba, s, z; locate(psm, tbp, tbw, bx * bsx, by * bsy, ba, s, z);
                XXH3_64bits_update(&st, sh.mem.data() + (ba & ~255u), 256);
            }
    }
    return XXH3_64bits_digest(&st);
}

// palette of the draw as PCSX2's 32 bit CLUT buffer (16 or 256 entries), hashed (PaletteKeyHash)
inline uint64_t hashClut(const Shadow &sh, uint32_t psm, uint32_t cpsm, uint32_t csm, uint32_t csa, uint32_t texa)
{
    const bool sixteen = cpsm == P_CT16 || cpsm == P_CT16S;
    const bool four = isFour(psm), eight = psm == P_T8 || psm == P_T8H;
    const uint32_t n = four ? 16u : 256u, base = (csa & (sixteen ? 0x1Fu : 0x0Fu)) << 4;
    uint32_t c[256];
    for (uint32_t si = 0; si < n; ++si)
    {
        uint32_t ci = (base + si) & (sixteen ? 0x1FFu : 0xFFu);
        if (!sixteen && csm == 0u && eight) ci = std::min((si & 0xF0u) + base, 240u) + (si & 0xFu);
        if (sixteen) c[si] = expand16(sh.clut[ci], texa);
        else
        {
            uint32_t v = uint32_t(sh.clut[ci]) | (uint32_t(sh.clut[(ci + 256u) & 0x1FFu]) << 16);
            if (cpsm == P_CT24) v = (v & 0xFFFFFFu) | ((((texa >> 8) & 1u) && (v & 0xFFFFFFu) == 0u ? 0u : (texa & 0xFFu)) << 24);
            c[si] = v;
        }
    }
    return XXH3_64bits(c, size_t(n) * 4u);
}

struct Pic
{
    std::atomic<int> state{0};   // 0 not asked, 1 loading, 2 ready, 3 failed
    std::string path;
    uint32_t w = 0, h = 0;
    std::vector<uint32_t> rgba;   // RGBA8, alpha as on the PS2 (0x80 = opaque), like PCSX2's dumps
};

// decode the top level of a replacement file
inline bool decode(Pic &p)
{
    std::FILE *f = std::fopen(p.path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> d;
    { std::fseek(f, 0, SEEK_END); const long n = std::ftell(f); std::fseek(f, 0, SEEK_SET); if (n > 0) { d.resize(size_t(n)); if (std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear(); } std::fclose(f); }
    if (d.size() < 16) return false;
    if (std::memcmp(d.data(), "DDS ", 4) == 0)
    {
        if (d.size() < 128) return false;
        uint32_t hh, ww; std::memcpy(&hh, &d[12], 4); std::memcpy(&ww, &d[16], 4);
        uint32_t fmt = 0; size_t off = 128;
        if (std::memcmp(&d[84], "DX10", 4) == 0) { if (d.size() < 148) return false; std::memcpy(&fmt, &d[128], 4); off = 148; }
        else if (std::memcmp(&d[84], "DXT1", 4) == 0) fmt = 71;
        else if (std::memcmp(&d[84], "DXT5", 4) == 0) fmt = 77;
        const int kind = (fmt == 98 || fmt == 99) ? 7 : (fmt == 71 || fmt == 72) ? 1 : (fmt == 77 || fmt == 78) ? 3 : 0;
        if (!kind || ww == 0 || hh == 0 || ww > 8192 || hh > 8192) return false;
        const uint32_t bx = (ww + 3u) / 4u, by = (hh + 3u) / 4u, bb = kind == 1 ? 8u : 16u;
        if (d.size() < off + size_t(bx) * by * bb) return false;
        std::vector<uint32_t> out(size_t(bx) * 4u * by * 4u);
        const uint8_t *src = d.data() + off;
        for (uint32_t y = 0; y < by; ++y)
            for (uint32_t x = 0; x < bx; ++x, src += bb)
            {
                uint32_t *dst = out.data() + size_t(y) * 4u * bx * 4u + size_t(x) * 4u;
                if (kind == 7) bcdec_bc7(src, dst, int(bx * 4u * 4u));
                else if (kind == 1) bcdec_bc1(src, dst, int(bx * 4u * 4u));
                else bcdec_bc3(src, dst, int(bx * 4u * 4u));
            }
        p.w = ww; p.h = hh; p.rgba.resize(size_t(ww) * hh);
        for (uint32_t y = 0; y < hh; ++y) std::memcpy(&p.rgba[size_t(y) * ww], &out[size_t(y) * bx * 4u], size_t(ww) * 4u);
        return true;
    }
    int w = 0, h = 0, n = 0;
    stbi_uc *px = stbi_load_from_memory(d.data(), int(d.size()), &w, &h, &n, 4);
    if (!px) return false;
    p.w = uint32_t(w); p.h = uint32_t(h); p.rgba.resize(size_t(w) * h);
    std::memcpy(p.rgba.data(), px, size_t(w) * h * 4u);
    stbi_image_free(px);
    return true;
}

struct FileKey { uint64_t tex, clut; uint32_t bits; bool operator==(const FileKey &o) const { return tex == o.tex && clut == o.clut && bits == o.bits; } };
struct FileKeyHash { size_t operator()(const FileKey &k) const { return size_t(k.tex ^ (k.clut * 0x9E3779B97F4A7C15ull) ^ (uint64_t(k.bits) << 17)); } };

// #62 (12 Dec): texture dump for making replacements (TS2_GS_TEXDUMP=<folder>): every texture the renderer looks up
// and has no replacement for is written once as <hash>[-<clut hash>]-<bits>.png, the same names the loader reads.
// Diagnostic only (writes on the GS thread), never on in packages.
inline uint32_t pngCrc(const uint8_t *d, size_t n, uint32_t c = 0xFFFFFFFFu)
{
    for (size_t i = 0; i < n; ++i) { c ^= d[i]; for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return c;
}
inline bool writePng(const std::string &path, uint32_t w, uint32_t h, const std::vector<uint32_t> &rgba)
{
    // RGBA8 PNG with stored (uncompressed) deflate blocks: no zlib needed
    std::vector<uint8_t> raw; raw.reserve(size_t(h) * (size_t(w) * 4u + 1u));
    for (uint32_t y = 0; y < h; ++y) { raw.push_back(0); const uint8_t *row = reinterpret_cast<const uint8_t *>(rgba.data() + size_t(y) * w); raw.insert(raw.end(), row, row + size_t(w) * 4u); }
    std::vector<uint8_t> z{0x78, 0x01};
    uint32_t a1 = 1, a2 = 0;
    for (uint8_t b : raw) { a1 = (a1 + b) % 65521u; a2 = (a2 + a1) % 65521u; }
    for (size_t o = 0; o < raw.size() || o == 0; )
    {
        const size_t n = std::min<size_t>(65535u, raw.size() - o); const bool last = o + n >= raw.size();
        z.push_back(last ? 1 : 0); z.push_back(uint8_t(n)); z.push_back(uint8_t(n >> 8)); z.push_back(uint8_t(~n)); z.push_back(uint8_t((~n) >> 8));
        z.insert(z.end(), raw.begin() + long(o), raw.begin() + long(o + n)); o += n; if (last) break;
    }
    const uint32_t ad = (a2 << 16) | a1; z.push_back(uint8_t(ad >> 24)); z.push_back(uint8_t(ad >> 16)); z.push_back(uint8_t(ad >> 8)); z.push_back(uint8_t(ad));
    std::vector<uint8_t> out{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    auto chunk = [&](const char *typ, const std::vector<uint8_t> &d) {
        const uint32_t n = uint32_t(d.size()); out.push_back(uint8_t(n >> 24)); out.push_back(uint8_t(n >> 16)); out.push_back(uint8_t(n >> 8)); out.push_back(uint8_t(n));
        const size_t st = out.size(); out.insert(out.end(), typ, typ + 4); out.insert(out.end(), d.begin(), d.end());
        const uint32_t c = ~pngCrc(out.data() + st, out.size() - st); out.push_back(uint8_t(c >> 24)); out.push_back(uint8_t(c >> 16)); out.push_back(uint8_t(c >> 8)); out.push_back(uint8_t(c)); };
    std::vector<uint8_t> ih{uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w), uint8_t(h >> 24), uint8_t(h >> 16), uint8_t(h >> 8), uint8_t(h), 8, 6, 0, 0, 0};
    chunk("IHDR", ih); chunk("IDAT", z); chunk("IEND", {});
    FILE *f = std::fopen(path.c_str(), "wb"); if (!f) return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size(); std::fclose(f); return ok;
}
inline void dumpTexture(const Shadow &sh, uint32_t tbp, uint32_t tbw, uint32_t psm, uint32_t cpsm, uint32_t csm, uint32_t csa, uint32_t texa,
                        uint32_t tw, uint32_t th, uint64_t hash, uint64_t clutHash, uint32_t bits)
{
    static const std::string dir = [] { const char *e = std::getenv("TS2_GS_TEXDUMP"); return std::string(e ? e : ""); }();
    if (dir.empty()) return;
    static std::mutex mx; static std::unordered_map<FileKey, char, FileKeyHash> done; static uint32_t n = 0;
    const bool pal = isPal(psm);
    { std::lock_guard<std::mutex> lk(mx); FileKey k{hash, pal ? clutHash : 0ull, bits}; if (n >= 20000u || !done.emplace(k, 1).second) return; ++n; }
    uint32_t c[256] = {};
    if (pal)
    {
        const bool sixteen = cpsm == P_CT16 || cpsm == P_CT16S;
        const bool four = isFour(psm), eight = psm == P_T8 || psm == P_T8H;
        const uint32_t cnt = four ? 16u : 256u, base = (csa & (sixteen ? 0x1Fu : 0x0Fu)) << 4;
        for (uint32_t si = 0; si < cnt; ++si)
        {
            uint32_t ci = (base + si) & (sixteen ? 0x1FFu : 0xFFu);
            if (!sixteen && csm == 0u && eight) ci = std::min((si & 0xF0u) + base, 240u) + (si & 0xFu);
            if (sixteen) c[si] = expand16(sh.clut[ci], texa);
            else { uint32_t v = uint32_t(sh.clut[ci]) | (uint32_t(sh.clut[(ci + 256u) & 0x1FFu]) << 16); if (cpsm == P_CT24) v = (v & 0xFFFFFFu) | ((texa & 0xFFu) << 24); c[si] = v; }
        }
    }
    std::vector<uint32_t> px(size_t(tw) * th);
    for (uint32_t y = 0; y < th; ++y)
        for (uint32_t x = 0; x < tw; ++x)
        {
            const uint32_t v = sh.rd(psm, tbp, tbw, x, y);
            uint32_t col = pal ? c[v & 0xFFu] : v;
            if (!pal && (psm == P_CT24 || psm == P_Z24)) col = (v & 0xFFFFFFu) | ((texa & 0xFFu) << 24);
            else if (!pal && (psm == P_CT16 || psm == P_CT16S || psm == P_Z16 || psm == P_Z16S)) col = expand16(v, texa);
            const uint32_t a = std::min<uint32_t>((col >> 24) * 2u, 255u);   // PS2 alpha 0x80 = opaque
            px[size_t(y) * tw + x] = (col & 0xFFFFFFu) | (a << 24);
        }
    char name[80];
    if (pal) std::snprintf(name, sizeof name, "/%016llx-%016llx-%08x.png", (unsigned long long)hash, (unsigned long long)clutHash, bits);
    else std::snprintf(name, sizeof name, "/%016llx-%08x.png", (unsigned long long)hash, bits);
    std::error_code ec; std::filesystem::create_directories(dir, ec);
    writePng(dir + name, tw, th, px);
}

// the folder index and the loader, shared by all renderer instances (in-between frames use several)
class Manager
{
public:
    static Manager &get() { static Manager *m = new Manager; return *m; }   // never destroyed: the loader thread waits on it until the process ends
    // the bridge (ps2xgs_texrepl_dir) or TS2_GS_TEXREPL names the folder; re-read when its generation changes
    void poll()
    {
        const auto now = std::chrono::steady_clock::now();
        if (now - m_lastPoll < std::chrono::seconds(1)) return;
        m_lastPoll = now;
        char buf[4096] = {}; int g = 0;
        if (const char *e = std::getenv("TS2_GS_TEXREPL"); e && *e && !(e[0] == '0' && e[1] == 0)) { std::snprintf(buf, sizeof buf, "%s", e); g = 1; }   // tests
        else if (texDirFn()) g = texDirFn()(buf, int(sizeof buf));
        if (g <= 0 || (g == m_gen && m_dir == buf)) return;
        m_gen = g; m_dir = buf;
        rescan();
    }
    bool any() const { return m_count.load() > 0; }
    uint32_t generation() const { return m_indexGen.load(); }
    // the picture for this key, or nullptr; asks the loader for it the first time
    Pic *find(const FileKey &k)
    {
        std::lock_guard<std::mutex> lk(m_mx);
        auto it = m_files.find(k);
        if (it == m_files.end()) return nullptr;
        Pic *p = it->second.get();
        int z = 0;
        if (p->state.compare_exchange_strong(z, 1)) { m_queue.push_back(p); m_cv.notify_one(); }
        return p;
    }
    static int (*&texDirFn())(char *, int) { static int (*f)(char *, int) = nullptr; return f; }
    static int (*&optFn())(int, int) { static int (*f)(int, int) = nullptr; return f; }   // bridge menu options (ps2xgs_option)
private:
    Manager() { m_worker = std::thread([this] { work(); }); m_worker.detach(); }
    void rescan()
    {
        std::unordered_map<FileKey, std::unique_ptr<Pic>, FileKeyHash> files;
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(m_dir, std::filesystem::directory_options::follow_directory_symlink, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            if (!it->is_regular_file(ec)) continue;
            const std::string ext = it->path().extension().string();
            if (ext != ".dds" && ext != ".png" && ext != ".DDS" && ext != ".PNG") continue;
            const std::string stem = it->path().stem().string();
            unsigned long long a = 0, b = 0; unsigned c = 0; char tail = 0; FileKey k{};
            if (std::sscanf(stem.c_str(), "%llx-%llx-%x%c", &a, &b, &c, &tail) == 3 && stem.size() == 16 + 1 + 16 + 1 + 8) k = {a, b, c};
            else if (std::sscanf(stem.c_str(), "%llx-%x%c", &a, &c, &tail) == 2 && stem.size() == 16 + 1 + 8) k = {a, 0, c};
            else continue;
            auto p = std::make_unique<Pic>(); p->path = it->path().string();
            files[k] = std::move(p);
        }
        {
            std::lock_guard<std::mutex> lk(m_mx);
            for (auto &kv : m_files) m_old.push_back(std::move(kv.second));   // instances may still point at them
            m_files = std::move(files); m_queue.clear();
            m_count = uint32_t(m_files.size());
        }
        m_indexGen.fetch_add(1);
        std::fprintf(stderr, "[ts2gs] texture replacements: %u files in %s\n", m_count.load(), m_dir.c_str());
    }
    void work()
    {
        for (;;)
        {
            Pic *p = nullptr;
            {
                std::unique_lock<std::mutex> lk(m_mx);
                m_cv.wait(lk, [&] { return !m_queue.empty(); });
                p = m_queue.front(); m_queue.pop_front();
            }
            const bool ok = decode(*p);
            p->state.store(ok ? 2 : 3);
            if (!ok) std::fprintf(stderr, "[ts2gs] texture replacement could not be read: %s\n", p->path.c_str());
        }
    }
    std::mutex m_mx; std::condition_variable m_cv; std::deque<Pic *> m_queue; std::thread m_worker;
    std::unordered_map<FileKey, std::unique_ptr<Pic>, FileKeyHash> m_files;
    std::vector<std::unique_ptr<Pic>> m_old;
    std::atomic<uint32_t> m_count{0}, m_indexGen{0};
    std::string m_dir; int m_gen = 0;
    std::chrono::steady_clock::time_point m_lastPoll{};
};

// per renderer instance: the hashes it already worked out and where its pictures sit in its GPU pool
struct Inst
{
    Shadow sh;
    struct TexK { uint32_t tbp, tbw, psm, tw, th, texa; bool operator==(const TexK &o) const { return std::memcmp(this, &o, sizeof o) == 0; } };
    struct TexKH { size_t operator()(const TexK &k) const { return size_t(XXH3_64bits(&k, sizeof k)); } };
    struct TexV { uint32_t gen; uint64_t hash; bool ok; };
    std::unordered_map<TexK, TexV, TexKH> texCache;
    struct Res { Pic *pic; uint32_t idxGen; uint32_t texGen; uint32_t clutGen; };
    std::unordered_map<uint64_t, Res> resCache;   // (draw texture + palette) -> picture
    std::unordered_map<Pic *, uint32_t> pool;      // picture -> offset in the pool (uint32 words)
    uint32_t poolUsed = 0, poolWords = 0;
    bool enabled = false;
};
} // namespace repl
