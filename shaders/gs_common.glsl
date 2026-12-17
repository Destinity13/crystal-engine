// TS2 own renderer: GS local memory on the GPU. Addressing is a 1:1 port of GSMem (ps2_gs_memory.h/.cpp):
// addr = page * pixelsPerPage + (block%32 + blockTable) * pixelsPerBlock + columnTable, bits = addr * unpackedBits + bitOffset.
// All float math that has to match the CPU rasterizer bit for bit is marked precise (no FMA contraction; the CPU build has no -mfma).
#ifndef VULKAN
#extension GL_ARB_gpu_shader_fp64 : require
#endif
// 13 Dec: sub-pixel shading spread over the idle lanes of a subgroup (gs_raster.comp drawTriangleC), real higher resolution
// only; research switch while it is measured: TS2_GS_ABLATE=24 switches it on
#if defined(HIRES) && defined(ABLATE) && ABLATE == 24
#define COMPACT 1
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_KHR_shader_subgroup_shuffle : require
#endif

// 13 Dec research (ABLATE 20): without "coherent" the GPU may keep GS memory in its first-level cache. Each pixel (and
// each memory word of it) belongs to one tile, so one workgroup, within a pass; passes and memory operations are
// separated by barriers.
// 13 Dec (j4307: 3x -6 % GPU, all 10 test pictures pixel-identical): "restrict" on the read-only inputs tells the
// compiler no store can change them, so their loads may be moved ahead of the sample writes (memory latency of the next
// sub-pixel overlaps the current one). Every binding is its own buffer object.
#define RST restrict
#if defined(ABLATE) && ABLATE == 20
#define GSCOH
#else
#define GSCOH coherent
#endif
layout(std430, binding = 0) GSCOH buffer Vram { uint vram[]; };
layout(std430, binding = 1) RST buffer Clut { uint clut[]; };     // 512 16-bit entries, one per uint
layout(std430, binding = 8) readonly buffer VramCopy { uint vramCopy[]; };   // snapshot for primitives that sample what they draw

// Anti-aliasing (SSK samples per pixel, set at shader build): sample 0 is the pixel centre and lives in the GS memory
// itself, so it stays bit for bit what the CPU renderer draws (textures, read-backs and the lamp test only see it).
// Samples 1..SSK-1 live in planes with the same layout. Like the colour compression of hardware MSAA, a memory word only
// gets its own sample values once an edge or an anti-aliased source touches it ("expanded" bit); until then all its
// samples are sample 0 and only sample 0 is drawn. Memory operations and full overdraws make a word plain again.
#ifndef SSK
#define SSK 1u
#endif
layout(std430, binding = 9) GSCOH buffer Planes { uint planes[]; };
layout(std430, binding = 10) readonly buffer PlanesCopy { uint planesCopy[]; };
layout(std430, binding = 11) GSCOH buffer Expanded { uint expanded[]; };       // 1 bit per GS memory word
layout(std430, binding = 12) readonly buffer ExpandedCopy { uint expandedCopy[]; };
const uint PLANE_WORDS = 1048576u;
uint g_plane = 0u;
bool g_readExpanded = false;   // this primitive read a sample of its own (anti-aliased source)
bool g_forceExpand = false;    // an edge: the samples differ even if nothing read was anti-aliased
bool g_collapse = false;       // this write covers all samples alike: the word becomes plain again
bool isExpandedWord(uint wi) { return SSK > 1u && ((expanded[wi >> 5] >> (wi & 31u)) & 1u) != 0u; }
uint memLoad(bool fromCopy, uint wi)
{
    if (SSK == 1u || g_plane == 0u) return fromCopy ? vramCopy[wi] : vram[wi];
    if ((((fromCopy ? expandedCopy[wi >> 5] : expanded[wi >> 5]) >> (wi & 31u)) & 1u) == 0u) return fromCopy ? vramCopy[wi] : vram[wi];
    g_readExpanded = true;
    const uint o = (g_plane - 1u) * PLANE_WORDS + wi;
    return fromCopy ? planesCopy[o] : planes[o];
}

const uint PSM_CT32 = 0u, PSM_CT24 = 1u, PSM_CT16 = 2u, PSM_CT16S = 10u, PSM_T8 = 19u, PSM_T4 = 20u, PSM_T8H = 27u,
           PSM_T4HL = 36u, PSM_T4HH = 44u, PSM_Z32 = 48u, PSM_Z24 = 49u, PSM_Z16 = 50u, PSM_Z16S = 58u;

const uint BT_C32[32] = uint[32](0,1,4,5,16,17,20,21, 2,3,6,7,18,19,22,23, 8,9,12,13,24,25,28,29, 10,11,14,15,26,27,30,31);
const uint BT_Z32[32] = uint[32](24,25,28,29,8,9,12,13, 26,27,30,31,10,11,14,15, 16,17,20,21,0,1,4,5, 18,19,22,23,2,3,6,7);
const uint BT_C16[32] = uint[32](0,2,8,10, 1,3,9,11, 4,6,12,14, 5,7,13,15, 16,18,24,26, 17,19,25,27, 20,22,28,30, 21,23,29,31);
const uint BT_C16S[32] = uint[32](0,2,16,18, 1,3,17,19, 8,10,24,26, 9,11,25,27, 4,6,20,22, 5,7,21,23, 12,14,28,30, 13,15,29,31);
const uint BT_Z16[32] = uint[32](24,26,16,18, 25,27,17,19, 28,30,20,22, 29,31,21,23, 8,10,0,2, 9,11,1,3, 12,14,4,6, 13,15,5,7);
const uint BT_Z16S[32] = uint[32](24,26,8,10, 25,27,9,11, 16,18,0,2, 17,19,1,3, 28,30,12,14, 29,31,13,15, 20,22,4,6, 21,23,5,7);

const uint CT32[64] = uint[64](0,1,4,5,8,9,12,13, 2,3,6,7,10,11,14,15, 16,17,20,21,24,25,28,29, 18,19,22,23,26,27,30,31,
    32,33,36,37,40,41,44,45, 34,35,38,39,42,43,46,47, 48,49,52,53,56,57,60,61, 50,51,54,55,58,59,62,63);
const uint CT16[128] = uint[128](0,2,8,10,16,18,24,26,1,3,9,11,17,19,25,27, 4,6,12,14,20,22,28,30,5,7,13,15,21,23,29,31,
    32,34,40,42,48,50,56,58,33,35,41,43,49,51,57,59, 36,38,44,46,52,54,60,62,37,39,45,47,53,55,61,63,
    64,66,72,74,80,82,88,90,65,67,73,75,81,83,89,91, 68,70,76,78,84,86,92,94,69,71,77,79,85,87,93,95,
    96,98,104,106,112,114,120,122,97,99,105,107,113,115,121,123, 100,102,108,110,116,118,124,126,101,103,109,111,117,119,125,127);
const uint CT8[256] = uint[256](
    0,4,16,20,32,36,48,52,2,6,18,22,34,38,50,54, 8,12,24,28,40,44,56,60,10,14,26,30,42,46,58,62,
    33,37,49,53,1,5,17,21,35,39,51,55,3,7,19,23, 41,45,57,61,9,13,25,29,43,47,59,63,11,15,27,31,
    96,100,112,116,64,68,80,84,98,102,114,118,66,70,82,86, 104,108,120,124,72,76,88,92,106,110,122,126,74,78,90,94,
    65,69,81,85,97,101,113,117,67,71,83,87,99,103,115,119, 73,77,89,93,105,109,121,125,75,79,91,95,107,111,123,127,
    128,132,144,148,160,164,176,180,130,134,146,150,162,166,178,182, 136,140,152,156,168,172,184,188,138,142,154,158,170,174,186,190,
    161,165,177,181,129,133,145,149,163,167,179,183,131,135,147,151, 169,173,185,189,137,141,153,157,171,175,187,191,139,143,155,159,
    224,228,240,244,192,196,208,212,226,230,242,246,194,198,210,214, 232,236,248,252,200,204,216,220,234,238,250,254,202,206,218,222,
    193,197,209,213,225,229,241,245,195,199,211,215,227,231,243,247, 201,205,217,221,233,237,249,253,203,207,219,223,235,239,251,255);
const uint CT4[512] = uint[512](
    0,8,32,40,64,72,96,104,2,10,34,42,66,74,98,106,4,12,36,44,68,76,100,108,6,14,38,46,70,78,102,110,
    16,24,48,56,80,88,112,120,18,26,50,58,82,90,114,122,20,28,52,60,84,92,116,124,22,30,54,62,86,94,118,126,
    65,73,97,105,1,9,33,41,67,75,99,107,3,11,35,43,69,77,101,109,5,13,37,45,71,79,103,111,7,15,39,47,
    81,89,113,121,17,25,49,57,83,91,115,123,19,27,51,59,85,93,117,125,21,29,53,61,87,95,119,127,23,31,55,63,
    192,200,224,232,128,136,160,168,194,202,226,234,130,138,162,170,196,204,228,236,132,140,164,172,198,206,230,238,134,142,166,174,
    208,216,240,248,144,152,176,184,210,218,242,250,146,154,178,186,212,220,244,252,148,156,180,188,214,222,246,254,150,158,182,190,
    129,137,161,169,193,201,225,233,131,139,163,171,195,203,227,235,133,141,165,173,197,205,229,237,135,143,167,175,199,207,231,239,
    145,153,177,185,209,217,241,249,147,155,179,187,211,219,243,251,149,157,181,189,213,221,245,253,151,159,183,191,215,223,247,255,
    256,264,288,296,320,328,352,360,258,266,290,298,322,330,354,362,260,268,292,300,324,332,356,364,262,270,294,302,326,334,358,366,
    272,280,304,312,336,344,368,376,274,282,306,314,338,346,370,378,276,284,308,316,340,348,372,380,278,286,310,318,342,350,374,382,
    321,329,353,361,257,265,289,297,323,331,355,363,259,267,291,299,325,333,357,365,261,269,293,301,327,335,359,367,263,271,295,303,
    337,345,369,377,273,281,305,313,339,347,371,379,275,283,307,315,341,349,373,381,277,285,309,317,343,351,375,383,279,287,311,319,
    448,456,480,488,384,392,416,424,450,458,482,490,386,394,418,426,452,460,484,492,388,396,420,428,454,462,486,494,390,398,422,430,
    464,472,496,504,400,408,432,440,466,474,498,506,402,410,434,442,468,476,500,508,404,412,436,444,470,478,502,510,406,414,438,446,
    385,393,417,425,449,457,481,489,387,395,419,427,451,459,483,491,389,397,421,429,453,461,485,493,391,399,423,431,455,463,487,495,
    401,409,433,441,465,473,497,505,403,411,435,443,467,475,499,507,405,413,437,445,469,477,501,509,407,415,439,447,471,479,503,511);

// byte address and bit shift of one pixel, size = bytes of the packed type (4, 2 or 1)
void gsLocate(uint psm, uint bp, uint bw, uint x, uint y, out uint byteAddr, out uint shift, out uint size)
{
    uint pw, ph, cw, ch, bx, ppb, ubits, boff = 0u, blk, col;
    if (psm == PSM_CT16 || psm == PSM_CT16S || psm == PSM_Z16 || psm == PSM_Z16S) {
        pw = 64u; ph = 64u; cw = 16u; ch = 8u; bx = 4u; ppb = 128u; ubits = 16u; size = 2u;
        uint bi = ((y / ch) % 8u) * 4u + (x / cw) % 4u;
        blk = psm == PSM_CT16 ? BT_C16[bi] : psm == PSM_CT16S ? BT_C16S[bi] : psm == PSM_Z16 ? BT_Z16[bi] : BT_Z16S[bi];
        col = CT16[(y % 8u) * 16u + x % 16u];
    } else if (psm == PSM_T8) {
        pw = 128u; ph = 64u; cw = 16u; ch = 16u; ppb = 256u; ubits = 8u; size = 1u;
        blk = BT_C32[((y / 16u) % 4u) * 8u + (x / 16u) % 8u];
        col = CT8[(y % 16u) * 16u + x % 16u];
    } else if (psm == PSM_T4) {
        pw = 128u; ph = 128u; cw = 32u; ch = 16u; ppb = 512u; ubits = 4u; size = 1u;
        blk = BT_C16[((y / 16u) % 8u) * 4u + (x / 32u) % 4u];
        col = CT4[(y % 16u) * 32u + x % 32u];
    } else {
        pw = 64u; ph = 32u; ppb = 64u; ubits = 32u; size = 4u;
        uint bi = ((y / 8u) % 4u) * 8u + (x / 8u) % 8u;
        blk = (psm == PSM_Z32 || psm == PSM_Z24) ? BT_Z32[bi] : BT_C32[bi];
        col = CT32[(y % 8u) * 8u + x % 8u];
        if (psm == PSM_T8H || psm == PSM_T4HL) { boff = 24u; size = 1u; }
        else if (psm == PSM_T4HH) { boff = 28u; size = 1u; }
    }
    uint page = bp / 32u + (y / ph) * ((bw * 64u) / pw) + x / pw;
    uint addr = page * (pw * ph) + ((bp % 32u) + blk) * ppb + col;
    uint bits = addr * ubits + boff;
    byteAddr = (bits / 8u) & (4194304u - size);
    shift = bits % 8u;
}

uint gsReadLoc(bool fromCopy, uint psm, uint ba, uint sh, uint sz)
{
    uint w = memLoad(fromCopy, ba >> 2);
    if (sz == 4u) return (psm == PSM_CT24 || psm == PSM_Z24) ? (w & 0xFFFFFFu) : w;
    if (sz == 2u) return (w >> ((ba & 3u) * 8u)) & 0xFFFFu;
    uint b = (w >> ((ba & 3u) * 8u)) & 0xFFu;
    if (psm == PSM_T4 || psm == PSM_T4HL || psm == PSM_T4HH) return (b >> sh) & 0xFu;
    return b;
}
uint gsReadEx(bool fromCopy, uint psm, uint bp, uint bw, uint x, uint y)
{
    uint ba, sh, sz; gsLocate(psm, bp, bw, x, y, ba, sh, sz);
    return gsReadLoc(fromCopy, psm, ba, sh, sz);
}

uint gsRead(uint psm, uint bp, uint bw, uint x, uint y) { return gsReadEx(false, psm, bp, bw, x, y); }

void gsPut(uint wordIdx, uint mask, uint value)
{
    if (SSK > 1u && g_plane != 0u)
    {
        const uint bit = 1u << (wordIdx & 31u);
        if ((expanded[wordIdx >> 5] & bit) == 0u)
        {
            if (!g_readExpanded && !g_forceExpand) return;   // would be what sample 0 gets: nothing to keep
            if ((atomicOr(expanded[wordIdx >> 5], bit) & bit) == 0u)
            {   // first own sample of this word: all samples start as sample 0 (still the old value, sample 0 is drawn last)
                const uint v = vram[wordIdx];
                for (uint k = 0u; k + 1u < SSK; ++k) planes[k * PLANE_WORDS + wordIdx] = v;
            }
        }
        const uint o = (g_plane - 1u) * PLANE_WORDS + wordIdx;
        if (mask == 0xFFFFFFFFu) { planes[o] = value; return; }
        atomicAnd(planes[o], ~mask);
        atomicOr(planes[o], value & mask);
        return;
    }
    if (SSK > 1u && g_collapse) atomicAnd(expanded[wordIdx >> 5], ~(1u << (wordIdx & 31u)));
    if (mask == 0xFFFFFFFFu) { vram[wordIdx] = value; return; }
    atomicAnd(vram[wordIdx], ~mask);
    atomicOr(vram[wordIdx], value & mask);
}

void gsWriteLoc(uint psm, uint ba, uint sh, uint sz, uint value)
{
    uint wi = ba >> 2, bs = (ba & 3u) * 8u;
    if (sz == 4u) {
        if (psm == PSM_CT24 || psm == PSM_Z24) gsPut(wi, 0x00FFFFFFu, value);
        else if (psm == PSM_CT32 || psm == PSM_Z32) gsPut(wi, 0xFFFFFFFFu, value);
        return;
    }
    if (sz == 2u) { gsPut(wi, 0xFFFFu << bs, (value & 0xFFFFu) << bs); return; }
    if (psm == PSM_T4 || psm == PSM_T4HL || psm == PSM_T4HH) { gsPut(wi, 0xFu << (bs + sh), (value & 0xFu) << (bs + sh)); return; }
    gsPut(wi, 0xFFu << bs, (value & 0xFFu) << bs);
}
void gsWrite(uint psm, uint bp, uint bw, uint x, uint y, uint value)
{
    uint ba, sh, sz; gsLocate(psm, bp, bw, x, y, ba, sh, sz);
    gsWriteLoc(psm, ba, sh, sz, value);
}

bool pixelExpanded(uint psm, uint bp, uint bw, uint x, uint y)
{
    if (SSK == 1u) return false;
    uint ba, sh, sz; gsLocate(psm, bp, bw, x, y, ba, sh, sz);
    return isExpandedWord(ba >> 2);
}

uint rgba5551To8888(uint c)
{
    return (((c >> 0) & 0x1Fu) << 3) | ((((c >> 5) & 0x1Fu) << 3) << 8) | ((((c >> 10) & 0x1Fu) << 3) << 16) | ((((c >> 15) & 1u) << 7) << 24);
}
uint rgba8888To5551(uint c)
{
    return (((c >> 0) & 0xFFu) >> 3) | ((((c >> 8) & 0xFFu) >> 3) << 5) | ((((c >> 16) & 0xFFu) >> 3) << 10) | ((((c >> 24) & 0xFFu) >> 7) << 15);
}
uint bitsPerPixel(uint psm)
{
    if (psm == PSM_CT16 || psm == PSM_CT16S || psm == PSM_Z16 || psm == PSM_Z16S) return 16u;
    if (psm == PSM_T8 || psm == PSM_T8H) return 8u;
    if (psm == PSM_T4 || psm == PSM_T4HL || psm == PSM_T4HH) return 4u;
    return 32u;
}
int clampU8(int v) { return clamp(v, 0, 255); }
