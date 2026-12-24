#pragma once
// TS2 own renderer: GPU GS (compute shaders, OpenGL 4.5). Shared by the runtime (GSGpuBackend) and the replay tool
// (tools/ts2gs). Exact port of GSCpuBackend; checked bit for bit against it (tools/ts2gs/ts2gs_replay --cpu / --check).
#include <deque>
#include <list>
#include "runtime/gs/gs_types.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef EXCEPTION_BREAKPOINT // clashes with PS2Exception in ps2_runtime.h
#else
#include <dlfcn.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#if !defined(__ANDROID__)
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
#endif
#endif
#include <condition_variable>
#include <functional>
#include <mutex>
#include <fstream>
#include <cctype>
#include <map>
#include <unordered_map>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>
#include "runtime/gs/ts2gs_repl.h"

int ps2xGsBridgeOption(int id, int fallback);   // gs_frontend.cpp
int ps2xGsBridgeMonitorHeight();   // gs_frontend.cpp: monitor pixel height before the bridge starts (17 Dec 2026)
// ps2_memory.cpp: 16:9 scope bars (scopeBalken)
extern std::atomic<int> g_ps2xScopeRingX0, g_ps2xScopeRingX1; extern std::atomic<long long> g_ps2xScopeRingMs; extern std::atomic<bool> g_ps2xFovGezoomt;
namespace ts2gs
{
inline int g_mapZbp = -1, g_mapZpsm = 0, g_mapFbw = 8;   // 16 Dec research: depth buffer of the uplink map draws (TS2GS_BOXLOG)

// ---- minimal OpenGL 4.5 / EGL loader (no glad: the game already links raylib's GL loader, so names stay private) ----
typedef unsigned int GLenum; typedef unsigned int GLuint; typedef int GLint; typedef int GLsizei; typedef unsigned int GLbitfield;
typedef unsigned char GLboolean; typedef char GLchar; typedef unsigned char GLubyte; typedef std::ptrdiff_t GLintptr; typedef std::ptrdiff_t GLsizeiptr;
typedef uint64_t GLuint64; typedef void *GLsync;
typedef void *EGLDisplay; typedef void *EGLConfig; typedef void *EGLContext; typedef void *EGLSurface; typedef int32_t EGLint; typedef unsigned int EGLBoolean; typedef unsigned int EGLenum;
constexpr GLenum GL_COMPUTE_SHADER = 0x91B9, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82, GL_SHADER_STORAGE_BUFFER = 0x90D2,
    GL_DYNAMIC_DRAW = 0x88E8, GL_RENDERER = 0x1F01, GL_VERSION = 0x1F02, GL_QUERY_RESULT = 0x8866, GL_TIME_ELAPSED = 0x88BF;
constexpr GLbitfield GL_DYNAMIC_STORAGE_BIT = 0x0100, GL_SHADER_STORAGE_BARRIER_BIT = 0x2000, GL_BUFFER_UPDATE_BARRIER_BIT = 0x0200;
constexpr EGLint EGL_NONE = 0x3038, EGL_RENDERABLE_TYPE = 0x3040, EGL_OPENGL_BIT = 0x0008, EGL_CONTEXT_MAJOR_VERSION = 0x3098,
    EGL_CONTEXT_MINOR_VERSION = 0x30FB, EGL_CONTEXT_OPENGL_PROFILE_MASK = 0x30FD, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT = 0x0001;
constexpr EGLenum EGL_OPENGL_API = 0x30A2, EGL_PLATFORM_SURFACELESS_MESA = 0x31DD;
#define TS2GS_GL_FUNCS(X) \
    X(GLuint, glCreateShader, (GLenum)) X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, glCompileShader, (GLuint)) X(void, glGetShaderiv, (GLuint, GLenum, GLint *)) X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(GLuint, glCreateProgram, ()) X(void, glAttachShader, (GLuint, GLuint)) X(void, glLinkProgram, (GLuint)) X(void, glGetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) X(void, glUseProgram, (GLuint)) X(void, glCreateBuffers, (GLsizei, GLuint *)) \
    X(void, glNamedBufferStorage, (GLuint, GLsizeiptr, const void *, GLbitfield)) X(void, glNamedBufferData, (GLuint, GLsizeiptr, const void *, GLenum)) \
    X(void, glNamedBufferSubData, (GLuint, GLintptr, GLsizeiptr, const void *)) X(void, glGetNamedBufferSubData, (GLuint, GLintptr, GLsizeiptr, void *)) \
    X(void, glCopyNamedBufferSubData, (GLuint, GLuint, GLintptr, GLintptr, GLsizeiptr)) X(void, glBindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, glDispatchCompute, (GLuint, GLuint, GLuint)) X(void, glMemoryBarrier, (GLbitfield)) X(GLint, glGetUniformLocation, (GLuint, const GLchar *)) \
    X(void, glUniform1uiv, (GLint, GLsizei, const GLuint *)) X(void, glFinish, ()) X(const GLubyte *, glGetString, (GLenum)) \
    X(void, glGenQueries, (GLsizei, GLuint *)) X(void, glBeginQuery, (GLenum, GLuint)) X(void, glEndQuery, (GLenum)) X(void, glGetQueryObjectui64v, (GLuint, GLenum, GLuint64 *)) X(void, glQueryCounter, (GLuint, GLenum)) \
    X(GLsync, glFenceSync, (GLenum, GLbitfield)) X(GLenum, glClientWaitSync, (GLsync, GLbitfield, GLuint64)) X(void, glDeleteSync, (GLsync)) X(void, glFlush, ())
// 17 Dec 2026, new own renderer (hardware path): drawing into real colour/depth targets with the GPU's rasterizer, depth test
// and blending. Optional: when one is missing the hardware path stays off and the compute path draws as before.
#define TS2GS_GL_HW(X) \
    X(void, glCreateTextures, (GLenum, GLsizei, GLuint *)) X(void, glTextureStorage2D, (GLuint, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, glCreateFramebuffers, (GLsizei, GLuint *)) X(void, glNamedFramebufferTexture, (GLuint, GLenum, GLuint, GLint)) \
    X(GLenum, glCheckNamedFramebufferStatus, (GLuint, GLenum)) X(void, glBindFramebuffer, (GLenum, GLuint)) X(void, glViewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, glEnable, (GLenum)) X(void, glDisable, (GLenum)) X(void, glBlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void, glBlendEquationSeparate, (GLenum, GLenum)) X(void, glBlendColor, (float, float, float, float)) X(void, glDepthFunc, (GLenum)) X(void, glClipControl, (GLenum, GLenum)) \
    X(void, glDepthMask, (GLboolean)) X(void, glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) X(void, glDrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, glCreateVertexArrays, (GLsizei, GLuint *)) X(void, glBindVertexArray, (GLuint)) X(void, glUniform1f, (GLint, float)) \
    X(void, glUniform2f, (GLint, float, float)) X(void, glUniform1ui, (GLint, GLuint)) \
    X(void, glClearNamedFramebufferfv, (GLuint, GLenum, GLint, const float *)) X(void, glDeleteTextures, (GLsizei, const GLuint *)) \
    X(void, glDeleteFramebuffers, (GLsizei, const GLuint *)) X(void, glBindTextureUnit, (GLuint, GLuint)) X(void, glScissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, glNamedFramebufferDrawBuffers, (GLuint, GLsizei, const GLenum *)) X(void, glColorMaski, (GLuint, GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, glEnablei, (GLenum, GLuint)) X(void, glDisablei, (GLenum, GLuint)) \
    X(void, glTextureSubImage2D, (GLuint, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, glTextureParameteri, (GLuint, GLenum, GLint)) X(void, glTextureParameterf, (GLuint, GLenum, float)) \
    X(void, glBindBuffer, (GLenum, GLuint)) X(void, glPixelStorei, (GLenum, GLint)) \
    X(void, glTextureStorage2DMultisample, (GLuint, GLsizei, GLenum, GLsizei, GLsizei, GLboolean)) X(void, glGetIntegerv, (GLenum, GLint *)) \
    X(void, glGetTextureImage, (GLuint, GLint, GLenum, GLenum, GLsizei, void *))
#define TS2GS_DECL(r, n, a) inline r (*n) a = nullptr;
TS2GS_GL_FUNCS(TS2GS_DECL)
TS2GS_GL_HW(TS2GS_DECL)
// optional (zero copy into memory the window's Vulkan device shares, GL_EXT_memory_object_fd); null = not offered
#define TS2GS_GL_EXT(X) \
    X(void, glTextureBarrier, ()) X(void, glCopyImageSubData, (GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei)) X(const GLubyte *, glGetStringi, (GLenum, GLuint)) X(void, glMaxShaderCompilerThreadsKHR, (GLuint)) \
    X(void, glCreateMemoryObjectsEXT, (GLsizei, GLuint *)) X(void, glMemoryObjectParameterivEXT, (GLuint, GLenum, const GLint *)) \
    X(void, glImportMemoryFdEXT, (GLuint, GLuint64, GLenum, GLint)) X(void, glNamedBufferStorageMemEXT, (GLuint, GLsizeiptr, GLuint, GLuint64)) \
    X(void, glGetUnsignedBytei_vEXT, (GLenum, GLuint, GLubyte *)) X(void, glDeleteMemoryObjectsEXT, (GLsizei, const GLuint *)) X(void, glDeleteBuffers, (GLsizei, const GLuint *)) \
    X(void *, glMapNamedBufferRange, (GLuint, GLintptr, GLsizeiptr, GLbitfield)) X(void, glBindBufferRange, (GLenum, GLuint, GLuint, GLintptr, GLsizeiptr)) \
    X(void, glGetProgramBinary, (GLuint, GLsizei, GLsizei *, GLenum *, void *)) X(void, glProgramBinary, (GLuint, GLenum, const void *, GLsizei))
TS2GS_GL_EXT(TS2GS_DECL)
#undef TS2GS_DECL
// the bridge's shared picture slots (set by gs_frontend from the bridge library, newer bridges only)
inline int (*&sharedAllocFn())(unsigned long long, int *, unsigned long long *, unsigned char *) { static int (*f)(unsigned long long, int *, unsigned long long *, unsigned char *) = nullptr; return f; }
inline void (*&sharedReadyFn())(int, int, int) { static void (*f)(int, int, int) = nullptr; return f; }
// 20 Dec 2026: text events to the bridge overlay (ps2xgs_text): id 10 = shader progress "done\ttotal", id 11 = notice line
inline void (*&textFn())(int, const char *) { static void (*f)(int, const char *) = nullptr; return f; }
// 22 Dec 2026 (research; Steam Deck OLED, menus at 2x: graphics chip 99 % busy in 49 of 50 seconds, 14.1 W, 50 pictures/s;
// ready specialised shaders lowered the GPU draw time by 4 % only, and on 18 Dec 68 % of the draw time at 4x was fixed cost
// per pixel): the colour targets of the hardware path are 16-bit float, 8 bytes a pixel, read and written by every blended
// fragment (the menus cover each pixel about 16 times). PCSX2 keeps its targets at 8 bits per channel, 4 bytes.
// TS2_GS_HWRT8=1: RGBA8 targets. Same encoding (rgb = value / 255, a = alpha / 128), but the target clamps: alpha above
// 0x80 is stored (and used as a blend factor) as 0x80, every write is rounded to 8 bits and clamped like the real GS does.
// 23 Dec 2026 (p59, user: "a general render problem"): the default now, as in PCSX2. The real GS stops at 255 after EVERY write; the
// float targets kept counting, so light, glass and smoke drawn over each other came out too bright (pause menu: 0.60 % of the picture
// off against the exact path, 0.007 % with 8 bits; level selection 0.034 -> 0.010 %). TS2_GS_HWRT8=0 = float targets as before (tests).
inline GLenum hwColFmt() { static const GLenum f = [] { const char *e = std::getenv("TS2_GS_HWRT8"); return (e && *e == '0') ? GLenum(0x881A) /* RGBA16F */ : GLenum(0x8058) /* RGBA8 */; }(); return f; }
// 22 Dec 2026 (user: "shaders belong to the installation or the first start, never INTO the game"): a linked draw-shader
// variant as a file (12 bytes in front: mark, the driver's format, length). Written by the prepare step
// (GpuGs::hwSpecPrepare), loaded by the game. A driver that does not accept the file (updated since) returns 0.
inline bool saveProgramBinary(GLuint pr, const std::string &path)
{
    if (!glGetProgramBinary) return false;
    GLint len = 0; glGetProgramiv(pr, 0x8741 /* PROGRAM_BINARY_LENGTH */, &len);
    if (len <= 0) return false;
    std::vector<char> d(static_cast<size_t>(len)); GLsizei got = 0; GLenum fmt = 0;
    glGetProgramBinary(pr, len, &got, &fmt, d.data());
    if (got <= 0) return false;
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        const uint32_t head[3] = {0x42325354u /* "TS2B" */, static_cast<uint32_t>(fmt), static_cast<uint32_t>(got)};
        f.write(reinterpret_cast<const char *>(head), sizeof head); f.write(d.data(), got);
        if (!f) return false;
    }
    std::error_code ec; std::filesystem::rename(tmp, path, ec);   // complete or not there: a reader never sees half a file
    return !ec;
}
inline GLuint loadProgramBinary(const std::string &path)
{
    if (!glProgramBinary) return 0;
    std::ifstream f(path, std::ios::binary);
    uint32_t head[3] = {0, 0, 0};
    if (!f.read(reinterpret_cast<char *>(head), sizeof head) || head[0] != 0x42325354u || head[2] == 0u || head[2] > (64u << 20)) return 0;
    std::vector<char> d(head[2]);
    if (!f.read(d.data(), head[2])) return 0;
    const GLuint pr = glCreateProgram();
    glProgramBinary(pr, head[1], d.data(), static_cast<GLsizei>(head[2]));
    GLint ok = 0; glGetProgramiv(pr, GL_LINK_STATUS, &ok);
    return ok ? pr : 0u;
}

// 19 Dec 2026: a second OpenGL context that shares objects with the renderer's, for a compiler thread (specialised draw
// shaders, ts2gs_core.h HwSpecCompiler). makeCurrent() is called once on that thread. Empty = no worker context.
struct GlWorkerCtx { std::function<bool()> makeCurrent; };
inline GlWorkerCtx &glWorkerCtx() { static GlWorkerCtx w; return w; }
// 23 Dec 2026 (p56): one more context of that kind for the thread that hands the in-between frames to the window (only made when the
// display rate is above 60).
inline GlWorkerCtx &glPaceCtx() { static GlWorkerCtx w; return w; }
inline bool paceCtxWanted() { const char *e = std::getenv("TS2_GS_HZ"), *z = std::getenv("TS2_GS_HZ_DIRECT"); return e && std::atoi(e) > 60 && !(z && *z == '0'); }
// compiles and links draw-shader variants on its own thread and context (low priority), the renderer only picks up finished
// programs: no shader compile on the drawing thread at all (j4992: compiling there took the 4x deathmatch from 61.7 to 38.5 fps)
class HwSpecCompiler
{
public:
    struct Done { uint64_t key; GLuint pr; bool ok; std::string log; double ms = 0; };
    bool start()
    {
        if (!glWorkerCtx().makeCurrent) return false;
        m_th = std::thread([this] { run(); }); m_th.detach();   // the process ends it (it only waits on its queue when idle)
        return true;
    }
    void push(uint64_t key, std::string vs, std::string fs)
    {
        { std::lock_guard<std::mutex> l(m_mx); m_q.push_back({key, std::move(vs), std::move(fs), {}}); }
        m_cv.notify_one();
    }
    // 22 Dec 2026: a variant prepared before the game (program binary on disk): loaded and warmed up here, nothing is compiled
    void pushBinary(uint64_t key, std::string file)
    {
        { std::lock_guard<std::mutex> l(m_mx); m_q.push_back({key, {}, {}, std::move(file)}); }
        m_cv.notify_one();
    }
    bool pop(Done &d)
    {
        std::lock_guard<std::mutex> l(m_mx);
        if (m_done.empty()) return false;
        d = std::move(m_done.front()); m_done.pop_front(); return true;
    }
    bool broken() const { return m_broken; }
private:
    struct Job { uint64_t key; std::string vs, fs, bin; };
    void run()
    {
        // 19 Dec 2026 (Deck 0130: at nice 10 only 9 of ~25 variants got ready in a whole match, < 1 %% of the draws used one):
        // normal priority. TS2_GS_HWSPEC_NICE=n sets it lower again (research).
        if (const char *nv = std::getenv("TS2_GS_HWSPEC_NICE"); nv && *nv)
        {
#if defined(_WIN32)
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
            setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), std::atoi(nv));
#endif
        }
        if (!glWorkerCtx().makeCurrent()) { m_broken = true; std::fprintf(stderr, "[ts2gs] shader compiler context failed: specialised shaders off\n"); return; }
        // 20 Dec 2026 (j5070: cold driver cache, one at a time: 22 of 82 variants in 124 s): the queue is taken in batches and
        // every shader of a batch is handed to the driver before the first result is asked for, so a driver with
        // KHR_parallel_shader_compile (Mesa, Nvidia) builds them on all its threads at once. TS2_GS_HWSPEC_BATCH=n (1 = old way).
        static const size_t batchMax = [] { const char *v = std::getenv("TS2_GS_HWSPEC_BATCH"); const long n = v && *v ? std::atol(v) : 1; return size_t(n < 1 ? 1 : n > 64 ? 64 : n); }();
        // 21 Dec 2026 (Windows AMD report on 1.6.4: shaders "built for over an hour", then a crash): the driver thread pool is only
        // asked for when batching is on (TS2_GS_HWSPEC_BATCH > 1, research); 1.6.3 never called it.
        if (batchMax > 1 && glMaxShaderCompilerThreadsKHR) glMaxShaderCompilerThreadsKHR(0xFFFFFFFFu);
        struct Run { uint64_t key; GLuint sh[2]; GLuint pr; bool bin; };
        for (;;)
        {
            std::vector<Job> jobs;
            {
                std::unique_lock<std::mutex> l(m_mx);
                m_cv.wait(l, [this] { return !m_q.empty(); });
                while (!m_q.empty() && jobs.size() < batchMax) { jobs.push_back(std::move(m_q.front())); m_q.pop_front(); }
            }
            const auto t0 = std::chrono::steady_clock::now();
            std::vector<Run> runs; runs.reserve(jobs.size());
            for (Job &j : jobs)
            {
                if (!j.bin.empty()) { runs.push_back(Run{j.key, {0u, 0u}, loadProgramBinary(j.bin), true}); continue; }
                Run r{j.key, {glCreateShader(0x8B31 /* VERTEX */), glCreateShader(0x8B30 /* FRAGMENT */)}, 0, false};
                const std::string src[2] = {"#version 450\n" + j.vs, "#version 450\n" + j.fs};
                for (int i = 0; i < 2; ++i) { const char *c = src[i].c_str(); glShaderSource(r.sh[i], 1, &c, nullptr); glCompileShader(r.sh[i]); }
                r.pr = glCreateProgram(); glAttachShader(r.pr, r.sh[0]); glAttachShader(r.pr, r.sh[1]); glLinkProgram(r.pr);
                runs.push_back(r);
            }
            for (Run &r : runs)
            {
                GLint ok = 0;
                if (r.bin) ok = r.pr != 0u; else glGetProgramiv(r.pr, GL_LINK_STATUS, &ok);   // waits for this one only; the others keep building
                if (ok && warmOn()) warmUp(r.pr);
                Done d{r.key, r.pr, ok != 0, {}, 0};
                if (!ok && r.bin) d.log = "prepared program not accepted by this driver";
                else if (!ok)
                {
                    char log[4096] = {}; GLint cs = 0; glGetShaderiv(r.sh[1], GL_COMPILE_STATUS, &cs);
                    if (!cs) glGetShaderInfoLog(r.sh[1], sizeof log, nullptr, log); else glGetProgramInfoLog(r.pr, sizeof log, nullptr, log);
                    d.log = log;
                }
                glFinish();   // the program is complete before the renderer's context uses it
                d.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                std::lock_guard<std::mutex> l(m_mx); m_done.push_back(std::move(d));
            }
        }
    }
    // 19 Dec 2026 (Deck 0131: every newly ready variant gave a 0.2-0.7 s hitch on the drawing thread at its first draw: the driver
    // builds the final GPU code for the real draw state only then): one draw here, on this thread, into a tiny target of the same
    // formats (RGBA16F colour, 32-bit float depth, depth test, with and without blending), so that work happens here. The buffers
    // are zero: the triangle is degenerate and draws nothing. TS2_GS_HWSPEC_WARM=0 = off.
    static bool warmOn() { static const bool e = [] { const char *v = std::getenv("TS2_GS_HWSPEC_WARM"); return !(v && *v == '0'); }(); return e; }
    GLuint m_wFbo = 0, m_wVao = 0, m_wBuf = 0, m_wCol = 0, m_wDep = 0;
    void warmUp(GLuint pr)
    {
        if (!glCreateFramebuffers || !glCreateTextures || !glCreateVertexArrays) return;
        if (!m_wFbo)
        {
            glCreateTextures(0x0DE1, 1, &m_wCol); glTextureStorage2D(m_wCol, 1, hwColFmt(), 4, 4);
            glCreateTextures(0x0DE1, 1, &m_wDep); glTextureStorage2D(m_wDep, 1, 0x8CAC /* DEPTH_COMPONENT32F */, 4, 4);
            glCreateFramebuffers(1, &m_wFbo); glNamedFramebufferTexture(m_wFbo, 0x8CE0, m_wCol, 0); glNamedFramebufferTexture(m_wFbo, 0x8D00, m_wDep, 0);
            glCreateVertexArrays(1, &m_wVao);
            glCreateBuffers(1, &m_wBuf); std::vector<uint8_t> z(1u << 16, 0); glNamedBufferData(m_wBuf, GLsizeiptr(z.size()), z.data(), 0x88E4 /* STATIC_DRAW */);
            for (GLuint b = 0; b <= 16; ++b) glBindBufferBase(0x90D2 /* SHADER_STORAGE */, b, m_wBuf);
        }
        glBindFramebuffer(0x8D40, m_wFbo); glViewport(0, 0, 4, 4); glBindVertexArray(m_wVao);
        glUseProgram(pr);
        glEnable(0x0B71 /* DEPTH_TEST */); glDepthFunc(0x0206 /* GEQUAL */); glDepthMask(1);
        glDisablei(0x0BE2, 0); glDrawArrays(4, 0, 3);
        glEnablei(0x0BE2, 0); glBlendFuncSeparate(0x0302, 0x0303, 1, 0); glDrawArrays(4, 0, 3);
        glDisablei(0x0BE2, 0); glBindFramebuffer(0x8D40, 0);
    }
    std::thread m_th; std::mutex m_mx; std::condition_variable m_cv; std::deque<Job> m_q; std::deque<Done> m_done; bool m_broken = false;
};
#if defined(_WIN32)
// Windows: a hidden 1x1 window only to own a WGL context (never shown), OpenGL 4.5 core through
// wglCreateContextAttribsARB; the driver's GPU (the one the desktop runs on)
inline bool initGl()
{
    HMODULE gl = LoadLibraryA("opengl32.dll"), user = LoadLibraryA("user32.dll"), gdi = LoadLibraryA("gdi32.dll");
    if (!gl || !user || !gdi) { std::fprintf(stderr, "[ts2gs] opengl32/user32/gdi32 missing\n"); return false; }
    auto createWindowEx = reinterpret_cast<HWND(WINAPI *)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID)>(reinterpret_cast<void *>(GetProcAddress(user, "CreateWindowExA")));
    auto getDC = reinterpret_cast<HDC(WINAPI *)(HWND)>(reinterpret_cast<void *>(GetProcAddress(user, "GetDC")));
    auto choosePf = reinterpret_cast<int(WINAPI *)(HDC, const PIXELFORMATDESCRIPTOR *)>(reinterpret_cast<void *>(GetProcAddress(gdi, "ChoosePixelFormat")));
    auto setPf = reinterpret_cast<BOOL(WINAPI *)(HDC, int, const PIXELFORMATDESCRIPTOR *)>(reinterpret_cast<void *>(GetProcAddress(gdi, "SetPixelFormat")));
    auto wglCreate = reinterpret_cast<HGLRC(WINAPI *)(HDC)>(reinterpret_cast<void *>(GetProcAddress(gl, "wglCreateContext")));
    auto wglMake = reinterpret_cast<BOOL(WINAPI *)(HDC, HGLRC)>(reinterpret_cast<void *>(GetProcAddress(gl, "wglMakeCurrent")));
    auto wglDelete = reinterpret_cast<BOOL(WINAPI *)(HGLRC)>(reinterpret_cast<void *>(GetProcAddress(gl, "wglDeleteContext")));
    auto wglProc = reinterpret_cast<PROC(WINAPI *)(LPCSTR)>(reinterpret_cast<void *>(GetProcAddress(gl, "wglGetProcAddress")));
    if (!createWindowEx || !getDC || !choosePf || !setPf || !wglCreate || !wglMake || !wglDelete || !wglProc) { std::fprintf(stderr, "[ts2gs] WGL functions missing\n"); return false; }
    // "STATIC" is a system window class: nothing to register; WS_POPUP without WS_VISIBLE stays hidden
    HWND wnd = createWindowEx(0, "STATIC", "ts2gs", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
    HDC dc = wnd ? getDC(wnd) : nullptr;
    if (!dc) { std::fprintf(stderr, "[ts2gs] hidden window failed\n"); return false; }
    PIXELFORMATDESCRIPTOR pfd{}; pfd.nSize = sizeof pfd; pfd.nVersion = 1; pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL; pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32;
    const int pf = choosePf(dc, &pfd);
    if (!pf || !setPf(dc, pf, &pfd)) { std::fprintf(stderr, "[ts2gs] pixel format failed\n"); return false; }
    HGLRC legacy = wglCreate(dc);
    if (!legacy || !wglMake(dc, legacy)) { std::fprintf(stderr, "[ts2gs] WGL context failed\n"); return false; }
    auto createAttribs = reinterpret_cast<HGLRC(WINAPI *)(HDC, HGLRC, const int *)>(reinterpret_cast<void *>(wglProc("wglCreateContextAttribsARB")));
    if (!createAttribs) { std::fprintf(stderr, "[ts2gs] no wglCreateContextAttribsARB\n"); return false; }
    const int attr[] = {0x2091 /* MAJOR */, 4, 0x2092 /* MINOR */, 5, 0x9126 /* PROFILE_MASK */, 0x0001 /* CORE */, 0};
    HGLRC ctx = createAttribs(dc, nullptr, attr);
    wglMake(nullptr, nullptr); wglDelete(legacy);
    if (!ctx || !wglMake(dc, ctx)) { std::fprintf(stderr, "[ts2gs] OpenGL 4.5 context failed\n"); return false; }
    if (HGLRC wctx = createAttribs(dc, ctx, attr)) glWorkerCtx().makeCurrent = [=] { return wglMake(dc, wctx) != FALSE; };
    if (paceCtxWanted()) if (HGLRC pctx = createAttribs(dc, ctx, attr)) glPaceCtx().makeCurrent = [=] { return wglMake(dc, pctx) != FALSE; };
    // core functions of OpenGL 1.1 come from opengl32.dll itself, everything newer from wglGetProcAddress
    auto getProc = [&](const char *n) -> void * {
        void *p = reinterpret_cast<void *>(wglProc(n));
        const intptr_t v = reinterpret_cast<intptr_t>(p);
        if (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) p = reinterpret_cast<void *>(GetProcAddress(gl, n));
        return p; };
#define TS2GS_LOAD(r, n, a) n = reinterpret_cast<r (*) a>(getProc(#n)); if (!n) { std::fprintf(stderr, "[ts2gs] missing %s\n", #n); return false; }
    TS2GS_GL_FUNCS(TS2GS_LOAD)
#undef TS2GS_LOAD
#define TS2GS_LOADOPT(r, n, a) n = reinterpret_cast<r (*) a>(getProc(#n));
    TS2GS_GL_HW(TS2GS_LOADOPT)   // new renderer step 1: optional, checked before the hardware path is switched on
    // 22 Dec 2026 (GTX 1050 laptop, w036: "frame-fetch strips 0" on Windows, 26880 on Linux on the same route; menus at
    // 16-27 pictures/s for 40 s): this optional list was only ever loaded on Linux. It started as the Linux-only zero-copy
    // functions, later glTextureBarrier, glCopyImageSubData, glMapNamedBufferRange, glBindBufferRange and glDeleteBuffers
    // were added to it. On Windows they all stayed null, so since 1.6.0 EVERY Windows PC ran without the frame-fetch path
    // (screen-effect strips, scopes and some menu elements went to the compute path, whole passes with them) and without
    // the mapped upload rings. They are loaded here now; the Linux-only file-descriptor memory functions stay off.
    // TS2_GS_WINEXT=0 = as before.
    if (const char *e = std::getenv("TS2_GS_WINEXT"); !(e && *e == '0'))
    {
        TS2GS_GL_EXT(TS2GS_LOADOPT)
        glCreateMemoryObjectsEXT = nullptr; glMemoryObjectParameterivEXT = nullptr; glImportMemoryFdEXT = nullptr;
        glNamedBufferStorageMemEXT = nullptr; glGetUnsignedBytei_vEXT = nullptr; glDeleteMemoryObjectsEXT = nullptr;
    }
#undef TS2GS_LOADOPT
    std::fprintf(stderr, "[ts2gs] optional GL functions: texture barrier %d, image copy %d, mapped buffer ranges %d, buffer range binding %d\n",
                 int(glTextureBarrier != nullptr), int(glCopyImageSubData != nullptr), int(glMapNamedBufferRange != nullptr), int(glBindBufferRange != nullptr));
    std::fprintf(stderr, "[ts2gs] GL: %s | %s\n", reinterpret_cast<const char *>(glGetString(GL_RENDERER)), reinterpret_cast<const char *>(glGetString(GL_VERSION)));
    return true;
}
#else
// headless context on the calling thread: EGL surfaceless (Mesa) or default display, OpenGL 4.5 core
inline bool initGl()
{
    void *egl = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!egl) { std::fprintf(stderr, "[ts2gs] no libEGL.so.1\n"); return false; }
    auto sym = [&](const char *n) { return dlsym(egl, n); };
    auto getProc = reinterpret_cast<void *(*)(const char *)>(sym("eglGetProcAddress"));
    auto getPlatformDisplay = reinterpret_cast<EGLDisplay (*)(EGLenum, void *, const intptr_t *)>(sym("eglGetPlatformDisplay"));
    auto getDisplay = reinterpret_cast<EGLDisplay (*)(void *)>(sym("eglGetDisplay"));
    auto initialize = reinterpret_cast<EGLBoolean (*)(EGLDisplay, EGLint *, EGLint *)>(sym("eglInitialize"));
    auto bindApi = reinterpret_cast<EGLBoolean (*)(EGLenum)>(sym("eglBindAPI"));
    auto chooseConfig = reinterpret_cast<EGLBoolean (*)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *)>(sym("eglChooseConfig"));
    auto createContext = reinterpret_cast<EGLContext (*)(EGLDisplay, EGLConfig, EGLContext, const EGLint *)>(sym("eglCreateContext"));
    auto makeCurrent = reinterpret_cast<EGLBoolean (*)(EGLDisplay, EGLSurface, EGLSurface, EGLContext)>(sym("eglMakeCurrent"));
    if (!getProc || !getDisplay || !initialize || !bindApi || !chooseConfig || !createContext || !makeCurrent) { std::fprintf(stderr, "[ts2gs] EGL symbols missing\n"); return false; }
    EGLDisplay dpy = nullptr;
    // pick the GPU: the EGL device whose DRM render node has the most video memory (the dedicated card, not the
    // processor's built-in graphics, which Mesa's surfaceless platform would take first); TS2_GS_RENDER_NODE overrides
    {
        auto queryDevices = reinterpret_cast<EGLBoolean (*)(EGLint, void **, EGLint *)>(getProc("eglQueryDevicesEXT"));
        auto queryDeviceString = reinterpret_cast<const char *(*)(void *, EGLint)>(getProc("eglQueryDeviceStringEXT"));
        if (queryDevices && queryDeviceString && getPlatformDisplay)
        {
            void *devs[16]; EGLint nd = 0;
            if (queryDevices(16, devs, &nd))
            {
                const char *want = std::getenv("TS2_GS_RENDER_NODE");
                long long best = -1; void *pick = nullptr; std::string pickNode;
                for (EGLint i = 0; i < nd; ++i)
                {
                    const char *node = queryDeviceString(devs[i], 0x3377 /* EGL_DRM_RENDER_NODE_FILE_EXT */);
                    if (!node) continue;
                    std::string nm(node); const std::string base = nm.substr(nm.find_last_of('/') + 1);
                    long long vram = 0;
                    if (std::FILE *f = std::fopen(("/sys/class/drm/" + base + "/device/mem_info_vram_total").c_str(), "r")) { if (std::fscanf(f, "%lld", &vram) != 1) vram = 0; std::fclose(f); }
                    if (want && *want) { if (nm == want || base == want) { pick = devs[i]; pickNode = nm; break; } continue; }
                    if (vram > best) { best = vram; pick = devs[i]; pickNode = nm; }
                }
                if (pick)
                {
                    dpy = getPlatformDisplay(0x313F /* EGL_PLATFORM_DEVICE_EXT */, pick, nullptr);
                    std::fprintf(stderr, "[ts2gs] device %s (%lld MB video memory)\n", pickNode.c_str(), best >> 20);
                    EGLint a = 0, b = 0;
                    if (dpy && !initialize(dpy, &a, &b)) dpy = nullptr;
                }
            }
        }
    }
    if (!dpy && getPlatformDisplay) dpy = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, nullptr, nullptr);
    EGLint ma = 0, mi = 0;
    if (!dpy || !initialize(dpy, &ma, &mi)) { dpy = getDisplay(nullptr); if (!dpy || !initialize(dpy, &ma, &mi)) { std::fprintf(stderr, "[ts2gs] eglInitialize failed\n"); return false; } }
    bindApi(EGL_OPENGL_API);
    // no surface is ever used: any config that can make GL contexts, or none at all (EGL_KHR_no_config_context)
    const EGLint cfgAttr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, 0x3033 /* EGL_SURFACE_TYPE */, -1 /* EGL_DONT_CARE */, EGL_NONE};
    EGLConfig cfg = nullptr; EGLint n = 0;
    if (!chooseConfig(dpy, cfgAttr, &cfg, 1, &n) || n < 1) { std::fprintf(stderr, "[ts2gs] no EGL config, trying without one\n"); cfg = nullptr; }
    const EGLint ctxAttr[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5, EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    EGLContext ctx = createContext(dpy, cfg, nullptr, ctxAttr);
    if (!ctx || !makeCurrent(dpy, nullptr, nullptr, ctx)) { std::fprintf(stderr, "[ts2gs] EGL context failed\n"); return false; }
    if (EGLContext wctx = createContext(dpy, cfg, ctx, ctxAttr)) glWorkerCtx().makeCurrent = [=] { bindApi(EGL_OPENGL_API); return makeCurrent(dpy, nullptr, nullptr, wctx) != 0; };
    if (paceCtxWanted()) if (EGLContext pctx = createContext(dpy, cfg, ctx, ctxAttr)) glPaceCtx().makeCurrent = [=] { bindApi(EGL_OPENGL_API); return makeCurrent(dpy, nullptr, nullptr, pctx) != 0; };
#define TS2GS_LOAD(r, n, a) n = reinterpret_cast<r (*) a>(getProc(#n)); if (!n) { std::fprintf(stderr, "[ts2gs] missing %s\n", #n); return false; }
    TS2GS_GL_FUNCS(TS2GS_LOAD)
#undef TS2GS_LOAD
#define TS2GS_LOADOPT(r, n, a) n = reinterpret_cast<r (*) a>(getProc(#n));
    TS2GS_GL_EXT(TS2GS_LOADOPT)
    TS2GS_GL_HW(TS2GS_LOADOPT)
#undef TS2GS_LOADOPT
    std::fprintf(stderr, "[ts2gs] optional GL functions: texture barrier %d, image copy %d, mapped buffer ranges %d, buffer range binding %d\n",
                 int(glTextureBarrier != nullptr), int(glCopyImageSubData != nullptr), int(glMapNamedBufferRange != nullptr), int(glBindBufferRange != nullptr));
    std::fprintf(stderr, "[ts2gs] GL: %s | %s\n", reinterpret_cast<const char *>(glGetString(GL_RENDERER)), reinterpret_cast<const char *>(glGetString(GL_VERSION)));
    return true;
}
#endif
} // namespace ts2gs
#include "runtime/gs/ts2gs_vk.h"
namespace ts2gs
{
// TS2_GS_API=vulkan: the own renderer on Vulkan (falls back to OpenGL if Vulkan does not start)
inline bool initGpu()
{
    if (const char *a = std::getenv("TS2_GS_API"); a && (std::strcmp(a, "vulkan") == 0 || std::strcmp(a, "vk") == 0))
    {
        auto *d = new VkDev();
        if (d->init()) return true;
        delete d; VkDev::get() = nullptr;
        std::fprintf(stderr, "[ts2gs] Vulkan did not start, using OpenGL\n");
    }
    return initGl();
}
inline std::string readFile(const std::string &p)
{
    std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str();
}

inline GLuint makeProgram(const std::string &common, const std::string &body, const char *name)
{
    std::string src = "#version 450\n" + common + "\n" + body;
    GLuint sh = glCreateShader(GL_COMPUTE_SHADER);
    const char *s = src.c_str(); glShaderSource(sh, 1, &s, nullptr); glCompileShader(sh);
    GLint ok = 0; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[8192]; glGetShaderInfoLog(sh, sizeof log, nullptr, log); std::fprintf(stderr, "[ts2gs] %s: compile failed\n%s\n", name, log); return 0; }
    GLuint pr = glCreateProgram(); glAttachShader(pr, sh); glLinkProgram(pr);
    glGetProgramiv(pr, GL_LINK_STATUS, &ok);
    if (!ok) { char log[8192]; glGetProgramInfoLog(pr, sizeof log, nullptr, log); std::fprintf(stderr, "[ts2gs] %s: link failed\n%s\n", name, log); return 0; }
    return pr;
}

// 17 Dec 2026, hardware path: vertex + fragment program (OpenGL)
inline GLuint makeGfxProgram(const std::string &vs, const std::string &fs, const char *name)
{
    GLuint sh[2] = {glCreateShader(0x8B31 /* VERTEX */), glCreateShader(0x8B30 /* FRAGMENT */)};
    const std::string src[2] = {"#version 450\n" + vs, "#version 450\n" + fs};
    for (int i = 0; i < 2; ++i)
    {
        const char *c = src[i].c_str(); glShaderSource(sh[i], 1, &c, nullptr); glCompileShader(sh[i]);
        GLint ok = 0; glGetShaderiv(sh[i], GL_COMPILE_STATUS, &ok);
        if (!ok) { char log[8192]; glGetShaderInfoLog(sh[i], sizeof log, nullptr, log); std::fprintf(stderr, "[ts2gs] %s (%s): compile failed\n%s\n", name, i ? "fragment" : "vertex", log); return 0; }
    }
    GLuint pr = glCreateProgram(); glAttachShader(pr, sh[0]); glAttachShader(pr, sh[1]); glLinkProgram(pr);
    GLint ok = 0; glGetProgramiv(pr, GL_LINK_STATUS, &ok);
    if (!ok) { char log[8192]; glGetProgramInfoLog(pr, sizeof log, nullptr, log); std::fprintf(stderr, "[ts2gs] %s: link failed\n%s\n", name, log); return 0; }
    return pr;
}
inline uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
inline int clampInt(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
inline uint8_t clampU8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }
inline float fabsQ(float q) { return (std::fabs(q) > 1.0e-8f) ? q : 1.0f; }
inline bool isIndexed(uint8_t p) { return p == GS_PSM_T8 || p == GS_PSM_T8H || p == GS_PSM_T4 || p == GS_PSM_T4HL || p == GS_PSM_T4HH; }
inline bool isFourBit(uint8_t p) { return p == GS_PSM_T4 || p == GS_PSM_T4HL || p == GS_PSM_T4HH; }

inline void pageExtent(uint32_t psm, uint32_t &pw, uint32_t &ph)
{
    switch (psm)
    {
    case GS_PSM_CT16: case GS_PSM_CT16S: case GS_PSM_Z16: case GS_PSM_Z16S: pw = 64; ph = 64; break;
    case GS_PSM_T8: pw = 128; ph = 64; break;
    case GS_PSM_T4: pw = 128; ph = 128; break;
    default: pw = 64; ph = 32; break;
    }
}
struct Range { uint32_t lo, hi; uint64_t key; };
// conservative page interval [lo, hi) touched by (0..maxX, 0..maxY) of a buffer at block bp
inline Range pageRange(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t maxX, uint32_t maxY)
{
    uint32_t pw, ph; pageExtent(psm, pw, ph);
    const uint32_t first = bp / 32u;
    const uint32_t last = first + (maxY / ph) * ((bw * 64u) / pw) + maxX / pw;
    return {first, last + 1u + ((bp % 32u) ? 1u : 0u), (uint64_t(bp) << 16) | (uint64_t(bw) << 8) | psm};
}
inline bool overlaps(const Range &a, const Range &b) { return a.lo < b.hi && b.lo < a.hi; }

constexpr uint32_t PS = 48, SS = 48, CLUT_SLOTS = 1024;   // 15 Dec: words 41-47 = the game's own mipmaps (PS2 TEX1/MIPTBP)
//   // 13 Dec: word 40 = mipmaps/anisotropic

class GpuGs
{
public:
    GLuint raster = 0, ops = 0, fsr = 0, bufs[17] = {};   // 15: texture replacement pool, 16: decoded textures (sub-pixels)
    VkDev *vk = nullptr;   // Vulkan (TS2_GS_API=vulkan): bufs/programs are VkDev handles
    // ---- the few GPU calls, OpenGL or Vulkan ----
    // 13 Dec (rc10 PAL 3x 56 fps vs 61 in rc8): the picture buffers were given new storage every frame (7, and 13 for the new
    // display width pass, ~12 MB each at 3x). Without data and with the same size the storage stays (its contents are
    // written over by the next pass anyway); TS2_GS_REALLOC=1 = old behaviour.
    size_t m_bsz[17] = {};
    void bData(int i, size_t n, const void *d)
    {
        static const bool alt = std::getenv("TS2_GS_REALLOC") != nullptr;
        if (!d && !vk && !alt && n <= m_bsz[i]) return;   // big enough: every pass and copy names its own size (the 1x and the
                                                           // real-size picture share buffer 7, which made it flip between two sizes)
        ++bufAllocs; m_bsz[i] = d ? 0 : n;
        if (vk) vk->data(bufs[i], n, d); else glNamedBufferData(bufs[i], GLsizeiptr(n), d, GL_DYNAMIC_DRAW);
    }
    void bRead(int i, size_t off, size_t n, void *out) { if (vk) vk->read(bufs[i], off, n, out); else glGetNamedBufferSubData(bufs[i], GLintptr(off), GLsizeiptr(n), out); }
    void bCopy(GLuint src, GLuint dst, size_t so, size_t dof, size_t n) { if (vk) vk->copy(src, dst, so, dof, n); else glCopyNamedBufferSubData(src, dst, GLintptr(so), GLintptr(dof), GLsizeiptr(n)); }
    void bBarrier(GLbitfield b) { if (!vk) glMemoryBarrier(b); }   // Vulkan: every recorded step ends in a barrier
    void run(GLuint prog, const uint32_t *P, uint32_t x, uint32_t y, uint32_t z)
    {
        if (vk) { vk->dispatch(prog, bufs, P, x, y, z); return; }
        glUseProgram(prog);
        if (P) glUniform1uiv(glGetUniformLocation(prog, "P"), 16, P);
        const bool tq = timing && (prog == ops || (prog == hwSync && hwSync));   // 13 Dec: memory operations timed too (tag 2), TS2_GS_STATS=2; 17 Dec: hardware sync (tag 3)
        if (tq) { if (qUsed == queries.size()) { queries.resize(queries.size() + 256); qFeedback.resize(queries.size()); glGenQueries(256, queries.data() + qUsed); } qFeedback[qUsed] = prog == ops ? 2 : 3; glBeginQuery(GL_TIME_ELAPSED, queries[qUsed++]); }
        glDispatchCompute(x, y, z);
        if (tq) glEndQuery(GL_TIME_ELAPSED);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    }
    uint32_t fsrScale = 0; float fsrSharp = 0.2f;   // FSR 1 on the display picture (TS2_GS_FSR=2|3, TS2_GS_FSR_SHARP stops, 0 = sharpest)
    uint32_t ssk = 1;
    uint32_t hwRaster = 0;   // 17 Dec 2026: hardware rasterization pipeline (Vulkan), 0 = compute tiles
    // ---- 17 Dec 2026, new own renderer step 1: hardware targets (OpenGL) ----
    GLuint hwDraw = 0, hwSync = 0, hwLoad = 0, hwVao = 0; GLint m_hwLoadP = -1; bool hwRtOn = false; uint32_t hwMs = 0;
    // 19 Dec 2026 (Deck 0120/0122: texture reads 66 %% of the draw time, filter and texture size not the cause; one uber-shader for
    // every state = high register use, few pixel groups in flight, every fetch waits on memory): the draw shader specialised per
    // draw state like PCSX2's hardware renderer. The state's mode words become constants, the compiler drops the unused paths.
    // Compiled in the background (KHR_parallel_shader_compile); the generic program draws until a variant is ready (no hitch).
    // TS2_GS_HWSPEC=0 = generic only.
    struct HwProg { GLuint pr = 0; bool ready = false, failed = false; GLint first = -1, target = -1, scale = -1, tex = -1, zs = -1, at = -1, fb = -1, rt = -1, rtSz = -1, date = -1; };
    std::string m_hwVsSrc, m_hwFsHead, m_hwFsBody;
    std::vector<std::array<int, 4>> m_stripBox, m_stripRead; uint64_t hwSelfTexWhole = 0;   
    GLuint m_fbCopyTex = 0; GLsizei m_fbCopyW = 0, m_fbCopyH = 0; uint64_t hwFbCopyRuns = 0;   // frame-fetch strips read a copy (non-Mesa)   // frame-fetch strips drawn since the last texture barrier
    std::unordered_map<uint64_t, HwProg> m_hwSpec; HwProg m_hwGen; bool m_hwPar = false; std::string m_hwSpecFile;
    // 22 Dec 2026 (user, with a photo of "Preparing graphics shaders 4 / 83" in the level select: "not IN the game, the game
    // needs the power itself"; Steam Deck 0155: with the variants compiled during play the 2x match fell from 52.4 to 44.4 and
    // 41.2 pictures/s, 18 of 83 ready after three runs): specialised draw shaders are never compiled while the game runs.
    // They are compiled before it, by this same program started with TS2_GS_PREPARE=1 (setup, and the start script before
    // every start: hwSpecPrepare below), and kept as program binaries in <cache>/ts2-recomp/shaders/<set>/<key>.bin.
    // <set> = graphics driver + shader sources with everything prepended to them (resolution step, texture options).
    // The game only loads them. A draw state without a prepared variant draws with the generic shader, its key is
    // remembered (hwspec_keys.txt) and prepared before the next start.
    std::string m_hwSpecDir; uint32_t m_hwSpecMissing = 0, m_hwSpecNew = 0; bool m_hwSpecWant = false; const char *m_hwSpecWhy = "";
    uint64_t hwSpecDraws = 0, hwSpecGeneric = 0, hwSpecMade = 0, hwSpecFailed = 0;
    // which graphics drivers get them: TS2_GS_HWSPEC=1/0 decides by hand; otherwise gs_shaders/hwspec_drivers.txt (one part
    // of the "vendor | version" text per line; a data file, so the choice can change with an update without a new build).
    // History: 20 Dec off on Nvidia (laptop GTX 1050 w005: 18 instead of 22 pictures/s and freezes of up to 6 s while they
    // were compiled), 21 Dec off on every driver (one common path), 22 Dec: the Steam Deck lost its 60 at 2x with that
    // (0154: title screen 45.1, match 52.4).
    bool hwSpecOn() const
    {
        if (const char *v = std::getenv("TS2_GS_HWSPEC"); v && *v) return *v != '0';
        if (!glGetString) return false;
        const char *ven = reinterpret_cast<const char *>(glGetString(0x1F00 /* VENDOR */)), *ver = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        const std::string text = std::string(ven ? ven : "") + " | " + (ver ? ver : "");
        std::ifstream f(m_shaderDir + "/hwspec_drivers.txt"); std::string ln;
        while (std::getline(f, ln))
        {
            while (!ln.empty() && (ln.back() == '\r' || ln.back() == ' ' || ln.back() == '\t')) ln.pop_back();
            if (ln.empty() || ln[0] == '#') continue;
            if (text.find(ln) != std::string::npos) return true;
        }
        return false;
    }
    // 0 = the game, 1 = prepare step (parent: finds what is missing, starts one child per processor thread), 2 = child
    static int hwSpecPrepareMode()
    {
        static const int m = [] { const char *e = std::getenv("TS2_GS_PREPARE"); if (!e || !*e || *e == '0') return 0; const char *t = std::getenv("TS2_GS_PREPARE_PART"); return (t && *t) ? 2 : 1; }();
        return m;
    }
    static uint64_t fnv64(const std::string &t, uint64_t h) { for (const unsigned char c : t) { h ^= c; h *= 1099511628211ull; } return h; }
    // name of the folder with this set's program binaries: the card name without the driver details in brackets (they hold
    // the kernel version on Mesa), the GL version text (driver version), the sources
    std::string hwSpecSet() const
    {
        std::string drv;
        for (const GLenum n : {GLenum(0x1F00) /* VENDOR */, GL_RENDERER, GL_VERSION})
        {
            const GLubyte *t = glGetString(n); std::string x = t ? reinterpret_cast<const char *>(t) : "?";
            if (n == GL_RENDERER) if (const size_t k = x.find(" ("); k != std::string::npos) x.resize(k);
            drv += x; drv += '\n';
        }
        uint64_t h = fnv64("ts2 specialised draw shaders, file format 1\n", 1469598103934665603ull);
        h = fnv64(drv, h); h = fnv64(m_hwVsSrc, h); h = fnv64(m_hwFsHead, h); h = fnv64(m_hwFsBody, h);
        if (const char *salt = std::getenv("TS2_GS_HWSPEC_SALT")) h = fnv64(salt, h);
        char b[24]; std::snprintf(b, sizeof b, "%016llx", (unsigned long long)h);
        return b;
    }
    std::string hwSpecBin(uint64_t key) const { char b[32]; std::snprintf(b, sizeof b, "/%016llx.bin", (unsigned long long)key); return m_hwSpecDir + b; }
    // the draw states to prepare: the ones this player's earlier sessions met, then the list shipped with the package
    std::vector<uint64_t> hwSpecKeys() const
    {
        std::vector<uint64_t> keys; std::unordered_map<uint64_t, bool> seen; std::string ln;
        const auto take = [&](const std::string &file, size_t cap) {
            std::ifstream f(file);
            while (std::getline(f, ln) && keys.size() < cap)
            {
                const uint64_t k = std::strtoull(ln.c_str(), nullptr, 16);
                if (!(k >> 63) || seen.count(k)) continue;
                seen[k] = true; keys.push_back(k);
            }
        };
        take(m_hwSpecFile, 512u); take(m_shaderDir + "/hwspec_keys_default.txt", 768u);
        return keys;
    }
    struct HwZ;
    struct HwRt { uint32_t fbp = 0, fbw = 0, psm = 0, zbp = 0, zpsm = 0, W = 0, H = 0; GLuint fbo = 0, col = 0, zc = 0, dep = 0; uint64_t gen = 0;
                  bool dirty = false, dz = false; int dx0 = 0, dy0 = 0, dx1 = -1, dy1 = -1; HwZ *z = nullptr; };   // 17 Dec: drawn, not yet written back (lazy)
    std::vector<HwRt> m_hwRts;
    // 17 Dec 2026 (shared depth): TS2 draws its frames into two colour buffers (fbp 0 and 112) with ONE depth buffer (zbp 224).
    // With the depth texture inside each colour target, every frame found the depth pages written by the other target and
    // loaded the whole target back from GS memory (about one full upload per frame). Now a depth buffer is its own object,
    // shared by every colour target that uses it, with its own sync state (gen), like a GPU texture cache does it.
    struct HwZ { uint32_t zbp = 0, zpsm = 0, fbw = 0, W = 0, H = 0; GLuint zc = 0, dep = 0; uint64_t gen = 0; };
    std::list<HwZ> m_hwZs;
    struct HwGl { uint32_t fbp, fbw, psm, zbp, zpsm; uint32_t blend; float fix; uint32_t zfunc; bool zwrite, zread, amask; uint32_t y1; uint32_t afail; uint32_t cmask = 15u; bool fbRead = false; bool selfTex = false; uint8_t date = 0; uint32_t rtTbp = ~0u, rtTbw = 0u, rtTpsm = 0u, rtTw = 0u, rtTh = 0u; };
    std::vector<HwGl> m_hwGl;   // per draw state of the open pass (same index as m_states / SS)
    // 22 Dec 2026, fast draw path, stage 1 of the rebuild after PCSX2's hardware renderer (user: the stitched-together way must
    // go). A draw run of plain triangles is drawn with the small pixel shader gs_fast_frag.glsl: corners interpolated by the
    // rasterizer, the run's state as 16 uniform words, one read of the GPU texture. Nothing is read from a list per pixel.
    // Runs that need more keep the full shader. Steam Deck, menus at 2x with the full shader: 50.8 pictures/s, with all its
    // texture reads switched off 59.9. TS2_GS_HWFAST=0 = every run with the full shader as before.
    // 23 Dec 2026: p = the program for the ordinary run (gs_fast_frag.glsl with FAST_PLAIN), ps = the one for the two special
    // kinds (the run reads its own pixel; an alpha-test fail mode other than keep-nothing). hwFlushPass picks per run.
    struct HwFast { HwProg p; GLint fw = -1; HwProg ps; GLint fws = -1; } m_hwFast; uint64_t hwFastSpPrims = 0; uint64_t hwFastRuns = 0, hwFastPrims = 0, hwFullPrims = 0;
    static bool hwFastOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWFAST"); return !(e && *e == '0'); }(); return on; }
    // which runs: triangles or sprites (one kind per run), above 1x (at 1x the full shader reads the exact texels, not the GPU texture); not a frame used
    // as texture, no own-pixel read, no alpha-test fail mode; a texture only through the GPU copy path of sampleHi (linear
    // filter, no region repeat, no replacement texture, none of the game's own mipmaps, not the 1:1 self redraw)
    // why a run keeps the full shader (statistics line "[hwrt] fast draw path"): primitives per reason
    enum { FW_OK = 0, FW_KIND, FW_1X, FW_RTTEX, FW_FBREAD, FW_AFAIL, FW_NOGPUTEX, FW_REPL, FW_GAMEMIP, FW_NOCOPY, FW_SELF, FW_NEAREST, FW_REGIONREPEAT, FW_DATE, FW_N };
    uint64_t hwFastWhy[FW_N] = {};
    static const char *hwFastWhyName(int i) { static const char *n[FW_N] = {"ok", "points/lines or mixed kinds", "1x", "frame as texture", "reads its own pixel", "alpha-test fail mode", "no GPU texture", "replacement texture", "the game's own mipmaps", "no scaled copy", "1:1 self redraw", "nearest filter", "region repeat", "destination alpha test"}; return n[i]; }
    int hwFastWhyOf(const uint32_t *sw, uint32_t kinds, bool texOn, bool rtTex, const HwGl &g) const
    {
        if (kinds != 1u && kinds != 2u) return FW_KIND;
        if (hires <= 1u) return FW_1X;
        if (rtTex) return FW_RTTEX;
        if (g.date != 0u) return FW_DATE;
        // 22 Dec 2026 late: runs with an alpha-test fail mode and runs that read their own pixel take the small shader too
        // (u_atMode, u_fbRead / u_fb in gs_fast_frag.glsl). TS2_GS_HWFAST_AFAIL=0 / TS2_GS_HWFAST_FBREAD=0 = full shader for them.
        static const bool fAfail = [] { const char *e = std::getenv("TS2_GS_HWFAST_AFAIL"); return !(e && *e == '0'); }();
        static const bool fFb = [] { const char *e = std::getenv("TS2_GS_HWFAST_FBREAD"); return !(e && *e == '0'); }();
        const bool special = m_hwFast.ps.pr != 0u;   // 23 Dec 2026: both kinds are drawn by the second program
        if (g.afail != 0u && !(fAfail && special)) return FW_AFAIL;
        if (g.fbRead) return (fFb && special) ? FW_OK : FW_FBREAD;   // its texel is the target's own pixel: no texture of its own to check
        if ((sw[15] & 2u) == 0u) return FW_OK;
        if (!texOn) return FW_NOGPUTEX;
        if (sw[33] != 0u) return FW_REPL;
        if ((sw[41] & 1u) != 0u) return FW_GAMEMIP;
        if (sw[39] == 0u) return FW_NOCOPY;
        if ((sw[31] & 0x100u) != 0u) return FW_SELF;
        const uint32_t w = sw[31], m = (w >> 4) & 7u;
        const bool lin = m == 0u ? (w & 1u) != 0u : m == 1u ? false : m == 4u ? ((w & 0x80u) != 0u ? (w & 1u) != 0u : true) : true;   // gs_raster.comp texLinear
        if (!lin) return FW_NEAREST;
        const uint32_t clo = sw[26];
        return ((clo & 3u) != 3u && ((clo >> 2) & 3u) != 3u) ? FW_OK : FW_REGIONREPEAT;
    }
    void hwFastWords(const uint32_t *sw, bool sprite, uint32_t *w) const
    {
        const uint32_t fl = sw[15], clo = sw[26], chi = sw[27], F = 1u << ((sw[39] >> 28) & 3u), m = sw[40];
        const bool tme = (fl & 2u) != 0u, fst = (fl & 16u) != 0u, grad = tme && !fst && !sprite && hires > 1u && m != 0u && (m & 15u) != 0u;
        w[0] = (sprite ? 16384u : (fl & 1u)) | (tme ? 2u : 0u) | ((fl & 4u) != 0u ? 4u : 0u) | (fst ? 8u : 0u) | (sw[21] != 0u ? 16u : 0u) | ((sw[22] & 3u) << 5) | (grad ? 128u : 0u)
             | (hires > 1u ? 256u : 0u) | ((clo & 3u) << 10) | (((clo >> 2) & 3u) << 12);
        if ((fl & 8u) != 0u && (sw[12] & 0xDFu) == 0x49u) w[0] |= 32768u | ((sw[12] & 0x20u) != 0u ? 65536u | ((sw[13] & 0xFFu) << 17) : 0u);   // Cd * (1 + C), see hwBlendMap
        else if ((fl & 8u) != 0u && hwMulOn() && hwMulKind(sw[12])) w[0] |= 0x2000000u | ((sw[12] & 0x20u) != 0u ? 65536u | ((sw[13] & 0xFFu) << 17) : 0u);   // Cs * C in the shader, see hwMulOn
        w[1] = sw[11]; w[2] = sw[29]; w[3] = sw[30]; w[4] = F; w[5] = sw[37] * F; w[6] = sw[38] * F;
        w[7] = (clo >> 4) & 0x3FFu; w[8] = (clo >> 14) & 0x3FFu; w[9] = (clo >> 24) | ((chi & 0x3u) << 8); w[10] = (chi >> 2) & 0x3FFu;
        w[11] = sw[17]; w[12] = sw[7]; w[13] = sw[8]; w[14] = sw[9]; w[15] = sw[10];
        w[16] = sw[20]; w[17] = sw[28];   // texture format and TEXA (a run that reads its own pixel: alpha of 24/16-bit pixels)
    }
    uint64_t hwColUploads = 0, hwZUploads = 0; bool m_hwGlZ = false; uint64_t hwSplitPasses = 0, hwSplitPrims = 0; std::vector<uint32_t> m_hwCul; uint64_t hwPasses = 0, hwPrimsDrawn = 0, hwUploads = 0, hwResolves = 0, hwRej[6] = {}, hwRejP[6] = {}, m_hwLastNp = 0; int m_hwLastWhy = -1;
    uint32_t hires = 1;   // TS2_GS_SCALE=2: the picture comes out at twice the width and height (presentFrame with ow/oh)   // anti-aliasing samples per pixel (TS2_GS_MSAA=4 -> 5 incl. centre, 8 -> 9)
    uint64_t planeFills = 0;
    uint64_t passes = 0, prims = 0, dispatchedTiles = 0, tileEntries = 0, opCount = 0, opHist[16] = {}, opBarriers = 0, clutSkip = 0, clutReuse = 0, dataUploads = 0, dataBytes = 0, bufAllocs = 0;   // 13 Dec: GPU load study
    bool singlePass = false;
    bool timing = true;   // GPU timer queries per pass (the game turns them off unless TS2_GS_STATS; collectQueries() must run)
    uint64_t flushWhy[4] = {0, 0, 0, 0};
    double cpuSubmitMs = 0, cpuFlushMs = 0, gpuRasterMs = 0, gpuFeedbackMs = 0, gpuOpsMs = 0, gpuHwSyncMs = 0, gpuHwDrawMs = 0, gpuHwMiscMs[3] = {0, 0, 0}, gpuPresMs = 0;
    // 17 Dec 2026 (6x: 4.3 ms renderer GPU time but ~10 ms GPU busy per frame): the shown picture's GPU time (scaling, FSR,
    // effects, copy out) by two timestamps, not nested timer queries (the passes inside have their own)
    std::vector<GLuint> tsFree; std::vector<std::pair<GLuint, GLuint>> tsPend; GLuint tsA = 0;
    GLuint tsGet() { if (tsFree.empty()) { tsFree.resize(64); glGenQueries(64, tsFree.data()); } const GLuint q = tsFree.back(); tsFree.pop_back(); return q; }
    void tsStart() { if (!timing || vk || !glQueryCounter) return; if (tsA) tsFree.push_back(tsA); tsA = tsGet(); glQueryCounter(tsA, 0x8E28 /* GL_TIMESTAMP */); }
    void tsStop() { if (!tsA) return; const GLuint b = tsGet(); glQueryCounter(b, 0x8E28); tsPend.emplace_back(tsA, b); tsA = 0; }
    // 17 Dec evening (6x: the GL thread waited 8-10 ms per frame for the previous picture although the timed parts were ~4.7 ms):
    // more GPU timers, tags 5 odd primitives on the compute path, 6 depth fill, 7 GPU texture uploads
    bool tqBegin(uint8_t tag) { if (!timing || vk) return false; if (qUsed == queries.size()) { queries.resize(queries.size() + 256); qFeedback.resize(queries.size()); glGenQueries(256, queries.data() + qUsed); } qFeedback[qUsed] = tag; glBeginQuery(GL_TIME_ELAPSED, queries[qUsed++]); return true; }   // gpuOpsMs: memory operations (13 Dec, GL timer queries)
    std::vector<GLuint> queries; std::vector<uint8_t> qFeedback; size_t qUsed = 0;
    // 21 Dec 2026 (menu GPU study, TS2_GS_DRAWPROF=1): GPU time of the hardware draws by kind (blend, frame fetch, texture
    // on/off): per query its kind, primitive count and covered area; summed in collectQueries, printed with the stats
    struct DrawMeta { uint32_t key, prims; double area; };
    std::vector<DrawMeta> qMeta; std::map<uint32_t, std::array<double, 4>> drawBy;   // key -> ms, prims, area (Mpx), draws
    static bool drawProf() { static const bool on = std::getenv("TS2_GS_DRAWPROF") != nullptr; return on; }
    uint64_t feedbackTiles = 0, feedbackPrimsInPasses = 0; bool m_passHasFeedback = false;
    uint64_t feedbackPrims = 0, fbJoined = 0, einsPrims = 0; bool lastWasFeedback = false;
    uint64_t cachePrims = 0, fullPrims = 0; double fullMs = 0, binMs = 0;
    static bool hwPassOn() { static const bool e = [] { const char *v = std::getenv("TS2GS_HWPASS"); return v && *v == '1'; }(); return e; }
    static bool phasen() { static const bool e = std::getenv("TS2_GS_PHASES") != nullptr; return e; }   // research (12 Dec): where the CPU time of submit goes
    static bool einsOn() { static const bool e = [] { const char *v = std::getenv("TS2_GS_EINS"); return !(v && v[0] == '0'); }(); return e; }
    struct FbBatch { bool on = false; uint64_t key = 0; uint32_t lo = 0, hi = 0; size_t n = 0; std::vector<std::array<int, 4>> wr; } m_fbB;
    static bool fbBatchOn() { static const bool e = [] { const char *v = std::getenv("TS2_GS_FBBATCH"); return !(v && v[0] == '0'); }(); return e; }
    static float ffrom(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }   // --check: every primitive in its own pass, so memory can be compared after each one

    // 13 Dec (user test of rc2: picture soft, log "own renderer picture shown (640x448 in 3100x1728)"): for players nobody set
    // TS2_GS_SCALE, so the own renderer always drew 1x and the bridge stretched it; the launcher/menu setting
    // "eigene_aufloesung" only sized the bridge frame. The renderer now reads it from the settings file itself, the same file and
    // folder the bridge uses (PS2XGS_CFG, else <XDG_CONFIG_HOME|~/.config | %APPDATA%>/<PS2XGS_CFGNAME|ts2-recomp>/einstellungen.ini).
    // TS2_GS_SCALE (tests) still wins. Read once at start: a change needs a restart, like the menu says.
    // 14 Dec (player test: a fresh install showed the 640 PS2 picture stretched, sharpness 11): a player who never set the
    // resolution gets 2x on a PC and 1x on the Steam Deck (Steam sets SteamDeck=1, or the board vendor is Valve).
    static bool aufSteamDeck()
    {
        static const bool deck = [] {
            if (const char *e = std::getenv("SteamDeck"); e && *e == '1') return true;
#ifndef _WIN32
            if (std::FILE *f = std::fopen("/sys/devices/virtual/dmi/id/board_vendor", "r"))
            { char b[32] = {}; const size_t n = std::fread(b, 1, sizeof(b) - 1, f); std::fclose(f); return n >= 5 && std::strncmp(b, "Valve", 5) == 0; }
#endif
            return false; }();
        return deck;
    }
    static int maxSkala()
    {   // 6x/8x only on the OpenGL path of the new renderer (the Vulkan path ships SPIR-V for 2x-4x only)
        const char *e = std::getenv("TS2_GS_HWRT"), *api = std::getenv("TS2_GS_API");
        const bool vkApi = api && (std::strcmp(api, "vulkan") == 0 || std::strcmp(api, "vk") == 0);
        return (e && *e == '1' && !vkApi) ? 8 : 4;
    }
    static int skalaAusEinstellungen()
    {
        // 15 Dec 2026 (user: soft double picture, "crooked numbers"): two settings sized the same picture. The player's
        // resolution "aufloesung"/"resolution" (1..4, 9 = auto) stayed at 4 (PCSX2 drew 2560x1792 and scaled it DOWN to the
        // window, sharp), while the own renderer read "eigene_aufloesung" (3 -> 1920x1344, stretched UP 1.61 x 1.29 into a
        // 3100x1728 rectangle, soft, and with the clarity pass before it: double contours). Now the player's one resolution
        // setting sizes the own renderer too; "eigene_aufloesung" only when that is auto or missing. TS2_GS_EINE_AUFL=0 = old.
        static const bool eine = [] { const char *e = std::getenv("TS2_GS_EINE_AUFL"); return !(e && *e == '0'); }();
        // 17 Dec 2026 (user: still soft at 4128x1713; his settings aufloesung=4, eigene_aufloesung=2, the start script
        // exported the 2 and the picture came out 1024x896): the launcher shows "eigene_aufloesung" on its main page and
        // "aufloesung" under advanced, the game menu has both. Whichever the player raised wins: the higher of the two.
        // 6x/8x (launcher, meant for PCSX2) count as 4x, the most the own renderer draws; 9 = auto counts as not set.
        int roh = -1;
        // 17 Dec 2026: with the new renderer (hardware targets, a third of the GPU work) 6x and 8x are drawn for real
        const int cap = maxSkala();
        if (eine) { const int a = einstellung("aufloesung", "resolution"); if (a >= 1 && a <= 8) roh = std::min(a, cap); }
        if (const int e = einstellung("eigene_aufloesung", "render_scale"); e >= 1 && e <= 4) roh = std::max(roh, e);
        if (roh < 0 && !aufSteamDeck())
        {   // 17 Dec 2026: "Auto (best)" / nothing set = as many lines as the monitor shows, no more (each step costs N x N work):
            // the bridge reports the real pixel height of the game's monitor (option 72). TS2 draws 448 lines:
            // 1080 -> 3x, 1440 -> 3x, 2160 -> 4x, 900 -> 2x.
            int mh = ::ps2xGsBridgeOption(72, 0);
            if (mh < 240) mh = ::ps2xGsBridgeMonitorHeight();   // the renderer starts before the bridge window
            if (mh >= 240) { roh = std::clamp(int(std::ceil(double(mh) / 448.0 - 0.25)), 1, 4); std::fprintf(stderr, "[ts2gs] auto resolution: monitor %d pixels high -> %dx\n", mh, roh); }
        }
        if (roh < 0) roh = aufSteamDeck() ? 1 : 3;
        const int st = std::clamp(roh, 0, cap);
        std::fprintf(stderr, "[ts2gs] resolution from the settings: %dx\n", st ? st : 1);
        return st;
    }
    // a whole number from the settings file (German or English key), -1 when missing; same file as the bridge
    static std::string einstellungsOrdner()
    {
#ifdef _WIN32
        const char *xdg = std::getenv("APPDATA"), *home = std::getenv("USERPROFILE");
#else
        const char *xdg = std::getenv("XDG_CONFIG_HOME"), *home = std::getenv("HOME");
#endif
        const char *name = std::getenv("PS2XGS_CFGNAME");
        return ((xdg && *xdg) ? std::string(xdg) : std::string(home ? home : "/tmp") + "/.config") + "/" + (name && *name ? name : "ts2-recomp");
    }
    static std::string einstellungsPfad()
    {
        if (const char *c = std::getenv("PS2XGS_CFG"); c && *c) return c;
        const char *en = std::getenv("PS2XGS_CFG_EN");
        return einstellungsOrdner() + ((en && *en == '1') ? "/settings.ini" : "/einstellungen.ini");
    }
    // ---- 22 Dec 2026, resolution guard (GTX 1050 laptop: 26 pictures/s in the menus at 2x, 12.5 at 3x, 60 at 1x; "Auto" in
    // the launcher picks by the screen height only, so that card got 3x on a 1080p screen). When the graphics card cannot
    // hold 60 at the resolution in use (under 50 pictures a second for 30 s while the game waits for the card), the highest
    // step that should work is written to gpu_limit.txt in the settings folder, with the card's name. From the next start
    // "Auto" (launcher: target resolution auto) uses at most that step; a resolution set by hand is kept and only a hint is
    // shown. A different graphics card starts fresh. TS2_GS_SCALEGUARD=0 = off.
    static std::string limitPfad() { const std::string e = einstellungsPfad(); const size_t k = e.find_last_of("/\\"); return (k == std::string::npos ? std::string(".") : e.substr(0, k)) + "/gpu_limit.txt"; }   // next to the settings file in use
    static std::atomic<int> &scaleNow() { static std::atomic<int> v{1}; return v; }
    static std::string &glName() { static std::string n; return n; }
    static bool scaleGuardOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_SCALEGUARD"); return !(e && *e == '0'); }(); return on; }
    static bool zielAuto()
    {   // the launcher's "target resolution": auto = the player left the choice to the game
        std::ifstream f(einstellungsPfad());
        for (std::string z; std::getline(f, z);)
        {
            while (!z.empty() && (z.back() == '\r' || z.back() == ' ')) z.pop_back();
            if (z.rfind("ziel_aufloesung=", 0) == 0 || z.rfind("target_resolution=", 0) == 0) return z.substr(z.find('=') + 1) == "auto";
        }
        {   // 23 Dec 2026 (code check): the game's menu saves the settings file from its own key list, the launcher's "target
            // resolution" was lost there and "auto" counted as set by hand from then on. The launcher keeps its choice in a file of
            // its own with the step it stood for; it counts as long as nobody chose another step in the game.
            const std::string e = einstellungsPfad(); const size_t k = e.find_last_of("/\\");
            std::ifstream l((k == std::string::npos ? std::string(".") : e.substr(0, k)) + "/launcher_target.txt"); std::string ziel; int stufe = -1;
            for (std::string z; std::getline(l, z);)
            {
                while (!z.empty() && (z.back() == '\r' || z.back() == ' ')) z.pop_back();
                if (z.rfind("ziel_aufloesung=", 0) == 0) ziel = z.substr(16); else if (z.rfind("eigene_aufloesung=", 0) == 0) stufe = std::atoi(z.c_str() + 18);
            }
            if (ziel == "auto" && stufe >= 1 && stufe == einstellung("eigene_aufloesung", "render_scale")) return true;
        }
        // 22 Dec 2026 (code review): a start with no resolution setting at all (no launcher, fresh settings) picks by the
        // monitor height, which is the game's choice too, but counted as "set by hand": the guard only showed a hint.
        const int a = einstellung("aufloesung", "resolution"), e = einstellung("eigene_aufloesung", "render_scale");
        return !(a >= 1 && a <= 8) && !(e >= 1 && e <= 4);
    }
    // 22 Dec 2026 (code review): the limit was kept for ever. A driver update or a game update can change what the card
    // holds, so the limit counts only for the driver and the game version it was measured with (learned again otherwise).
    static const std::string &limitStand()
    {   // filled at the first call: init(), on the renderer's thread (the guard itself runs on the health thread, without GL)
        static const std::string st = [] {
            const GLubyte *v = glGetString ? glGetString(GL_VERSION) : nullptr; const char *g = std::getenv("TS2_VERSION");
            return std::string(v ? reinterpret_cast<const char *>(v) : "?") + " | game " + (g && *g ? g : "?"); }();
        return st;
    }
    static int scaleLimitLesen()
    {
        if (!scaleGuardOn()) return 0;
        std::ifstream f(limitPfad());
        std::string karte, stand; int mx = 0;
        for (std::string z; std::getline(f, z);)
        {
            while (!z.empty() && z.back() == '\r') z.pop_back();
            if (z.rfind("card=", 0) == 0) karte = z.substr(5); else if (z.rfind("max_scale=", 0) == 0) mx = std::atoi(z.c_str() + 10);
            else if (z.rfind("measured_with=", 0) == 0) stand = z.substr(14);
        }
        if (!(mx >= 1 && mx <= 8 && !karte.empty() && karte == glName())) return 0;
        if (stand != limitStand()) { std::fprintf(stderr, "[ts2gs] resolution guard: the saved limit (%dx) was measured with another driver or game version, it is not used and learned again\n", mx); return 0; }
        return std::max(mx, 2);   // (a limit of 1 saved by an earlier version counts as 2)
    }
    // every 10 s from the health thread: pictures a second to the window, milliseconds a second the game waited for read-backs
    static void scaleGuard(double pics, double waitMs)
    {
        const int sc = scaleNow().load();
        static int slow = 0; static bool done = false;
        if (!scaleGuardOn() || done || sc <= 2 || glName().empty()) return;   // 23 Dec 2026: never below 2x, so there is nothing to say at 2x
        if (static const bool test = std::getenv("TS2_GS_SCALEGUARD_TEST") != nullptr; test) { pics = 20.0; waitMs = 500.0; }   // tests: as if the card were too slow
        if (pics < 50.0 && waitMs > 250.0) ++slow; else slow = 0;
        if (slow < 3) return;
        done = true;
        const int neu = std::max(2, sc - (pics < 25.0 ? 2 : 1));
        bool saved = false;
        { std::ofstream o(limitPfad()); o << "card=" << glName() << "\nmax_scale=" << neu << "\nfailed_at=" << sc << "\npictures_per_second=" << int(pics + 0.5) << "\nmeasured_with=" << limitStand() << "\n"; o.flush(); saved = o.good(); }
        const bool au = zielAuto();
        std::fprintf(stderr, "[ts2gs] resolution guard: %.0f pictures a second at %dx for 30 s, the graphics card cannot hold 60 here. Limit %dx %s (gpu_limit.txt). %s\n",
                     pics, sc, neu, saved ? "saved" : "could NOT be saved", au ? "Auto resolution uses it from the next start." : "The resolution is set by hand and stays; the lower step is recommended.");
        if (textFn())
        {
            char b[200];
            if (au) std::snprintf(b, sizeof b, "This graphics card cannot hold 60 at %dx. From the next start the game uses %dx.", sc, neu);
            else std::snprintf(b, sizeof b, "This graphics card cannot hold 60 at %dx. Resolution %dx is recommended (launcher settings).", sc, neu);
            textFn()(11, b);
        }
    }
    // 23 Dec 2026 (code check): a launcher setting the game menu does not know is lost when the menu saves the settings file;
    // the launcher keeps those in launcher_target.txt next to it (see zielAuto). -1 = not there.
    static int launcherWert(const char *key)
    {
        const std::string e = einstellungsPfad(); const size_t k = e.find_last_of("/\\"); const std::string s = std::string(key) + "="; int w = -1;
        std::ifstream l((k == std::string::npos ? std::string(".") : e.substr(0, k)) + "/launcher_target.txt");
        for (std::string z; std::getline(l, z);) if (z.rfind(s, 0) == 0) w = std::atoi(z.c_str() + s.size());
        return w;
    }
    static int einstellung(const char *k1, const char *k2)
    {
        const std::string pfad = einstellungsPfad();
        std::ifstream f(pfad);
        const bool offen = f.is_open();
        int st = -1;
        for (std::string z; std::getline(f, z);)
        {
            const size_t g = z.find('=');
            if (g == std::string::npos) continue;
            std::string k = z.substr(0, g); while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (k == k1 || k == k2) st = std::atoi(z.c_str() + g + 1);
        }
        return offen ? st : -1;
    }

    bool init(const std::string &dir)
    {
        std::string common = readFile(dir + "/gs_common.glsl");
        if (const char *m = std::getenv("TS2_GS_MSAA")) { const int n = std::atoi(m); ssk = n >= 8 ? 9u : n >= 4 ? 5u : 1u; }
        // TS2_GS_SCALE=2: real 2x resolution, four shaded sub-pixels per PS2 pixel (planes 1..4), sample 0 stays exact
        if (const char *e = std::getenv("TS2_GS_SCALE"); e && *e) { if (std::atoi(e) >= 2) { hires = uint32_t(std::min(maxSkala(), std::atoi(e))); ssk = hires * hires + 1u; } }
        else if (int st = skalaAusEinstellungen(); st >= 2)
        {
            if (const GLubyte *r = glGetString ? glGetString(GL_RENDERER) : nullptr) { glName() = reinterpret_cast<const char *>(r); if (const size_t k = glName().find(" ("); k != std::string::npos) glName().resize(k); }   // (the name without the driver details in brackets: a driver update is still the same card)
            if (const int lim = scaleLimitLesen(); lim >= 1 && st > lim)
            {   // resolution guard (see scaleGuard): learned in an earlier session on this graphics card
                if (zielAuto()) { std::fprintf(stderr, "[ts2gs] resolution guard: this graphics card could not hold 60 at a higher step before, auto resolution uses %dx instead of %dx\n", lim, st); st = lim; }
                else std::fprintf(stderr, "[ts2gs] resolution guard: %dx is set by hand and kept (this graphics card held 60 only up to %dx before)\n", st, lim);
            }
            if (st >= 2) { hires = uint32_t(st); ssk = hires * hires + 1u; }
        }
        if (glName().empty()) { if (const GLubyte *r = glGetString ? glGetString(GL_RENDERER) : nullptr) { glName() = reinterpret_cast<const char *>(r); if (const size_t k = glName().find(" ("); k != std::string::npos) glName().resize(k); } }
        (void)limitStand();   // (driver + game version text for the resolution guard, read here on the GL thread)
        scaleNow().store(int(hires));
        if (ssk > 1u) common = "#define SSK " + std::to_string(ssk) + "u\n" + common;
        if (hires > 1u) common = "#define HIRES " + std::to_string(hires) + "\n" + common;
        if (const char *e = std::getenv("TS2_GS_ABLATE"); e && *e && !vk) common = "#define ABLATE " + std::string(e) + "\n" + common;
        // 17 Dec 2026: cooperative sub-pixel shading of 13 Dec (drawTriangleC: the covered sub-pixels of all 256 lanes are shaded
        // by all lanes together, then each lane writes its own pixel) - switchable for the A/B measurement, OpenGL only for now
        if (const char *e = std::getenv("TS2_GS_COMPACT"); e && *e == '1' && hires > 1u && !vk) { common = "#define COMPACT\n" + common; std::fprintf(stderr, "[ts2gs] cooperative sub-pixel shading on\n"); }
        if (const char *e = std::getenv("TS2_GS_ATOMIC24"); e && *e == '1' && !vk) common = "#define GS_ATOMIC24\n" + common;   // research: old atomic 24-bit writes
        if (const char *e = std::getenv("TS2_GS_COARSE_T"); e && *e && !vk) common = "#define COARSE_T " + std::string(e) + "\n" + common;   // research: coarse shading threshold (texels per PS2 pixel)
        // 13 Dec: sub-pixels keep half a texel inside the primitive's texture range (seams at 2x-4x); TS2_GS_UVCLAMP=0 off (tests, OpenGL)
        if (const char *e = std::getenv("TS2_GS_UVCLAMP"); e && *e == '0' && !vk) common = "#define NO_UVCLAMP\n" + common;   // research: switch parts of the sub-pixel work off (OpenGL)
        if (common.empty()) { std::fprintf(stderr, "[ts2gs] shaders not found in %s\n", dir.c_str()); return false; }
        vk = VkDev::get();
        const std::string spv = dir + "/spv/", sk = "_s" + std::to_string(ssk) + (hires > 1u ? "h" : "") + ".spv";
        m_shaderDir = dir;
        // (a shader-preparation child, hwSpecPrepare, needs only the sources of the hardware draw shader: it builds nothing else)
        const bool prepChild = hwSpecPrepareMode() == 2;
        if (!prepChild) raster = vk ? vk->program(spv + "gs_raster" + sk, "gs_raster") : makeProgram(common, readFile(dir + "/gs_raster.comp"), "gs_raster");
        // 17 Dec 2026: hardware rasterization (Vulkan with ordered pixel interlock): the GPU's rasterizer finds the covered PS2
        // pixels, the fragment shader runs the same drawPrim as the tiles. No tile binning on the CPU, no list walking on the GPU.
        // TS2_GS_HWRASTER=1 on (first the A/B phase), anything else = the compute tiles as before.
        // 17 Dec 2026, new own renderer step 1 (OpenGL first): real colour/depth targets, the GPU's rasterizer, depth test and
        // blending for whole passes of plain triangles; GS memory kept in step around them (hw_sync.comp). TS2_GS_HWRT=1 on.
        if (!vk && glCreateTextures && glNamedFramebufferDrawBuffers && glColorMaski && glEnablei)
            if (const char *e = std::getenv("TS2_GS_HWRT"); e && *e == '1')
            {
                // 18 Dec 2026: early-Z is the default (Deck 2x worst fps +28 %, in-game pictures checked); TS2_GS_HWZ=0 = exact double depth per fragment, 1 = float fma
            static const std::string hwz = [] { const char *e = std::getenv("TS2_GS_HWZ"); const char k = e && *e ? *e : '2'; return (k == '1' || k == '2') ? std::string("#define HWZ ") + k + "\n" + (k == '2' && hwZ01() ? "#define HWZ01\n" : "") : std::string(); }();   // 18 Dec: depth mode, see gs_hw_frag.glsl
            if (hwZ01()) glClipControl(0x8CA1 /* LOWER_LEFT */, 0x935F /* ZERO_TO_ONE */);
                static const std::string vary = [] { const char *e = std::getenv("TS2_GS_HWVARY"); return (e && *e == '1') ? std::string("#define HW_VARY\n") : std::string(); }();   // 19 Dec 2026: weights from the rasterizer; off by default (PC -0.6 %%, Deck within noise: no gain for the risk)
                m_hwVsSrc = hwz + vary + readFile(dir + "/gs_hw_vert.glsl");
                m_hwFsHead = common + "\n#define HW_FRAG\n#define HW_FBFETCH\n" + hwz + vary + (hwMulOn() ? "#define HW_MULSH\n" : "") + (hwZcopyOn() ? "" : "#define HW_NOZC\n") + (hwTexOn() ? (hwAnisoOn() ? "#define HW_TEX\n#define HW_ANISO\n" : "#define HW_TEX\n") : "") + (std::getenv("TS2_GS_HWABL") ? "#define HWABL " + std::string(std::getenv("TS2_GS_HWABL")) + "\n" : std::string());
                m_hwFsBody = readFile(dir + "/gs_raster.comp") + "\n" + readFile(dir + "/gs_hw_frag.glsl");
                // 23 Dec 2026: program and shader files have to belong together (a lab run with an old shader folder drew levels without their world)
                if ((hwZ01() && m_hwVsSrc.find("ifdef HWZ01") == std::string::npos) || (hwMulOn() && m_hwFsBody.find("ifdef HW_MULSH") == std::string::npos))
                { std::fprintf(stderr, "[ts2gs] the shader files in gs_shaders are older than the program: please set the game up again\n"); return false; }
                if (!prepChild) hwDraw = makeGfxProgram(m_hwVsSrc, m_hwFsHead + m_hwFsBody, "gs_hw_draw");
                if (hwDraw) { m_hwGen.pr = hwDraw; m_hwGen.ready = true; hwProgLocs(m_hwGen); }
                if (hwDraw && !prepChild && hwFastOn() && hwz.compare(0, 14, "#define HWZ 2\n") == 0 && !hwZcopyOn() && hwTexOn() && hwAnisoOn() && !std::getenv("TS2_GS_HWABL"))
                {   // 22 Dec 2026: the fast draw path's program, built once here at the start
                    const std::string ffs = readFile(dir + "/gs_fast_frag.glsl");
                    // 23 Dec 2026: built twice from the same file. FAST_PLAIN = the ordinary run; without it the two special kinds.
                    // (One program for everything made every pixel of every run pay for the special kinds: GTX 1050, title at 3x, -10 %.)
                    const std::string fvs = hwz + "#define HW_VARY\n#define HW_FAST\n" + readFile(dir + "/gs_hw_vert.glsl");
                    const GLuint fp = ffs.empty() ? 0u : makeGfxProgram(fvs, "#define FAST_PLAIN\n" + ffs, "gs_fast_draw");
                    if (fp) { m_hwFast.p.pr = fp; m_hwFast.p.ready = true; hwProgLocs(m_hwFast.p); m_hwFast.fw = glGetUniformLocation(fp, "u_fw"); }
                    const GLuint fq = fp ? makeGfxProgram(fvs, ffs, "gs_fast_draw_special") : 0u;
                    if (fq) { m_hwFast.ps.pr = fq; m_hwFast.ps.ready = true; hwProgLocs(m_hwFast.ps); m_hwFast.fws = glGetUniformLocation(fq, "u_fw"); }
                    if (fp) std::fprintf(stderr, "[ts2gs] fast draw path: two programs, the ordinary run and the special kinds (own-pixel read, other fail modes): %s\n", fq ? "both built" : "the second one was not built, those runs keep the full shader");
                    std::fprintf(stderr, "[ts2gs] fast draw path (triangles and sprites, small pixel shader): %s\n", fp ? "on" : "off (gs_fast_frag.glsl missing or not built)");
                }
                m_hwSpecWant = false; m_hwSpecWhy = "this graphics driver is not in gs_shaders/hwspec_drivers.txt; TS2_GS_HWSPEC=1 forces them on";
                if (hwSpecOn() && (hwDraw || prepChild))
                {
                    const char *xc = std::getenv("XDG_CACHE_HOME"), *hm = std::getenv("HOME"), *la = std::getenv("LOCALAPPDATA");
                    const std::string cdir = (xc && *xc) ? std::string(xc) + "/ts2-recomp" : (hm && *hm) ? std::string(hm) + "/.cache/ts2-recomp" : (la && *la) ? std::string(la) + "/ts2-recomp" : std::string();
                    GLint formats = 0; if (glGetIntegerv) glGetIntegerv(0x87FE /* NUM_PROGRAM_BINARY_FORMATS */, &formats);
                    if (cdir.empty()) m_hwSpecWhy = "no cache folder";
                    else if (!glProgramBinary || !glGetProgramBinary || formats <= 0) m_hwSpecWhy = "this driver hands out no program binaries";
                    else if (!glWorkerCtx().makeCurrent) m_hwSpecWhy = "no second GL context";
                    else
                    {
                        m_hwSpecFile = cdir + "/hwspec_keys.txt";
                        m_hwSpecDir = cdir + "/shaders/" + hwSpecSet();
                        std::error_code ec; std::filesystem::create_directories(m_hwSpecDir, ec);
                        m_hwSpecWant = true; m_hwSpecWhy = "";
                        if (hwSpecPrepareMode() == 0) hwSpecLoad();
                    }
                }
                if (!m_hwSpecWant) std::fprintf(stderr, "[ts2gs] specialised draw shaders: off (%s)\n", m_hwSpecWhy);
                if (prepChild) return true;   // a prepare child needs the sources and the folder only
                // 17 Dec: anti-aliasing setting = real multisampling of the hardware targets (edges smoothed by the GPU, the
                // pixel shaded once): 4 or 8 samples, when the driver can read/write multisampled images. TS2_GS_HWMSAA=0/4/8.
                {
                    int want = 0;
                    // default off (j4819: 4x with 8 samples 42.8 fps instead of 61, and dotted seams along edges: the depth is written
                    // per pixel, so edge samples fail the depth test). Research only: TS2_GS_HWMSAA=4/8.
                    if (const char *m = std::getenv("TS2_GS_HWMSAA")) want = std::atoi(m) >= 8 ? 8 : std::atoi(m) >= 4 ? 4 : 0;
                    GLint maxImg = 0; if (glGetIntegerv) glGetIntegerv(0x906D /* MAX_IMAGE_SAMPLES */, &maxImg);
                    if (want && (!glTextureStorage2DMultisample || maxImg < want)) { std::fprintf(stderr, "[ts2gs] multisampled targets: %d wanted, driver allows %d images -> off\n", want, int(maxImg)); want = 0; }
                    hwMs = uint32_t(want);
                }
                const std::string msDef = hwMs ? "#define HW_MS\n#define HW_SAMPLES " + std::to_string(hwMs) + "\n" : std::string();
                hwSync = makeProgram(common, msDef + readFile(dir + "/hw_sync.comp"), "hw_sync");
                if (hwColFmt() == 0x8058u) { glDisable(0x0BD0 /* DITHER */); std::fprintf(stderr, "[ts2gs] hardware targets: 8 bits per channel, depth %s\n", hwZ01() ? "0..1 (exact)" : "-1..1"); }
                hwLoad = makeGfxProgram(readFile(dir + "/hw_load.vert"), common + "\n" + msDef + (hwZcopyOn() ? "" : "#define HW_NOZC\n") + readFile(dir + "/hw_load.frag"), "hw_load");
                if (hwLoad) m_hwLoadP = glGetUniformLocation(hwLoad, "P");
                if (hwDraw && hwSync && hwLoad) { glCreateVertexArrays(1, &hwVao); hwRtOn = true; }
                std::fprintf(stderr, "[ts2gs] hardware targets (new renderer, step 1): %s, multisampling %ux\n", hwRtOn ? "on" : "failed, compute path", hwMs);
            }
        if (vk && vk->interlock())
            if (const char *e = std::getenv("TS2_GS_HWRASTER"); e && *e == '1')
            {
                const std::string b = spv + "gs_hw_vk" + sk.substr(0, sk.size() - 4);
                hwRaster = vk->graphicsProgram(b + "_v.spv", b + "_f.spv", "gs_hw_vk");
                std::fprintf(stderr, "[ts2gs] hardware rasterization: %s\n", hwRaster ? "on" : "failed, compute tiles");
            }
        ops = vk ? vk->program(spv + "gs_ops" + sk, "gs_ops") : makeProgram(common, readFile(dir + "/gs_ops.comp"), "gs_ops");
        if (!raster || !ops) return false;
        if (const char *e = std::getenv("TS2_GS_FSR"); e && std::atoi(e) >= 2)
        {
            fsr = vk ? vk->program(spv + "gs_fsr.spv", "gs_fsr") : makeProgram("", readFile(dir + "/gs_fsr.comp"), "gs_fsr");
            if (fsr) { fsrScale = uint32_t(std::min(4, std::atoi(e))); std::fprintf(stderr, "[ts2gs] FSR 1: %ux\n", fsrScale); }
            if (const char *k = std::getenv("TS2_GS_FSR_SHARP")) fsrSharp = float(std::atof(k));
        }
        if (vk)
        {   // same sizes and start contents as the OpenGL buffers below
            const size_t planeB = ssk > 1u ? size_t(ssk - 1u) * (4u << 20) : 16u;
            const size_t sz[17] = {4u << 20, size_t(512) * CLUT_SLOTS * 4, 16, 16, 16, 16, 16, 16, 4u << 20, planeB, planeB, 32768 * 4, 32768 * 4, 16, 16, 16, 16};
            for (int i = 0; i < 17; ++i) bufs[i] = vk->create(sz[i]);
            initRepl();
            if (ssk > 1u) std::fprintf(stderr, "[ts2gs] anti-aliasing: %u samples per pixel\n", ssk);
            return true;
        }
        glCreateBuffers(17, bufs); glNamedBufferStorage(bufs[8], 4u << 20, nullptr, 0); glNamedBufferData(bufs[15], 16, nullptr, GL_DYNAMIC_DRAW); glNamedBufferData(bufs[16], 16, nullptr, GL_DYNAMIC_DRAW);
        initRepl();
        glNamedBufferData(bufs[13], 16, nullptr, GL_DYNAMIC_DRAW); glNamedBufferData(bufs[14], 16, nullptr, GL_DYNAMIC_DRAW);
        const GLsizeiptr planeBytes = ssk > 1u ? GLsizeiptr(ssk - 1u) * (4 << 20) : 16;
        glNamedBufferStorage(bufs[9], planeBytes, nullptr, 0); glNamedBufferStorage(bufs[10], planeBytes, nullptr, 0);
        { std::vector<uint32_t> zb(32768, 0u); glNamedBufferStorage(bufs[11], 32768 * 4, zb.data(), 0); glNamedBufferStorage(bufs[12], 32768 * 4, zb.data(), 0); }
        if (ssk > 1u) std::fprintf(stderr, "[ts2gs] anti-aliasing: %u samples per pixel\n", ssk);
        glNamedBufferStorage(bufs[0], 4u << 20, nullptr, GL_DYNAMIC_STORAGE_BIT);
        std::vector<uint32_t> z(size_t(512) * CLUT_SLOTS, 0); glNamedBufferStorage(bufs[1], z.size() * 4, z.data(), GL_DYNAMIC_STORAGE_BIT);
        for (int i = 2; i < 8; ++i) glNamedBufferData(bufs[i], 16, nullptr, GL_DYNAMIC_DRAW);
        bindAll();
        return true;
    }
    void bindAll() { if (vk) return; for (int i = 0; i < 16; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, bufs[i == 14 ? 16 : i]);   // 21 Dec: OpenGL bindings 0..15 only (Intel limit), the decoded textures (buffer 16) on 14
                     for (int k = 0; k < 2; ++k) if (m_stream[k].curLen) glBindBufferRange(GL_SHADER_STORAGE_BUFFER, GLuint(2 + k), m_stream[k].buf, GLintptr(m_stream[k].curOff), GLsizeiptr(m_stream[k].curLen));
                     boundRef() = this; }
    static GpuGs *&boundRef() { static GpuGs *b = nullptr; return b; }
    void bindMine() { if (boundRef() != this) bindAll(); }   // several renderers in one context (in-between frames)
    // 24 Dec 2026: the CPU copy gets the same memory (recordings start with a full one; their textures were all taken for the same empty one)
    void setVram(const uint8_t *v)
    {
        if (vk) vk->sub(bufs[0], 0, 4u << 20, v); else glNamedBufferSubData(bufs[0], 0, 4u << 20, v);
        auto &sh = m_repl.sh; std::memcpy(sh.mem.data(), v, sh.mem.size()); sh.bump();
        for (uint32_t p = 0; p < 512u; ++p) { sh.gen[p] = sh.counter; sh.drawn[p] = 0; }
        m_dtc.clear(); m_dtcC.clear(); m_dtcUsed = 0; ++m_dtcEpoch;
    }
    void readVram(std::vector<uint8_t> &out) { hwResolvePending(nullptr); out.resize(4u << 20); bRead(0, 0, 4u << 20, out.data()); }

    // 16 Dec (research, missing radar): TS2_GS_RADARSTOP=1 drops every primitive of a frame after the radar rotation
    // triangles (the self-sampling triangles at full alpha), so the shown picture is the frame memory right after the radar
    bool m_radarSeen = false, m_radarStop = false; uint32_t m_radarFbp = 0;
    static bool radarStopOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_RADARSTOP"); return e && *e == '1'; }(); return on; }
    void radarFrameEnd()
    {
        m_radarSeen = false; m_radarStop = false; ++m_shownN;
        // TS2_GS_SHADOWCHECK=n (tests, 24 Dec 2026): every n-th shown picture: is the CPU copy the textures are known by the same as the GPU's memory
        // on every page that counts as plain uploaded data?
        static const long chk = [] { const char *e = std::getenv("TS2_GS_SHADOWCHECK"); return e ? std::atol(e) : 0l; }();
        if (chk <= 0 || m_shownN % chk || !shadowData()) return;
        std::vector<uint8_t> v; flush(); readVram(v); const auto &sh = m_repl.sh; uint32_t clean = 0, bad = 0; uint64_t bytes = 0; std::string seiten;
        for (uint32_t p = 0; p < 512u; ++p) if (!sh.drawn[p])
        {
            ++clean; uint32_t n = 0; for (uint32_t i = 0; i < 8192u; ++i) n += v[p * 8192u + i] != sh.mem[p * 8192u + i];
            if (n) { ++bad; bytes += n; if (seiten.size() < 160u) seiten += " " + std::to_string(p) + ":" + std::to_string(n) + "/gen" + std::to_string(sh.counter - sh.gen[p]); }
        }
        std::fprintf(stderr, "[shadowcheck] picture %ld: %u clean pages, %u with other bytes than the GPU (%llu bytes)%s\n", m_shownN, clean, bad, (unsigned long long)bytes, seiten.c_str());
    }
    // TS2GS_ORDERLOG=<shown frame number>: every primitive of that frame in drawing order (finds where the radar goes)
    long m_shownN = 0;
    // ---- draws ----
    // run (22 Dec 2026, draw-state runs): 0 = a batch from somewhere else (in-between frames, replays): nothing is known about
    // its state; 1 = the next batch of the game's stream; 2 = the same, and its draw state is byte for byte the state of
    // the stream's batch before it. m_runEq: the stream batch handed in last had exactly the state in m_cacheState, and
    // nothing else was handed in since. Only then a batch marked 2 takes the cached state without the 300-byte compare.
    bool m_runEq = false, m_runSame = false, m_runStream = false; uint64_t runSkips = 0, runWrong = 0;
    void submit(const GSPrimitiveBatch &b, int run = 0)
    {
        TCat tcat_(this, 0);
        m_runSame = run == 2 && m_runEq; m_runStream = run != 0; m_runEq = false;
        if (m_radarStop)
        {   // the next frame starts when the game draws into the other frame buffer (the present calls do not run when PCSX2 shows the picture)
            if (uint32_t(b.state.context.frame.fbp) != m_radarFbp) { m_radarStop = false; m_radarSeen = false; }
            else return;
        }
        {   // TS2GS_ORDERLOG=K: at the K-th radar rotation triangle, the 800 primitives before it and 300 after, in order
            static const long ol = [] { const char *e = std::getenv("TS2GS_ORDERLOG"); return e ? std::atol(e) : -1L; }();
            if (ol >= 0)
            {
                static std::vector<std::string> ring; static size_t pos = 0; static long rot = 0; static int after = -1;
                const auto &q = b.state; const auto &k = q.context; const GSVertex &a0 = b.vertices[0];
                char line[400];
                std::snprintf(line, sizeof line, "[order] type %u tme %u fst %u abe %u ctxt %u fbp %u fbmsk %08x tbp %u psm %u alpha %02x test %05x sc %d-%d %d-%d ofs %d,%d v0 %.1f,%.1f a %02x rgb %02x%02x%02x uv %.1f,%.1f",
                    unsigned(q.prim.type), unsigned(q.prim.tme), unsigned(q.prim.fst), unsigned(q.prim.abe), unsigned(q.prim.ctxt), unsigned(k.frame.fbp), unsigned(k.frame.fbmsk),
                    unsigned(k.tex0.tbp0), unsigned(k.tex0.psm), unsigned(k.alpha & 0xFF), unsigned(k.test & 0xFFFFF), k.scissor.x0, k.scissor.x1, k.scissor.y0, k.scissor.y1,
                    k.xyoffset.ofx >> 4, k.xyoffset.ofy >> 4, a0.x, a0.y, unsigned(a0.a), unsigned(a0.r), unsigned(a0.g), unsigned(a0.b), a0.u / 16.0f, a0.v / 16.0f);
                if (after > 0)
                {   // after the trigger: everything that touches the radar window or reads a frame buffer
                    const bool rd = q.prim.tme && (k.tex0.psm == 0u || k.tex0.psm == 1u) && (uint32_t(k.tex0.tbp0) % 32u) == 0u && uint32_t(k.tex0.tbp0) <= 3584u + 32u * 70u;
                    if (rd || k.scissor.x0 == 128 || k.scissor.y1 == 181) { std::fprintf(stderr, "%s\n", line); --after; }
                }
                else if (after < 0)
                {
                    if (ring.size() < 300) ring.emplace_back(line); else { ring[pos] = line; pos = (pos + 1) % 300; }
                    const bool rotTri = (q.prim.type == 1u || q.prim.type == 2u) && k.scissor.x0 == 128;
                    if (rotTri && ++rot == ol)
                    {
                        for (size_t i = 0; i < ring.size(); ++i) std::fprintf(stderr, "%s\n", ring[(pos + i) % ring.size()].c_str());
                        std::fprintf(stderr, "[order] ===== radar line %ld above =====\n", rot); after = 2500;
                    }
                }
            }
        }
        // 16 Dec 2026 (profiler: two clock reads per primitive were ~17 % of the GL thread): only with TS2_GS_STATS
        struct T { double *acc; std::chrono::steady_clock::time_point t; T(double *a) : acc(a) { if (acc) t = std::chrono::steady_clock::now(); } ~T() { if (acc) *acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); } } timer{tcatOn() ? &cpuSubmitMs : nullptr};
        const GSDrawState &st = b.state;
        const auto &ctx = st.context;
        const int ofx = ctx.xyoffset.ofx >> 4, ofy = ctx.xyoffset.ofy >> 4;
        std::array<uint32_t, PS> rec{};
        auto bbox = [&](int x0, int y0, int x1, int y1) { rec[2] = uint32_t(x0); rec[3] = uint32_t(y0); rec[4] = uint32_t(x1); rec[5] = uint32_t(y1); };
        auto rgba = [](const GSVertex &v) { return uint32_t(v.r) | (uint32_t(v.g) << 8) | (uint32_t(v.b) << 16) | (uint32_t(v.a) << 24); };
        auto putD = [&](uint32_t i, double d) { uint64_t u; std::memcpy(&u, &d, 8); rec[i] = uint32_t(u); rec[i + 1] = uint32_t(u >> 32); };
        switch (st.prim.type)
        {
        case GS_PRIM_TRIANGLE: case GS_PRIM_TRISTRIP: case GS_PRIM_TRIFAN:
        {
            const GSVertex &v0 = b.vertices[0], &v1 = b.vertices[1], &v2 = b.vertices[2];
            const float fx0 = v0.x - float(ofx), fy0 = v0.y - float(ofy), fx1 = v1.x - float(ofx), fy1 = v1.y - float(ofy);
            const float fx2 = v2.x - float(ofx), fy2 = v2.y - float(ofy);
            int minX = int(std::floor(std::min({fx0, fx1, fx2}))), maxX = int(std::ceil(std::max({fx0, fx1, fx2})));
            int minY = int(std::floor(std::min({fy0, fy1, fy2}))), maxY = int(std::ceil(std::max({fy0, fy1, fy2})));
            minX = clampInt(minX, ctx.scissor.x0, ctx.scissor.x1); maxX = clampInt(maxX, ctx.scissor.x0, ctx.scissor.x1);
            minY = clampInt(minY, ctx.scissor.y0, ctx.scissor.y1); maxY = clampInt(maxY, ctx.scissor.y0, ctx.scissor.y1);
            const float denom = (fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2);
            if (std::fabs(denom) < 0.001f) return;
            {   // 18 Dec 2026 (research #61, black wedges in the 16:9 sky): STQ triangles whose corners have Q of different sign or
                // Q <= 0 (a corner behind the camera, not clipped by the game). TS2GS_QLOG=n logs n of them with corners;
                // the count of all such triangles is printed every 600 pictures.
                static long qLeft = [] { const char *e = std::getenv("TS2GS_QLOG"); return e ? std::atol(e) : -1L; }();
                if (qLeft >= 0)
                {   // GS coordinates are 12.4 in 16 bits: a corner the game projected far outside wraps around to the other side.
                    // Triangles spanning more than half of the 4096 range are counted (and the first ones logged) as "wrapped".
                    static uint64_t wAll = 0, wBad = 0; static long wLeft = 30, wShown = 0; ++wAll;
                    const float xs = std::max({v0.x, v1.x, v2.x}) - std::min({v0.x, v1.x, v2.x}), ys = std::max({v0.y, v1.y, v2.y}) - std::min({v0.y, v1.y, v2.y});
                    if (xs > 2048.f || ys > 2048.f)
                    {
                        ++wBad;
                        if (wLeft > 0) { --wLeft; std::fprintf(stderr, "[wrap] n %ld fst %u tme %u tbp %u psm %u fbp %u raw %.1f,%.1f %.1f,%.1f %.1f,%.1f ofs %d,%d box %d,%d-%d,%d rgba %08x\n",
                            presentCount(), unsigned(st.prim.fst), unsigned(st.prim.tme), unsigned(ctx.tex0.tbp0), unsigned(ctx.tex0.psm), unsigned(ctx.frame.fbp), v0.x, v0.y, v1.x, v1.y, v2.x, v2.y, ofx, ofy, minX, minY, maxX, maxY, rgba(v0)); }
                    }
                    if (presentCount() - wShown >= 600) { wShown = presentCount(); std::fprintf(stderr, "[wrap] picture %ld: triangles %llu, spanning more than half the GS range: %llu\n", presentCount(), (unsigned long long)wAll, (unsigned long long)wBad); }
                }
                if (qLeft >= 0 && st.prim.tme && !st.prim.fst)
                {
                    static uint64_t qBad = 0, qAll = 0; static long qShown = 0; ++qAll;
                    const bool bad = !(v0.q > 0.f && v1.q > 0.f && v2.q > 0.f);
                    if (bad)
                    {
                        ++qBad;
                        if (qLeft > 0) { --qLeft; std::fprintf(stderr, "[qlog] n %ld fbp %u tbp %u psm %u box %d,%d-%d,%d | %.1f,%.1f q %.4g s %.4g t %.4g | %.1f,%.1f q %.4g s %.4g t %.4g | %.1f,%.1f q %.4g s %.4g t %.4g | rgba %08x z %.0f\n",
                            presentCount(), unsigned(ctx.frame.fbp), unsigned(ctx.tex0.tbp0), unsigned(ctx.tex0.psm), minX, minY, maxX, maxY, fx0, fy0, v0.q, v0.s, v0.t, fx1, fy1, v1.q, v1.s, v1.t, fx2, fy2, v2.q, v2.s, v2.t, rgba(v0), v0.z); }
                    }
                    if (presentCount() - qShown >= 600) { qShown = presentCount(); std::fprintf(stderr, "[qlog] picture %ld: STQ triangles %llu, with a corner Q <= 0: %llu\n", presentCount(), (unsigned long long)qAll, (unsigned long long)qBad); }
                }
            }
            const float winding = denom < 0.0f ? -1.0f : 1.0f, inv = 1.0f / std::fabs(denom);
            rec[0] = 0; bbox(minX, minY, maxX, maxY);
            const float f[8] = {fx0, fy0, fx1, fy1, fx2, fy2, winding, inv};
            for (int i = 0; i < 8; ++i) rec[6 + i] = fbits(f[i]);
            putD(14, v0.z); putD(16, v1.z); putD(18, v2.z);
            rec[20] = rgba(v0); rec[21] = rgba(v1); rec[22] = rgba(v2);
            rec[23] = uint32_t(v0.fog) | (uint32_t(v1.fog) << 8) | (uint32_t(v2.fog) << 16);
            const GSVertex *vs[3] = {&v0, &v1, &v2};
            for (int i = 0; i < 3; ++i) { rec[24 + i * 3] = fbits(vs[i]->s); rec[25 + i * 3] = fbits(vs[i]->t); rec[26 + i * 3] = fbits(vs[i]->q); rec[33 + i] = uint32_t(vs[i]->u) | (uint32_t(vs[i]->v) << 16); }
            if (st.prim.tme && uint32_t(ctx.tex0.tbp0) == (uint32_t(ctx.frame.fbp) << 5))
            {   // 16 Dec (research, fir 'film'): textured triangles that sample the frame they draw into. TS2GS_SELFTRI=n logs
                // their corners (xy, uv, stq), TS2_GS_SELFTRI_SKIP=1 leaves them out
                static int left = [] { const char *e = std::getenv("TS2GS_SELFTRI"); return e ? std::atoi(e) : 0; }();
                // 16 Dec 2026: the full-screen strips TS2 blends over the frame every frame (ALPHA 0x44, about 40 %) read
                // exactly the pixel they draw (UV = XY after ps2xVersatzFix): blending a pixel with itself changes nothing,
                // it only cost a full-screen pass at 4x. Exact 1:1 strips are left out. TS2_GS_SELFTRI_SKIP=0 = draw them.
                static const bool skipEnv = [] { const char *e = std::getenv("TS2_GS_SELFTRI_SKIP"); return !(e && *e == '0'); }();
                // only untinted copies (vertex colour 0x7f/0x80 = texture unchanged): TS2 also uses 1:1 strips with a tint
                // (e.g. 0x203f10) as a colour grade, those must stay
                auto neutral = [](const GSVertex &v) { return v.r >= 0x7Fu && v.r <= 0x80u && v.g >= 0x7Fu && v.g <= 0x80u && v.b >= 0x7Fu && v.b <= 0x80u; };
                bool skip = skipEnv && st.prim.fst && st.prim.abe && (uint32_t(ctx.alpha) & 0xFFu) == 0x44u && neutral(v0) && neutral(v1) && neutral(v2);
                if (skip)
                {
                    const GSVertex *cv[3] = {&v0, &v1, &v2}; const float cx[3] = {fx0, fx1, fx2}, cy[3] = {fy0, fy1, fy2};
                    for (int i = 0; i < 3 && skip; ++i)
                        if (std::fabs(float(cv[i]->u) / 16.0f - cx[i]) > 0.01f || std::fabs(float(cv[i]->v) / 16.0f - cy[i]) > 0.01f) skip = false;
                }
                if (left > 0) { --left; std::fprintf(stderr, "[selftri] fst %u a %02x | %.2f,%.2f uv %.2f,%.2f stq %.4f,%.4f,%.4f | %.2f,%.2f uv %.2f,%.2f stq %.4f,%.4f,%.4f | %.2f,%.2f uv %.2f,%.2f stq %.4f,%.4f,%.4f\n",
                    unsigned(st.prim.fst), unsigned(v0.a), fx0, fy0, v0.u / 16.0f, v0.v / 16.0f, v0.s, v0.t, v0.q, fx1, fy1, v1.u / 16.0f, v1.v / 16.0f, v1.s, v1.t, v1.q, fx2, fy2, v2.u / 16.0f, v2.v / 16.0f, v2.s, v2.t, v2.q); }
                if (skip) return;
                if (radarStopOn() && v0.a >= 0x7Fu && ctx.frame.fbmsk == 0u) m_radarSeen = true;
            }
            else if (m_radarSeen) { m_radarStop = true; m_radarFbp = uint32_t(ctx.frame.fbp); return; }
            add(st, rec);
            return;
        }
        case GS_PRIM_SPRITE:
        {
            const GSVertex &v0 = b.vertices[0], &v1 = b.vertices[1];
            int x0 = int(v0.x) - ofx, y0 = int(v0.y) - ofy, x1 = int(v1.x) - ofx, y1 = int(v1.y) - ofy;
            if (x0 > x1) std::swap(x0, x1);
            if (y0 > y1) std::swap(y0, y1);
            const int spanX = std::max(1, x1 - x0), spanY = std::max(1, y1 - y0);
            const int ux1 = x0 + spanX - 1, uy1 = y0 + spanY - 1;
            if (ux1 < ctx.scissor.x0 || x0 > ctx.scissor.x1 || uy1 < ctx.scissor.y0 || y0 > ctx.scissor.y1) return;
            rec[0] = 1;
            bbox(clampInt(x0, ctx.scissor.x0, ctx.scissor.x1), clampInt(y0, ctx.scissor.y0, ctx.scissor.y1),
                 clampInt(ux1, ctx.scissor.x0, ctx.scissor.x1), clampInt(uy1, ctx.scissor.y0, ctx.scissor.y1));
            rec[21] = rgba(v1); rec[23] = uint32_t(v1.fog) << 8; rec[44] = uint32_t(v1.z);
            float u0f = 0, v0f = 0, u1f = 0, v1f = 0;
            if (st.prim.tme)
            {
                if (st.prim.fst) { u0f = float(v0.u >> 4); v0f = float(v0.v >> 4); u1f = float(v1.u >> 4); v1f = float(v1.v >> 4); }
                else
                {
                    const float q0 = fabsQ(v0.q), q1 = fabsQ(v1.q);
                    u0f = (v0.s / q0) * float(st.textureWidth); v0f = (v0.t / q0) * float(st.textureHeight);
                    u1f = (v1.s / q1) * float(st.textureWidth); v1f = (v1.t / q1) * float(st.textureHeight);
                }
            }
            rec[36] = uint32_t(x0); rec[37] = uint32_t(y0);
            rec[38] = fbits(std::max(1.0f, float(spanX))); rec[39] = fbits(std::max(1.0f, float(spanY)));
            rec[40] = fbits(u0f); rec[41] = fbits(v0f); rec[42] = fbits(u1f); rec[43] = fbits(v1f);
            if (st.prim.tme && uint32_t(ctx.tex0.tbp0) == (uint32_t(ctx.frame.fbp) << 5))
            {   // 16 Dec (user: doubled railings/roof edges, offset vertically): sprites that sample the frame they draw into.
                // TS2GS_SELFSPR=n logs box, uv (raw 1/16 and texel), alpha; TS2_GS_SELFSPR_SKIP=1 leaves them out
                static int left = [] { const char *e = std::getenv("TS2GS_SELFSPR"); return e ? std::atoi(e) : 0; }();
                // 16 Dec 2026 (user for days: "doubled picture / film"; his crop: railings and roof edges doubled vertically):
                // every frame TS2 draws the finished frame onto itself as one sprite at XY (0,1)-(511,448) with UV (0.5,0.5)-
                // (511.5,447.5), ALPHA 0x44 at about 50 %. Sampled the PS2 way (pixel corner) this reads the line above: a
                // one-line deflicker blur for the TV. PCSX2 samples at pixel centres, reads the pixel itself and the sprite
                // changes nothing. Our renderer samples like the PS2, so at 4x the frame got a second copy 4 lines lower
                // at half strength = the double image. Same-frame test: tree detail bands 46 % -> 103 % of PCSX2,
                // railings single. A near 1:1 self copy blended (Cs-Cd)*As+Cd is left out (what PCSX2 shows).
                // TS2_GS_SELFSPR_SKIP=0 = draw it as the PS2 does.
                static const bool skipEnv = [] { const char *e = std::getenv("TS2_GS_SELFSPR_SKIP"); return !(e && *e == '0'); }();
                const float dxu = std::fabs(u0f - (v0.x - float(ofx))), dyv = std::fabs(v0f - (v0.y - float(ofy)));
                const bool neutral = v1.r >= 0x7Fu && v1.r <= 0x80u && v1.g >= 0x7Fu && v1.g <= 0x80u && v1.b >= 0x7Fu && v1.b <= 0x80u;
                const bool skip = skipEnv && neutral && st.prim.abe && (uint32_t(ctx.alpha) & 0xFFu) == 0x44u && dxu <= 1.0f && dyv <= 1.0f &&
                                  std::fabs((u1f - u0f) - (v1.x - v0.x)) <= 1.0f && std::fabs((v1f - v0f) - (v1.y - v0.y)) <= 1.0f;
                if (left > 0) { --left; std::fprintf(stderr, "[selfspr] fst %u a %02x abe %u | xy %.3f,%.3f - %.3f,%.3f | uv16 %u,%u - %u,%u | uv %.3f,%.3f - %.3f,%.3f | clamp %llx\n",
                    unsigned(st.prim.fst), unsigned(v1.a), unsigned(st.prim.abe), v0.x - float(ofx), v0.y - float(ofy), v1.x - float(ofx), v1.y - float(ofy),
                    unsigned(v0.u), unsigned(v0.v), unsigned(v1.u), unsigned(v1.v), u0f, v0f, u1f, v1f, (unsigned long long)ctx.clamp); }
                if (skip) return;
            }
            add(st, rec);
            return;
        }
        case GS_PRIM_POINT:
        {
            const GSVertex &v = b.vertices[0];
            pixel(st, int(v.x) - ofx, int(v.y) - ofy, uint32_t(v.z), rgba(v), v.fog);
            return;
        }
        case GS_PRIM_LINE: case GS_PRIM_LINESTRIP:
        {
            const GSVertex &v0 = b.vertices[0], &v1 = b.vertices[1];
            int x0 = int(v0.x) - ofx, y0 = int(v0.y) - ofy;
            static int lineLog = [] { const char *e = std::getenv("TS2GS_LINELOG"); return e ? std::atoi(e) : 0; }();
            static const int lineY = [] { const char *e = std::getenv("TS2GS_LINELOG_Y"); return e ? std::atoi(e) : -100000; }();
            static const int lineYmax = [] { const char *e = std::getenv("TS2GS_LINELOG_YMAX"); return e ? std::atoi(e) : 100000; }();
            static const int lineSx = [] { const char *e = std::getenv("TS2GS_LINELOG_SX"); return e ? std::atoi(e) : -1; }();
            if (lineLog > 0 && !(std::fabs(v1.x - v0.x) >= 500.0f && v1.y == v0.y) && (int(v0.y) - ofy) >= lineY && (int(v0.y) - ofy) <= lineYmax && (lineSx < 0 || ctx.scissor.x0 == lineSx)) { --lineLog; std::fprintf(stderr, "[line] %.2f,%.2f -> %.2f,%.2f ofs %d,%d z %.0f rgba %02x%02x%02x%02x iip %u tme %u abe %u aa1 %u fbp %u fbw %u fpsm %u test %08x zbuf zbp %u zmsk %u scissor %d-%d %d-%d fbmsk %08x ctxt %u type %u\n",
                v0.x, v0.y, v1.x, v1.y, ofx, ofy, v0.z, v1.r, v1.g, v1.b, v1.a, unsigned(st.prim.iip), unsigned(st.prim.tme), unsigned(st.prim.abe), unsigned(st.prim.aa1), unsigned(ctx.frame.fbp), unsigned(ctx.frame.fbw), unsigned(ctx.frame.psm),
                unsigned(ctx.test), unsigned(ctx.zbuf.zbp), unsigned(ctx.zbuf.zmask), ctx.scissor.x0, ctx.scissor.x1, ctx.scissor.y0, ctx.scissor.y1, unsigned(ctx.frame.fbmsk), unsigned(st.prim.ctxt), unsigned(st.prim.type)); }
            const int x1 = int(v1.x) - ofx, y1 = int(v1.y) - ofy;
            if (hwRtOn && std::max(std::abs(x1 - x0), std::abs(y1 - y0)) <= 2047)
            {   // 17 Dec 2026 (new renderer): the whole line as one primitive (kind 3, gs_raster.comp lineT): the hardware path
                // draws it as a band at full resolution (smooth instead of PS2-pixel steps), the compute path the same pixels
                std::array<uint32_t, PS> rec{};
                rec[0] = 3; rec[2] = uint32_t(std::max(0, std::min(x0, x1))); rec[3] = uint32_t(std::max(0, std::min(y0, y1)));
                rec[4] = uint32_t(std::min(2047, std::max(x0, x1))); rec[5] = uint32_t(std::min(2047, std::max(y0, y1)));
                if (int(rec[4]) < int(rec[2]) || int(rec[5]) < int(rec[3]) || std::max(x0, x1) < 0 || std::max(y0, y1) < 0) return;
                rec[6] = fbits(float(x0)); rec[7] = fbits(float(y0)); rec[8] = fbits(float(x1)); rec[9] = fbits(float(y1));
                rec[20] = rgba(v0); rec[21] = rgba(v1); rec[23] = uint32_t(v0.fog) | (uint32_t(v1.fog) << 8);
                rec[44] = uint32_t(std::clamp(double(v0.z), 0.0, 4294967295.0)); rec[45] = uint32_t(std::clamp(double(v1.z), 0.0, 4294967295.0));
                add(st, rec);
                return;
            }
            const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
            int err = dx + dy, total = std::max(std::abs(x1 - x0), std::abs(y1 - y0)), step = 0;
            if (total == 0) total = 1;
            for (;;)
            {
                const float t = float(step) / float(total);
                uint8_t r, g, bb, a;
                if (st.prim.iip)
                {
                    r = clampU8(int(v0.r + (v1.r - v0.r) * t)); g = clampU8(int(v0.g + (v1.g - v0.g) * t));
                    bb = clampU8(int(v0.b + (v1.b - v0.b) * t)); a = clampU8(int(v0.a + (v1.a - v0.a) * t));
                }
                else { r = v1.r; g = v1.g; bb = v1.b; a = v1.a; }
                const double z = v0.z + (v1.z - v0.z) * t;
                const uint8_t fog = clampU8(int(v0.fog + (v1.fog - v0.fog) * t));
                pixel(st, x0, y0, uint32_t(z), uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(bb) << 16) | (uint32_t(a) << 24), fog);
                if (x0 == x1 && y0 == y1) break;
                const int e2 = 2 * err;
                if (e2 >= dy) { err += dy; x0 += sx; }
                if (e2 <= dx) { err += dx; y0 += sy; }
                ++step;
            }
            return;
        }
        default: return;
        }
    }

    void collectQueries()
    {
        if (vk) { vk->collect(gpuRasterMs, gpuFeedbackMs); return; }
        for (size_t i = 0; i < qUsed; ++i) { GLuint64 ns = 0; glGetQueryObjectui64v(queries[i], GL_QUERY_RESULT, &ns); if (qFeedback[i] == 2u) { gpuOpsMs += double(ns) / 1e6; continue; } if (qFeedback[i] == 3u) { gpuHwSyncMs += double(ns) / 1e6; continue; } if (qFeedback[i] == 4u) { gpuHwDrawMs += double(ns) / 1e6; if (drawProf() && i < qMeta.size()) { auto &a = drawBy[qMeta[i].key]; a[0] += double(ns) / 1e6; a[1] += qMeta[i].prims; a[2] += qMeta[i].area / 1e6; a[3] += 1; } continue; } if (qFeedback[i] >= 5u && qFeedback[i] <= 7u) { gpuHwMiscMs[qFeedback[i] - 5u] += double(ns) / 1e6; continue; } gpuRasterMs += double(ns) / 1e6; if (qFeedback[i]) gpuFeedbackMs += double(ns) / 1e6; }
        qUsed = 0;
        for (auto &pq : tsPend) { GLuint64 a = 0, b = 0; glGetQueryObjectui64v(pq.first, GL_QUERY_RESULT, &a); glGetQueryObjectui64v(pq.second, GL_QUERY_RESULT, &b); if (b > a) gpuPresMs += double(b - a) / 1e6; tsFree.push_back(pq.first); tsFree.push_back(pq.second); }
        tsPend.clear();
    }
    void flush()
    {
        TCat tcat_(this, 1);
        if (m_repl.enabled) repl::Manager::get().poll();
        {   // texture filter of the menu (PCSX2's setting: 0 nearest, 1 bilinear forced, 2 as the PS2, 3 forced except sprites)
            const auto now = std::chrono::steady_clock::now();
            if (now - m_filterPoll > std::chrono::milliseconds(500))
            {
                m_filterPoll = now;
                const char *e = std::getenv("TS2_GS_TEXFILTER");
                int f = e ? std::atoi(e) : 2;
                if (!e && repl::Manager::optFn()) f = repl::Manager::optFn()(70, 2);
                if (f != int(m_texFilter)) { m_texFilter = uint32_t(std::clamp(f, 0, 3)); m_cacheValid = false; }
            }
        }
        // someone wants GS memory as it is: pending hardware targets first. 17 Dec evening (direct display path): not here any
        // more, every real reader of GS memory (op() for memory operations and downloads, readVram, the display fallback, the
        // snapshot, copyStateFrom, compute passes) writes back itself; this one made every flush a full write-back.
        if (m_prims.empty()) { if (!hwDirectOn()) hwResolvePending(nullptr); return; }
        bool hwWhole = hwRtOn && !m_passHasFeedback && !m_primHw.empty() && m_hwGl.size() == m_states.size() / SS;
        if (hwRtOn)
        {   // 17 Dec: why a pass stays on the compute path (counted per pass and per primitive, printed with [hwrt])
            const uint64_t np = m_prims.size() / PS;
            int why = -1;
            if (m_passHasFeedback) why = 0; else if (m_primHw.empty() || m_hwGl.size() != m_states.size() / SS) why = 1;
            else for (uint8_t w : m_primHw) if (w) { why = 2; break; }
            if (why >= 0) { ++hwRej[why]; hwRejP[why] += np; } else m_hwLastWhy = -1;
            m_hwLastWhy = why; m_hwLastNp = np;
        }
        if (hwWhole) for (uint8_t w : m_primHw) if (w) { hwWhole = false; break; }
        // 17 Dec (j4829: 423 passes with 2.9 million primitives went to the compute path because of ONE primitive each):
        // a pass with a few such primitives is split: hardware runs, the odd primitive on the compute path in between
        bool hwSplit = false; m_hwCul.clear();
        if (hwRtOn && !hwWhole && !m_passHasFeedback && !m_primHw.empty() && m_hwGl.size() == m_states.size() / SS && hwSplitOn())
        {
            m_hwCulRb.clear();
            for (uint32_t k = 0; k < m_primHw.size(); ++k) if (m_primHw[k]) { m_hwCul.push_back(k); if (size_t(k) * 4u + 3u < m_primRb.size()) m_hwCulRb.insert(m_hwCulRb.end(), &m_primRb[size_t(k) * 4u], &m_primRb[size_t(k) * 4u] + 4); else m_hwCulRb.insert(m_hwCulRb.end(), {-1, -1, -1, -1}); if (m_hwCul.size() > 16u) break; }
            hwSplit = !m_hwCul.empty() && m_hwCul.size() <= 16u && m_primHw.size() >= 8u * m_hwCul.size();
            // 18 Dec 2026 evening (1x: garbage blocks at the radar, ammo digits, health arc and the right picture edge; j4948: gone with
            // split passes off or with the alpha-fail hardware draw off): a split pass whose states use the alpha-fail draw goes to
            // the compute path whole. TS2_GS_HWSPLITAF=0 = split them as before.
            static const bool splitAf = [] { const char *e = std::getenv("TS2_GS_HWSPLITAF"); return !(e && *e == '0'); }();
            if (hwSplit && splitAf) for (const HwGl &g : m_hwGl) if (g.afail) { hwSplit = false; ++hwSplitAfOff; break; }
            if (hwSplit) for (uint32_t k : m_hwCul) ++m_culWhy[m_primHw[k] < HW_N ? m_primHw[k] : 0];
        }
        m_passRb.swap(m_primRb); m_primRb.clear();
        if (!hwPassOn()) m_primHw.clear();
        if (hwPassOn())
        {   // TS2GS_HWPASS=1: how many passes (and their primitives) the hardware path could draw whole; reasons for the rest
            bool all = true; for (uint8_t w : m_primHw) { if (w) { all = false; ++m_hwWhyN[w]; } else ++m_hwWhyN[0]; }
            const int k = all ? 1 : 0; ++m_hwPass[k]; m_hwPrim[k] += m_primHw.size(); m_primHw.clear();
            static long lastShown = 0;
            if (presentCount() - lastShown >= 600)
            {
                lastShown = presentCount();
                const double P = double(m_hwPass[0] + m_hwPass[1]), Q = double(m_hwPrim[0] + m_hwPrim[1]); uint64_t T = 0; for (auto v : m_hwWhyN) T += v;
                std::fprintf(stderr, "[hwpass] picture %ld: passes whole in hardware %.1f %% (%llu of %.0f), primitives in those %.1f %%, primitives hardware-able %.1f %%\n",
                             presentCount(), 100.0 * m_hwPass[1] / std::max(1.0, P), (unsigned long long)m_hwPass[1], P, 100.0 * m_hwPrim[1] / std::max(1.0, Q), 100.0 * m_hwWhyN[0] / std::max<double>(1.0, double(T)));
                for (int i = 1; i < HW_N; ++i) if (m_hwWhyN[i]) std::fprintf(stderr, "[hwpass]    not hardware: %-22s %.2f %% of primitives\n", hwWhyName(i), 100.0 * m_hwWhyN[i] / std::max<double>(1.0, double(T)));
            }
        }
        const auto tf = std::chrono::steady_clock::now();
        struct T { double &acc; std::chrono::steady_clock::time_point t; ~T() { acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); } } timer{cpuFlushMs, tf};
        if (!((hwWhole || hwSplit) && hwFlushPass(hwSplit ? &m_hwCul : nullptr))) hwResolvePending(nullptr);   // compute pass: it reads/writes GS memory itself
        else
        {   // drawn by the hardware path: same bookkeeping as a compute pass
            ++passes; ++hwPasses; hwPrimsDrawn += m_prims.size() / PS; if (hwSplit) { ++hwSplitPasses; hwSplitPrims += m_hwCul.size(); }
            for (uint32_t k : m_tileOrder) m_tileCnt[(k >> 16) * 128u + (k & 0xFFFFu)] = 0u;
            m_primRect.clear();
            // 24 Dec 2026 (recorded in story level 5: the black body of the scanner missing for one picture; the weapon that "disappears depending on
            // where it is held"): a full-screen effect one pixel wider than the frame buffer reaches into the next memory page, and behind the
            // second frame buffer that is the first page of the depth buffer. The graphics card cuts that pixel off, nothing was written there, but
            // the page was noted as written, the depth on the card counted as out of date and the depth of an OLDER picture was loaded over it.
            // A pass that ran on the card alone has written its target and its depth buffer, nothing else.
            if (m_hwLast && !hwSplit)
            {
                const HwRt &t = *m_hwLast; const Range own[2] = {pageRange(t.psm, t.fbp << 5, t.fbw, t.W - 1u, t.H - 1u), pageRange(t.zpsm, t.zbp << 5, t.fbw, t.W - 1u, t.H - 1u)};
                for (const Range &wr : m_writes) for (const Range &o : own) { Range c = wr; c.lo = std::max(wr.lo, o.lo); c.hi = std::min(wr.hi, o.hi); if (c.lo < c.hi) markWritten(c); }
            }
            else for (const Range &wr : m_writes) markWritten(wr);
            if (m_hwLast) { m_hwLast->gen = m_pgCounter; if (m_hwLast->z && m_hwGlZ) m_hwLast->z->gen = m_pgCounter; }   // the target (and its depth, if this pass used it) and GS memory are in step again
            m_prims.clear(); m_states.clear(); m_stateIdx.clear(); m_tileOrder.clear(); m_writes.clear(); m_reads.clear(); m_cacheValid = false; m_passHasFeedback = false; m_fbB.on = false;
            m_hwGl.clear();
            static long shown = 0; if (presentCount() - shown >= 600) { shown = presentCount(); std::fprintf(stderr, "[hwrt] passes in hardware %llu, primitives %llu, uploads %llu (colour %llu, depth %llu), resolves %llu (memory ops: all %llu, targeted %llu, sample 0 only %llu), direct display reads %llu (missed %llu), GPU ms draw %.0f sync %.0f odd %.0f zfill %.0f tex %.0f present %.0f, GPU textures %llu (runs with one %llu)\n", (unsigned long long)hwPasses, (unsigned long long)hwPrimsDrawn, (unsigned long long)hwUploads, (unsigned long long)hwColUploads, (unsigned long long)hwZUploads, (unsigned long long)hwResolves, (unsigned long long)hwOpResolveAll, (unsigned long long)hwOpResolveHit, (unsigned long long)hwS0Resolves, (unsigned long long)hwDirectReads, (unsigned long long)hwDirectMiss, gpuHwDrawMs, gpuHwSyncMs, gpuHwMiscMs[0], gpuHwMiscMs[1], gpuHwMiscMs[2], gpuPresMs, (unsigned long long)hwTexMade, (unsigned long long)hwTexRuns);
                std::fprintf(stderr, "[hwrt] fast draw path: %llu of %llu primitives of the hardware runs, in %llu runs (%llu of them by the program for the special kinds)\n", (unsigned long long)hwFastPrims, (unsigned long long)(hwFastPrims + hwFullPrims), (unsigned long long)hwFastRuns, (unsigned long long)hwFastSpPrims);
                { std::fprintf(stderr, "[hwrt]    full shader, primitives by reason:"); for (int i = 1; i < FW_N; ++i) if (hwFastWhy[i]) std::fprintf(stderr, " %s %llu |", hwFastWhyName(i), (unsigned long long)hwFastWhy[i]); std::fprintf(stderr, "\n"); }
                std::fprintf(stderr, "[hwrt] split passes %llu (odd primitives on the compute path %llu; write-back by box %llu, whole %llu, pending fixed %llu, alpha-fail passes not split %llu, frame-fetch strips %llu in %llu draws (%llu runs from a copy), target textures %llu runs (missed %llu))\n", (unsigned long long)hwSplitPasses, (unsigned long long)hwSplitPrims, (unsigned long long)culBoxKnown, (unsigned long long)culBoxUnknown, (unsigned long long)culPendingFix, (unsigned long long)hwSplitAfOff, (unsigned long long)hwFbFetchPrims, (unsigned long long)hwFbFetchDraws, (unsigned long long)hwFbCopyRuns, (unsigned long long)hwRtTexRuns, (unsigned long long)hwRtTexMiss);
                std::fprintf(stderr, "[hwrt] specialised shaders: %llu loaded, %u not prepared, %zu known (%u new this session); draws with a variant %llu, with the generic one %llu\n", (unsigned long long)hwSpecMade, m_hwSpecMissing, m_hwSpec.size(), m_hwSpecNew, (unsigned long long)hwSpecDraws, (unsigned long long)hwSpecGeneric);
                std::fprintf(stderr, "[hwrt] draw-state runs: %llu of %llu primitives took the state of the batch before without a compare (wrongly marked: %llu)\n", (unsigned long long)runSkips, (unsigned long long)(cachePrims + fullPrims), (unsigned long long)runWrong);
                std::fprintf(stderr, "[hwrt] depth downloads: %llu straight from the depth buffer, %llu the way before (not a 32-bit depth buffer of a target %llu, memory newer %llu, another pending target %llu, boxes not nested %llu, nothing pending %llu), self check mismatches %llu\n", (unsigned long long)hwDlDirect, (unsigned long long)hwDlOld, (unsigned long long)hwDlWhy[0], (unsigned long long)hwDlWhy[1], (unsigned long long)hwDlWhy[2], (unsigned long long)hwDlWhy[3], (unsigned long long)hwDlWhy[4], (unsigned long long)hwDlBad);
                std::fprintf(stderr, "[hwrt] local copies: %llu on the GPU (target to target), %llu the way before (kind of copy %llu, no live source target %llu, another pending target %llu, target not made %llu)\n", (unsigned long long)hwLcGpu, (unsigned long long)hwLcOld, (unsigned long long)hwLcWhy[0], (unsigned long long)hwLcWhy[1], (unsigned long long)hwLcWhy[2], (unsigned long long)hwLcWhy[3]);
                std::fprintf(stderr, "[hwrt] shown pictures: %llu as a texture, %llu through pixel buffers\n", (unsigned long long)presTexNew, (unsigned long long)presTexOld);
                if (presTexCheck()) std::fprintf(stderr, "[hwrt] shown pictures self check: %llu compared, %llu with a difference (%llu bytes, largest difference %u)\n", (unsigned long long)presTexChecked, (unsigned long long)presTexBad, (unsigned long long)presTexBadBytes, presTexMaxDiff);
                std::fprintf(stderr, "[hwrt] primitives that read the frame they draw into (not 1:1): %llu drawn by the hardware path from a GPU copy, in %llu runs (%llu with the whole frame copied)\n", (unsigned long long)hwSelfTexPrims, (unsigned long long)hwSelfTexRuns, (unsigned long long)hwSelfTexWhole);
                std::fprintf(stderr, "[hwrt] decoded textures: %llu decoded, %llu taken again by their content, %llu found by place, %llu not hashed | GPU textures made %llu\n", (unsigned long long)dtcDecodes, (unsigned long long)dtcContentHits, (unsigned long long)dtcHits, (unsigned long long)dtcContentNo, (unsigned long long)hwTexMade);
                for (int i = 0; i < 32; ++i) if (m_opHitBy[i]) std::fprintf(stderr, "[hwrt]    targeted write-back before memory op %d: %llu\n", i, (unsigned long long)m_opHitBy[i]);
                for (int i = 0; i < 32; ++i) if (m_opAllBy[i]) std::fprintf(stderr, "[hwrt]    full write-back before memory op %d: %llu\n", i, (unsigned long long)m_opAllBy[i]);
                for (int i = 1; i < HW_N; ++i) if (m_culWhy[i]) std::fprintf(stderr, "[hwrt]    odd primitive because: %-22s %llu\n", hwWhyName(i), (unsigned long long)m_culWhy[i]);
                std::fprintf(stderr, "[hwrt] compute passes (primitives): reads own target %llu (%llu), state list %llu (%llu), primitive not hardware %llu (%llu), blend %llu (%llu), several targets %llu (%llu), frame format %llu (%llu)\n",
                    (unsigned long long)hwRej[0], (unsigned long long)hwRejP[0], (unsigned long long)hwRej[1], (unsigned long long)hwRejP[1], (unsigned long long)hwRej[2], (unsigned long long)hwRejP[2],
                    (unsigned long long)hwRej[3], (unsigned long long)hwRejP[3], (unsigned long long)hwRej[4], (unsigned long long)hwRejP[4], (unsigned long long)hwRej[5], (unsigned long long)hwRejP[5]); }
            return;
        }
        // tiles in first-touch order, each with its primitive list in submission order.
        // 12 Dec 2026 (Steam Deck: 21 ms CPU per frame for 37,000 primitives, binning a quarter of it): counting sort instead
        // of a growing vector per tile plus a copy of every list: addPrim only counts, here every primitive is written
        // once into its tiles' ranges, in submission order (the same lists as before)
        if (hwRaster)
        {   // hardware rasterization: the pass in one draw, primitives in submission order (pixel interlock keeps it per pixel)
            const uint32_t np = uint32_t(m_primRect.size() / 4u);
            bindMine();
            upload(2, m_prims); upload(3, m_states);
            const int q = timing ? vk->timeBegin() : -1;
            const uint32_t P[16] = {0u, ts2gs::VkDev::kHwTarget, ts2gs::VkDev::kHwTarget};
            vk->draw(hwRaster, bufs, P, np * 6u);
            vk->timeEnd(q, m_passHasFeedback);
            ++passes; dispatchedTiles += np;
            for (uint32_t k : m_tileOrder) m_tileCnt[(k >> 16) * 128u + (k & 0xFFFFu)] = 0u;
            m_primRect.clear();
            for (const Range &wr : m_writes) markWritten(wr);
            m_prims.clear(); m_states.clear(); m_stateIdx.clear(); m_tileOrder.clear(); m_writes.clear(); m_reads.clear(); m_cacheValid = false; m_passHasFeedback = false; m_fbB.on = false;
            m_hwGl.clear();
            return;
        }
        binNow();
        auto &lists = m_lists; auto &tiles = m_tilesBuf; lists.clear(); tiles.clear();
        const std::vector<uint32_t> &keys = m_tileOrder;
        {
            uint32_t off = 0;
            for (uint32_t k : keys)
            {
                const uint32_t g = (k >> 16) * 128u + (k & 0xFFFFu), n = m_tileCnt[g];
                tiles.push_back(k & 0xFFFFu); tiles.push_back(k >> 16); tiles.push_back(off); tiles.push_back(n);
                m_tileCnt[g] = off; off += n;   // from here on: write position of the tile
            }
            lists.resize(off);
            const uint32_t np = uint32_t(m_primRect.size() / 4u);
            for (uint32_t pi = 0; pi < np; ++pi)
            {
                const uint32_t *r = &m_primRect[pi * 4u];
                const bool exact = (r[0] & 0x80000000u) != 0u; const uint32_t rx0 = r[0] & 0x7FFFFFFFu;
                const uint32_t *pr = &m_prims[size_t(pi) * PS];
                for (uint32_t ty = r[1]; ty <= r[3] && rx0 <= r[2]; ++ty)
                    for (uint32_t tx = rx0; tx <= r[2]; ++tx)
                        if (!exact || tileTouch(pr, tx, ty)) lists[m_tileCnt[ty * 128u + tx]++] = pi;
            }
        }
        bindMine();
        upload(2, m_prims); upload(3, m_states); upload(4, tiles); upload(5, lists);
        if (m_passHasFeedback) feedbackTiles += m_tileOrder.size();
        if (vk)
        {
            const int q = timing ? vk->timeBegin() : -1;
            vk->dispatch(raster, bufs, nullptr, uint32_t(keys.size()), 1, 1);
            vk->timeEnd(q, m_passHasFeedback);
        }
        else
        {
        glUseProgram(raster);
        if (timing)
        {
            if (qUsed == queries.size()) { queries.resize(queries.size() + 256); qFeedback.resize(queries.size()); glGenQueries(256, queries.data() + qUsed); }
            qFeedback[qUsed] = m_passHasFeedback ? 1 : 0;
            glBeginQuery(GL_TIME_ELAPSED, queries[qUsed++]);
        }
        glDispatchCompute(GLuint(keys.size()), 1, 1);
        if (timing) glEndQuery(GL_TIME_ELAPSED);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }
        ++passes; dispatchedTiles += keys.size();
        for (uint32_t k : m_tileOrder) m_tileCnt[(k >> 16) * 128u + (k & 0xFFFFu)] = 0u;
        m_primRect.clear();
        for (const Range &wr : m_writes) markWritten(wr);
        m_prims.clear(); m_states.clear(); m_stateIdx.clear(); m_tileOrder.clear(); m_writes.clear(); m_reads.clear(); m_cacheValid = false; m_passHasFeedback = false; m_fbB.on = false;
        m_hwGl.clear();
    }

    // ---- 17 Dec 2026, new own renderer step 1: hardware targets (OpenGL) ----
    HwRt *m_hwLast = nullptr;
    // ---- step 2: the decoded/scaled-up textures (decTex chain, gs_ops op 11-13) as real GPU textures with their mip levels:
    // hardware bilinear/trilinear/anisotropic filtering instead of 4-16 buffer reads per sample. GPU-to-GPU copy out of the
    // decTex buffer (pixel unpack), made once per copy (key: decTex epoch + place, immutable until the pool starts over).
    // TS2_GS_HWTEX=0 off (then the shader reads the buffer as before).
    // 18 Dec 2026 evening (4x: 68 % of GPU draw time is fixed cost per pixel, not shading): every fragment wrote colour (RGBA16F)
    // AND an R32F depth copy next to the real depth buffer. The copy now goes away: the resolve reads the depth buffer itself
    // (same value, it is what the copy held) and the R32F texture is only a staging area for uploads (zfill). TS2_GS_HWZCOPY=1 old way.
    // 23 Dec 2026 (p59, user: "a general render problem"; pause menu 2.5 % of the picture off, 17 layers of light one depth step apart, only the
    // first was drawn): OpenGL's own depth range is -1..1, and the game's 32-bit depths sit right at -1, where a float only knows steps of
    // 128 of them (the hand weapon has 65,000 depths of its own: 500 were left, so its parts won by turns, and far surfaces as well).
    // With the range 0..1 (glClipControl, core since 4.5) the depth of a corner arrives as it is: every whole number up to 16.7 million
    // exactly. TS2_GS_Z01=0 = as before (tests).
    static bool hwZ01() { static const bool on = [] { const char *e = std::getenv("TS2_GS_Z01"); return !(e && *e == '0'); }() && glClipControl; return on; }
    static bool hwZcopyOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWZCOPY"); return e && *e == '1'; }(); return on; }
    static bool hwAnisoOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWANISO"); return !(e && *e == '0'); }(); return on; }
    static bool hwTexOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWTEX"); return !(e && *e == '0'); }(); return on; }
    std::unordered_map<uint64_t, GLuint> m_hwTex; uint32_t m_hwTexEpoch = 0; uint64_t hwTexMade = 0, hwTexRuns = 0, culPendingFix = 0, hwSplitAfOff = 0, hwFbFetchPrims = 0, hwFbFetchDraws = 0, hwRtTexRuns = 0, hwRtTexMiss = 0;
    GLuint hwTexFor(const uint32_t *sw)
    {
        if (!hwTexOn() || !glTextureSubImage2D || !glBindBuffer) return 0;
        const uint32_t w39 = sw[39]; if (!w39) return 0;
        // 18 Dec 2026: region clamp (mode 2) gets a GPU texture too, the shader clamps the coordinate (TS2_GS_HWREGCLAMP=0 = old: buffer reads)
        static const bool regClamp = [] { const char *e = std::getenv("TS2_GS_HWREGCLAMP"); return !(e && *e == '0'); }();
        const uint32_t clo = sw[26], wu = clo & 3u, wv = (clo >> 2) & 3u; if (wu >= (regClamp ? 3u : 2u) || wv >= (regClamp ? 3u : 2u)) return 0;
        if (m_hwTexEpoch != m_dtcEpoch)
        {   // the pool started over: every place now holds something else
            for (auto &e : m_hwTex) glDeleteTextures(1, &e.second);
            m_hwTex.clear(); m_hwTexEpoch = m_dtcEpoch;
        }
        const uint32_t hiOff = w39 & 0x0FFFFFFFu, F = 1u << ((w39 >> 28) & 3u), levels = sw[40] & 15u;
        const uint64_t key = uint64_t(hiOff) | (uint64_t(levels) << 32);
        if (auto it = m_hwTex.find(key); it != m_hwTex.end()) return it->second;
        uint32_t w = sw[37] * F, h = sw[38] * F;
        GLuint t = 0; glCreateTextures(0x0DE1, 1, &t);
        glTextureStorage2D(t, GLsizei(levels + 1u), 0x8058 /* RGBA8 */, GLsizei(w), GLsizei(h));
        glBindBuffer(0x88EC /* PIXEL_UNPACK */, bufs[16]); glPixelStorei(0x0CF5 /* UNPACK_ALIGNMENT */, 4); glPixelStorei(0x0CF2 /* ROW_LENGTH */, 0);
        size_t off = size_t(hiOff - 1u) * 4u;
        const bool tq = tqBegin(7);
        for (uint32_t l = 0; l <= levels; ++l)
        {
            glTextureSubImage2D(t, GLint(l), 0, 0, GLsizei(w), GLsizei(h), 0x1908 /* RGBA */, 0x1401 /* UNSIGNED_BYTE */, reinterpret_cast<const void *>(off));
            off += size_t(w) * h * 4u; w = std::max(w >> 1, 1u); h = std::max(h >> 1, 1u);
        }
        if (tq) glEndQuery(GL_TIME_ELAPSED);
        glBindBuffer(0x88EC, 0);
        glTextureParameteri(t, 0x813D /* MAX_LEVEL */, GLint(levels));
        m_hwTex[key] = t; ++hwTexMade;
        return t;
    }
    void hwProgLocs(HwProg &h)
    {
        h.first = glGetUniformLocation(h.pr, "u_first"); h.target = glGetUniformLocation(h.pr, "u_target"); h.scale = glGetUniformLocation(h.pr, "u_scale");
        h.tex = glGetUniformLocation(h.pr, "u_hwTex"); h.zs = glGetUniformLocation(h.pr, "u_zs"); h.at = glGetUniformLocation(h.pr, "u_atMode");
        h.fb = glGetUniformLocation(h.pr, "u_fbRead"); h.rt = glGetUniformLocation(h.pr, "u_rtTex"); h.rtSz = glGetUniformLocation(h.pr, "u_rtSz"); h.date = glGetUniformLocation(h.pr, "u_date");
    }
    // 19 Dec 2026: the mode words of a draw state that steer branches in the draw shader, as (word, mask). Only these bits become
    // constants; addresses, sizes, colours, alpha reference stay read from the state buffer. Order = the key's bit order.
    struct SpecW { uint8_t w; uint32_t m; uint8_t bits; };
    static constexpr SpecW kSpecW[] = {{15, 0x1Fu, 5}, {20, 0x3Fu, 6}, {21, 0x1u, 1}, {22, 0x3u, 2}, {23, 0x3Fu, 6}, {24, 0x1u, 1}, {31, 0x7FFu, 11},
                                       {14, 0x1u, 1}, {16, 0x1u, 1}, {6, 0x1u, 1}, {11, 0xFu, 4}, {11, 0x7F000u, 7}, {26, 0xFu, 4}, {28, 0x100u, 1}, {41, 0x1u, 1}};
    static constexpr uint8_t kSpecZ[] = {3, 33, 36, 39};   // words fixed only when zero
    // key: spec bits | zero flags << 52 | hwTex << 56 | rtTex << 57 | fbRead << 58 | kinds << 59 (bit 63 = valid)
    static uint64_t hwSpecKey(const uint32_t *sw, uint32_t kinds, bool tex, bool rtTex, bool fbRead)
    {
        uint64_t k = 0; uint32_t sh = 0;
        for (const auto &e : kSpecW)
        {
            uint32_t v = sw[e.w] & e.m; uint32_t m = e.m; while (!(m & 1u)) { m >>= 1; v >>= 1; }
            k |= uint64_t(v) << sh; sh += e.bits;
        }
        for (size_t z = 0; z < sizeof kSpecZ; ++z) if (sw[kSpecZ[z]] == 0u) k |= uint64_t(1) << (52 + z);
        return k | (uint64_t(tex) << 56) | (uint64_t(rtTex) << 57) | (uint64_t(fbRead) << 58) | (uint64_t(kinds & 15u) << 59) | (uint64_t(1) << 63);
    }
    std::string hwSpecDefs(uint64_t k) const
    {
        uint32_t mw[SS] = {}, vw[SS] = {}; uint32_t sh = 0;
        for (const auto &e : kSpecW)
        {
            const uint32_t raw = uint32_t((k >> sh) & ((uint64_t(1) << e.bits) - 1u)); sh += e.bits;
            uint32_t m = e.m, lo = 0; while (!(m & 1u)) { m >>= 1; ++lo; }
            mw[e.w] |= e.m; vw[e.w] |= raw << lo;
        }
        for (size_t z = 0; z < sizeof kSpecZ; ++z) if ((k >> (52 + z)) & 1u) { mw[kSpecZ[z]] = 0xFFFFFFFFu; vw[kSpecZ[z]] = 0u; }
        std::string body = "#define HW_SPEC 1\n#define HW_SPEC_BODY ";
        char b[96];
        for (uint32_t w = 0; w < SS; ++w)
            if (mw[w]) { std::snprintf(b, sizeof b, "if (i == %uu) return (v & 0x%08Xu) | 0x%08Xu; ", w, ~mw[w], vw[w] & mw[w]); body += b; }
        body += "\n";
        std::snprintf(b, sizeof b, "#define SPEC_HWTEX %uu\n#define SPEC_RTTEX %uu\n#define SPEC_FBREAD %uu\n#define HWK_MASK %u\n",
                      unsigned((k >> 56) & 1u), unsigned((k >> 57) & 1u), unsigned((k >> 58) & 1u), unsigned((k >> 59) & 15u));
        if (const char *salt = std::getenv("TS2_GS_HWSPEC_SALT")) { body += "// salt "; body += salt; body += "\n"; }   // tests: force fresh compiles
        return body + b;
    }
    // the program for this draw: the ready variant, else the generic one (a missing variant is queued for the compiler thread)
    const HwProg &hwProgFor(uint64_t key)
    {
        if (!m_hwSpecWant) return m_hwGen;
        auto it = m_hwSpec.find(key);
        if (it == m_hwSpec.end())
        {   // a draw state no earlier session met: generic shader, the key is kept and its variant prepared before the next start
            ++hwSpecGeneric;
            if (m_hwSpec.size() >= 1024u) return m_hwGen;
            m_hwSpec.emplace(key, HwProg{});
            static std::unordered_map<uint64_t, bool> written;   // (several renderer instances meet the same state: one line)
            if (!m_hwSpecFile.empty() && !written.count(key))
            {
                written[key] = true;
                if (std::FILE *kf = std::fopen(m_hwSpecFile.c_str(), "a")) { std::fprintf(kf, "%016llx\n", (unsigned long long)key); std::fclose(kf); }
            }
            if (++m_hwSpecNew == 1u) std::fprintf(stderr, "[ts2gs] a draw state without a prepared shader: it draws with the generic one and is prepared before the next start\n");
            return m_hwGen;
        }
        if (it->second.ready) { ++hwSpecDraws; return it->second; }
        ++hwSpecGeneric; return m_hwGen;
    }
    // the game: every prepared variant of this set is loaded (worker context: load + warm-up draw) before the first frame;
    // nothing is compiled. One loaded set serves all renderer instances of the process (in-between frames run three more
    // on the same context).
    void hwSpecLoad()
    {
        struct Shared { std::string dir; std::unordered_map<uint64_t, HwProg> progs; uint32_t missing = 0, loaded = 0; };
        static Shared sh;
        if (sh.dir != m_hwSpecDir)
        {
            sh = Shared{}; sh.dir = m_hwSpecDir;
            static HwSpecCompiler *loader = nullptr;   // lives as long as the process (its thread is detached)
            if (!loader) { loader = new HwSpecCompiler(); if (!loader->start()) { delete loader; loader = nullptr; } }
            const auto t0 = std::chrono::steady_clock::now();
            uint32_t pending = 0, refused = 0;
            for (const uint64_t k : hwSpecKeys())
            {
                sh.progs.emplace(k, HwProg{});
                std::error_code ec;
                if (loader && std::filesystem::exists(hwSpecBin(k), ec)) { loader->pushBinary(k, hwSpecBin(k)); ++pending; }
                else ++sh.missing;
            }
            HwSpecCompiler::Done d;
            while (pending && loader && !loader->broken() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(120))
            {
                if (!loader->pop(d)) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
                --pending;
                auto it = sh.progs.find(d.key); if (it == sh.progs.end()) continue;
                if (!d.ok) { ++refused; ++sh.missing; continue; }
                it->second.pr = d.pr; it->second.ready = true; hwProgLocs(it->second); ++sh.loaded;
            }
            sh.missing += pending;
            std::fprintf(stderr, "[ts2gs] specialised draw shaders: on, %u prepared ones loaded in %.0f ms, %u not prepared (%u refused by the driver); set %s\n",
                         sh.loaded, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), sh.missing, refused,
                         std::filesystem::path(m_hwSpecDir).filename().string().c_str());
            if (sh.missing) std::fprintf(stderr, "[ts2gs] specialised draw shaders: the ones not prepared draw with the generic shader; they are prepared before the next start (start script) or by setup\n");
            std::error_code ec; std::filesystem::last_write_time(m_hwSpecDir, std::filesystem::file_time_type::clock::now(), ec);   // "used now" for hwSpecTidy
        }
        m_hwSpec = sh.progs; m_hwSpecMissing = sh.missing; hwSpecMade = sh.loaded;
    }
#if !defined(__ANDROID__)
    static bool hwSpecSpawn(unsigned i, unsigned n, std::vector<intptr_t> &kids)
    {
        char part[32]; std::snprintf(part, sizeof part, "%u/%u", i, n);
#if defined(_WIN32)
        SetEnvironmentVariableA("TS2_GS_PREPARE_PART", part);
        char exe[2048]; const DWORD l = GetModuleFileNameA(nullptr, exe, sizeof exe); if (!l || l >= sizeof exe) return false;
        std::string cmd = std::string("\"") + exe + "\"";
        STARTUPINFOA si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
        if (!CreateProcessA(exe, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
        CloseHandle(pi.hThread); kids.push_back(reinterpret_cast<intptr_t>(pi.hProcess));
#else
        setenv("TS2_GS_PREPARE_PART", part, 1);
        char exe[4096]; const ssize_t l = readlink("/proc/self/exe", exe, sizeof exe - 1); if (l <= 0) return false;
        exe[l] = 0;
        char *argv[] = {exe, nullptr}; pid_t pid = 0;
        if (posix_spawn(&pid, exe, nullptr, nullptr, argv, environ) != 0) return false;
        kids.push_back(static_cast<intptr_t>(pid));
#endif
        return true;
    }
    static bool hwSpecAlive(std::vector<intptr_t> &kids)
    {
        for (size_t i = 0; i < kids.size();)
        {
#if defined(_WIN32)
            const HANDLE h = reinterpret_cast<HANDLE>(kids[i]);
            const bool gone = WaitForSingleObject(h, 0) != WAIT_TIMEOUT; if (gone) CloseHandle(h);
#else
            int st = 0; const bool gone = waitpid(static_cast<pid_t>(kids[i]), &st, WNOHANG) != 0;
#endif
            if (gone) kids.erase(kids.begin() + static_cast<std::ptrdiff_t>(i)); else ++i;
        }
        return !kids.empty();
    }
    // sets nobody used lately (other resolution steps, the driver before an update) are removed; this one and the three used last stay
    void hwSpecTidy() const
    {
        std::error_code ec; const std::filesystem::path mine(m_hwSpecDir), root = mine.parent_path();
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> sets;
        for (const auto &e : std::filesystem::directory_iterator(root, ec))
        {
            const std::string n = e.path().filename().string();
            if (!e.is_directory(ec) || n.size() != 16u || n.find_first_not_of("0123456789abcdef") != std::string::npos || n == mine.filename().string()) continue;
            sets.emplace_back(e.last_write_time(ec), e.path());
        }
        std::sort(sets.begin(), sets.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        for (size_t i = 3; i < sets.size(); ++i) std::filesystem::remove_all(sets[i].second, ec);
    }
    // TS2_GS_PREPARE=1 (main.cpp -> ps2xGsPrepareShaders, instead of the game): builds every variant of this set that is not
    // on disk yet and writes its program binary. The parent prints "PREP <done> <total>" lines on stdout (setup and the start
    // scripts turn them into a progress bar) and starts one child process per processor thread (at most 8,
    // TS2_GS_PREPARE_JOBS=n by hand). A child is this program again with TS2_GS_PREPARE_PART=i/n: it builds every n-th line
    // of <set>/todo.txt on its own GL context. Processes instead of threads: every driver builds in parallel that way, and
    // a driver fault during one compile costs that one variant, not the preparation.
    // Returns 0 = everything there, 2 = some could not be built (they draw with the generic shader).
    int hwSpecPrepare()
    {
        if (!m_hwSpecWant) { if (hwSpecPrepareMode() != 2) { std::printf("PREP off\n"); std::fflush(stdout); } return 0; }   // (children never write to stdout: it is the parent's progress line)
        const std::string todoFile = m_hwSpecDir + "/todo.txt";
        const auto failed = [&](uint64_t k, const char *why) { if (std::FILE *x = std::fopen((hwSpecBin(k) + ".failed").c_str(), "w")) { std::fputs(why, x); std::fclose(x); } };
        if (hwSpecPrepareMode() == 2)
        {
            unsigned i = 0, n = 1; if (const char *t = std::getenv("TS2_GS_PREPARE_PART")) std::sscanf(t, "%u/%u", &i, &n);
            if (!n) n = 1;
            std::ifstream f(todoFile); std::string ln; unsigned z = 0;
            while (std::getline(f, ln))
            {
                const uint64_t k = std::strtoull(ln.c_str(), nullptr, 16);
                if (!(k >> 63) || (z++ % n) != i) continue;
                const GLuint pr = makeGfxProgram(m_hwVsSrc, m_hwFsHead + hwSpecDefs(k) + m_hwFsBody, "specialised draw shader");
                if (!pr) failed(k, "compile or link failed (see the log)\n");
                else if (!saveProgramBinary(pr, hwSpecBin(k))) failed(k, "the driver handed out no program binary, or the file could not be written\n");
            }
            return 0;
        }
        std::vector<uint64_t> todo; uint32_t there = 0, failedBefore = 0;
        for (const uint64_t k : hwSpecKeys())
        {
            std::error_code ec; const std::string bin = hwSpecBin(k);
            if (loadProgramBinary(bin)) { ++there; continue; }   // on disk and accepted by this driver
            if (std::filesystem::exists(bin + ".failed", ec)) { ++failedBefore; continue; }   // this driver could not build it: not tried again at every start
            todo.push_back(k);
        }
        std::fprintf(stderr, "[ts2gs] shader preparation: set %s, %u ready, %zu to build, %u failed before\n", std::filesystem::path(m_hwSpecDir).filename().string().c_str(), there, todo.size(), failedBefore);
        { std::error_code ec; std::filesystem::last_write_time(m_hwSpecDir, std::filesystem::file_time_type::clock::now(), ec); }
        if (todo.empty()) { std::printf("PREP 0 0\n"); std::fflush(stdout); return 0; }
        { std::ofstream f(todoFile, std::ios::trunc); char b[24]; for (const uint64_t k : todo) { std::snprintf(b, sizeof b, "%016llx\n", (unsigned long long)k); f << b; } }
        unsigned n = std::max(1u, std::thread::hardware_concurrency());
        if (const char *e = std::getenv("TS2_GS_PREPARE_JOBS"); e && *e) n = static_cast<unsigned>(std::max(1, std::atoi(e)));
        else n = std::min(n, 8u);
        n = std::min<unsigned>(n, static_cast<unsigned>(todo.size()));
        std::printf("PREP 0 %zu\n", todo.size()); std::fflush(nullptr);
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<intptr_t> kids; unsigned started = 0;
        for (unsigned i = 0; i < n; ++i) if (hwSpecSpawn(i, n, kids)) ++started;
        const auto count = [&](bool binOnly) { size_t c = 0; std::error_code ec; for (const uint64_t k : todo) { const std::string bin = hwSpecBin(k); if (std::filesystem::exists(bin, ec) || (!binOnly && std::filesystem::exists(bin + ".failed", ec))) ++c; } return c; };
        size_t shown = 0;
        // TS2_GS_PREPARE_MAX=<seconds> (default 1500): a driver that hangs in a compile must not keep the game from starting
        const long limit = [] { const char *e = std::getenv("TS2_GS_PREPARE_MAX"); const long v = e && *e ? std::atol(e) : 1500; return v < 5 ? 5 : v; }();
        bool late = false;
#if !defined(_WIN32)
        // closed from outside (the start script ends, the player cancels): the children go with the parent
        static std::vector<intptr_t> *s_kids = nullptr; s_kids = &kids;
        const auto stop = [](int) { if (s_kids) for (const intptr_t k : *s_kids) kill(static_cast<pid_t>(k), SIGKILL); _exit(4); };
        std::signal(SIGTERM, stop); std::signal(SIGINT, stop); std::signal(SIGHUP, stop);
#endif
        while (hwSpecAlive(kids))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            const size_t done = count(false);
            if (done != shown) { shown = done; std::printf("PREP %zu %zu\n", done, todo.size()); std::fflush(stdout); }
            if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(limit))
            {
                late = true;
                for (const intptr_t k : kids)
                {
#if defined(_WIN32)
                    TerminateProcess(reinterpret_cast<HANDLE>(k), 4);
#else
                    kill(static_cast<pid_t>(k), SIGKILL);
#endif
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(300)); hwSpecAlive(kids);
                break;
            }
        }
#if !defined(_WIN32)
        std::signal(SIGTERM, SIG_DFL); std::signal(SIGINT, SIG_DFL); std::signal(SIGHUP, SIG_DFL); s_kids = nullptr;
#endif
        // Each child works through its lines in order. The first line of a child with neither a file nor a mark is the one it
        // was building when it ended early (driver fault) or when the time limit hit (driver hangs): that one is marked, so it
        // is not tried at every start. Its lines after that one stay open and are built before the next start.
        {
            std::error_code ec;
            for (unsigned i = 0; i < n; ++i)
                for (size_t z = i; z < todo.size(); z += n)
                {
                    if (std::filesystem::exists(hwSpecBin(todo[z]), ec) || std::filesystem::exists(hwSpecBin(todo[z]) + ".failed", ec)) continue;
                    failed(todo[z], late ? "building took longer than the time limit\n" : "the building process ended early\n");
                    std::fprintf(stderr, "[ts2gs] shader preparation: variant %016llx marked as not buildable on this driver (%s)\n", (unsigned long long)todo[z], late ? "time limit" : "its process ended early");
                    break;
                }
        }
        const size_t ok = count(true);
        std::printf("PREP %zu %zu\n", todo.size(), todo.size()); std::fflush(stdout);
        std::fprintf(stderr, "[ts2gs] shader preparation: %zu of %zu built in %.1f s with %u processes\n", ok, todo.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), started);
        { std::error_code ec; std::filesystem::remove(todoFile, ec); }
        hwSpecTidy();
        return ok == todo.size() ? 0 : 2;
    }
#endif
    GLuint hwTexPick(const uint32_t *sw) { return (sw[31] & 0x100u) ? 0u : hwTexFor(sw); }
    bool hwTexBind(const uint32_t *sw, GLint locOn)
    {
        const GLuint t = (sw[31] & 0x100u) ? 0u : hwTexFor(sw);
        if (locOn >= 0) glUniform1ui(locOn, t ? 1u : 0u);
        if (!t) return false;
        ++hwTexRuns;
        const uint32_t clo = sw[26], m = sw[40], levels = m & 15u;
        glTextureParameteri(t, 0x2802 /* WRAP_S */, (clo & 3u) == 0u ? 0x2901 /* REPEAT */ : 0x812F /* CLAMP_TO_EDGE */);
        glTextureParameteri(t, 0x2803 /* WRAP_T */, ((clo >> 2) & 3u) == 0u ? 0x2901 : 0x812F);
        glTextureParameteri(t, 0x2800 /* MAG */, 0x2601 /* LINEAR */);
        glTextureParameteri(t, 0x2801 /* MIN */, levels == 0u ? 0x2601 : ((m >> 7) & 1u) ? 0x2703 /* LINEAR_MIPMAP_LINEAR */ : 0x2701 /* LINEAR_MIPMAP_NEAREST */);
        glTextureParameterf(t, 0x84FE /* MAX_ANISOTROPY */, hwAnisoOn() ? float(1u << ((m >> 4) & 7u)) : 1.0f);   // 18 Dec: the GPU's own anisotropic filter (TS2_GS_HWANISO=0: taps in the shader)
        glBindTextureUnit(0, t);
        return true;
    }
    HwRt &hwTarget(const HwGl &g, uint32_t W, uint32_t H)
    {
        const uint32_t N = std::max<uint32_t>(hires, 1u);
        for (size_t i = 0; i < m_hwRts.size(); ++i)
        {
            HwRt &r = m_hwRts[i];
            if (r.fbp == g.fbp && r.fbw == g.fbw && r.psm == g.psm && r.zbp == g.zbp && r.zpsm == g.zpsm)
            {
                if (r.W >= W && r.H >= H) return r;
                hwResolveOne(r);
                glDeleteTextures(1, &r.col); glDeleteFramebuffers(1, &r.fbo); m_hwRts.erase(m_hwRts.begin() + long(i)); break;
            }
        }
        if (m_hwRts.size() >= 16u) { HwRt &o = m_hwRts.front(); hwResolveOne(o); glDeleteTextures(1, &o.col); glDeleteFramebuffers(1, &o.fbo); m_hwRts.erase(m_hwRts.begin()); }
        HwZ &z = hwDepth(g, W, H);
        HwRt r; r.fbp = g.fbp; r.fbw = g.fbw; r.psm = g.psm; r.zbp = g.zbp; r.zpsm = g.zpsm; r.W = W; r.H = H; r.gen = 0;
        const GLenum TEX2D = 0x0DE1;
        if (hwMs)
        {
            const GLenum MS = 0x9100 /* TEXTURE_2D_MULTISAMPLE */;
            glCreateTextures(MS, 1, &r.col); glTextureStorage2DMultisample(r.col, GLsizei(hwMs), hwColFmt(), GLsizei(z.W * N), GLsizei(z.H * N), 1);
        }
        else
        {
            glCreateTextures(TEX2D, 1, &r.col); glTextureStorage2D(r.col, 1, hwColFmt(), GLsizei(z.W * N), GLsizei(z.H * N));
        }
        r.z = &z; r.zc = z.zc; r.dep = z.dep;   // shared depth (all attachments of a framebuffer have the same size: z.W x z.H)
        glCreateFramebuffers(1, &r.fbo);
        glNamedFramebufferTexture(r.fbo, 0x8CE0 /* COLOR0 */, r.col, 0); if (hwZcopyOn()) glNamedFramebufferTexture(r.fbo, 0x8CE1 /* COLOR1 */, r.zc, 0); glNamedFramebufferTexture(r.fbo, 0x8D00 /* DEPTH */, r.dep, 0);
        const GLenum db[2] = {0x8CE0, 0x8CE1}; glNamedFramebufferDrawBuffers(r.fbo, hwZcopyOn() ? 2 : 1, db);
        const GLenum stt = glCheckNamedFramebufferStatus(r.fbo, 0x8D40);
        std::fprintf(stderr, "[hwrt] target fbp %u fbw %u psm %u zbp %u: %ux%u (%ux%u texels)%s\n", g.fbp, g.fbw, g.psm, g.zbp, W, H, W * N, H * N, stt == 0x8CD5 ? "" : " INCOMPLETE");
        m_hwRts.push_back(r);
        return m_hwRts.back();
    }
    // 17 Dec evening (direct display read-out, like PCSX2's texture cache): the shown picture is read straight from the colour
    // target when it holds the newest contents of that memory, instead of writing the whole target back to GS memory every
    // frame and reading it from there. Same result bit for bit (hw_sync.comp mode 2 = the resolve + op 10 / op 7 in one step).
    // TS2_GS_HWDIRECT=0 off.
    // 17 Dec evening: default ON (j4859, GPU timer queries, 4 runs each: sync + memory ops 4x 0.66 -> 0.47 ms, 6x 1.57 -> 1.15 ms
    // per frame, with the sample-0 read-back and the direct 1x picture). TS2_GS_HWDIRECT=0 = the previous way.
    static bool hwDirectOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWDIRECT"); return !(e && *e == '0'); }(); return on; }
    uint64_t hwLoadSaves = 0, hwDirectReads = 0, hwDirectMiss = 0, hwOpResolveAll = 0, hwOpResolveHit = 0;
    const Range *m_opR[2] = {nullptr, nullptr}; uint64_t m_opAllBy[32] = {}, m_opHitBy[32] = {};   // memory range(s) the next op() touches (nullptr = unknown: every target written back)
    uint64_t hwS0Resolves = 0;
    void hwResolveTouching(const Range &a, bool s0 = false)
    {   // write back only the targets whose colour (or not yet written depth) memory overlaps a
        // s0 (17 Dec evening, j4857: the game reads the frame back to the CPU once per frame, op 9): only sample 0 of the
        // drawn area, the sub-pixels stay on the GPU (1 of N*N+1 planes); the target stays pending for everything else
        static const bool s0On = [] { const char *e = std::getenv("TS2_GS_HWS0"); return !(e && *e == '0'); }();
        for (HwRt &o : m_hwRts)
        {
            if (!o.dirty) continue;
            const bool hit = overlaps(a, pageRange(o.psm, o.fbp << 5, o.fbw, o.W - 1u, o.H - 1u)) || (o.dz && overlaps(a, pageRange(o.zpsm, o.zbp << 5, o.fbw, o.W - 1u, o.H - 1u)));
            if (!hit) continue;
            ++hwOpResolveHit;
            if (s0 && s0On && hires > 1u)
            {
                ++hwS0Resolves; bindMine();
                hwSyncRun(o, uint32_t(o.dx0), uint32_t(o.dy0), uint32_t(o.dx1 - o.dx0 + 1), uint32_t(o.dy1 - o.dy0 + 1), o.dz, true);
            }
            else hwResolveOne(o);
        }
    }
    HwRt *hwDirectFind(uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, bool grid)
    {
        if (!hwRtOn || !hwDirectOn() || hwMs || psm > 1u || !w || !h) return nullptr;
        const uint32_t N = std::max<uint32_t>(hires, 1u);
        if (N >= 2u ? ssk < N * N + 1u : (grid || ssk != 1u)) return nullptr;   // N x N: op 10 (grid) or op 7 (average); 1x: op 7 without AA
        for (HwRt &r : m_hwRts)
        {
            if ((r.fbp << 5) != fbpBlock || r.fbw != fbw || r.psm != psm || r.gen == 0 || ox + w > r.W || oy + h > r.H) continue;
            const Range dr = pageRange(psm, fbpBlock, fbw, ox + w - 1u, oy + h - 1u);
            bool fresh = true; for (uint32_t pg = dr.lo; pg < dr.hi && pg < 512u; ++pg) if (m_pgGen[pg] > r.gen) { fresh = false; break; }
            if (fresh) { ++hwDirectReads; return &r; }
        }
        ++hwDirectMiss;
        return nullptr;
    }
    void hwDirectRun(HwRt &r, uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, bool grid = true)
    {
        const uint32_t N = std::max<uint32_t>(hires, 1u);
        if (!grid && N >= 2u)
        {   // the 1x picture of an N x N target (op 7: samples averaged)
            bindMine();
            hwSyncTex(r.col, r.dep, r.zc);
            uint32_t P[16] = {3u, psm, fbpBlock, fbw, ox, oy, w, h, N};
            run(hwSync, P, (w * h + 63u) / 64u, 1, 1);
            glMemoryBarrier(0xFFFFFFFFu);
            return;
        }
        bindMine();
        hwSyncTex(r.col, r.dep, r.zc);
        uint32_t P[16] = {2u, psm, fbpBlock, fbw, ox, oy, w, h, N};
        run(hwSync, P, (w * h * N * N + 63u) / 64u, 1, 1);
        glMemoryBarrier(0xFFFFFFFFu);
    }
    // the shared depth buffer for a target: same zbp/zpsm/fbw; made larger (with every target using it) when a target needs more
    HwZ &hwDepth(const HwGl &g, uint32_t &W, uint32_t &H)
    {
        const uint32_t N = std::max<uint32_t>(hires, 1u);
        for (auto it = m_hwZs.begin(); it != m_hwZs.end(); ++it)
        {
            if (it->zbp != g.zbp || it->zpsm != g.zpsm || it->fbw != g.fbw) continue;
            if (it->W >= W && it->H >= H) { W = it->W; H = it->H; return *it; }
            W = std::max(W, it->W); H = std::max(H, it->H);
            for (size_t i = 0; i < m_hwRts.size();)
                if (m_hwRts[i].z == &*it) { hwResolveOne(m_hwRts[i]); glDeleteTextures(1, &m_hwRts[i].col); glDeleteFramebuffers(1, &m_hwRts[i].fbo); m_hwRts.erase(m_hwRts.begin() + long(i)); }
                else ++i;
            GLuint t[2] = {it->zc, it->dep}; glDeleteTextures(2, t); m_hwZs.erase(it); m_hwLast = nullptr; break;
        }
        if (m_hwZs.size() >= 8u)
        {   // drop the oldest depth buffer no target uses
            for (auto it = m_hwZs.begin(); it != m_hwZs.end(); ++it)
            {
                bool used = false; for (const HwRt &r : m_hwRts) used = used || r.z == &*it;
                if (!used) { GLuint t[2] = {it->zc, it->dep}; glDeleteTextures(2, t); m_hwZs.erase(it); break; }
            }
        }
        HwZ z; z.zbp = g.zbp; z.zpsm = g.zpsm; z.fbw = g.fbw; z.W = W; z.H = H; z.gen = 0;
        if (hwMs)
        {
            const GLenum MS = 0x9100 /* TEXTURE_2D_MULTISAMPLE */;
            if (hwZcopyOn()) glCreateTextures(MS, 1, &z.zc), glTextureStorage2DMultisample(z.zc, GLsizei(hwMs), 0x822E, GLsizei(W * N), GLsizei(H * N), 1);
            glCreateTextures(MS, 1, &z.dep); glTextureStorage2DMultisample(z.dep, GLsizei(hwMs), 0x8CAC, GLsizei(W * N), GLsizei(H * N), 1);
        }
        else
        {
            if (hwZcopyOn()) glCreateTextures(0x0DE1, 1, &z.zc), glTextureStorage2D(z.zc, 1, 0x822E /* R32F */, GLsizei(W * N), GLsizei(H * N));
            glCreateTextures(0x0DE1, 1, &z.dep); glTextureStorage2D(z.dep, 1, 0x8CAC /* DEPTH_COMPONENT32F */, GLsizei(W * N), GLsizei(H * N));
        }
        m_hwZs.push_back(z);
        return m_hwZs.back();
    }
    // a target as the source of hw_sync.comp: read as textures. No framebuffer stays bound, so what was drawn is there to be read.
    void hwSyncTex(GLuint col, GLuint dep, GLuint zc) { glBindFramebuffer(0x8D40, 0); glBindTextureUnit(4, col); glBindTextureUnit(5, hwZcopyOn() ? zc : dep); }
    // target -> GS memory
    void hwSyncRun(HwRt &r, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, bool dep, bool s0 = false)
    {
        if (!w || !h) return;
        hwSyncTex(r.col, r.dep, r.zc);
        uint32_t P[16] = {0u, r.psm, r.fbp << 5, r.fbw, x0, y0, w, h, std::max<uint32_t>(hires, 1u), r.zpsm, r.zbp << 5, dep ? 1u : 0u, 1u, r.zpsm == 0x31u ? 1u : 0u, s0 ? 1u : 0u};
        run(hwSync, P, (w * h + 63u) / 64u, 1, 1);
        glMemoryBarrier(0xFFFFFFFFu);
        ++hwResolves;
    }
    // 24 Dec 2026: GS memory -> target, drawn in one pass (colour and depth together) instead of stored by a compute shader plus a depth fill
    // (see hw_load.frag). The target's framebuffer and hwVao are bound afterwards; program, masks and depth state are the caller's again.
    void hwLoadRun(HwRt &r, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, bool dep, bool col)
    {
        if (!w || !h || (!dep && !col)) return;
        const uint32_t N = std::max<uint32_t>(hires, 1u);
        glBindFramebuffer(0x8D40, r.fbo); glBindVertexArray(hwVao); glViewport(0, 0, GLsizei(r.z->W * N), GLsizei(r.z->H * N));
        glEnable(0x0C11 /* SCISSOR_TEST */); glScissor(GLint(x0 * N), GLint(y0 * N), GLsizei(w * N), GLsizei(h * N));
        const GLboolean c = col ? 1 : 0, d = dep ? 1 : 0;
        glColorMaski(0, c, c, c, c); glColorMaski(1, d, d, d, d); glDisablei(0x0BE2 /* BLEND */, 0); glDisablei(0x0BE2, 1);
        if (dep) { glEnable(0x0B71 /* DEPTH_TEST */); glDepthFunc(0x0207 /* ALWAYS */); glDepthMask(1); } else glDisable(0x0B71);
        const uint32_t P[16] = {1u, r.psm, r.fbp << 5, r.fbw, x0, y0, w, h, N, r.zpsm, r.zbp << 5, dep ? 1u : 0u, col ? 1u : 0u, r.zpsm == 0x31u ? 1u : 0u, 0u, 0u};
        glUseProgram(hwLoad); glUniform1uiv(m_hwLoadP, 16, P);
        { const bool tq = tqBegin(6); glDrawArrays(4 /* TRIANGLES */, 0, 3); if (tq) glEndQuery(GL_TIME_ELAPSED); }
        glDisable(0x0C11);
        ++hwUploads;
    }
    void hwResolveOne(HwRt &r)
    {
        if (!r.dirty) return;
        r.dirty = false;
        bindMine();
        hwSyncRun(r, uint32_t(r.dx0), uint32_t(r.dy0), uint32_t(r.dx1 - r.dx0 + 1), uint32_t(r.dy1 - r.dy0 + 1), r.dz);
        r.dz = false;
    }
    void hwResolvePending(const HwRt *keep)
    {
        if (!hwRtOn) return;
        for (HwRt &r : m_hwRts) if (r.dirty && &r != keep) hwResolveOne(r);
    }
    static bool hwDateOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWDATE"); return !(e && *e == '0'); }(); return on && glCopyImageSubData; }
    static bool hwFbFetchOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWFBFETCH"); return !(e && *e == '0'); }() && glCopyImageSubData; return on; }
    static bool hwRtTexOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWRTTEX"); return !(e && *e == '0'); }(); return on; }
    // the colour target a texture can be read from directly (fresh: GS memory has nothing newer there), or null
    HwRt *hwRtTexFind(const HwGl &g, const HwRt *drawing)
    {
        if (g.rtTbp == ~0u) return nullptr;
        for (HwRt &o : m_hwRts)
        {
            if (&o == drawing || (o.fbp << 5) != g.rtTbp || !sameTexels(g.rtTbw, o.fbw, int(g.rtTw), int(g.rtTh)) || o.psm > 1u || o.gen == 0 || g.rtTw > o.W || g.rtTh > o.H) continue;
            const Range tr = pageRange(g.rtTpsm, g.rtTbp, g.rtTbw, g.rtTw - 1u, g.rtTh - 1u);
            bool fresh = true; for (uint32_t pg = tr.lo; pg < tr.hi && pg < 512u; ++pg) if (m_pgGen[pg] > o.gen) { fresh = false; break; }
            if (fresh) return &o;
        }
        return nullptr;
    }
    static bool hwSplitOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWSPLIT"); return !(e && *e == '0'); }(); return on; }
    // one primitive of the open pass on the compute path (its own tile list), GS memory must be current
    void computeOnePrim(uint32_t k)
    {
        std::vector<uint32_t> tiles, lists;
        const uint32_t *r = &m_primRect[size_t(k) * 4u];
        const bool exact = (r[0] & 0x80000000u) != 0u; const uint32_t rx0 = r[0] & 0x7FFFFFFFu;
        const uint32_t *pr = &m_prims[size_t(k) * PS];
        for (uint32_t ty = r[1]; ty <= r[3] && rx0 <= r[2]; ++ty)
            for (uint32_t tx = rx0; tx <= r[2]; ++tx)
                if (!exact || tileTouch(pr, tx, ty)) { tiles.push_back(tx); tiles.push_back(ty); tiles.push_back(uint32_t(lists.size())); tiles.push_back(1u); lists.push_back(k); }
        if (tiles.empty()) return;
        bindMine();
        upload(4, tiles); upload(5, lists);
        glMemoryBarrier(0xFFFFFFFFu);
        glUseProgram(raster);
        const bool tq = tqBegin(5);
        glDispatchCompute(GLuint(tiles.size() / 4u), 1, 1);
        if (tq) glEndQuery(GL_TIME_ELAPSED);
        glMemoryBarrier(0xFFFFFFFFu);
        dispatchedTiles += tiles.size() / 4u;
    }
    bool hwFlushPass(const std::vector<uint32_t> *cul = nullptr)
    {
        const HwGl &g0 = m_hwGl[0];
        bool zUsed = false; uint32_t H = 1;
        for (const HwGl &g : m_hwGl)
        {
            if (g.blend == 9u) { ++hwRej[3]; hwRejP[3] += m_hwLastNp; return false; }
            if (g.fbp != g0.fbp || g.fbw != g0.fbw || g.psm != g0.psm || g.zbp != g0.zbp || g.zpsm != g0.zpsm) { ++hwRej[4]; hwRejP[4] += m_hwLastNp; return false; }
            zUsed = zUsed || g.zwrite || g.zread; H = std::max(H, g.y1 + 1u);
        }
        if (g0.psm > 1u) { ++hwRej[5]; hwRejP[5] += m_hwLastNp; return false; }
        const uint32_t W = std::min<uint32_t>(g0.fbw * 64u, 2048u), N = std::max<uint32_t>(hires, 1u);
        H = std::min<uint32_t>(H, 2048u);
        HwRt &rt = hwTarget(g0, W, H); m_hwLast = &rt; m_hwGlZ = zUsed;
        if (!hwDirectOn()) hwResolvePending(&rt);   // other targets drawn but not written back: this pass may read them (textures) or overlap them
        else
        {   // 17 Dec evening: only the ones whose memory this pass really reads or writes (the two frame buffers take turns:
            // drawing the next frame no longer writes the shown one back). A shared depth buffer is the same texture, no hazard.
            for (HwRt &o : m_hwRts)
            {
                if (!o.dirty || &o == &rt) continue;
                const Range oc = pageRange(o.psm, o.fbp << 5, o.fbw, o.W - 1u, o.H - 1u);
                const bool oz = o.dz && o.z != rt.z; const Range ozr = pageRange(o.zpsm, o.zbp << 5, o.fbw, o.W - 1u, o.H - 1u);
                bool hit = false;
                for (const Range &r : m_reads) hit = hit || overlaps(r, oc) || (oz && overlaps(r, ozr));
                for (const Range &r : m_writes) hit = hit || overlaps(r, oc) || (oz && overlaps(r, ozr));
                if (hit) hwResolveOne(o);
            }
        }
        if (rt.dirty)
        {   // 17 Dec (j4810: scanner screen wrong with lazy write-back): the pass reads a texture inside this target's own memory
            // (another part of the same buffer, so not counted as feedback): GS memory must hold what was drawn there
            const Range own = pageRange(rt.psm, rt.fbp << 5, rt.fbw, rt.W - 1u, rt.H - 1u);
            for (const Range &r : m_reads) if (overlaps(r, own)) { hwResolveOne(rt); break; }
        }
        // GS memory newer than the target (compute passes, transfers, clears since the last sync)? then load it into the target
        // colour and the shared depth buffer each have their own sync state (17 Dec: shared depth, see HwZ)
        static const bool sharedZ = [] { const char *e = std::getenv("TS2_GS_HWSHAREDZ"); return !(e && *e == '0'); }();
        auto older = [&](const Range &r, uint64_t gen) { for (uint32_t pg = r.lo; pg < r.hi && pg < 512u; ++pg) if (m_pgGen[pg] > gen) return true; return false; };
        const Range zr = pageRange(rt.zpsm, rt.zbp << 5, rt.fbw, W - 1u, H - 1u);
        const bool colStale = rt.gen == 0 || older(pageRange(rt.psm, rt.fbp << 5, rt.fbw, W - 1u, H - 1u), rt.gen);
        const bool zStale = zUsed && (sharedZ ? (rt.z->gen == 0 || older(zr, rt.z->gen)) : (rt.gen == 0 || older(zr, rt.gen)));
        const bool stale = sharedZ ? (colStale || zStale) : (colStale || zStale);
        if (colStale) ++hwColUploads; if (zStale) ++hwZUploads;
        // What is loaded comes over everything in the target, so drawing that GS memory does not have yet is written back first (24 Dec 2026)
        if (colStale && rt.dirty) { hwResolveOne(rt); ++hwLoadSaves; }
        if (zStale) for (HwRt &o : m_hwRts) if (o.dirty && o.dz && o.z == rt.z) { hwResolveOne(o); ++hwLoadSaves; }
        bindMine();
        upload(2, m_prims); upload(3, m_states);
        glMemoryBarrier(0xFFFFFFFFu);
        glBindFramebuffer(0x8D40, rt.fbo); glViewport(0, 0, GLsizei(W * N), GLsizei(H * N)); glBindVertexArray(hwVao);
        if (stale)
        {
            if (sharedZ) hwLoadRun(rt, 0u, 0u, W, H, zStale, colStale); else hwLoadRun(rt, 0u, 0u, W, H, zUsed, true);
            glViewport(0, 0, GLsizei(W * N), GLsizei(H * N));
        }
        glUseProgram(hwDraw);
        const HwProg *cur = &m_hwGen;   // 19 Dec 2026: the program in use (generic or a specialised variant, hwProgFor)
        const float zsVal = rt.zpsm == 0x31u ? 1.0f / 16777216.0f : 1.0f / 4294967296.0f;
        glUniform2f(cur->target, float(W), float(H)); glUniform1f(cur->scale, float(N)); glUniform1f(cur->zs, zsVal);
        glEnable(0x0B71); glDisablei(0x0BE2, 1);
        const uint32_t np = uint32_t(m_prims.size() / PS);
        int bx0 = 1 << 30, by0 = 1 << 30, bx1 = -1, by1 = -1;
        size_t ci = 0;   // next odd primitive (split pass)
        int px0 = 1 << 30, py0 = 1 << 30, px1 = -1, py1 = -1;   // drawn in hardware since the last write-back (split pass)
        for (uint32_t i = 0; i < np;)
        {
            if (cul && ci < cul->size() && (*cul)[ci] == i)
            {   // the odd primitive: hardware drawing so far written back, the primitive on the compute path, its box loaded back
                glBindFramebuffer(0x8D40, 0); glMemoryBarrier(0xFFFFFFFFu);
                static const bool culBox = [] { const char *e = std::getenv("TS2_GS_HWCULBOX"); return !(e && *e == '0'); }();
                const int32_t *rb = (ci * 4u + 3u < m_hwCulRb.size()) ? &m_hwCulRb[ci * 4u] : nullptr;
                // 18 Dec 2026 evening (1x: garbage blocks at the radar, ammo digits and health arc, compute path clean): with the lazy
                // write-back (default since 17 Dec) the target can still hold drawing of EARLIER passes that GS memory does not have
                // yet. The odd primitive runs on the compute path on GS memory and its box is then loaded back into the target, so it
                // blended onto stale memory and that went back over the target. Pending drawing where the primitive reads and draws
                // is written back first. TS2_GS_HWSPLITFIX=0 = old.
                static const bool splitFix = [] { const char *e = std::getenv("TS2_GS_HWSPLITFIX"); return !(e && *e == '0'); }();   // 23 Dec: on (needed for a right picture; split passes have become rare, TS2_GS_HWSPLITFIX=0 = off)
                if (splitFix && rt.dirty)
                {
                    const uint32_t *pr0 = &m_prims[size_t(i) * PS];
                    const bool known = rb && rb[2] >= 0;
                    const int bxs[2][4] = {{known ? rb[0] : 0, known ? rb[1] : 0, known ? rb[2] : int(W) - 1, known ? rb[3] : int(H) - 1}, {int(pr0[2]), int(pr0[3]), int(pr0[4]), int(pr0[5])}};
                    for (const auto &q : bxs)
                    {
                        const int x0 = std::max({rt.dx0, q[0], 0}), y0 = std::max({rt.dy0, q[1], 0}), x1 = std::min({rt.dx1, q[2], int(W) - 1}), y1 = std::min({rt.dy1, q[3], int(H) - 1});
                        if (x1 >= x0 && y1 >= y0) { hwSyncRun(rt, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), rt.dz); ++culPendingFix; }
                    }
                }
                if (px1 >= 0 && culBox && rb && rb[2] >= 0)
                {   // 17 Dec evening: only where the primitive reads (its texel box) and draws (its box), clipped to what the hardware
                    // drew since the last full write-back; the rest stays pending (the union is kept, written back at the end)
                    ++culBoxKnown;
                    const uint32_t *pr = &m_prims[size_t(i) * PS];
                    const int bx[2][4] = {{rb[0], rb[1], rb[2], rb[3]}, {int(pr[2]), int(pr[3]), int(pr[4]), int(pr[5])}};
                    for (const auto &q : bx)
                    {
                        const int x0 = std::max({px0, q[0], 0}), y0 = std::max({py0, q[1], 0}), x1 = std::min({px1, q[2], int(W) - 1}), y1 = std::min({py1, q[3], int(H) - 1});
                        if (x1 >= x0 && y1 >= y0) hwSyncRun(rt, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), zUsed);
                    }
                }
                else if (px1 >= 0)
                {   // only what the hardware drew since the last write-back (j4831: the whole union each time cost 6x more than it saved)
                    ++culBoxUnknown;
                    const int x0 = std::max(px0, 0), y0 = std::max(py0, 0), x1 = std::min(px1, int(W) - 1), y1 = std::min(py1, int(H) - 1);
                    if (x1 >= x0 && y1 >= y0) hwSyncRun(rt, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), zUsed);
                    px0 = py0 = 1 << 30; px1 = py1 = -1;
                }
                computeOnePrim(i);
                const uint32_t *r = &m_prims[size_t(i) * PS];
                const int x0 = std::max(int(r[2]), 0), y0 = std::max(int(r[3]), 0), x1 = std::min(int(r[4]), int(W) - 1), y1 = std::min(int(r[5]), int(H) - 1);
                glBindVertexArray(hwVao);
                if (x1 >= x0 && y1 >= y0)
                {
                    hwLoadRun(rt, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), zUsed, true);
                    bx0 = std::min(bx0, x0); by0 = std::min(by0, y0); bx1 = std::max(bx1, x1); by1 = std::max(by1, y1);
                }
                glBindFramebuffer(0x8D40, rt.fbo); glViewport(0, 0, GLsizei(W * N), GLsizei(H * N));
                glUseProgram(hwDraw); cur = &m_hwGen;
                glUniform2f(cur->target, float(W), float(H)); glUniform1f(cur->scale, float(N)); glUniform1f(cur->zs, zsVal);
                glEnable(0x0B71); glDisablei(0x0BE2, 1);
                ++ci; ++i; continue;
            }
            const uint32_t si = m_prims[size_t(i) * PS + 1u];
            uint32_t j = i + 1u; while (j < np && m_prims[size_t(j) * PS + 1u] == si && !(cul && ci < cul->size() && (*cul)[ci] == j)) ++j;
            const HwGl &g = m_hwGl[si];
            const uint32_t *swp = &m_states[size_t(si) * SS];
            const bool texOn = m_hwGen.tex >= 0 && hwTexBind(swp, -1);
            HwRt *rtSrc = m_hwGen.rt >= 0 ? hwRtTexFind(g, &rt) : nullptr;
            // 23 Dec 2026 (p50): three kinds of runs need the target as it stands right before a primitive: the texture is the pixel itself
            // (fbRead), the texture is the frame at another place (selfTex), the target's alpha is tested (date). One way for all:
            // the boxes they read are copied into one scratch texture, then the draw. No feedback loop, no barrier.
            const bool selfRead = g.selfTex && m_hwGen.rt >= 0, copyRun = g.fbRead || g.date != 0u || selfRead;
            if (copyRun)
            {
                const GLsizei tw = GLsizei(rt.W * N), th = GLsizei(rt.H * N);
                if (!m_fbCopyTex || m_fbCopyW < tw || m_fbCopyH < th)
                {   // it only grows (targets of different sizes take turns)
                    m_fbCopyW = std::max(m_fbCopyW, tw); m_fbCopyH = std::max(m_fbCopyH, th);
                    if (m_fbCopyTex) glDeleteTextures(1, &m_fbCopyTex);
                    glCreateTextures(0x0DE1, 1, &m_fbCopyTex); glTextureStorage2D(m_fbCopyTex, 1, hwColFmt(), m_fbCopyW, m_fbCopyH);
                }
                if (selfRead) { m_selfRt.col = m_fbCopyTex; m_selfRt.W = uint32_t(m_fbCopyW) / N; m_selfRt.H = uint32_t(m_fbCopyH) / N; rtSrc = &m_selfRt; ++hwSelfTexRuns; }
            }
            {
                uint32_t kinds = 0; for (uint32_t k = i; k < j; ++k) kinds |= 1u << (m_prims[size_t(k) * PS] & 3u);
                const int fwhy = m_hwFast.p.pr != 0u ? hwFastWhyOf(swp, kinds, texOn, rtSrc != nullptr, g) : FW_N;
                const bool fast = fwhy == FW_OK;
                if (fwhy < FW_N) hwFastWhy[fwhy] += j - i;
                const bool fastSp = fast && (g.fbRead || g.afail != 0u);   // 23 Dec 2026: the special kinds take the second program
                const HwProg &P = fast ? (fastSp ? m_hwFast.ps : m_hwFast.p) : hwProgFor(hwSpecKey(swp, kinds, texOn, rtSrc != nullptr, g.fbRead));
                if (&P != cur) { cur = &P; glUseProgram(P.pr); glUniform2f(P.target, float(W), float(H)); glUniform1f(P.scale, float(N)); glUniform1f(P.zs, zsVal); }
                if (fast) { uint32_t fw[18]; hwFastWords(swp, kinds == 2u, fw); glUniform1uiv(fastSp ? m_hwFast.fws : m_hwFast.fw, 18, fw); ++hwFastRuns; hwFastPrims += j - i; if (fastSp) hwFastSpPrims += j - i; } else hwFullPrims += j - i;
            }
            if (cur->tex >= 0) glUniform1ui(cur->tex, texOn ? 1u : 0u);
            if (g.blend == 0u || (g.blend & 0x20010u) == 0x20000u) glDisablei(0x0BE2, 0);   // (0x20000: the shader has multiplied; 0x10: plus the target)
            else if ((g.blend & 0x20000u) != 0u) { glEnablei(0x0BE2, 0); glBlendEquationSeparate(0x8006, 0x8006); glBlendFuncSeparate(1, 1, 1, 0); }
            else
            {
                glEnablei(0x0BE2, 0);
                const uint32_t b = g.blend, cs = (b >> 12) & 3u;
                const GLenum X = cs == 0u ? 0x0302 /* SRC_ALPHA */ : cs == 1u ? 0x0304 /* DST_ALPHA */ : 0x8003 /* CONSTANT_ALPHA */;
                const GLenum IX = cs == 0u ? 0x0303 : cs == 1u ? 0x0305 : 0x8004;
                auto fac = [&](uint32_t f) -> GLenum { return f == 0u ? 0u : f == 1u ? 1u : f == 2u ? X : IX; };
                const uint32_t eq = (b >> 8) & 3u;
                glBlendEquationSeparate(eq == 0u ? 0x8006 /* ADD */ : eq == 1u ? 0x800A /* SUBTRACT */ : 0x800B /* REVERSE_SUBTRACT */, 0x8006);
                if (cs == 2u) glBlendColor(0, 0, 0, g.fix);
                if ((b & 0x10000u) != 0u) glBlendFuncSeparate(0x0306 /* DST_COLOR */, 1, 1, 0); else   // Cd * (1 + C)
                glBlendFuncSeparate(fac(b & 3u), fac((b >> 4) & 3u), 1, 0);
            }
            glDepthFunc(g.zfunc == 2u ? 0x0206 /* GEQUAL */ : g.zfunc == 3u ? 0x0204 /* GREATER */ : 0x0207);
            glDepthMask(g.zwrite ? 1 : 0);
            glColorMaski(0, (g.cmask & 1u) != 0u, (g.cmask & 2u) != 0u, (g.cmask & 4u) != 0u, (g.cmask & 8u) != 0u && !g.amask); glColorMaski(1, g.zwrite ? 1 : 0, 0, 0, 0);
            glUniform1ui(cur->first, i);
            glUniform1ui(cur->at, g.afail ? 1u : 0u);
            if (cur->fb >= 0) glUniform1ui(cur->fb, g.fbRead ? 1u : 0u);
            if (m_hwGen.rt >= 0)
            {
                HwRt *src = rtSrc;
                if (g.rtTbp != ~0u) { if (src) ++hwRtTexRuns; else ++hwRtTexMiss; }
                if (cur->rt >= 0) glUniform1ui(cur->rt, src ? 1u : 0u);
                if (src)
                {
                    glTextureParameteri(src->col, 0x2801 /* MIN */, 0x2601 /* LINEAR */); glTextureParameteri(src->col, 0x2800 /* MAG */, 0x2601);
                    glTextureParameteri(src->col, 0x2802, 0x812F); glTextureParameteri(src->col, 0x2803, 0x812F);
                    glBindTextureUnit(3, src->col); glUniform2f(cur->rtSz, float(src->W), float(src->H));
                }
            }
            if (cur->date >= 0) glUniform1ui(cur->date, uint32_t(g.date));
            if (copyRun)
            {   // primitives whose boxes were not drawn over by an earlier one since the last copy read the same as one by one: one draw for them
                glBindTextureUnit(2, m_fbCopyTex);
                auto copyBox = [&](int x0, int y0, int x1, int y1)
                {
                    x0 = std::max(x0, 0); y0 = std::max(y0, 0); x1 = std::min(x1, int(rt.W) - 1); y1 = std::min(y1, int(rt.H) - 1);
                    if (x1 < x0 || y1 < y0) return;
                    glCopyImageSubData(rt.col, 0x0DE1, 0, GLint(x0 * N), GLint(y0 * N), 0, m_fbCopyTex, 0x0DE1, 0, GLint(x0 * N), GLint(y0 * N), 0,
                                       GLsizei((x1 - x0 + 1) * N), GLsizei((y1 - y0 + 1) * N), 1);
                };
                const auto hits = [](const std::array<int, 4> &a, const std::array<int, 4> &b) { return a[0] <= b[2] && b[0] <= a[2] && a[1] <= b[3] && b[1] <= a[3]; };
                const bool ownPixel = g.fbRead || g.date != 0u;
                m_stripBox.clear(); m_stripRead.clear(); uint32_t run0 = i;
                auto drawStrips = [&](uint32_t bis)
                {
                    for (size_t k = 0; k < m_stripBox.size(); ++k)
                    {
                        const auto &d = m_stripBox[k];
                        if (!selfRead) { copyBox(d[0], d[1], d[2], d[3]); continue; }
                        const auto &q = m_stripRead[k];
                        if (!ownPixel) copyBox(q[0], q[1], q[2], q[3]);
                        else if (hits(d, q)) copyBox(std::min(d[0], q[0]), std::min(d[1], q[1]), std::max(d[2], q[2]), std::max(d[3], q[3]));
                        else { copyBox(d[0], d[1], d[2], d[3]); copyBox(q[0], q[1], q[2], q[3]); }
                    }
                    glDrawArrays(4, GLint((run0 - i) * 6u), GLsizei((bis - run0) * 6u)); ++hwFbFetchDraws;
                    m_stripBox.clear(); m_stripRead.clear(); run0 = bis;
                };
                for (uint32_t k = i; k < j; ++k)
                {
                    const uint32_t *r = &m_prims[size_t(k) * PS];
                    const std::array<int, 4> d{int(r[2]), int(r[3]), int(r[4]), int(r[5])}; std::array<int, 4> q = d;
                    if (selfRead)
                    {
                        const int32_t *rb = size_t(k) * 4u + 3u < m_passRb.size() ? &m_passRb[size_t(k) * 4u] : nullptr;
                        if (rb && rb[2] >= 0) q = {rb[0], rb[1], rb[2], rb[3]}; else { q = {0, 0, int(rt.W) - 1, int(rt.H) - 1}; ++hwSelfTexWhole; }
                    }
                    bool hit = false;
                    for (const auto &bx : m_stripBox) if ((ownPixel && hits(bx, d)) || (selfRead && hits(bx, q))) { hit = true; break; }
                    if (hit) drawStrips(k);
                    m_stripBox.push_back(d); m_stripRead.push_back(q);
                }
                drawStrips(j);
                ++hwFbCopyRuns;
                if (cur->fb >= 0) glUniform1ui(cur->fb, 0u);
                if (cur->date >= 0) glUniform1ui(cur->date, 0u);
                for (uint32_t k = i; k < j; ++k) { const uint32_t *r = &m_prims[size_t(k) * PS]; bx0 = std::min(bx0, int(r[2])); by0 = std::min(by0, int(r[3])); bx1 = std::max(bx1, int(r[4])); by1 = std::max(by1, int(r[5]));
                                                   px0 = std::min(px0, int(r[2])); py0 = std::min(py0, int(r[3])); px1 = std::max(px1, int(r[4])); py1 = std::max(py1, int(r[5])); }
                i = j; continue;
            }
            const bool tq = timing; if (tq) { if (qUsed == queries.size()) { queries.resize(queries.size() + 256); qFeedback.resize(queries.size()); glGenQueries(256, queries.data() + qUsed); } qFeedback[qUsed] = 4;
                if (drawProf()) { if (qMeta.size() < queries.size()) qMeta.resize(queries.size()); double ar = 0; for (uint32_t k = i; k < j; ++k) { const uint32_t *r = &m_prims[size_t(k) * PS]; ar += double(std::max(0, int(r[4]) - int(r[2]) + 1)) * double(std::max(0, int(r[5]) - int(r[3]) + 1)); }
                                  qMeta[qUsed] = {(g.blend & 0xFFFFu) | (g.afail ? 0x10000u : 0u) | (g.zread ? 0x20000u : 0u) | (g.zwrite ? 0x40000u : 0u) | (g.amask ? 0x80000u : 0u), j - i, ar}; }
                glBeginQuery(GL_TIME_ELAPSED, queries[qUsed++]); }
            glDrawArrays(4, 0, GLsizei((j - i) * 6u));
            if (g.afail)
            {   // the failing fragments with the GS fail mode: 1 colour only, 2 depth only, 3 RGB only (like PCSX2's hardware renderer)
                const bool col = g.afail != 2u, rgb = col, a = g.afail == 1u && !g.amask && (g.cmask & 8u), zw = g.afail == 2u && g.zwrite;
                glColorMaski(0, rgb && (g.cmask & 1u), rgb && (g.cmask & 2u), rgb && (g.cmask & 4u), a); glColorMaski(1, zw, 0, 0, 0); glDepthMask(zw ? 1 : 0);
                glUniform1ui(cur->at, 2u);
                glDrawArrays(4, 0, GLsizei((j - i) * 6u));
                (void)col;
            }
            if (tq) glEndQuery(GL_TIME_ELAPSED);
            for (uint32_t k = i; k < j; ++k) { const uint32_t *r = &m_prims[size_t(k) * PS]; bx0 = std::min(bx0, int(r[2])); by0 = std::min(by0, int(r[3])); bx1 = std::max(bx1, int(r[4])); by1 = std::max(by1, int(r[5]));
                                               px0 = std::min(px0, int(r[2])); py0 = std::min(py0, int(r[3])); px1 = std::max(px1, int(r[4])); py1 = std::max(py1, int(r[5])); }
            i = j;
        }
        glBindFramebuffer(0x8D40, 0);
        glMemoryBarrier(0xFFFFFFFFu);
        if (cul) { bx0 = px0; by0 = py0; bx1 = px1; by1 = py1; }   // split pass: everything before the last odd primitive is written back already
        bx0 = std::max(bx0, 0); by0 = std::max(by0, 0); bx1 = std::min(bx1, int(W) - 1); by1 = std::min(by1, int(H) - 1);
        if (bx1 >= bx0 && by1 >= by0)
        {   // 17 Dec (j4801: a write-back after every pass, 2453 in 108 s, made the new path 31 % slower at 3x): only noted here,
            // written back once something else needs GS memory (hwResolvePending). TS2_GS_HWLAZY=0: right away as before.
            if (!rt.dirty) { rt.dx0 = bx0; rt.dy0 = by0; rt.dx1 = bx1; rt.dy1 = by1; }
            else { rt.dx0 = std::min(rt.dx0, bx0); rt.dy0 = std::min(rt.dy0, by0); rt.dx1 = std::max(rt.dx1, bx1); rt.dy1 = std::max(rt.dy1, by1); }
            rt.dirty = true; rt.dz = rt.dz || zUsed;
            // default off (j4807: no measurable gain; j4810: the frame snapshot for self-reading primitives copied memory
            // before the write-back = wrong scanner screen). TS2_GS_HWLAZY=1 on, for research.
            // 17 Dec evening: on together with the direct display read-out (the shown picture no longer forces a write-back every
            // frame, so a write-back is only done when something really reads GS memory). TS2_GS_HWLAZY=0/1 forces it.
            static const bool lazy = [] { const char *e = std::getenv("TS2_GS_HWLAZY"); return e && *e ? *e == '1' : hwDirectOn(); }();
            if (!lazy) hwResolveOne(rt);
        }
        return true;
    }

    // ---- memory operations ----
    // A memory operation runs right away on the GPU, ahead of the primitives still queued in the open pass. That is only
    // allowed when it touches nothing those primitives read or write; otherwise the pass is drawn first.
    bool touchesPass(const Range &r, bool readsOnly)
    {
        for (auto &b : m_writes) if (overlaps(r, b)) return true;
        if (!readsOnly) for (auto &b : m_reads) if (overlaps(r, b)) return true;
        return false;
    }
    void op(uint32_t (&p)[16], uint32_t threads, bool needFlush = true)
    {
        TCat tcat_(this, 2);
        if (needFlush && !m_prims.empty()) { ++flushWhy[3]; static int shown = 0; if (std::getenv("TS2GS_WHY") && shown < 20) { ++shown; std::printf("op %u flush\n", p[0]); } }
        if (needFlush) flush();
        // 17 Dec: memory operations see GS memory with the hardware targets written back. Ops that only work on the shown
        // picture or decoded textures (6 CLUT reset, 12..18) do not touch GS memory: no write-back for them (direct display path)
        if (!hwDirectOn()) hwResolvePending(nullptr);
        else if (!(p[0] == 6u || (p[0] >= 12u && p[0] <= 18u)))
        {   // with a known range only the targets it touches (texture uploads every frame no longer write the frame back)
            if (m_opR[0]) { const uint64_t h0 = hwOpResolveHit; hwResolveTouching(*m_opR[0], p[0] == 9u); if (m_opR[1]) hwResolveTouching(*m_opR[1], p[0] == 9u); if (hwOpResolveHit != h0) ++m_opHitBy[p[0] & 31u]; }
            else { ++hwOpResolveAll; ++m_opAllBy[p[0] & 31u]; hwResolvePending(nullptr); }
        }
        m_opR[0] = m_opR[1] = nullptr;
        m_cacheValid = false;   // memory changed: the next primitive takes the full path (decoded copy, hazards)
        p[15] = m_clutSlot;
        if (threads == 0) return;
        bindMine();
        ++opCount; ++opHist[p[0] & 15u];
        run(ops, p, (threads + 63u) / 64u, 1, 1);
    }
    void setData(const void *d, size_t n) { ++dataUploads; dataBytes += n; std::vector<uint8_t> v(std::max<size_t>(16, (n + 3) & ~size_t(3)), 0); std::memcpy(v.data(), d, n); bData(6, v.size(), v.data()); }

    // 23 Dec 2026 (w084: the Temporal Uplink map, a 128x128 copy out of the frame in every story picture, cut the picture
    // into 6 passes and cost 24 ms of this thread on Windows): a local -> local copy whose source is a colour target that
    // holds the newest contents of its memory is done on the GPU. The destination becomes a colour target of its own
    // (texels copied at the full resolution, pending like any drawn target); draws that use it as a texture read it
    // through hwRtTexFind. Only whole 32/24-bit copies to a block-aligned start with no flip; everything else as before.
    // TS2_GS_HWLCOPY=0 = as before.
    uint64_t hwLcGpu = 0, hwLcOld = 0, hwLcWhy[4] = {};
    HwRt m_selfRt; uint64_t hwSelfTexPrims = 0, hwSelfTexRuns = 0;
    static bool hwSelfTexOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWSELFTEX"); return !(e && *e == '0'); }(); return on; }
    static bool hwLocalCopyOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWLCOPY"); return !(e && *e == '0'); }(); return on; }
    bool hwLocalCopy(const GSTransferCommand &c, const Range &src, const Range &dst)
    {
        const uint32_t spsm = c.bitbltbuf.spsm, dpsm = c.bitbltbuf.dpsm, sbw = std::max<uint32_t>(c.bitbltbuf.sbw, 1u), dbw = std::max<uint32_t>(c.bitbltbuf.dbw, 1u);
        const uint32_t w = c.trxreg.rrw, h = c.trxreg.rrh, sx = c.trxpos.ssax, sy = c.trxpos.ssay;
        if (vk || !hwRtOn || hwMs || !hwLocalCopyOn() || !hwRtTexOn() || !glCopyImageSubData || spsm > 1u || dpsm != spsm || c.trxpos.dir != 0u || !w || !h
            || (c.bitbltbuf.dbp & 31u) != 0u || c.trxpos.dsax != 0u || c.trxpos.dsay != 0u || w > dbw * 64u || overlaps(src, dst)) { ++hwLcOld; ++hwLcWhy[0]; return false; }
        flush();   // the copy sees what the open pass drew
        int si = -1;
        for (size_t i = 0; i < m_hwRts.size() && si < 0; ++i)
        {
            const HwRt &o = m_hwRts[i];
            if ((o.fbp << 5) != c.bitbltbuf.sbp || o.fbw != sbw || o.psm != spsm || o.gen == 0 || sx + w > o.W || sy + h > o.H) continue;
            bool fresh = true; for (uint32_t pg = src.lo; pg < src.hi && pg < 512u; ++pg) if (m_pgGen[pg] > o.gen) { fresh = false; break; }
            if (fresh) si = int(i);
        }
        if (si < 0)
        {   // no target holds the newest source
            ++hwLcOld; ++hwLcWhy[1]; return false;
        }
        for (const HwRt &o : m_hwRts)
        {   // another pending target in the destination memory would be written back over the copy later
            if (!o.dirty || ((o.fbp << 5) == c.bitbltbuf.dbp && o.fbw == dbw && o.psm == dpsm && o.zbp == 0x1FFu && o.zpsm == 0x30u)) continue;   // (only the copy's own target; the same memory with another depth buffer is a different one)
            if (overlaps(dst, pageRange(o.psm, o.fbp << 5, o.fbw, o.W - 1u, o.H - 1u)) || (o.dz && overlaps(dst, pageRange(o.zpsm, o.zbp << 5, o.fbw, o.W - 1u, o.H - 1u)))) { ++hwLcOld; ++hwLcWhy[2]; return false; }
        }
        const uint32_t sFbp = m_hwRts[size_t(si)].fbp, sZbp = m_hwRts[size_t(si)].zbp, sZpsm = m_hwRts[size_t(si)].zpsm;
        HwGl g{}; g.fbp = c.bitbltbuf.dbp >> 5; g.fbw = dbw; g.psm = dpsm; g.zbp = 0x1FFu; g.zpsm = 0x30u;   // (a depth buffer of its own that nothing reads)
        HwRt *d = &hwTarget(g, w, h);   // (may move the list: the source is looked up again)
        const HwRt *s = nullptr;
        for (const HwRt &o : m_hwRts) if (o.fbp == sFbp && o.fbw == sbw && o.psm == spsm && o.zbp == sZbp && o.zpsm == sZpsm) { s = &o; break; }
        if (!s || s == d || d->W < w || d->H < h) { ++hwLcOld; ++hwLcWhy[3]; return false; }
        if (d->W > w || d->H > h)
        {   // G1: an older, larger target: outside the copied box it must hold what GS memory holds, or the whole copy goes the way before
            bool step = d->gen != 0; const Range all = pageRange(d->psm, d->fbp << 5, d->fbw, d->W - 1u, d->H - 1u);
            for (uint32_t pg = all.lo; step && pg < all.hi && pg < 512u; ++pg) step = m_pgGen[pg] <= d->gen;
            if (!step) { ++hwLcOld; ++hwLcWhy[3]; return false; }
        }
        const uint32_t N = std::max<uint32_t>(hires, 1u);
        glCopyImageSubData(s->col, 0x0DE1 /* TEXTURE_2D */, 0, GLint(sx * N), GLint(sy * N), 0, d->col, 0x0DE1, 0, 0, 0, 0, GLsizei(w * N), GLsizei(h * N), 1);
        markWritten(dst);
        d->gen = m_pgCounter;   // the target holds the newest contents of the destination memory
        if (!d->dirty) { d->dx0 = 0; d->dy0 = 0; d->dx1 = int(w) - 1; d->dy1 = int(h) - 1; }
        else { d->dx0 = 0; d->dy0 = 0; d->dx1 = std::max(d->dx1, int(w) - 1); d->dy1 = std::max(d->dy1, int(h) - 1); }
        d->dirty = true;
        m_hwLast = nullptr; m_cacheValid = false;
        ++hwLcGpu;
        return true;
    }
    void beginTransfer(const GSTransferCommand &c)
    {
        TCat tcat_(this, 4);
        m_tr = c; m_dir = c.direction; m_total = uint32_t(c.trxreg.rrw) * c.trxreg.rrh; m_copied = 0;
        {   // TS2GS_XFERLOG=n (research): transfers, filtered by destination block range TS2GS_XFERLOG_DBP=lo,hi
            static int left = [] { const char *e = std::getenv("TS2GS_XFERLOG"); return e ? std::atoi(e) : 0; }();
            static long lo = -1, hi = -1; static bool init = false;
            if (!init) { init = true; if (const char *e = std::getenv("TS2GS_XFERLOG_DBP")) std::sscanf(e, "%ld,%ld", &lo, &hi); }
            if (left > 0 && (lo < 0 || (long(c.bitbltbuf.dbp) >= lo && long(c.bitbltbuf.dbp) <= hi) || (c.direction >= 1u && long(c.bitbltbuf.sbp) >= lo && long(c.bitbltbuf.sbp) <= hi)))
            { --left; std::fprintf(stderr, "[xfer] dir %u spsm %u sbp %u sbw %u dpsm %u dbp %u dbw %u rr %ux%u src %u,%u dst %u,%u\n", c.direction, unsigned(c.bitbltbuf.spsm), unsigned(c.bitbltbuf.sbp), unsigned(c.bitbltbuf.sbw),
                unsigned(c.bitbltbuf.dpsm), unsigned(c.bitbltbuf.dbp), unsigned(c.bitbltbuf.dbw), unsigned(c.trxreg.rrw), unsigned(c.trxreg.rrh), unsigned(c.trxpos.ssax), unsigned(c.trxpos.ssay), unsigned(c.trxpos.dsax), unsigned(c.trxpos.dsay)); }
        }
        if (c.direction == 2u)
        {
            if (m_total == 0) { m_dir = 3; return; }
            bData(7, size_t(m_total) * 4u, nullptr);
            uint32_t p[16] = {1u, c.bitbltbuf.spsm, c.bitbltbuf.sbp, std::max<uint32_t>(c.bitbltbuf.sbw, 1u), c.bitbltbuf.dpsm, c.bitbltbuf.dbp,
                              std::max<uint32_t>(c.bitbltbuf.dbw, 1u), c.trxreg.rrw, c.trxreg.rrh, c.trxpos.ssax, c.trxpos.ssay, c.trxpos.dsax, c.trxpos.dsay, c.trxpos.dir};
            const Range src = pageRange(c.bitbltbuf.spsm, c.bitbltbuf.sbp, std::max<uint32_t>(c.bitbltbuf.sbw, 1u), c.trxpos.ssax + c.trxreg.rrw - 1u, c.trxpos.ssay + c.trxreg.rrh - 1u);
            const Range dst = pageRange(c.bitbltbuf.dpsm, c.bitbltbuf.dbp, std::max<uint32_t>(c.bitbltbuf.dbw, 1u), c.trxpos.dsax + c.trxreg.rrw - 1u, c.trxpos.dsay + c.trxreg.rrh - 1u);
            if (!hwLocalCopy(c, src, dst))
            {
                const bool nf = touchesPass(src, true) || touchesPass(dst, false);
                m_opR[0] = &src; m_opR[1] = &dst; op(p, m_total, nf); p[0] = 2u; m_opR[0] = &src; m_opR[1] = &dst; op(p, m_total, false); markWritten(dst);
            }
            {   // TS2GS_COPYPNG=dbp,n (16 Dec, radar/minigame research): after a local copy to block dbp, the source and destination
                // rectangles as GPU memory holds them (sample 0), written as PPM to TS2GS_COPYPNG_DIR (default /tmp)
                static long cDbp = -1; static int cLeft = 0; static bool cInit = false;
                if (!cInit) { cInit = true; if (const char *e = std::getenv("TS2GS_COPYPNG")) std::sscanf(e, "%ld,%d", &cDbp, &cLeft); }
                if (cLeft > 0 && long(c.bitbltbuf.dbp) == cDbp)
                {
                    --cLeft; flush(); std::vector<uint8_t> m; readVram(m);
                    const char *dir = std::getenv("TS2GS_COPYPNG_DIR"); static int nr = 0; ++nr;
                    auto dump = [&](const char *tag, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x0, uint32_t y0) {
                        char fn[512]; std::snprintf(fn, sizeof fn, "%s/copy_%03d_%s_bp%u.ppm", dir ? dir : "/tmp", nr, tag, bp);
                        FILE *f = std::fopen(fn, "wb"); if (!f) return;
                        const uint32_t W = c.trxreg.rrw, H = c.trxreg.rrh; std::fprintf(f, "P6\n%u %u\n255\n", W, H);
                        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x)
                        {
                            uint32_t ba, bs, bz; repl::locate(psm, bp, bw, x0 + x, y0 + y, ba, bs, bz);
                            uint32_t v = 0; std::memcpy(&v, m.data() + (ba & ~3u), 4);
                            const uint8_t rgb[3] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16)}; std::fwrite(rgb, 1, 3, f);
                        }
                        std::fclose(f);
                        uint32_t amin = 255, amax = 0; uint64_t asum = 0, n80 = 0;
                        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x)
                        { uint32_t ba, bs, bz; repl::locate(psm, bp, bw, x0 + x, y0 + y, ba, bs, bz); const uint32_t a = m[(ba & ~3u) + 3];
                          amin = std::min(amin, a); amax = std::max(amax, a); asum += a; n80 += a >= 0x80u; }
                        std::fprintf(stderr, "[copypng] %s bp %u alpha min %u max %u mean %.1f (>=0x80: %llu of %u)\n", tag, bp, amin, amax, double(asum) / double(W * H), (unsigned long long)n80, W * H); };
                    dump("src", c.bitbltbuf.spsm, c.bitbltbuf.sbp, std::max<uint32_t>(c.bitbltbuf.sbw, 1u), c.trxpos.ssax, c.trxpos.ssay);
                    dump("dst", c.bitbltbuf.dpsm, c.bitbltbuf.dbp, std::max<uint32_t>(c.bitbltbuf.dbw, 1u), c.trxpos.dsax, c.trxpos.dsay);
                    if (g_mapZbp >= 0)
                    {   // depth values in the map area (x 128-309, y 0-181) as GPU memory holds them
                        uint32_t zmin = ~0u, zmax = 0u;
                        for (uint32_t y = 0; y < 182; y += 3) for (uint32_t x = 128; x < 310; x += 3)
                        { uint32_t ba, bs, bz; repl::locate(uint32_t(g_mapZpsm), uint32_t(g_mapZbp) << 5, uint32_t(g_mapFbw), x, y, ba, bs, bz);
                          uint32_t v = 0; std::memcpy(&v, m.data() + (ba & ~3u), 4); if (bz == 2) v = (ba & 2u) ? (v >> 16) : (v & 0xFFFFu); else if (g_mapZpsm == 49) v &= 0xFFFFFFu;
                          zmin = std::min(zmin, v); zmax = std::max(zmax, v); }
                        std::fprintf(stderr, "[copypng] map depth zbp %d zpsm %d: min %08x max %08x\n", g_mapZbp, g_mapZpsm, zmin, zmax);
                    }
                    std::fprintf(stderr, "[copypng] %d written (sbp %u -> dbp %u)\n", nr, unsigned(c.bitbltbuf.sbp), unsigned(c.bitbltbuf.dbp));
                }
            }
            if (shadowData())
            {   // local -> local in the CPU copy too; what came from drawn pages counts as drawn
                auto &sh = m_repl.sh; sh.bump(); m_replMarked.clear();
                const uint32_t rrw = c.trxreg.rrw, rrh = c.trxreg.rrh, sbw = std::max<uint32_t>(c.bitbltbuf.sbw, 1u), dbw = std::max<uint32_t>(c.bitbltbuf.dbw, 1u);
                std::vector<uint32_t> tmp(m_total); std::vector<uint8_t> dr(m_total);
                for (uint32_t i = 0; i < m_total; ++i)
                {
                    uint32_t x = i % rrw, y = i / rrw;
                    if (c.trxpos.dir & 2u) x = rrw - x - 1u;
                    if (c.trxpos.dir & 1u) y = rrh - y - 1u;
                    tmp[i] = sh.rd(c.bitbltbuf.spsm, c.bitbltbuf.sbp, sbw, x + c.trxpos.ssax, y + c.trxpos.ssay);
                    uint32_t ba, bs, bz; repl::locate(c.bitbltbuf.spsm, c.bitbltbuf.sbp, sbw, x + c.trxpos.ssax, y + c.trxpos.ssay, ba, bs, bz);
                    dr[i] = sh.drawn[ba >> 13];
                }
                for (uint32_t i = 0; i < m_total; ++i)
                {
                    uint32_t x = i % rrw, y = i / rrw;
                    if (c.trxpos.dir & 2u) x = rrw - x - 1u;
                    if (c.trxpos.dir & 1u) y = rrh - y - 1u;
                    sh.wr(c.bitbltbuf.dpsm, c.bitbltbuf.dbp, dbw, x + c.trxpos.dsax, y + c.trxpos.dsay, tmp[i], dr[i]);
                }
            }
            else if (shadowOn())
            {   // 16 Dec 2026 (CPU study: the per-texel CPU copy of GS memory was ~38 % of the GL thread): without texture packs
                // only the page bookkeeping the decoded copies need (generation + "drawn"), per page instead of per texel
                auto &sh = m_repl.sh; sh.bump(); m_replMarked.clear();
                uint8_t dr = 0; for (uint32_t pg = src.lo; pg < src.hi && pg < 512u; ++pg) dr |= sh.drawn[pg];
                for (uint32_t pg = dst.lo; pg < dst.hi && pg < 512u; ++pg) { sh.gen[pg] = sh.counter; sh.drawn[pg] = dr; }
            }
            m_dir = 3;
        }
    }
    void upload(const uint8_t *d, uint32_t size)
    {
        TCat tcat_(this, 3);
        if (!d || !size || m_dir != 0u || m_tr.trxreg.rrw == 0u || m_tr.trxreg.rrh == 0u || m_total == 0u) return;
        const uint8_t psm = m_tr.bitbltbuf.dpsm;
        uint32_t bpp, n; const uint32_t rem = m_total - m_copied;
        switch (psm)
        {
        case GS_PSM_CT32: case GS_PSM_Z32: bpp = 4; n = std::min(size / 4u, rem); break;
        case GS_PSM_CT24: case GS_PSM_Z24: bpp = 3; n = std::min(size / 3u, rem); break;
        case GS_PSM_CT16: case GS_PSM_CT16S: case GS_PSM_Z16: case GS_PSM_Z16S: bpp = 2; n = std::min(size / 2u, rem); break;
        case GS_PSM_T8: case GS_PSM_T8H: bpp = 1; n = std::min(size, rem); break;
        case GS_PSM_T4: case GS_PSM_T4HL: case GS_PSM_T4HH: bpp = 0; n = std::min(size * 2u, rem); break;
        default: return;
        }
        setData(d, size);
        uint32_t p[16] = {0u, psm, m_tr.bitbltbuf.dbp, std::max<uint32_t>(m_tr.bitbltbuf.dbw, 1u), m_tr.trxreg.rrw, m_tr.trxpos.dsax, m_tr.trxpos.dsay, m_copied, n, bpp};
        const uint32_t y0 = m_tr.trxpos.dsay + m_copied / m_tr.trxreg.rrw, y1 = m_tr.trxpos.dsay + (m_copied + n - 1u) / m_tr.trxreg.rrw;
        (void)y0;
        const Range dst = pageRange(psm, m_tr.bitbltbuf.dbp, std::max<uint32_t>(m_tr.bitbltbuf.dbw, 1u), m_tr.trxpos.dsax + m_tr.trxreg.rrw - 1u, y1);
        m_opR[0] = &dst; op(p, n, touchesPass(dst, false)); markWritten(dst);
        if (shadowData())
        {   // the same pixels into the CPU copy of GS memory (texture replacement hashes)
            auto &sh = m_repl.sh; sh.bump(); m_replMarked.clear();
            const uint32_t bw = std::max<uint32_t>(m_tr.bitbltbuf.dbw, 1u), rrw = m_tr.trxreg.rrw;
            for (uint32_t i = 0; i < n; ++i)
            {
                uint32_t v;
                if (bpp == 0u) v = (d[i >> 1] >> ((i & 1u) * 4u)) & 0xFu;
                else if (bpp == 4u) v = uint32_t(d[i * 4]) | (uint32_t(d[i * 4 + 1]) << 8) | (uint32_t(d[i * 4 + 2]) << 16) | (uint32_t(d[i * 4 + 3]) << 24);
                else if (bpp == 3u) v = uint32_t(d[i * 3]) | (uint32_t(d[i * 3 + 1]) << 8) | (uint32_t(d[i * 3 + 2]) << 16);
                else if (bpp == 2u) v = uint32_t(d[i * 2]) | (uint32_t(d[i * 2 + 1]) << 8);
                else v = d[i];
                const uint32_t pix = m_copied + i;
                sh.wr(psm, m_tr.bitbltbuf.dbp, bw, m_tr.trxpos.dsax + pix % rrw, m_tr.trxpos.dsay + pix / rrw, v, 0);
            }
        }
        else if (shadowOn())
        {   // page bookkeeping only (see beginTransfer): an upload makes its pages plain uploaded data again
            auto &sh = m_repl.sh; sh.bump(); m_replMarked.clear();
            for (uint32_t pg = dst.lo; pg < dst.hi && pg < 512u; ++pg) { sh.gen[pg] = sh.counter; sh.drawn[pg] = 0; }
        }
        m_copied += n;
        if (m_copied >= m_total) { m_dir = 3; m_total = 0; }
    }
    void clear(const GSContext &c, uint32_t rgba)
    {
        TCat tcat_(this, 5);
        if (c.frame.fbw == 0u) return;
        const uint32_t x0 = c.scissor.x0, x1 = std::max<uint32_t>(x0, c.scissor.x1), y0 = c.scissor.y0, y1 = std::max<uint32_t>(y0, c.scissor.y1);
        uint8_t r = uint8_t(rgba), g = uint8_t(rgba >> 8), b = uint8_t(rgba >> 16), a = uint8_t(rgba >> 24);
        if ((c.fba & 1ull) != 0ull && c.frame.psm != GS_PSM_CT24) a |= 0x80u;
        uint32_t v;
        if (c.frame.psm == GS_PSM_CT32 || c.frame.psm == GS_PSM_CT24) v = uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
        else if (c.frame.psm == GS_PSM_CT16 || c.frame.psm == GS_PSM_CT16S)
            v = ((r >> 3) & 0x1Fu) | (((g >> 3) & 0x1Fu) << 5) | (((b >> 3) & 0x1Fu) << 10) | (a >= 0x40u ? 0x8000u : 0u);
        else return;
        const uint32_t w = x1 - x0 + 1u, h = y1 - y0 + 1u;
        uint32_t p[16] = {3u, c.frame.psm, c.frame.fbp << 5, std::max<uint32_t>(c.frame.fbw, 1u), x0, y0, w, h, v, c.frame.fbmsk};
        const Range dst = pageRange(c.frame.psm, c.frame.fbp << 5, std::max<uint32_t>(c.frame.fbw, 1u), x1, y1);
        m_opR[0] = &dst; op(p, w * h, touchesPass(dst, false)); markWritten(dst);
        if (shadowOn()) { m_repl.sh.markDrawn(dst.lo, dst.hi); m_replMarked.clear(); }
    }
    void loadClut(const GSTex0Reg &t, const GSTexClutReg &c)
    {
        TCat tcat_(this, 6);
        if (!isIndexed(t.psm)) return;
        switch (t.cld)
        {
        case 1u: break;
        case 2u: m_cbp[0] = t.cbp; break;
        case 3u: m_cbp[1] = t.cbp; break;
        case 4u: if (m_cbp[0] == t.cbp) return; m_cbp[0] = t.cbp; break;
        case 5u: if (m_cbp[1] == t.cbp) return; m_cbp[1] = t.cbp; break;
        default: return;
        }
        const bool four = isFourBit(t.psm), sixteen = t.cpsm == GS_PSM_CT16 || t.cpsm == GS_PSM_CT16S, thirty = t.cpsm == GS_PSM_CT32 || t.cpsm == GS_PSM_CT24;
        if (!sixteen && !thirty) return;
        const uint32_t count = four ? 16u : 256u, destBase = (uint32_t(t.csa) & (sixteen ? 0x1Fu : 0x0Fu)) << 4;
        const bool suffix = t.csm == 0u && thirty && !four;
        const uint32_t first = suffix ? destBase : 0u;
        uint32_t p[16] = {4u, count, first, t.csm, t.cpsm, t.cbp, c.cbw, c.cou, c.cov, destBase, suffix ? 1u : 0u, sixteen ? 1u : 0u};
        // each load goes into a fresh CLUT slot (copy of the current one + the new entries), so primitives still queued
        // keep the palette they were drawn with and the pass does not have to be cut
        const Range src = t.csm == 0u ? pageRange(t.cpsm, t.cbp, 1u, 15u, 15u) : pageRange(t.cpsm, t.cbp, c.cbw ? c.cbw : 1u, (uint32_t(c.cou) << 4) + count - 1u, c.cov);
        bool gpu = true;
        uint64_t h = 0;
        if (clutCache())
        {
            if (touchesPass(src, true) && !m_prims.empty()) { ++flushWhy[3]; flush(); }   // the palette was drawn by the open pass
            uint32_t g = 0; for (uint32_t pg = src.lo; pg < src.hi && pg < 512u; ++pg) g = std::max(g, m_pgGen[pg]);
            const bool full = thirty && count == 256u && first == 0u;   // every entry of the slot rewritten
            struct K { uint32_t q[11]; uint32_t gen; uint64_t prev; } k{};
            for (int i = 0; i < 11; ++i) k.q[i] = p[1 + i];
            k.gen = g; k.prev = full ? 0ull : (m_slotH[m_clutSlot] ? m_slotH[m_clutSlot] : 0x9E3779B97F4A7C15ull ^ m_clutSlot);
            h = XXH3_64bits(&k, sizeof k) | 1ull;
            if (m_slotH[m_clutSlot] == h) { gpu = false; ++clutSkip; }
            else if (auto it = m_clutByH.find(h); it != m_clutByH.end() && m_slotH[it->second] == h) { m_clutSlot = it->second; m_cacheValid = false; gpu = false; ++clutReuse; }
        }
        if (gpu)
        {
            newClutSlot(touchesPass(src, true));
            m_opR[0] = &src; op(p, count > first ? count - first : 0u, false);
            if (h) { m_slotH[m_clutSlot] = h; m_clutByH[h] = m_clutSlot; }
        }
        static const bool clutSnap = [] { const char *e = std::getenv("TS2_GS_CLUTSNAP"); return !(e && *e == '0'); }();
        if (shadowData() && clutSnap && h && !gpu && m_shClutH == h) { /* 16 Dec: same palette as the CPU copy holds already (cache hit): nothing to redo */ }
        else if (shadowData() && clutSnap && h && !gpu && m_clutSnap.count(h))
        {   // 16 Dec: a palette slot reused by the cache: its CPU copy comes from the snapshot instead of 256 swizzled reads
            std::memcpy(m_repl.sh.clut, m_clutSnap[h].data(), sizeof m_repl.sh.clut); ++m_repl.sh.clutGen; m_shClutH = h;
        }
        else if (shadowData())
        {   // the same CLUT load on the CPU (gs_ops.comp op 4), for the palette hash
            auto &sh = m_repl.sh;
            for (uint32_t entry = first; entry < count; ++entry)
            {
                uint32_t sx, sy, sw = 1u;
                if (t.csm == 0u) { const uint32_t si = (entry & ~0x18u) | ((entry & 0x08u) << 1) | ((entry & 0x10u) >> 1); sx = si & 0xFu; sy = si >> 4; }
                else { sw = c.cbw ? c.cbw : 1u; sx = (uint32_t(c.cou) << 4) + entry; sy = c.cov; }
                const uint32_t raw = sh.rd(t.cpsm, t.cbp, sw, sx, sy);
                const uint32_t dst = (suffix ? entry : destBase + entry) & (sixteen ? 0x1FFu : 0xFFu);
                if (sixteen) sh.clut[dst] = uint16_t(raw & 0xFFFFu);
                else { sh.clut[dst] = uint16_t(raw & 0xFFFFu); sh.clut[(dst + 256u) & 0x1FFu] = uint16_t(raw >> 16); }
            }
            ++sh.clutGen;
            m_shClutH = h;
            if (h && clutSnap) { if (m_clutSnap.size() > 4096u) m_clutSnap.clear(); auto &v = m_clutSnap[h]; v.resize(512); std::memcpy(v.data(), sh.clut, sizeof sh.clut); }
        }
        else if (shadowOn()) { if (gpu || !clutCache()) ++m_repl.sh.clutGen; }   // palette identity without the CPU copy: see clutHash
    }
    void writeVram(const uint32_t (&a)[6])
    {
        TCat tcat_(this, 7);
        setData(a, sizeof a);
        uint32_t p[16] = {5u, 1u};
        op(p, 1, true); markWritten(pageRange(a[0], a[1], std::max<uint32_t>(a[2], 1u), a[3], a[4]));
        if (shadowOn()) { m_repl.sh.bump(); m_repl.sh.wr(a[0], a[1], a[2], a[3], a[4], a[5], 1); m_replMarked.clear(); }
    }
    // display read-out on the GPU: w*h RGBA pixels (alpha 255) of a CT32/CT24/CT16(S) frame buffer
    // 23 Dec 2026 (user: 60 in fights at 2x and above; j5283: sync 17-18.5 % and memory ops 11-12 % of the GPU time of a match
    // picture): a download of 32-bit depth words whose source is a hardware depth buffer is answered from that buffer
    // (hw_sync.comp mode 4). The way before it wrote colour and depth of the whole pending box into GS memory first (sample 0
    // resolve) and read the words from there with a second pass. Same words: inside the pending box the centre texel as the
    // resolve converts it, outside it GS memory. Not taken (the way before stands) when GS memory is newer than the depth
    // buffer, when nothing is pending, when a pending colour target lies in the same memory, or when two pending boxes are
    // not nested. TS2_GS_DLDIRECT=0 = the way before; TS2_GS_DLDIRECT_CHECK=1 = both, compared word by word.
    uint64_t hwDlDirect = 0, hwDlOld = 0, hwDlBad = 0, hwDlWhy[5] = {};
    static bool hwDlDirectOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_DLDIRECT"); return !(e && *e == '0'); }(); return on; }
    bool hwDlDirectTry(const GSTransferCommand &c, uint32_t (&p)[16], uint32_t words, const Range &dsrc)
    {
        if (vk || !hwRtOn || !hwSync || !hwDlDirectOn() || c.bitbltbuf.spsm != GS_PSM_Z32) { ++hwDlOld; ++hwDlWhy[0]; return false; }
        const uint32_t sbp = c.bitbltbuf.sbp, sbw = std::max<uint32_t>(c.bitbltbuf.sbw, 1u), x0 = c.trxpos.ssax, y0 = c.trxpos.ssay, w = c.trxreg.rrw, h = c.trxreg.rrh;
        if (!w || !h) { ++hwDlOld; ++hwDlWhy[0]; return false; }
        for (HwZ &z : m_hwZs)
        {
            if ((z.zbp << 5) != sbp || z.fbw != sbw || z.zpsm != GS_PSM_Z32 || x0 + w > z.W || y0 + h > z.H) continue;
            if (z.gen == 0) { ++hwDlOld; ++hwDlWhy[1]; return false; }
            for (uint32_t pg = dsrc.lo; pg < dsrc.hi && pg < 512u; ++pg) if (m_pgGen[pg] > z.gen) { ++hwDlOld; ++hwDlWhy[1]; return false; }   // GS memory is newer
            int bx0 = 0, by0 = 0, bx1 = -1, by1 = -1; const HwRt *first = nullptr;
            for (const HwRt &o : m_hwRts)
            {
                if (!o.dirty) continue;
                if (overlaps(dsrc, pageRange(o.psm, o.fbp << 5, o.fbw, o.W - 1u, o.H - 1u))) { ++hwDlOld; ++hwDlWhy[2]; return false; }   // a pending colour target in this memory
                if (!o.dz || !overlaps(dsrc, pageRange(o.zpsm, o.zbp << 5, o.fbw, o.W - 1u, o.H - 1u))) continue;
                if (o.z != &z || o.dx1 < o.dx0 || o.dy1 < o.dy0) { ++hwDlOld; ++hwDlWhy[2]; return false; }
                if (!first) { first = &o; bx0 = o.dx0; by0 = o.dy0; bx1 = o.dx1; by1 = o.dy1; continue; }
                if (o.dx0 <= bx0 && o.dy0 <= by0 && o.dx1 >= bx1 && o.dy1 >= by1) { bx0 = o.dx0; by0 = o.dy0; bx1 = o.dx1; by1 = o.dy1; }   // contains the box so far
                else if (!(o.dx0 >= bx0 && o.dy0 >= by0 && o.dx1 <= bx1 && o.dy1 <= by1)) { ++hwDlOld; ++hwDlWhy[3]; return false; }      // two boxes, not nested
            }
            if (!first) { ++hwDlOld; ++hwDlWhy[4]; return false; }   // nothing pending: the words are in GS memory
            bindMine();
            hwSyncTex(first->col, z.dep, z.zc);
            const uint32_t Q[16] = {4u, GS_PSM_Z32, sbp, sbw, x0, y0, w, h, std::max<uint32_t>(hires, 1u), uint32_t(bx0), uint32_t(by0), uint32_t(bx1), uint32_t(by1), 0u, 0u, 0u};
            run(hwSync, Q, (w * h + 63u) / 64u, 1, 1);
            glMemoryBarrier(0xFFFFFFFFu);
            ++hwDlDirect;
            static const bool check = [] { const char *e = std::getenv("TS2_GS_DLDIRECT_CHECK"); return e && *e == '1'; }();
            if (check)
            {   // tests: the way before on top, word by word (buffer 7 then holds the result of the way before)
                std::vector<uint32_t> a(words), b(words);
                bRead(7, 0, size_t(words) * 4u, a.data());
                m_opR[0] = &dsrc; op(p, words, false);
                bRead(7, 0, size_t(words) * 4u, b.data());
                uint32_t n = 0, at = 0; for (uint32_t k = 0; k < words; ++k) if (a[k] != b[k]) { if (!n) at = k; ++n; }
                if (n) { ++hwDlBad; static int shown = 0; if (shown++ < 12) std::fprintf(stderr, "[dl] DIRECT MISMATCH: %u of %u words differ, first at %u (pixel %u,%u): direct %08X, the way before %08X | box %d,%d-%d,%d\n", n, words, at, x0 + at % w, y0 + at / w, a[at], b[at], bx0, by0, bx1, by1); }
            }
            return true;
        }
        ++hwDlOld; ++hwDlWhy[0];
        return false;
    }
    // GS -> host transfer read out on the GPU (only its bytes come back, not 4 MB of GS memory). Formats of 32, 16 and
    // 8 bits; false for the others (24 and 4 bits: the caller uses the CPU path)
    bool downloadRect(const GSTransferCommand &c, std::vector<uint8_t> &out)
    {
        TCat tcat_(this, 8);
        const uint32_t psm = c.bitbltbuf.spsm;
        const uint32_t bpp = (psm == GS_PSM_CT32 || psm == GS_PSM_Z32) ? 32u
                           : (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S) ? 16u
                           : (psm == GS_PSM_T8 || psm == GS_PSM_T8H) ? 8u : 0u;
        if (!bpp) return false;
        flush();
        const uint32_t total = uint32_t(c.trxreg.rrw) * c.trxreg.rrh;
        const size_t bytes = (size_t(total) * bpp + 7u) / 8u;
        const uint32_t words = uint32_t((bytes + 3u) / 4u);
        bData(7, std::max<size_t>(size_t(words) * 4u, 16), nullptr);
        uint32_t p[16] = {9u, psm, c.bitbltbuf.sbp, std::max<uint32_t>(c.bitbltbuf.sbw, 1u), c.trxpos.ssax, c.trxpos.ssay, c.trxreg.rrw, total, bpp};
        const Range dsrc = pageRange(psm, c.bitbltbuf.sbp, std::max<uint32_t>(c.bitbltbuf.sbw, 1u), c.trxpos.ssax + c.trxreg.rrw - 1u, c.trxpos.ssay + c.trxreg.rrh - 1u);
        if (!hwDlDirectTry(c, p, words, dsrc)) { m_opR[0] = &dsrc; op(p, words, false); }
        out.resize(bytes);
        if (bytes) bRead(7, 0, bytes, out.data());
        return true;
    }
    // Asynchronous download (TS2_GS_DL_LATE): the bytes are converted on the GPU and copied into a read-back buffer of a
    // ring; the GL thread does not wait for the GPU. downloadPoll() hands them out once the GPU is done.
    // Returns the ring slot, -1 = format not handled on the GPU (caller takes the CPU path), -2 = done right away (Vulkan).
    int downloadStart(const GSTransferCommand &c, std::vector<uint8_t> &outIfDone)
    {
        TCat tcat_(this, 8);
        const uint32_t psm = c.bitbltbuf.spsm;
        const uint32_t bpp = (psm == GS_PSM_CT32 || psm == GS_PSM_Z32) ? 32u
                           : (psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S) ? 16u
                           : (psm == GS_PSM_T8 || psm == GS_PSM_T8H) ? 8u : 0u;
        if (!bpp) return -1;
        flush();
        const uint32_t total = uint32_t(c.trxreg.rrw) * c.trxreg.rrh;
        const size_t bytes = (size_t(total) * bpp + 7u) / 8u;
        const uint32_t words = uint32_t((bytes + 3u) / 4u);
        bData(7, std::max<size_t>(size_t(words) * 4u, 16), nullptr);
        uint32_t p[16] = {9u, psm, c.bitbltbuf.sbp, std::max<uint32_t>(c.bitbltbuf.sbw, 1u), c.trxpos.ssax, c.trxpos.ssay, c.trxreg.rrw, total, bpp};
        const Range dsrc = pageRange(psm, c.bitbltbuf.sbp, std::max<uint32_t>(c.bitbltbuf.sbw, 1u), c.trxpos.ssax + c.trxreg.rrw - 1u, c.trxpos.ssay + c.trxreg.rrh - 1u);
        if (!hwDlDirectTry(c, p, words, dsrc)) { m_opR[0] = &dsrc; op(p, words, false); }
        if (vk) { const int t = vk->readAsync(bufs[7], 0, bytes); return t < 0 ? -1 : 1000 + t; }   // Vulkan ticket
        const int k = int(m_rbNext); m_rbNext = (m_rbNext + 1u) % kRb;
        AsyncRb &r = m_rb[k];
        if (r.fence) { std::vector<uint8_t> drop; downloadPoll(k, drop, true); }   // (the caller polls first; never reached normally)
        if (!r.buf || r.cap < bytes) { if (!r.buf) glCreateBuffers(1, &r.buf); r.cap = std::max<size_t>(bytes, 16); glNamedBufferData(r.buf, GLsizeiptr(r.cap), nullptr, 0x88E9 /* GL_STREAM_READ */); }
        r.bytes = bytes;
        if (bytes) glCopyNamedBufferSubData(bufs[7], r.buf, 0, 0, GLsizeiptr(bytes));
        r.fence = glFenceSync(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0);
        glFlush();
        return k;
    }
    bool downloadPending(int k) const { return k >= 0 && m_rb[k].fence; }
    bool downloadPoll(int k, std::vector<uint8_t> &out, bool wait)
    {
        TCat tcat_(this, 8);
        if (vk) return k >= 1000 && vk->readPoll(k - 1000, out, wait);
        AsyncRb &r = m_rb[k];
        if (!r.fence) return false;
        const GLenum st = glClientWaitSync(r.fence, wait ? 0x1u : 0u, wait ? 1000000000ull : 0ull);
        if (st != 0x911A /* ALREADY_SIGNALED */ && st != 0x911C /* CONDITION_SATISFIED */) return false;
        glDeleteSync(r.fence); r.fence = nullptr;
        out.resize(r.bytes);
        if (r.bytes) glGetNamedBufferSubData(r.buf, 0, GLsizeiptr(r.bytes), out.data());
        return true;
    }
    static constexpr uint32_t kRb = 4;
    struct AsyncRb { GLuint buf = 0; size_t cap = 0, bytes = 0; GLsync fence = nullptr; const uint8_t *map = nullptr; };
    AsyncRb m_rb[kRb]; uint32_t m_rbNext = 0;
    // with ow/oh given and FSR on, the picture comes back upscaled (FSR 1: EASU + RCAS) and ow/oh say its size
    // 11 Dec 2026 (Steam Deck: the shown picture was read back with a full GPU wait, CPU and GPU took turns every frame):
    // the same picture into a read-back ring with a fence; presentPoll() hands it out once the GPU is done, so the next
    // frame is built while the GPU still draws this one. Returns the slot (or a Vulkan ticket + 1000), -1 = none.
    int presentStart(uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, bool gross, uint32_t &ow, uint32_t &oh)
    {
        TCat tcat_(this, 10);
        radarFrameEnd();
        int src = 7;
        presentEncode(psm, fbpBlock, fbw, ox, oy, w, h, gross, ow, oh, src);
        presTexVergleich(src, ow, oh);
        shotDump(src, ow, oh);
        const size_t bytes = size_t(ow) * oh * 4u;
        if (vk) { const int t = vk->readAsync(bufs[src], 0, bytes); return t < 0 ? -1 : 1000 + t; }
        const int k = int(m_prbNext); m_prbNext = (m_prbNext + 1u) % kPrb;
        AsyncRb &r = m_prb[k];
        if (r.fence) { std::vector<uint8_t> drop; presentPoll(k, drop, true); }
        // 16 Dec 2026 (CPU study: fetching the shown picture cost the GL thread 6.5-7 ms per frame at 2x, most of it reading
        // GPU-side memory through glGetNamedBufferSubData): the ring buffers are persistently mapped client-storage memory
        // (cached system RAM, what PCSX2 and other emulators read back from); the picture is a plain memcpy once the fence
        // has passed. TS2_GS_PBOMAP=0 = the old read-back
        static const bool pboMap = [] { const char *e = std::getenv("TS2_GS_PBOMAP"); return e && *e == '1'; }() && glMapNamedBufferRange && glDeleteBuffers;   // j4633: no gain, off by default
        if (pboMap)
        {
            if (r.cap < bytes || !r.map)
            {
                if (r.buf) { glDeleteBuffers(1, &r.buf); r.buf = 0; r.map = nullptr; }
                glCreateBuffers(1, &r.buf); r.cap = std::max<size_t>(bytes, 16);
                const GLbitfield fl = 0x0001 /* MAP_READ */ | 0x0040 /* PERSISTENT */ | 0x0080 /* COHERENT */ | 0x0200 /* CLIENT_STORAGE */;
                glNamedBufferStorage(r.buf, GLsizeiptr(r.cap), nullptr, fl);
                r.map = static_cast<const uint8_t *>(glMapNamedBufferRange(r.buf, 0, GLsizeiptr(r.cap), 0x0001 | 0x0040 | 0x0080));
                if (!r.map) { glDeleteBuffers(1, &r.buf); r.buf = 0; r.cap = 0; }
                static bool told = false; if (!told) { told = true; std::fprintf(stderr, "[ts2gs] picture read-back: persistent mapped buffers %s\n", r.map ? "on" : "failed, old way"); }
            }
        }
        if (!r.buf) glCreateBuffers(1, &r.buf);
        if (!r.map && r.cap < bytes) { r.cap = std::max<size_t>(bytes, 16); glNamedBufferData(r.buf, GLsizeiptr(r.cap), nullptr, 0x88E9 /* GL_STREAM_READ */); }
        r.bytes = bytes;
        if (bytes) picToBuffer(src, r.buf, bytes, false);
        tsStop();
        r.fence = glFenceSync(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0);
        glFlush();
        return k;
    }
    bool presentPoll(int k, std::vector<uint8_t> &out, bool wait)
    {
        TCat tcat_(this, 11);
        if (vk) return k >= 1000 && vk->readPoll(k - 1000, out, wait);
        if (k < 0 || k >= int(kPrb)) return false;
        AsyncRb &r = m_prb[k];
        if (!r.fence) return false;
        GLenum st;
        {   // 16 Dec 2026 (CPU study: the GL thread waited 6.5-7 ms per frame here, always, and the driver's blocking wait costs
            // CPU): look at the fence without blocking and sleep in short steps in between (the thread really sleeps, as PCSX2's
            // GS thread does). TS2_GS_FENCESLEEP=0 = the old blocking wait
            TCat w_(this, 13);
            static const bool sleepWait = [] { const char *e = std::getenv("TS2_GS_FENCESLEEP"); return e && *e == '1'; }();   // j4634: no CPU gain, off by default
            if (!wait || !sleepWait) st = glClientWaitSync(r.fence, wait ? 0x1u : 0u, wait ? 1000000000ull : 0ull);
            else
            {
                st = glClientWaitSync(r.fence, 0x1u, 0ull);   // flushes once
                const auto tEnd = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                while (st == 0x911B /* TIMEOUT_EXPIRED */ && std::chrono::steady_clock::now() < tEnd)
                {
                    std::this_thread::sleep_for(std::chrono::microseconds(250));
                    st = glClientWaitSync(r.fence, 0u, 0ull);
                }
            }
        }
        if (st != 0x911A /* ALREADY_SIGNALED */ && st != 0x911C /* CONDITION_SATISFIED */) return false;
        if (st == 0x911A) ++m_pollAlready; else ++m_pollWaited;
        glDeleteSync(r.fence); r.fence = nullptr;
        m_pollBytes += r.bytes;
        m_lastPollPtr = nullptr; m_lastPollBytes = r.bytes;
        if (r.map && m_pollNoCopy) { m_lastPollPtr = r.map; return true; }   // 16 Dec: the caller reads the mapped ring slot itself
        out.resize(r.bytes);
        if (r.bytes) { if (r.map) std::memcpy(out.data(), r.map, r.bytes); else glGetNamedBufferSubData(r.buf, 0, GLsizeiptr(r.bytes), out.data()); }
        m_lastPollPtr = out.data();
        return true;
    }
    // 16 Dec 2026 (profiler: 5.4 MB of picture copies per frame on the GL thread): like presentPoll, but with a persistently
    // mapped ring slot the picture is not copied: ptr points into the slot, valid until that slot is started again (two
    // frames later with two pictures per frame). TS2_GS_PRESENTPTR=0 = copy as before
    bool presentPollPtr(int k, std::vector<uint8_t> &fallback, bool wait, const uint8_t *&ptr, size_t &bytes)
    {
        static const bool on = [] { const char *e = std::getenv("TS2_GS_PRESENTPTR"); return e && *e == '1'; }();   // j4651: GL thread -0.54 s but game thread +1.14 s (reads of the mapped slot are slow): off
        m_pollNoCopy = on && !vk;
        const bool r = presentPoll(k, fallback, wait);
        m_pollNoCopy = false;
        if (r) { ptr = m_lastPollPtr ? m_lastPollPtr : fallback.data(); bytes = m_lastPollBytes; if (vk) bytes = fallback.size(); }
        return r;
    }
    // 18 Dec 2026 (j4880, copy path = Windows: in the menu every second shown picture was a repeat): the menu hands over two
    // pictures per frame, each taking 2 slots, so with one frame of delay 4 slots wrapped around and dropped the pending ones.
    static constexpr uint32_t kPrb = 8;
    AsyncRb m_prb[kPrb]; uint32_t m_prbNext = 0;
    uint64_t m_pollAlready = 0, m_pollWaited = 0, m_pollBytes = 0;
    const uint8_t *m_lastPollPtr = nullptr; size_t m_lastPollBytes = 0; bool m_pollNoCopy = false;
    uint64_t m_shClutH = 0; std::unordered_map<uint64_t, std::vector<uint16_t>> m_clutSnap;   // 16 Dec: CPU-copy palette per slot hash   // 16 Dec research (TS2_GS_STATS)
    // ---- zero copy (11 Dec 2026): the real-size picture straight into one of three slots of GPU memory the window's
    // Vulkan device shares (no read-back, no CPU copy, no upload). sharedStart() fills a slot and fences it,
    // sharedPoll() tells when the GPU is done; the caller then hands the slot to the bridge.
    struct SharedSlot { GLuint mem = 0, buf = 0; size_t size = 0; GLsync fence = nullptr; uint32_t w = 0, h = 0; };
    SharedSlot m_sh[3]; uint32_t m_shNext = 0; size_t m_shBytes = 0; bool m_shTried = false, m_shOn = false;
    std::mutex m_shMx;   // p56: the slots are used by the drawing thread (60 pictures/s) or by the pacing thread (in-between frames)
    bool sharedReady(size_t bytes)
    {
        if (vk || !sharedAllocFn() || !glImportMemoryFdEXT || !glCreateMemoryObjectsEXT || !glNamedBufferStorageMemEXT) return false;
        static const bool aus = [] { const char *e = std::getenv("PS2XGS_NULLKOPIE"); return e && *e == '0'; }();
        if (aus) return false;
        if (m_shOn && bytes <= m_shBytes) return true;
        if (m_shTried && !m_shOn) return false;
        m_shTried = true;
        for (SharedSlot &sl : m_sh) { if (sl.fence) { glClientWaitSync(sl.fence, 0x1u, 1000000000ull); glDeleteSync(sl.fence); } if (sl.buf && glDeleteBuffers) glDeleteBuffers(1, &sl.buf); if (sl.mem && glDeleteMemoryObjectsEXT) glDeleteMemoryObjectsEXT(1, &sl.mem); sl = SharedSlot{}; }
        m_shOn = false;
        const size_t want = bytes + bytes / 4;   // room for a bigger picture without a new allocation
        int fds[3] = {-1, -1, -1}; unsigned long long sizes[3] = {0, 0, 0}; unsigned char uuid[16] = {};
        if (sharedAllocFn()(want, fds, sizes, uuid) != 3) { std::fprintf(stderr, "[ts2gs] zero copy: the window offers no shared memory, copy path\n"); return false; }
        if (glGetUnsignedBytei_vEXT)
        {   // same GPU? (laptops with two GPUs: the window may sit on the other one)
            unsigned char mine[16] = {};
            glGetUnsignedBytei_vEXT(0x9597 /* GL_DEVICE_UUID_EXT */, 0, mine);
            if (std::memcmp(mine, uuid, 16) != 0) { std::fprintf(stderr, "[ts2gs] zero copy: the window is on another GPU, copy path\n"); return false; }
        }
        for (int i = 0; i < 3; ++i)
        {
            SharedSlot &sl = m_sh[i];
            glCreateMemoryObjectsEXT(1, &sl.mem);
            const GLint ded = 1; glMemoryObjectParameterivEXT(sl.mem, 0x9581 /* GL_DEDICATED_MEMORY_OBJECT_EXT */, &ded);
            glImportMemoryFdEXT(sl.mem, GLuint64(sizes[i]), 0x9586 /* GL_HANDLE_TYPE_OPAQUE_FD_EXT */, fds[i]);   // GL owns the fd now
            glCreateBuffers(1, &sl.buf);
            glNamedBufferStorageMemEXT(sl.buf, GLsizeiptr(want), sl.mem, 0);
            sl.size = want;
        }
        m_shBytes = want; m_shOn = true; m_shTried = false;
        std::fprintf(stderr, "[ts2gs] zero copy on: 3 shared slots of %zu bytes, the picture never leaves the GPU\n", want);
        return true;
    }
    // 17 Dec 2026 (user: "check it with pictures, zoom in"): TS2_GS_SHOTDIR + TS2_GS_SHOTAT=n1,n2,.. (shown-picture numbers)
    // write the exact finished picture the player sees (after scaling, smoothing, colour) as a PPM, full size. Both the
    // zero-copy and the read-back path call this.
    void shotDump(int src, uint32_t ow, uint32_t oh)
    {
        static const char *sd = std::getenv("TS2_GS_SHOTDIR");
        if (!sd || !*sd || vk) return;
        static const std::string at = [] { const char *e = std::getenv("TS2_GS_SHOTAT"); return std::string(",") + (e ? e : "") + ","; }();
        if (at.find("," + std::to_string(presentCount()) + ",") == std::string::npos) return;
        const size_t bytes = size_t(ow) * oh * 4u;
        std::vector<uint8_t> px(bytes); bBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
        if (src < 0) glGetTextureImage(m_ptTex[m_ptLast], 0, 0x1908, 0x1401, GLsizei(bytes), px.data()); else glGetNamedBufferSubData(bufs[src], 0, GLsizeiptr(bytes), px.data());
        char fn[600]; std::snprintf(fn, sizeof fn, "%s/own_%05ld_%ux%u.ppm", sd, presentCount(), ow, oh);
        if (std::FILE *f = std::fopen(fn, "wb"))
        {
            std::fprintf(f, "P6\n%u %u\n255\n", ow, oh);
            std::vector<uint8_t> row(size_t(ow) * 3u);
            for (uint32_t y = 0; y < oh; ++y) { for (uint32_t x = 0; x < ow; ++x) { const uint8_t *q = &px[(size_t(y) * ow + x) * 4u]; row[x * 3u] = q[0]; row[x * 3u + 1u] = q[1]; row[x * 3u + 2u] = q[2]; } std::fwrite(row.data(), 1, row.size(), f); }
            std::fclose(f); std::fprintf(stderr, "[ts2gs] picture saved %s\n", fn);
        }
    }
    // 21 Dec 2026: the same scope side bars as scopeBalken() for the zero-copy picture (it never reaches the CPU): one tiny compute pass
    GLuint m_balkenProg = 0; bool m_balkenTried = false;
    // the columns left and right of the squeezed scope ring (false = no scope view up, or no gap at the sides)
    bool scopeSpalten(uint32_t w, uint32_t h, uint32_t &c0, uint32_t &c1)
    {
        if (!::g_ps2xFovGezoomt.load(std::memory_order_relaxed) || w < 64u || h == 0u) return false;
        const long long jetzt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (jetzt - ::g_ps2xScopeRingMs.load(std::memory_order_relaxed) > 100) return false;
        const int x0 = ::g_ps2xScopeRingX0.load(std::memory_order_relaxed), x1 = ::g_ps2xScopeRingX1.load(std::memory_order_relaxed);
        if (x0 < 8 || x1 > 632 || x1 - x0 < 200) return false;
        // the 2D coordinates are centred on 320 with one unit = 1/512 of the shown width (TS2 draws a 512 wide frame; measured
        // j5112: the ring edges 152/488 lay at 110/530 of 640 on screen)
        auto spalte = [&](int x, bool hoch) { const double f = 0.5 + (double(x) - 320.0 + (hoch ? -1.5 : 1.5)) / 512.0;  /* 1.5 units inside: the sprite edge left a faint seam */ const double c = std::clamp(f, 0.0, 1.0) * double(w); return uint32_t(hoch ? std::ceil(c) : std::floor(c)); };
        c0 = spalte(x0, false); c1 = std::min<uint32_t>(w, spalte(x1, true));
        return true;
    }
    void gpuScopeBalken(int src, uint32_t w, uint32_t h)
    {
        uint32_t c0 = 0, c1 = 0;
        if (vk || !scopeSpalten(w, h, c0, c1)) return;
        if (!m_balkenTried)
        {
            m_balkenTried = true;
            const char *src2 = "#version 450\nlayout(local_size_x = 64) in;\nlayout(std430, binding = 0) buffer B { uint px[]; };\n"
                               "layout(location = 0) uniform uint W; layout(location = 1) uniform uint H; layout(location = 2) uniform uint C0; layout(location = 3) uniform uint C1;\n"
                               "void main() { const uint x = gl_GlobalInvocationID.x, y = gl_GlobalInvocationID.y; if (x >= W || y >= H) return; if (x < C0 || x >= C1) px[y * W + x] &= 0xFF000000u; }\n";
            const GLuint sh = glCreateShader(GL_COMPUTE_SHADER); glShaderSource(sh, 1, &src2, nullptr); glCompileShader(sh);
            GLint ok = 0; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
            if (ok) { m_balkenProg = glCreateProgram(); glAttachShader(m_balkenProg, sh); glLinkProgram(m_balkenProg); glGetProgramiv(m_balkenProg, GL_LINK_STATUS, &ok); if (!ok) m_balkenProg = 0; }
            std::fprintf(stderr, "[ts2gs] scope side bars (zero copy): %s\n", m_balkenProg ? "ready" : "compile failed, off");
        }
        if (!m_balkenProg) return;
        bBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, bufs[src]);   // (binding 0 for this pass, OpenGL allows 0..15 only; put back below)
        glUseProgram(m_balkenProg); glUniform1ui(0, w); glUniform1ui(1, h); glUniform1ui(2, c0); glUniform1ui(3, c1);
        glDispatchCompute((w + 63u) / 64u, h, 1);
        bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, bufs[0]);
    }
    // ---- 23 Dec 2026, rebuild step 4: the shown picture as a texture. The colour target is a texture already; the picture
    // went from it into a pixel buffer (compute), through CAS and two Lanczos passes buffer to buffer (compute, 4 bytes
    // packed and unpacked per texel and pass) and by a buffer copy into the slot. Now three fragment passes texture to
    // texture with the same arithmetic and one GPU-side copy texture -> slot. Taken when the picture comes straight from
    // a target, goes to the window rectangle and no FSR / edge smoothing / colour table is on (those keep the way before).
    GLuint m_ptProg[2] = {0, 0}, m_ptTex[3] = {0, 0, 0}, m_ptFbo[3] = {0, 0, 0}; uint32_t m_ptW[3] = {0, 0, 0}, m_ptH[3] = {0, 0, 0}; bool m_ptTried = false;
    uint64_t presTexNew = 0, presTexOld = 0;
    static bool presTexOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_PRESTEX"); return e && *e == '1'; }(); return on; }   // 23 Dec 2026: off in 1.6.6 (the way to a real window rectangle is not checked on Deck and Windows yet), TS2_GS_PRESTEX=1 = on
    bool presTexZiel(int k, uint32_t w, uint32_t h)
    {
        if (m_ptTex[k] && m_ptW[k] == w && m_ptH[k] == h) return true;
        if (m_ptTex[k]) { glDeleteTextures(1, &m_ptTex[k]); glDeleteFramebuffers(1, &m_ptFbo[k]); m_ptTex[k] = m_ptFbo[k] = 0; }
        glCreateTextures(0x0DE1, 1, &m_ptTex[k]); glTextureStorage2D(m_ptTex[k], 1, 0x8058 /* RGBA8 */, GLsizei(w), GLsizei(h));
        glTextureParameteri(m_ptTex[k], 0x2801, 0x2600 /* NEAREST */); glTextureParameteri(m_ptTex[k], 0x2800, 0x2600);
        glCreateFramebuffers(1, &m_ptFbo[k]); glNamedFramebufferTexture(m_ptFbo[k], 0x8CE0, m_ptTex[k], 0);
        if (glCheckNamedFramebufferStatus(m_ptFbo[k], 0x8D40) != 0x8CD5) { glDeleteTextures(1, &m_ptTex[k]); glDeleteFramebuffers(1, &m_ptFbo[k]); m_ptTex[k] = m_ptFbo[k] = 0; return false; }
        m_ptW[k] = w; m_ptH[k] = h;
        return true;
    }
    // true = the finished picture (ow x oh, as the window shows it) is in m_ptTex[m_ptLast]. The passes are the ones the
    // way before ran, in its order: to the window rectangle = sharpen, then scale both ways; without a rectangle =
    // scale to the display width, then sharpen.
    int m_ptLast = 0;
    bool presTex(HwRt &r, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, uint32_t &ow, uint32_t &oh)
    {
        if (!presTexOn() || vk || !hwRtOn || !glGetTextureImage || (fsr && fsrScale > 1u)) { ++presTexOld; return false; }
        static const bool rechteck = [] { const char *e = std::getenv("TS2_GS_RECHTECK"); return !(e && *e == '0'); }();
        static const bool zweiPass = [] { const char *e = std::getenv("TS2_GS_RECHTECK_2PASS"); return !(e && *e == '0'); }();
        static const bool klarDanach = [] { const char *e = std::getenv("TS2_GS_KLAR_DANACH"); return e && *e == '1'; }();
        static const int outW = [] { const char *e = std::getenv("TS2_GS_OUTW"); return e && *e ? std::atoi(e) : -1; }();
        const bool nach = nachbearbeitungAn();
        if (klarDanach || kantenStaerke() > 0 || (nach && m_fxMode != 0)) { ++presTexOld; return false; }
        const uint32_t N = std::max<uint32_t>(hires, 1u), W = w * N, H = h * N, klar = nach && m_klar > 0 ? uint32_t(m_klar) : 0u;
        const int rk = rechteck ? ::ps2xGsBridgeOption(71, 0) : 0;
        const uint32_t tw = uint32_t(rk) >> 16, th = uint32_t(rk) & 0xFFFFu;
        const bool aufRect = tw >= 64u && th >= 64u && tw <= 16384u && th <= 16384u && !(tw == W && th == H);
        if (aufRect && !zweiPass) { ++presTexOld; return false; }
        const uint32_t dw = outW >= 0 ? uint32_t(outW) : (w == 512u ? 640u : 0u), W2 = dw > w ? dw * N : W;
        if (!m_ptTried)
        {
            m_ptTried = true;
            static const char *vs = "void main() { const vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
            static const char *fa =
            "layout(binding = 6) uniform sampler2D src;\n"
            "layout(location = 0) uniform uint OX; layout(location = 1) uniform uint OY; layout(location = 2) uniform uint W; layout(location = 3) uniform uint H; layout(location = 4) uniform uint K; layout(location = 5) uniform uint C0; layout(location = 6) uniform uint C1;\n"
            "layout(location = 0) out vec4 o;\n"
            "vec3 px(int x, int y) { return clamp(round(texelFetch(src, ivec2(int(OX) + clamp(x, 0, int(W) - 1), int(OY) + clamp(y, 0, int(H) - 1)), 0).rgb * 255.0), 0.0, 255.0) / 255.0; }\n"
            "void main()\n"
            "{\n"
            "    const ivec2 p = ivec2(gl_FragCoord.xy); const int x = p.x, y = p.y;\n"
            "    const vec3 e = px(x, y);\n"
            "    if (uint(x) < C0 || uint(x) >= C1) { o = vec4(0.0, 0.0, 0.0, 1.0); return; }   // scope side bars\n"
            "    if (K == 0u) { o = vec4(e, 1.0); return; }\n"
            "    const vec3 b = px(x, y - 1), d = px(x - 1, y), f = px(x + 1, y), h = px(x, y + 1);\n"
            "    const vec3 a = px(x - 1, y - 1), cc = px(x + 1, y - 1), g = px(x - 1, y + 1), ii = px(x + 1, y + 1);\n"
            "    vec3 mn = min(min(min(d, e), min(f, b)), h), mx = max(max(max(d, e), max(f, b)), h);\n"
            "    mn += min(mn, min(min(a, cc), min(g, ii))); mx += max(mx, max(max(a, cc), max(g, ii)));\n"
            "    const vec3 amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, vec3(1.0e-4)), 0.0, 1.0));\n"
            "    const float peak = -1.0 / mix(8.0, 5.0, clamp(float(K) / 100.0, 0.0, 1.0));\n"
            "    const vec3 w = amp * peak;\n"
            "    const vec3 c = clamp((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w), 0.0, 1.0);\n"
            "    o = vec4(vec3(uvec3(c * 255.0 + 0.5)) / 255.0, 1.0);\n"
            "}\n";
            static const char *fb =
            "layout(binding = 6) uniform sampler2D src;\n"
            "layout(location = 0) uniform uint HZ; layout(location = 1) uniform uint S; layout(location = 2) uniform uint D; layout(location = 3) uniform uint C0; layout(location = 4) uniform uint C1;\n"
            "layout(location = 0) out vec4 o;\n"
            "void main()\n"
            "{\n"
            "    const ivec2 p = ivec2(gl_FragCoord.xy); const bool hz = HZ != 0u;\n"
            "    const float f = float(S) / float(D), k = max(f, 1.0);\n"
            "    const float sp = (float(hz ? p.x : p.y) + 0.5) * f - 0.5;\n"
            "    const int r = int(ceil(2.0 * k)), c0 = int(floor(sp)), lim = int(S) - 1;\n"
            "    vec4 acc = vec4(0.0); float ws = 0.0;\n"
            "    for (int d = -r + 1; d <= r; ++d)\n"
            "    {\n"
            "        const int q = c0 + d; const float t = abs(sp - float(q)) / k;\n"
            "        const float wgt = t < 1.0e-5 ? 1.0 : (t >= 2.0 ? 0.0 : 2.0 * sin(3.14159265 * t) * sin(1.57079633 * t) / (9.8696044 * t * t));\n"
            "        if (wgt == 0.0) continue;\n"
            "        const int qc = clamp(q, 0, lim);\n"
            "        acc += wgt * round(texelFetch(src, hz ? ivec2(qc, p.y) : ivec2(p.x, qc), 0) * 255.0); ws += wgt;\n"
            "    }\n"
            "    o = vec4(uvec4(clamp(acc / max(ws, 1.0e-6) + 0.5, 0.0, 255.0))) / 255.0;\n"
            "    if (uint(p.x) < C0 || uint(p.x) >= C1) o.rgb = vec3(0.0);   // scope side bars (last pass only)\n"
            "}\n";
            m_ptProg[0] = makeGfxProgram(vs, fa, "picture pass (convert + sharpen)");
            m_ptProg[1] = makeGfxProgram(vs, fb, "picture pass (scale)");
            std::fprintf(stderr, "[ts2gs] shown picture as a texture: %s\n", m_ptProg[0] && m_ptProg[1] ? "on (fragment passes, no pixel buffers)" : "shader build failed, the way before");
        }
        if (!m_ptProg[0] || !m_ptProg[1]) { ++presTexOld; return false; }
        // the passes of this picture: kind (0 convert/sharpen, 1 scale across, 2 scale down), size of its result
        struct Pass { int kind; uint32_t w, h, k; };
        Pass ps[3]; int np = 0;
        if (aufRect) { ps[np++] = {0, W, H, klar}; ps[np++] = {1, tw, H, 0u}; ps[np++] = {2, tw, th, 0u}; }
        else { ps[np++] = {0, W, H, W2 != W ? 0u : klar}; if (W2 != W) { ps[np++] = {1, W2, H, 0u}; if (klar) ps[np++] = {0, W2, H, klar}; } }
        for (int i = 0; i < np; ++i) if (!presTexZiel(i, ps[i].w, ps[i].h)) { ++presTexOld; return false; }
        uint32_t c0 = 0u, c1 = 0xFFFFFFFFu;
        if (!scopeSpalten(ps[np - 1].w, ps[np - 1].h, c0, c1)) { c0 = 0u; c1 = 0xFFFFFFFFu; }
        glBindVertexArray(hwVao);
        glDisable(0x0B71 /* DEPTH_TEST */); glDisable(0x0BD0 /* DITHER */); glDisablei(0x0BE2, 0); glColorMaski(0, 1, 1, 1, 1);
        GLuint cur = r.col; uint32_t cw = W, ch = H;
        for (int i = 0; i < np; ++i)
        {
            const bool last = i == np - 1; const uint32_t b0 = last ? c0 : 0u, b1 = last ? c1 : 0xFFFFFFFFu;
            if (ps[i].kind == 0)
            {
                glUseProgram(m_ptProg[0]);
                glUniform1ui(0, i == 0 ? ox * N : 0u); glUniform1ui(1, i == 0 ? oy * N : 0u); glUniform1ui(2, cw); glUniform1ui(3, ch); glUniform1ui(4, ps[i].k); glUniform1ui(5, b0); glUniform1ui(6, b1);
            }
            else
            {
                glUseProgram(m_ptProg[1]);
                glUniform1ui(0, ps[i].kind == 1 ? 1u : 0u); glUniform1ui(1, ps[i].kind == 1 ? cw : ch); glUniform1ui(2, ps[i].kind == 1 ? ps[i].w : ps[i].h); glUniform1ui(3, b0); glUniform1ui(4, b1);
            }
            glBindFramebuffer(0x8D40, m_ptFbo[i]); glViewport(0, 0, GLsizei(ps[i].w), GLsizei(ps[i].h)); glBindTextureUnit(6, cur); glDrawArrays(4, 0, 3);
            cur = m_ptTex[i]; cw = ps[i].w; ch = ps[i].h;
        }
        glBindFramebuffer(0x8D40, 0); glBindTextureUnit(6, 0);
        m_ptLast = np - 1;
        static uint32_t lw = 0, lh = 0;
        if (lw != cw || lh != ch) { lw = cw; lh = ch; std::fprintf(stderr, "[ts2gs] picture %ux%u goes out as %ux%u (%s, as a texture, %d passes)\n", W, H, cw, ch, aufRect ? "the window rectangle" : "display width", np); }
        ow = cw; oh = ch; ++presTexNew;
        return true;
    }
    static bool presTexCheck() { static const bool on = std::getenv("TS2_GS_PRESTEX_CHECK") != nullptr; return on; }
    bool m_ptCheckPending = false; uint32_t m_ptCheckW = 0, m_ptCheckH = 0; uint64_t presTexChecked = 0, presTexBad = 0, presTexBadBytes = 0; uint32_t presTexMaxDiff = 0;
    void presTexVergleich(int src, uint32_t ow, uint32_t oh)
    {
        if (!m_ptCheckPending) return;
        m_ptCheckPending = false; ++presTexChecked;
        if (src < 0 || ow != m_ptCheckW || oh != m_ptCheckH) { ++presTexBad; static int s = 0; if (s++ < 6) std::fprintf(stderr, "[present] TEXTURE CHECK: sizes differ, texture %ux%u, the way before %ux%u\n", m_ptCheckW, m_ptCheckH, ow, oh); return; }
        const size_t bytes = size_t(ow) * oh * 4u;
        std::vector<uint8_t> a(bytes), b(bytes);
        bBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
        glGetNamedBufferSubData(bufs[src], 0, GLsizeiptr(bytes), a.data());
        glGetTextureImage(m_ptTex[m_ptLast], 0, 0x1908, 0x1401, GLsizei(bytes), b.data());
        uint64_t n = 0, n2 = 0; uint32_t mx = 0; size_t at = 0;
        for (size_t k = 0; k < bytes; ++k) if (a[k] != b[k]) { const uint32_t d = uint32_t(std::abs(int(a[k]) - int(b[k]))); if (!n) at = k; ++n; if (d > 1u) ++n2; mx = std::max(mx, d); }
        if (n) { ++presTexBad; presTexBadBytes += n; presTexMaxDiff = std::max(presTexMaxDiff, mx); static int s = 0; if (s++ < 12) std::fprintf(stderr, "[present] TEXTURE CHECK: %llu of %zu bytes differ (by more than 1: %llu, largest %u), first at pixel %zu,%zu channel %zu: texture %u, the way before %u\n", (unsigned long long)n, bytes, (unsigned long long)n2, mx, (at / 4u) % ow, (at / 4u) / ow, at % 4u, unsigned(b[at]), unsigned(a[at])); }
    }
    // the finished picture into a buffer on the GPU: src >= 0 = pixel buffer src, src < 0 = the picture texture
    void picToBuffer(int src, GLuint dst, size_t bytes, bool barrier)
    {
        if (src >= 0)
        {
            if (barrier) bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            glCopyNamedBufferSubData(bufs[src], dst, 0, 0, GLsizeiptr(bytes));
            return;
        }
        glBindBuffer(0x88EB /* PIXEL_PACK_BUFFER */, dst);
        glGetTextureImage(m_ptTex[m_ptLast], 0, 0x1908 /* RGBA */, 0x1401 /* UNSIGNED_BYTE */, GLsizei(bytes), nullptr);
        glBindBuffer(0x88EB, 0);
    }
    int sharedStart(uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, uint32_t &ow, uint32_t &oh)
    {
        TCat tcat_(this, 12);
        radarFrameEnd();
        int src = 7;
        presentEncode(psm, fbpBlock, fbw, ox, oy, w, h, true, ow, oh, src);
        presTexVergleich(src, ow, oh);
        const size_t bytes = size_t(ow) * oh * 4u;
        std::lock_guard<std::mutex> shl(m_shMx);
        if (!sharedReady(bytes)) return -1;
        const int k = int(m_shNext); m_shNext = (m_shNext + 1u) % 3u;
        if (src >= 0) gpuScopeBalken(src, ow, oh);   // (texture path: the bars are part of its last pass)
        SharedSlot &sl = m_sh[k];
        if (sl.fence) { glClientWaitSync(sl.fence, 0x1u, 1000000000ull); glDeleteSync(sl.fence); sl.fence = nullptr; }
        picToBuffer(src, sl.buf, bytes, true);
        sl.w = ow; sl.h = oh;
        shotDump(src, ow, oh);
        tsStop();
        sl.fence = glFenceSync(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0);
        glFlush();
        return k;
    }
    bool sharedPoll(int k, bool wait, uint32_t &w, uint32_t &h)
    {
        TCat tcat_(this, 12);
        if (k < 0 || k > 2) return false;
        std::lock_guard<std::mutex> shl(m_shMx);
        SharedSlot &sl = m_sh[k];
        if (!sl.fence) return false;
        const GLenum st = glClientWaitSync(sl.fence, wait ? 0x1u : 0u, wait ? 1000000000ull : 0ull);
        if (st != 0x911A && st != 0x911C) return false;
        glDeleteSync(sl.fence); sl.fence = nullptr;
        w = sl.w; h = sl.h;
        return true;
    }
    // ---- p56, 23 Dec 2026 (user: "240 pictures did not arrive", RX 7900 XT at 4x: 100-120 in the window, the game itself down to
    // 50-55): every shown picture of the in-between mode was read back to the CPU by the drawing thread, waiting for it, and sent up
    // again (about 5 ms each at 4x), while the 60 Hz mode had the way without a copy for weeks. Now a finished picture stays in a
    // buffer on the GPU (OutBuf, a ring in the backend); the pacing thread has its own context and copies it into the slot shared
    // with the window when it is due (or reads it back there, where nobody waits, when the window offers no slots: Windows).
    struct OutBuf { GLuint buf = 0; size_t size = 0; GLsync fence = nullptr; uint32_t w = 0, h = 0; };
    bool presentToBuf(uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, OutBuf &o)
    {
        TCat tcat_(this, 9);
        radarFrameEnd();
        uint32_t ow = 0, oh = 0; int src = 7;
        presentEncode(psm, fbpBlock, fbw, ox, oy, w, h, true, ow, oh, src);
        const size_t bytes = size_t(ow) * oh * 4u;
        if (!bytes) return false;
        if (src >= 0) gpuScopeBalken(src, ow, oh);
        if (o.fence) { glDeleteSync(o.fence); o.fence = nullptr; }
        if (o.size < bytes)
        {
            if (!o.buf) glCreateBuffers(1, &o.buf);
            o.size = bytes + bytes / 8u; glNamedBufferData(o.buf, GLsizeiptr(o.size), nullptr, 0x88EA /* DYNAMIC_COPY */);
        }
        picToBuffer(src, o.buf, bytes, true);
        tsStop();
        o.w = ow; o.h = oh;
        o.fence = glFenceSync(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0);
        glFlush();
        return true;
    }
    // pacing thread (its own context): the picture into the next slot shared with the window; -1 = no slots here
    int outToShared(const OutBuf &o)
    {
        const size_t bytes = size_t(o.w) * o.h * 4u;
        std::lock_guard<std::mutex> shl(m_shMx);
        if (!sharedReady(bytes)) return -1;
        const int k = int(m_shNext); m_shNext = (m_shNext + 1u) % 3u;
        SharedSlot &sl = m_sh[k];
        if (sl.fence) { glClientWaitSync(sl.fence, 0x1u, 1000000000ull); glDeleteSync(sl.fence); sl.fence = nullptr; }
        glCopyNamedBufferSubData(o.buf, sl.buf, 0, 0, GLsizeiptr(bytes));
        sl.w = o.w; sl.h = o.h;
        GLsync f = glFenceSync(0x9117, 0);
        glClientWaitSync(f, 0x1u /* FLUSH */, 100000000ull); glDeleteSync(f);
        return k;
    }
    int kantenStaerke()
    {
        static const int aa = [this] {
            if (const char *e = std::getenv("TS2_GS_AA"); e && *e) return std::clamp(std::atoi(e), 0, 100);
            // 17 Dec 2026 (user: anti-aliasing settings seem to do nothing): launcher and game menu only write
            // kantenglaettung/anti_aliasing = 0, 4 or 8 (Bridge.cpp cfg.kanten), but this read it as a strength
            // 0..100, so "8x" meant 8 % and was invisible. 4 -> 75, 8 -> 100; any other value stays a strength.
            // The FXAA switch (fxaa=1) also turns it on (75) when the anti-aliasing setting itself is off.
            int v = einstellung("kantenglaettung", "anti_aliasing"); if (v < 0) v = einstellung("kantenglaettung", "antialiasing");
            v = v == 4 ? 75 : v == 8 ? 100 : v;
            if (v <= 0 && einstellung("fxaa", "fxaa") == 1) v = 75;
            return v >= 0 ? std::clamp(v, 0, 100) : 0; }();   // 15 Dec evening: off by default (PCSX2 1.5.5 look has none; the menu FXAA switch drives PCSX2's own)
        static bool gemeldet = false;
        if (!gemeldet) { gemeldet = true; std::fprintf(stderr, "[ts2gs] edge smoothing %d\n", aa); }
        return aa;
    }
    // the compute work of a shown picture: gross = real NxN size (+ FSR); src = buffer holding the result
    void presentEncode(uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, bool gross, uint32_t &ow, uint32_t &oh, int &src)
    {
        ++presentCount();
        flush();
        HwRt *dt = hwDirectFind(psm, fbpBlock, fbw, ox, oy, w, h, gross && hires > 1u);
        if (!dt) hwResolvePending(nullptr);   // the shown picture reads GS memory (unless it comes straight from a target)
        tsStart();
        src = 7;
        if (gross && dt && presTex(*dt, ox, oy, w, h, ow, oh))
        {
            if (!presTexCheck()) { src = -1; return; }
            tsStop(); m_ptCheckW = ow; m_ptCheckH = oh; m_ptCheckPending = true; tsStart();   // self check: the way before runs too
        }   // 23 Dec: the picture is a texture (src -1)
        if (gross && hires > 1u)
        {
            const uint32_t n = hires * hires;
            // (15 Dec: room for the window-rectangle picture too, the second scaling pass writes it back into this buffer)
            const int rk0 = ::ps2xGsBridgeOption(71, 0); const size_t rect0 = size_t(uint32_t(rk0) >> 16) * (uint32_t(rk0) & 0xFFFFu);
            bData(7, std::max(size_t(w) * h * n, rect0 <= (size_t(16384) * 16384) ? rect0 : 0) * 4u, nullptr);
            uint32_t p[16] = {10u, psm, fbpBlock, fbw, ox, oy, w, h, hires};
            if (dt) hwDirectRun(*dt, psm, fbpBlock, fbw, ox, oy, w, h); else op(p, w * h * n, false);
        }
        else
        {
            const size_t bytes = size_t(w) * h * 4u;
            bData(7, std::max<size_t>(bytes, 16), nullptr);
            uint32_t p[16] = {7u, psm, fbpBlock, fbw, ox, oy, w, h};
            if (dt) hwDirectRun(*dt, psm, fbpBlock, fbw, ox, oy, w, h, false); else op(p, w * h, false);
        }
        const uint32_t sc = (gross && hires > 1u) ? hires : 1u;
        if (gross && fsr && fsrScale > 1u)
        {
            const uint32_t ws = w * sc, hs = h * sc, W = ws * fsrScale, H = hs * fsrScale;
            const size_t ob = size_t(W) * H * 4u;
            if (fsrBytes != ob) { bData(13, ob, nullptr); bData(14, ob, nullptr); fsrBytes = ob; }
            bindMine();
            uint32_t q[16] = {0u, ws, hs, W, H, fbits(fsrSharp)};
            if (!vk) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, bufs[14]);   // FSR output on binding 15 for this pass (OpenGL: 14 = decoded textures)
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
            q[0] = 1u;
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
            if (!vk) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, bufs[15]);
            ow = W; oh = H; src = 14;
            nachbearbeitung(src, ow, oh);
            return;
        }
        ow = w * sc; oh = h * sc;
        if (!gross) return;
        // 15 Dec 2026 (user: "still hard edges, nothing soft"): edge smoothing (op 18, FXAA style) on the drawn picture before
        // it is scaled, so the scaling carries the soft edges. Setting "kantenglaettung"/"antialiasing" 0..100 (0 off,
        // default 75 = sub-pixel strength); TS2_GS_AA overrides for tests.
        if (src == 7)
        {
            const int aa = kantenStaerke();
            if (aa > 0)
            {
                const size_t bytes = size_t(ow) * oh * 4u;
                bData(13, bytes, nullptr); fsrBytes = 0;
                uint32_t q[16] = {18u, ow, oh, uint32_t(aa), 1u};
                op(q, ow * oh, false);
                bBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
                bCopy(bufs[13], bufs[7], 0, 0, bytes);
                bBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            }
        }
        // 13 Dec (user: picture soft, "pixel mush"): TS2 draws 512 wide and is shown 640 wide; the bridge stretched it
        // bilinearly and then again to the window. Here the picture goes to its display width with a sharp Lanczos 2 filter
        // (at every resolution, 1x on the Deck too), so the bridge copies it 1:1. TS2_GS_OUTW=0 off, =<n> display width at 1x.
        static const int outW = [] { const char *e = std::getenv("TS2_GS_OUTW"); return e && *e ? std::atoi(e) : -1; }();
        const uint32_t dw = outW >= 0 ? uint32_t(outW) : (w == 512u ? 640u : 0u);
        // 15 Dec 2026 (user: soft double picture, "crooked numbers"; his log: 1920x1344 stretched to 3100x1728 by the bridge,
        // then the desktop scaled the window again): the bridge reports the picture rectangle in window pixels (option 71).
        // The picture is scaled here to exactly that size in one sharp pass (op 17, Lanczos 2, wider kernel when shrinking),
        // the colour/clarity work runs after it on the final pixels, and the bridge copies 1:1. TS2_GS_RECHTECK=0 = old way.
        static const bool aufRechteck = [] { const char *e = std::getenv("TS2_GS_RECHTECK"); return !(e && *e == '0'); }();
        const int rk = aufRechteck ? ::ps2xGsBridgeOption(71, 0) : 0;
        const uint32_t tw = uint32_t(rk) >> 16, th = uint32_t(rk) & 0xFFFFu;
        if (tw >= 64u && th >= 64u && tw <= 16384u && th <= 16384u && !(tw == w * sc && th == h * sc))
        {
            const uint32_t W = w * sc, H = h * sc;
            // 15 Dec 2026 (window photo next to PCSX2: still softer): sharpening and colour work run on the drawn picture
            // BEFORE it is scaled to the window, like PCSX2 does (CAS at the internal resolution). After the scaling the
            // edges are spread over more pixels and the same strength did much less. TS2_GS_KLAR_DANACH=1 = after, as before.
            static const bool klarDanach = [] { const char *e = std::getenv("TS2_GS_KLAR_DANACH"); return e && *e == '1'; }();
            if (!klarDanach)
            {
                int s0 = 7; nachbearbeitung(s0, W, H);
                if (s0 == 13) { bBarrier(GL_SHADER_STORAGE_BARRIER_BIT); bCopy(bufs[13], bufs[7], 0, 0, size_t(W) * H * 4u); bBarrier(GL_SHADER_STORAGE_BARRIER_BIT); }
            }
            static const bool zweiPass = [] { const char *e = std::getenv("TS2_GS_RECHTECK_2PASS"); return !(e && *e == '0'); }();
            if (zweiPass && !vk && m_bsz[7] >= size_t(tw) * th * 4u)
            {   // separable: horizontal into 13 (tw x H), then vertical back into 7 (tw x th); 7 may grow after pass 1 read it
                bData(13, size_t(tw) * H * 4u, nullptr); fsrBytes = 0;
                uint32_t q[16] = {17u, W, H, tw, th, 1u};
                op(q, tw * H, false);
                bBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
                q[5] = 2u;
                op(q, tw * th, false);
                ow = tw; oh = th; src = 7;
            }
            else
            {
                bData(13, size_t(tw) * th * 4u, nullptr); fsrBytes = 0;
                uint32_t q[16] = {17u, W, H, tw, th};
                op(q, tw * th, false);
                ow = tw; oh = th; src = 13;
            }
            static uint32_t lw = 0, lh = 0;
            if (lw != tw || lh != th) { lw = tw; lh = th; std::fprintf(stderr, "[ts2gs] picture %ux%u scaled to the window rectangle %ux%u (Lanczos)\n", W, H, tw, th); }
            if (klarDanach) nachbearbeitung(src, ow, oh);
            return;
        }
        if (dw > w)
        {
            const uint32_t W = w * sc, H = h * sc, W2 = dw * sc;
            bData(13, size_t(W2) * H * 4u, nullptr); fsrBytes = 0;
            uint32_t q[16] = {14u, W, H, W2};
            op(q, W2 * H, false);
            ow = W2; oh = H; src = 13;
        }
        nachbearbeitung(src, ow, oh);
    }
    // 13 Dec (user: "milky mush", settings without effect): the picture work that used to sit outside the renderer and did
    // not reach it. Launcher "effects" (effekte=klar|filmisch, en clear|cinematic) ran through vkBasalt, which only hooks
    // Vulkan windows, while the own renderer shows through OpenGL: no effect at all. The same colour tables (and the
    // sharpening of those presets) now run here. "klarheit"/"clarity" 0..100 is the crystal clear pass. TS2_GS_FX and
    // TS2_GS_KLAR override for tests. Works at every resolution. src 7 or 13 (or 14 after FSR) -> result in 7 or 13.
    std::vector<uint32_t> m_lut; int m_fxMode = -2, m_klar = -1; std::string m_shaderDir;
    static std::string einstellungText(const char *k1, const char *k2)
    {
        std::string pfad;
        if (const char *c = std::getenv("PS2XGS_CFG"); c && *c) pfad = c;
        else
        {
#ifdef _WIN32
            const char *xdg = std::getenv("APPDATA"), *home = std::getenv("USERPROFILE");
#else
            const char *xdg = std::getenv("XDG_CONFIG_HOME"), *home = std::getenv("HOME");
#endif
            const char *name = std::getenv("PS2XGS_CFGNAME");
            pfad = ((xdg && *xdg) ? std::string(xdg) : std::string(home ? home : "/tmp") + "/.config") + "/" + (name && *name ? name : "ts2-recomp");
            const char *en = std::getenv("PS2XGS_CFG_EN");
            pfad += (en && *en == '1') ? "/settings.ini" : "/einstellungen.ini";
        }
        std::ifstream f(pfad); std::string st;
        for (std::string z; std::getline(f, z);)
        {
            const size_t g = z.find('=');
            if (g == std::string::npos) continue;
            std::string k = z.substr(0, g); while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (k == k1 || k == k2) { st = z.substr(g + 1); while (!st.empty() && (st.back() == '\r' || st.back() == ' ' || st.back() == '\t')) st.pop_back(); }
        }
        return st;
    }
    bool ladeLut(const std::string &name, const std::string &alt)
    {
        std::vector<std::string> dirs;
        if (const char *e = std::getenv("TS2_GS_FXDIR"); e && *e) dirs.push_back(e);
        for (const char *sub : {"/../effekte/", "/../effects/", "/effekte/", "/effects/", "/../../SotC Recomp/tools/effekte/"}) dirs.push_back(m_shaderDir + sub);
        for (const std::string &d : dirs)
            for (const std::string &n : {name, alt})
            {
                std::ifstream f(d + n + ".cube");
                if (!f.is_open()) continue;
                std::vector<uint32_t> t; t.reserve(32768);
                for (std::string z; std::getline(f, z) && t.size() < 32768;)
                {
                    if (z.empty() || !(std::isdigit((unsigned char)z[0]) || z[0] == '-' || z[0] == '.')) continue;
                    float r, g, b; if (std::sscanf(z.c_str(), "%f %f %f", &r, &g, &b) != 3) continue;
                    auto q = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                    t.push_back(q(r) | (q(g) << 8) | (q(b) << 16));
                }
                if (t.size() == 32768) { m_lut.swap(t); std::fprintf(stderr, "[ts2gs] effects: colour table %s\n", (d + n + ".cube").c_str()); return true; }
            }
        return false;
    }
    // true when the picture gets work of its own (effects, clarity): then it takes the real-size path at 1x too (Deck)
    bool nachbearbeitungAn()
    {
        if (m_fxMode == -2)
        {   // read once: a change applies on the next start, like the menu says
            std::string fx; if (const char *e = std::getenv("TS2_GS_FX")) fx = e; else fx = einstellungText("effekte", "effects");
            // 15 Dec 2026 (user: "a weird film / filter on it"): never set = no colour table (the plain picture)
            m_fxMode = (fx == "klar" || fx == "clear") ? 1 : (fx == "filmisch" || fx == "cinematic") ? 2 : 0;
            if (m_fxMode == 1 && !ladeLut("klar", "clear"))
            {   // the clear table is a plain levels curve: black point 0.0375, gain 1.0594 per channel (fitted exactly)
                m_lut.resize(32768);
                for (uint32_t b = 0; b < 32; ++b) for (uint32_t g = 0; g < 32; ++g) for (uint32_t r = 0; r < 32; ++r)
                {
                    auto q = [](uint32_t i) { return uint32_t(std::lround(std::clamp((float(i) / 31.0f - 0.0375f) * 1.0594f, 0.0f, 1.0f) * 255.0f)); };
                    m_lut[b * 1024u + g * 32u + r] = q(r) | (q(g) << 8) | (q(b) << 16);
                }
                std::fprintf(stderr, "[ts2gs] effects: clear (built-in table)\n");
            }
            if (m_fxMode == 2 && !ladeLut("filmisch", "cinematic")) { std::fprintf(stderr, "[ts2gs] effects: cinematic table not found, off\n"); m_fxMode = 0; }
            if (const char *e = std::getenv("TS2_GS_KLAR"); e && *e) m_klar = std::clamp(std::atoi(e), 0, 100);
            else
            {   // 15 Dec 2026 (user: settings without effect): the menu's "Sharpening (AMD CAS)" and its strength only reached
                // PCSX2's own picture, not the own renderer. They drive the clarity pass now: off = 0, on = strength x 1.4
                // (default 25 -> 35, the old default). An explicit "klarheit"/"clarity" still wins.
                const int v = einstellung("klarheit", "clarity"), cas = einstellung("cas", "cas"), st = einstellung("cas_staerke", "cas_strength");
                if (v >= 0) m_klar = std::clamp(v, 0, 100);
                // 15 Dec 2026 (measured on the dam tunnel: CAS 25 on the finished 4x picture raised the pixel noise 60-80 % over
                // PCSX2 = the "grain" the user saw): the own renderer does not sharpen unless "klarheit"/"clarity" asks for it.
                // The menu's CAS strength still applies when CAS is on AND set above the default 25. TS2_GS_KLAR overrides.
                // (17:00 correction: the PCSX2 test shots are taken BEFORE its CAS, so "PCSX2 has less pixel noise" compared a
                // sharpened own picture with an unsharpened PCSX2 one. In the window 1.5.5 shows PCSX2 + CAS 25. CAS stays as set.)
                // (18:35, new approach after the window photos: the picture goes through PCSX2's own chain, whose CAS now
                // reaches it (GSRenderer::PresentCurrentFrame). The renderer does not sharpen on top of that: only an explicit
                // "klarheit"/"clarity" turns the own pass on.)
                else if (cas >= 0) { (void)st; m_klar = 0; }
                else m_klar = m_fxMode ? 35 : 0;
            }
            std::fprintf(stderr, "[ts2gs] picture: effects %s, clarity %d\n", m_fxMode == 1 ? "clear" : m_fxMode == 2 ? "cinematic" : "off", m_klar);
        }
        return m_fxMode != 0 || m_klar > 0;
    }
    void nachbearbeitung(int &src, uint32_t W, uint32_t H)
    {
        if (!nachbearbeitungAn()) return;
        const size_t bytes = size_t(W) * H * 4u;
        if (src == 14) { bData(7, bytes, nullptr); bCopy(bufs[14], bufs[7], 0, 0, bytes); bBarrier(GL_SHADER_STORAGE_BARRIER_BIT); src = 7; }
        auto andere = [&](int s) { const int o = s == 7 ? 13 : 7; bData(o, bytes, nullptr); if (o == 13) fsrBytes = 0; return o; };
        if (m_fxMode)
        {
            setData(m_lut.data(), m_lut.size() * 4u);
            const int o = andere(src);
            uint32_t q[16] = {16u, W, H, 100u, src == 7 ? 1u : 0u};
            op(q, W * H, false);
            src = o;
        }
        if (m_klar > 0)
        {
            const int o = andere(src);
            uint32_t q[16] = {15u, W, H, uint32_t(m_klar), src == 7 ? 1u : 0u};
            op(q, W * H, false);
            src = o;
        }
    }
    void presentFrame(uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, std::vector<uint8_t> &out,
                      uint32_t *ow = nullptr, uint32_t *oh = nullptr)
    {
        TCat tcat_(this, 9);
        radarFrameEnd();
        ++presentCount();
        flush(); hwResolvePending(nullptr);
        if (ow && oh && hires > 1u)
        {   // real NxN: the sub-pixels become pixels, then FSR on top if wanted
            const uint32_t n = hires * hires;
            bData(7, size_t(w) * h * 4u * n, nullptr);
            uint32_t p[16] = {10u, psm, fbpBlock, fbw, ox, oy, w, h, hires};
            op(p, w * h * n, false);
            w *= hires; h *= hires;
        }
        else
        {
        const size_t bytes = size_t(w) * h * 4u;
        bData(7, std::max<size_t>(bytes, 16), nullptr);
        uint32_t p[16] = {7u, psm, fbpBlock, fbw, ox, oy, w, h};
        op(p, w * h, false);
        }
        const size_t bytes = size_t(w) * h * 4u;
        if (ow && oh && fsr && fsrScale > 1u)
        {
            const uint32_t W = w * fsrScale, H = h * fsrScale;
            const size_t ob = size_t(W) * H * 4u;
            if (fsrBytes != ob) { bData(13, ob, nullptr); bData(14, ob, nullptr); fsrBytes = ob; }
            bindMine();
            uint32_t q[16] = {0u, w, h, W, H, fbits(fsrSharp)};
            if (!vk) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, bufs[14]);   // FSR output on binding 15 for this pass (OpenGL: 14 = decoded textures)
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
            q[0] = 1u;
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
            if (!vk) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, bufs[15]);
            out.resize(ob);
            bRead(14, 0, ob, out.data());
            *ow = W; *oh = H;
            scopeBalken(out, W, H);
            return;
        }
        if (ow) *ow = w;
        if (oh) *oh = h;
        out.resize(bytes);
        bRead(7, 0, bytes, out.data());
        scopeBalken(out, w, h);
    }
    // 21 Dec 2026 (16:9 Vintage Rifle scope, ps2_memory.cpp g_ps2xScopeRing*): while a scope view is up, the columns left and right of
    // the squeezed scope ring are black like on the PS2 (there the black sides fill the 4:3 picture to its edges)
    static void scopeBalken(std::vector<uint8_t> &out, uint32_t w, uint32_t h)
    {
        if (!::g_ps2xFovGezoomt.load(std::memory_order_relaxed) || w < 64u || h == 0u || out.size() < size_t(w) * h * 4u) return;
        const long long jetzt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (jetzt - ::g_ps2xScopeRingMs.load(std::memory_order_relaxed) > 100) return;
        const int x0 = ::g_ps2xScopeRingX0.load(std::memory_order_relaxed), x1 = ::g_ps2xScopeRingX1.load(std::memory_order_relaxed);
        if (x0 < 8 || x1 > 632 || x1 - x0 < 200) return;   // no gap at the sides (4:3, full-width scope pictures)
        // the 2D coordinates are centred on 320 with one unit = 1/512 of the shown width (TS2 draws a 512 wide frame; measured
        // j5112: the ring edges 152/488 lay at 110/530 of 640 on screen)
        auto spalte = [&](int x, bool hoch) { const double f = 0.5 + (double(x) - 320.0 + (hoch ? -1.5 : 1.5)) / 512.0;  /* 1.5 units inside: the sprite edge left a faint seam */ const double c = std::clamp(f, 0.0, 1.0) * double(w); return uint32_t(hoch ? std::ceil(c) : std::floor(c)); };
        const uint32_t c0 = spalte(x0, false), c1 = std::min<uint32_t>(w, spalte(x1, true));
        for (uint32_t y = 0; y < h; ++y)
        {
            uint8_t *row = out.data() + size_t(y) * w * 4u;
            for (uint32_t x = 0; x < c0; ++x) { row[x * 4u] = row[x * 4u + 1u] = row[x * 4u + 2u] = 0u; }
            for (uint32_t x = c1; x < w; ++x) { row[x * 4u] = row[x * 4u + 1u] = row[x * 4u + 2u] = 0u; }
        }
    }
    size_t fsrBytes = 0;
    // the whole GS memory state of another renderer (same GL context): start point for an in-between frame
    void copyStateFrom(GpuGs &o)
    {
        o.flush(); o.hwResolvePending(nullptr); flush();
        // 23 Dec 2026 (p56, code reading; user with in-between frames on: "the weapon disappears depending on where it is held"): the
        // targets on the graphics card (colour and depth) still held the LAST in-between picture and were taken for current ones,
        // because the write counters come from the other renderer. They are not written back any more (their memory is replaced
        // right here) and are loaded again when they are used. TS2_GS_MIDFRESH=0 = as before (tests).
        static const bool frisch = [] { const char *e = std::getenv("TS2_GS_MIDFRESH"); return !(e && *e == '0'); }();
        if (!frisch) hwResolvePending(nullptr);
        else for (HwRt &r : m_hwRts) { r.gen = 0; r.dirty = false; r.dz = false; r.dx0 = r.dy0 = 0; r.dx1 = r.dy1 = -1; }
        if (frisch) for (HwZ &z : m_hwZs) z.gen = 0;
        if (!vk) glMemoryBarrier(0xFFFFFFFFu);   // 23 Dec 2026 (p57, j5495: blocks of garbage in the in-between pictures): what shaders wrote has to be there before it is copied
        bCopy(o.bufs[0], bufs[0], 0, 0, 4 << 20);
        bCopy(o.bufs[1], bufs[1], 0, 0, size_t(512) * CLUT_SLOTS * 4);
        if (ssk > 1u && o.ssk == ssk)
        {
            bCopy(o.bufs[9], bufs[9], 0, 0, size_t(ssk - 1u) * (4 << 20));
            bCopy(o.bufs[11], bufs[11], 0, 0, 32768 * 4);
        }
        bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        m_clutSlot = o.m_clutSlot; m_cbp[0] = o.m_cbp[0]; m_cbp[1] = o.m_cbp[1];
        m_clutRing = o.m_clutRing; m_slotH = o.m_slotH; m_clutByH = o.m_clutByH; std::memcpy(m_pgGen, o.m_pgGen, sizeof m_pgGen); m_pgCounter = o.m_pgCounter;
        m_tr = o.m_tr; m_dir = o.m_dir; m_total = o.m_total; m_copied = o.m_copied; m_cacheValid = false;
        if (o.shadowOn() && shadowOn())
        {
            m_repl.sh.mem = o.m_repl.sh.mem; std::memcpy(m_repl.sh.gen, o.m_repl.sh.gen, sizeof m_repl.sh.gen);
            std::memcpy(m_repl.sh.drawn, o.m_repl.sh.drawn, sizeof m_repl.sh.drawn); std::memcpy(m_repl.sh.clut, o.m_repl.sh.clut, sizeof m_repl.sh.clut);
            m_repl.sh.counter = std::max(m_repl.sh.counter, o.m_repl.sh.counter) + 1u; m_repl.sh.clutGen = std::max(m_repl.sh.clutGen, o.m_repl.sh.clutGen) + 1u;
            m_replMarked.clear();
        }
        // generations of the copied memory are not this renderer's: the entries by place go. 24 Dec 2026 (p76, measured alone at 165 and 240 Hz: an
        // in-between picture decoded its ~45 textures again, enlarged them and made GPU textures of them, 2.4 ms each on a fast PC, more than half of
        // the whole picture): the entries by CONTENT hold in any memory and stay. A part of the pool is enough here (a picture shows 30 to 60 MB of
        // them); when it is used up, everything starts over as before. TS2_GS_MIDTEX=0 = all of them again for every picture (tests).
        m_dtc.clear();
        static const uint32_t behalten = [] { const char *e = std::getenv("TS2_GS_MIDTEX"); return uint32_t(std::clamp(e && *e ? std::atoi(e) : 160, 0, 1024)) << 18; }();   // MB -> words
        if (!behalten || !shadowData() || m_dtcUsed > behalten) { m_dtcC.clear(); m_dtcUsed = 0; ++m_dtcEpoch; }
    }
    void reset()
    {
        m_cbp[0] = m_cbp[1] = 0; m_dir = 3; m_total = 0; m_copied = 0; m_tr = {};
        markAllWritten();
        newClutSlot(false);
        uint32_t p[16] = {6u}; op(p, 512, false);
    }

private:
    std::vector<uint32_t> m_prims, m_states;
    // 12 Dec 2026: hashed instead of ordered (the ordered map compared up to 40 words a step, log n steps, per new state)
    struct StateHash { size_t operator()(const std::vector<uint32_t> &v) const { return size_t(XXH3_64bits(v.data(), v.size() * 4u)); } };
    std::unordered_map<std::vector<uint32_t>, uint32_t, StateHash> m_stateIdx;
    std::vector<Range> m_hw, m_hr;   // hazard ranges of the current primitive (kept: no allocation per primitive)
    std::vector<uint32_t> m_tileCnt = std::vector<uint32_t>(128 * 128, 0u);   // primitives per tile (counting sort, see flush)
    std::vector<uint32_t> m_primRect, m_lists, m_tilesBuf;                   // tile rectangle per primitive (x0, y0, x1, y1; empty: x0 > x1)
    GSDrawState m_cacheState{}; uint32_t m_cacheSi = 0; bool m_cacheSelf = false, m_cacheValid = false, m_cacheOne = false;
    std::vector<uint32_t> m_tileOrder;
    std::vector<Range> m_writes, m_reads;
    GSTransferCommand m_tr{}; uint32_t m_dir = 3, m_total = 0, m_copied = 0;
    uint32_t m_cbp[2] = {0, 0};
    uint32_t m_clutSlot = 0;
    // 13 Dec (GPU load study j4301: ~470 CLUT loads per frame, each a slot copy + a dispatch + two full barriers, the
    // biggest part of the GPU time at 1x): a load whose result already sits in a slot of this lap is not done again.
    // A slot's content is named by a hash of the load (its parameters, the write generation of the palette's pages and,
    // for loads that leave entries untouched, the hash of the slot it started from). Pages: own write generations, kept
    // for every GS memory write (passes, uploads, copies, clears). TS2_GS_CLUTCACHE=0 switches it off.
    uint32_t m_clutRing = 0; std::vector<uint64_t> m_slotH = std::vector<uint64_t>(CLUT_SLOTS, 0ull);
    std::unordered_map<uint64_t, uint32_t> m_clutByH;
    uint32_t m_pgGen[512] = {}; uint32_t m_pgCounter = 1;
    static bool clutCache() { static const bool on = [] { const char *e = std::getenv("TS2_GS_CLUTCACHE"); return !(e && *e == '0'); }(); return on; }
public:
    double tcatMs[14] = {};   // 16 Dec (TS2_GS_STATS): GPU-thread time per kind: submit, flush, op, upload, transfer, clear, clut, write, download, present
    static bool tcatOn() { static const bool on = std::getenv("TS2_GS_STATS") != nullptr; return on; }
    struct TCat { GpuGs *g; int k; std::chrono::steady_clock::time_point t; TCat(GpuGs *gg, int kk) : g(tcatOn() ? gg : nullptr), k(kk) { if (g) t = std::chrono::steady_clock::now(); } ~TCat() { if (g) g->tcatMs[k] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); } };
    void markWritten(const Range &r) { ++m_pgCounter; for (uint32_t pg = r.lo; pg < r.hi && pg < 512u; ++pg) m_pgGen[pg] = m_pgCounter; }
    void markAllWritten() { ++m_pgCounter; for (uint32_t &g : m_pgGen) g = m_pgCounter; std::fill(m_slotH.begin(), m_slotH.end(), 0ull); m_clutByH.clear(); }
    uint32_t m_texFilter = 2; std::chrono::steady_clock::time_point m_filterPoll{};
    // ---- texture replacements (packs, HD text): see ts2gs_repl_body.h ----
public:
    repl::Inst m_repl;
    uint64_t replHits = 0, replPending = 0;
    bool replOn() const { return m_repl.enabled && repl::Manager::get().any(); }
    // the CPU copy of GS memory runs for texture packs and for the decoded textures of the sub-pixels (2x-4x, AA)
    // 11 Dec 2026 (M3): the decoded copy can also serve sample 0 at 1x (bit-identical, GPU raster -35 % in the replay),
    // but in the real game on the Deck the CPU copy it needs costs more (1x avg 57.9 -> 55.9 fps, GPU thread 0.11 ->
    // 0.18 cores, Deck job 0047, twice each). So at 1x only with TS2_GS_DTC1=1
    // 22 Dec 2026 (GTX 1050 laptop: menus 40.6 fps, with the decoded copies at 1x 59.8, w028; pictures bit-identical, j5186):
    // the menus draw every pixel ~16 times with textured blended triangles, and at 1x each bilinear sample was 4 swizzled GS
    // memory reads + palette. At 1x the decoded copies are now used WHILE A FRONTEND SCREEN IS UP (menuHint, set by the game
    // side); levels at 1x stay on the exact path as before (the Deck measurement above). The page bookkeeping (cheap since
    // 16 Dec, per page) runs all the time so the copies are valid when a menu comes up. TS2_GS_DTCMENU=0 = off.
    static std::atomic<bool> &menuHint() { static std::atomic<bool> b{false}; return b; }
    static bool dtcMenu() { static const bool on = [] { const char *e = std::getenv("TS2_GS_DTCMENU"); return !(e && *e == '0'); }(); return on; }
    static bool dtc1() { static const bool e1 = [] { const char *e = std::getenv("TS2_GS_DTC1"); return e && e[0] == '1'; }(); return e1; }
    bool dtcAn() const { return m_dtcOn && (ssk > 1u || dtc1() || dtcPass() || (dtcMenu() && menuHint().load(std::memory_order_relaxed))); }
    bool dtcTrack() const { return m_dtcOn && (ssk > 1u || dtc1() || dtcPass() || dtcMenu()); }
    static bool dtcPass() { static const bool e = [] { const char *v = std::getenv("TS2_GS_DTCPASS"); return v && v[0] == '1'; }(); return e; }
    bool shadowOn() const { return replOn() || dtcTrack(); }
    // the texel data of the CPU copy is only needed for texture packs (content hashes); the decoded copies need pages only.
    // TS2_GS_SHADOWDATA=1 = always keep the full CPU copy (old way)
    bool shadowData() const { static const bool all = [] { const char *e = std::getenv("TS2_GS_SHADOWDATA"); return e && *e == '1'; }(); return replOn() || (all && dtcAn()) || (dtcContentOn() && dtcTrack()); }   // 23 Dec 2026: the content cache of the decoded textures hashes the CPU copy
    bool m_dtcOn = true;
    // ---- decoded textures: the display samples (sub-pixels) read a plain RGBA copy of static textures instead of
    // un-swizzling GS memory and looking up the palette for every texel; sample 0 keeps the exact path ----
    struct DtcKey { uint32_t tbp, tbw, psm, w, h, cpsm, csm, csa, texa, pad; uint64_t clut; bool operator==(const DtcKey &o) const { return std::memcmp(this, &o, sizeof o) == 0; } };
    struct DtcKeyH { size_t operator()(const DtcKey &k) const { return size_t(XXH3_64bits(&k, sizeof k)); } };
    struct DtcVal { uint32_t gen, off, hi = 0u, mips = 0u; };
    // 13 Dec: own mipmaps + trilinear/anisotropic for the display samples (settings "anisotrop"/"anisotropic" 0,2,4,8,16 and
    // "trilinear"; TS2_GS_ANISO / TS2_GS_TRILINEAR for tests). Word 40: bits 0-3 levels, 4-6 log2 max anisotropy, 7 trilinear.
    uint32_t mipWort() const
    {
        static const uint32_t w = [] {
            int a = -1, t = -1;
            if (const char *e = std::getenv("TS2_GS_ANISO"); e && *e) a = std::atoi(e); else a = einstellung("anisotrop", "anisotropic");
            if (const char *e = std::getenv("TS2_GS_TRILINEAR"); e && *e) t = std::atoi(e); else { t = einstellung("trilinear", "trilinear"); if (t >= 0) t = t == 1 ? 0 : 1; }   // launcher: 0 auto (on, our own mipmaps), 1 as PS2 (off, the game has none), 2 forced
            if (a < 0) a = 8; if (t < 0) t = 1;
            uint32_t la = 0; while (la < 4u && (2 << la) <= a) ++la;   // 2 -> 1, 4 -> 2, 8 -> 3, 16 -> 4
            std::fprintf(stderr, "[ts2gs] texture filtering: anisotropic %ux, trilinear %s\n", la ? (1u << la) : 1u, t > 0 ? "on" : "off");
            if (la == 0u && t <= 0) return 0u;
            return (la << 4) | (t > 0 ? 0x80u : 0u);
        }();
        return hires > 1u ? w : 0u;
    }
    // 13 Dec: texture quality (settings "texturqualitaet"/"texture_quality": 0 original, 1 high = 2x, 2 ultra = 4x;
    // TS2_GS_TEXUP=1/2 for tests). Only with real higher resolution (display samples exist), read once.
    uint32_t texUpLog2()
    {
        static const int q = [] { if (const char *e = std::getenv("TS2_GS_TEXUP"); e && *e) return std::clamp(std::atoi(e), 0, 2);
                                  int v = einstellung("texturqualitaet", "texture_quality"); if (v < 0) v = launcherWert("texturqualitaet"); return std::clamp(v < 0 ? 2 : v, 0, 2); }();   // nothing set anywhere: ultra, it costs nothing per frame
        static bool gemeldet = false; if (!gemeldet) { gemeldet = true; std::fprintf(stderr, "[ts2gs] texture quality: %s\n", q == 2 ? "ultra (4x)" : q == 1 ? "high (2x)" : "original"); }
        return hires > 1u ? uint32_t(q) : 0u;
    }
    std::unordered_map<DtcKey, DtcVal, DtcKeyH> m_dtc;
    // 23 Dec 2026: the same copies by content. tex = hash of the texels in the CPU copy of GS memory (repl::hashTexture),
    // clut = the palette hash of DtcKey, kind 0 = level 0 with its scaled chain, 1 = a plain copy (a game mip level).
    // The copies live in the pool (buffer 16), which only grows until it is started over: an entry is good until then.
    // TS2_GS_DTCCONTENT=0 = by memory place and generation only, as before.
    struct DtcCKey { uint64_t tex, clut; uint32_t psm, w, h, texa, kind, pad; bool operator==(const DtcCKey &o) const { return std::memcmp(this, &o, sizeof o) == 0; } };
    struct DtcCKeyH { size_t operator()(const DtcCKey &k) const { return size_t(XXH3_64bits(&k, sizeof k)); } };
    std::unordered_map<DtcCKey, DtcVal, DtcCKeyH> m_dtcC; uint64_t dtcContentHits = 0, dtcContentNo = 0;
    static bool dtcContentOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_DTCCONTENT"); return !(e && *e == '0'); }(); return on; }
    // repl::hashTexture hashes whole 256-byte blocks for 32-bit, 8-bit and 4-bit textures of at least one block: only sizes
    // made of whole blocks are covered completely (every other case is hashed texel by texel)
    static bool dtcHashable(uint32_t psm, uint32_t W, uint32_t H)
    {
        const uint32_t bx = psm == 0x13u ? 16u : psm == 0x14u ? 32u : 8u, by = (psm == 0x13u || psm == 0x14u) ? 16u : 8u;
        const bool blocks = (psm == 0x00u || psm == 0x30u || psm == 0x13u || psm == 0x14u) && W >= bx && H >= by;
        return !blocks || (W % bx == 0u && H % by == 0u);
    }
    uint64_t dtcContentHash(uint32_t psm, uint32_t tbp, uint32_t tbw, uint32_t W, uint32_t H, uint32_t texa)
    {
        if (!dtcContentOn() || !shadowData() || !dtcHashable(psm, W, H)) { ++dtcContentNo; return 0ull; }
        return repl::hashTexture(m_repl.sh, tbp, tbw, psm, W, H, texa) | 1ull;
    }
    uint32_t m_dtcUsed = 0, m_dtcWords = 0, m_dtcEpoch = 0;
    uint64_t dtcDecodes = 0, dtcHits = 0;
    // the palette hash only changes when the palette does (clutGen) or the draw reads it differently: it was recomputed
    // (256 entries + XXH3) for every textured draw state; now once per palette upload
    struct ClutH { uint32_t gen = 0, psm = 0, cpsm = 0, csm = 0, csa = 0, texa = 0; uint64_t h = 0; } m_clutH[4];
    uint32_t m_clutHNext = 0;
    uint64_t clutHash(uint32_t psm, uint32_t cpsm, uint32_t csm, uint32_t csa, uint32_t texa)
    {
        if (!shadowData())
        {   // no CPU copy: the palette is identified by its slot's provenance hash (source pages' generation + load
            // parameters, see loadClut) or, without the palette cache, by the load counter
            const uint64_t slot = m_slotH[m_clutSlot] ? m_slotH[m_clutSlot] : (0x9E3779B97F4A7C15ull * (uint64_t(m_repl.sh.clutGen) + 1u));
            struct HK { uint64_t s; uint32_t a, b, c, d, e, f; } hk{slot, psm, cpsm, csm, csa, texa, 0u};
            return XXH3_64bits(&hk, sizeof hk) | 1ull;
        }
        const uint32_t g = m_repl.sh.clutGen;
        for (auto &c : m_clutH) if (c.gen == g && c.psm == psm && c.cpsm == cpsm && c.csm == csm && c.csa == csa && c.texa == texa) return c.h;
        auto &c = m_clutH[m_clutHNext++ & 3u];
        c = ClutH{g, psm, cpsm, csm, csa, texa, repl::hashClut(m_repl.sh, psm, cpsm, csm, csa, texa)};
        return c.h;
    }
    // TS2GS_DTCLOG=1 (research 13 Dec): why textured draws get no decoded copy (no sharper texture then)
    uint64_t dtcWhy[8] = {};
    void dtcLog()
    {
        static const bool on = [] { const char *e = std::getenv("TS2GS_DTCLOG"); return e && *e == '1'; }();
        if (!on) return;
        static const uint64_t every = [] { const char *e = std::getenv("TS2GS_DTCLOG_N"); return uint64_t(e ? std::max(1, std::atoi(e)) : 50000); }();
        static uint64_t n = 0; if ((++n % every) != 0u) return;
        std::fprintf(stderr, "[dtc] calls %llu | copy %llu (with sharper copy %llu) | too big %llu | drawn into %llu | palette drawn %llu | pool %llu | replacement %llu | not called (exact path) %llu\n",
                     (unsigned long long)n, (unsigned long long)dtcWhy[0], (unsigned long long)dtcWhy[7], (unsigned long long)dtcWhy[1], (unsigned long long)dtcWhy[2],
                     (unsigned long long)dtcWhy[3], (unsigned long long)dtcWhy[4], (unsigned long long)dtcWhy[5], (unsigned long long)dtcWhy[6]);
    }
    void dtcState(const GSDrawState &st, std::vector<uint32_t> &s)
    {
        dtcLog();
        const auto &t = st.context.tex0;
        const uint32_t psm = t.psm, tw = st.textureWidth, th = st.textureHeight, tbw = std::max<uint32_t>(t.tbw, 1u);
        if (tw == 0u || th == 0u || tw > 1024u || th > 1024u) { ++dtcWhy[1]; return; }
        // the area the sampler can reach (region clamp / repeat may go past TW/TH)
        const uint32_t clo = s[26], chi = s[27], wu = clo & 3u, wv = (clo >> 2) & 3u;
        const uint32_t minU = (clo >> 4) & 0x3FFu, maxU = (clo >> 14) & 0x3FFu, minV = (clo >> 24) | ((chi & 3u) << 8), maxV = (chi >> 2) & 0x3FFu;
        const uint32_t W = std::min(1024u, std::max(tw, wu == 2u ? maxU + 1u : wu == 3u ? (minU | maxU) + 1u : 0u));
        const uint32_t H = std::min(1024u, std::max(th, wv == 2u ? maxV + 1u : wv == 3u ? (minV | maxV) + 1u : 0u));
        const Range r = pageRange(psm, t.tbp0, tbw, W - 1u, H - 1u);
        uint32_t gen = 0;
        if (!m_repl.sh.pagesClean(r.lo, r.hi, gen)) { ++dtcWhy[2]; return; }   // drawn into (render target): exact path, its sub-pixels matter
        const bool pal = repl::isPal(psm);
        if (pal)
        {   // the palette's own pages must be plain uploads too (the CPU copy hashes it)
            const Range cr = pageRange(t.cpsm, t.cbp, 1u, 15u, 15u); uint32_t cg;
            if (!m_repl.sh.pagesClean(cr.lo, cr.hi, cg)) { ++dtcWhy[3]; return; }
        }
        DtcKey k{t.tbp0, tbw, psm, W, H, pal ? uint32_t(t.cpsm) : 0u, pal ? uint32_t(t.csm) : 0u, pal ? uint32_t(t.csa) : 0u, s[28], 0u,
                 pal ? clutHash(psm, t.cpsm, t.csm, t.csa, s[28]) : 0ull};
        auto it = m_dtc.find(k);
        uint32_t off;
        uint32_t hiOff = 0u, nLev = 0u;
        const uint32_t lf = texUpLog2(), F = 1u << lf, mw = mipWort();
        const bool hiCopy = lf != 0u || mw != 0u;   // mipmaps need the chain behind a level-0 copy (F = 1 when no upscale)
        const DtcCKey ck{(it != m_dtc.end() && it->second.gen == gen) ? 0ull : dtcContentHash(psm, t.tbp0, tbw, W, H, s[28]), k.clut, psm, W, H, s[28], 0u, 0u};
        const auto ci = ck.tex ? m_dtcC.find(ck) : m_dtcC.end();
        if (it != m_dtc.end() && it->second.gen == gen) { off = it->second.off; hiOff = it->second.hi; nLev = it->second.mips; ++dtcHits; }
        else if (ci != m_dtcC.end())
        {   // these texels (and this palette) were decoded before: the copy made then
            off = ci->second.off; hiOff = ci->second.hi; nLev = ci->second.mips; ++dtcContentHits;
            m_dtc[k] = DtcVal{gen, off, hiOff, nLev};
        }
        else
        {
            const uint32_t n = W * H;
            uint32_t chain = 0u, lev = 0u;
            if (hiCopy)
            {
                uint32_t w = W * F, h = H * F; chain = w * h;
                while (mw && lev < 10u && (w > 1u || h > 1u)) { w = std::max(w >> 1, 1u); h = std::max(h >> 1, 1u); chain += w * h; ++lev; }
            }
            const uint32_t nAll = n + chain;
            if (m_dtcWords == 0u)
            {
                const char *e = std::getenv("TS2_GS_DTC_MB");
                m_dtcWords = uint32_t(std::clamp(e ? std::atoi(e) : (lf == 2u ? 512 : lf == 1u ? 256 : 96), 8, 1024)) << 18;
                bData(16, size_t(m_dtcWords) * 4u, nullptr);
            }
            if (nAll > m_dtcWords) { ++dtcWhy[4]; return; }
            if (m_dtcUsed + nAll > m_dtcWords)
            {   // full: start over (queued primitives still name the old places, so they are drawn first)
                if (!m_prims.empty()) flush();
                m_dtc.clear(); m_dtcC.clear(); m_dtcUsed = 0; ++m_dtcEpoch;
            }
            off = m_dtcUsed; m_dtcUsed += n;
            uint32_t p[16] = {11u, psm, t.tbp0, tbw, W, H, t.cpsm, t.csm, t.csa, m_clutSlot, s[28], off};
            m_opR[0] = &r; op(p, n, false);
            if (hiCopy)
            {   // the scaled-up copy right behind it (gs_ops op 12, F = 1 = plain copy), then its mipmaps (op 13, level by level)
                hiOff = m_dtcUsed + 1u; m_dtcUsed += chain;
                uint32_t q[16] = {12u, off, W, H, F, hiOff - 1u};
                op(q, n * F * F, false);
                uint32_t src = hiOff - 1u, w = W * F, h = H * F;
                for (uint32_t l = 0; l < lev; ++l)
                {
                    const uint32_t w2 = std::max(w >> 1, 1u), h2 = std::max(h >> 1, 1u), dst = src + w * h;
                    uint32_t r2[16] = {13u, src, w, h, dst, w2, h2};
                    op(r2, w2 * h2, false);
                    src = dst; w = w2; h = h2;
                }
                nLev = lev;
            }
            m_dtc[k] = DtcVal{gen, off, hiOff, nLev};
            if (ck.tex) m_dtcC[ck] = DtcVal{gen, off, hiOff, nLev};
            ++dtcDecodes;
        }
        s[36] = off + 1u; s[37] = W; s[38] = H;
        s[39] = hiOff ? (hiOff | (lf << 28)) : 0u;
        s[40] = (hiOff && nLev && mw) ? (std::min(nLev, 15u) | mw) : 0u;
        ++dtcWhy[0]; if (s[39]) ++dtcWhy[7];
        psMips(st, s, k);
    }
    // 15 Dec 2026 (user: "our picture is unclear next to PCSX2"; firs and fences full of moire): the game ships its own mip
    // levels (TEX1 MXL up to 6, MIPTBP1/2 with the level addresses) and the hardware picks one per pixel from Q:
    // LOD = log2(1/|Q|) * 2^L + K (LCM 0) or K (LCM 1). The renderer only ever read level 0. Now every level is decoded
    // like level 0 (op 11, cached) and gs_raster.comp chooses the level the PS2 chooses. Word 41: bit 0 on, 1-3 MXL,
    // 4-6 MMIN, 7 LCM, 8-9 L, 16-27 K (signed 1/16). Words 42..47: level 1..6 offset + 1. TS2_GS_PSMIP=0 = old way.
    void psMips(const GSDrawState &st, std::vector<uint32_t> &s, const DtcKey &k0)
    {
        static const bool an = [] { const char *e = std::getenv("TS2_GS_PSMIP"); return !(e && *e == '0'); }();
        const uint64_t t1 = st.context.tex1;
        const uint32_t mxl = std::min<uint32_t>(uint32_t(t1 >> 2) & 7u, 6u), mmin = uint32_t(t1 >> 6) & 7u;
        if (!an || mxl == 0u || mmin < 2u || mmin > 5u || s[36] == 0u) return;
        const uint32_t lcm = uint32_t(t1) & 1u, L = uint32_t(t1 >> 19) & 3u, K = uint32_t(t1 >> 32) & 0xFFFu;
        const uint64_t mt[2] = {st.context.miptbp1, st.context.miptbp2};
        uint32_t lv = 0u;
        for (uint32_t l = 1; l <= mxl; ++l)
        {
            const uint64_t m = mt[(l - 1u) / 3u]; const uint32_t sh = ((l - 1u) % 3u) * 20u;
            const uint32_t tbp = uint32_t(m >> sh) & 0x3FFFu, tbw = std::max<uint32_t>(uint32_t(m >> (sh + 14u)) & 0x3Fu, 1u);
            const uint32_t W = std::max(k0.w >> l, 1u), H = std::max(k0.h >> l, 1u);
            const Range r = pageRange(k0.psm, tbp, tbw, W - 1u, H - 1u);
            uint32_t gen = 0;
            if (!m_repl.sh.pagesClean(r.lo, r.hi, gen)) break;
            DtcKey k = k0; k.tbp = tbp; k.tbw = tbw; k.w = W; k.h = H;
            uint32_t off;
            auto it = m_dtc.find(k);
            if (it != m_dtc.end() && it->second.gen == gen) off = it->second.off;
            else
            {
                const DtcCKey ck{dtcContentHash(k0.psm, tbp, tbw, W, H, s[28]), k0.clut, k0.psm, W, H, s[28], 1u, 0u};
                const auto ci = ck.tex ? m_dtcC.find(ck) : m_dtcC.end();
                if (ci != m_dtcC.end()) { off = ci->second.off; ++dtcContentHits; m_dtc[k] = DtcVal{gen, off, 0u, 0u}; }
                else
                {
                    const uint32_t n = W * H;
                    if (m_dtcUsed + n > m_dtcWords) break;   // full: level 0 only this time
                    off = m_dtcUsed; m_dtcUsed += n;
                    uint32_t p[16] = {11u, k0.psm, tbp, tbw, W, H, k0.cpsm, k0.csm, k0.csa, m_clutSlot, s[28], off};
                    m_opR[0] = &r; op(p, n, false);
                    m_dtc[k] = DtcVal{gen, off, 0u, 0u};
                    if (ck.tex) m_dtcC[ck] = DtcVal{gen, off, 0u, 0u};
                    ++dtcDecodes;
                }
            }
            s[41u + l] = off + 1u; lv = l;
        }
        if (lv == 0u) return;
        s[41] = 1u | (lv << 1) | (mmin << 4) | (lcm << 7) | (L << 8) | (K << 16);
        static bool gemeldet = false;
        if (!gemeldet) { gemeldet = true; std::fprintf(stderr, "[ts2gs] game mipmaps in use (PS2 level choice, first: %u levels, K %d/16)\n", lv, int(int16_t(uint16_t(K << 4)) >> 4)); }
    }
private:
    std::vector<std::pair<uint32_t, uint32_t>> m_replMarked;
    void initRepl()
    {
        if (const char *e = std::getenv("TS2_GS_DTC"); e && e[0] == '0') m_dtcOn = false;
        const char *e = std::getenv("TS2_GS_TEXREPL");
        m_repl.enabled = !(e && e[0] == '0' && e[1] == 0);
        if (m_repl.enabled) repl::Manager::get().poll();
    }
    // the replacement picture for this draw's texture: offset + 1, width and height in the pool into s[33..35]
    void replState(const GSDrawState &st, std::vector<uint32_t> &s)
    {
        auto &M = repl::Manager::get();
        const auto &t = st.context.tex0;
        const uint32_t psm = t.psm, tw = st.textureWidth, th = st.textureHeight, tbw = std::max<uint32_t>(t.tbw, 1u);
        if (tw == 0u || th == 0u || tw > 1024u || th > 1024u) return;
        uint32_t twl = 0, thl = 0; while ((1u << twl) < tw) ++twl; while ((1u << thl) < th) ++thl;
        const uint32_t texa = s[28];
        const bool pal = repl::isPal(psm);
        const bool texaMatters = psm == repl::P_CT24 || psm == repl::P_CT16 || psm == repl::P_CT16S || psm == repl::P_Z24 || psm == repl::P_Z16 || psm == repl::P_Z16S;
        const Range r = pageRange(psm, t.tbp0, tbw, tw - 1u, th - 1u);
        uint32_t maxGen = 0;
        if (!m_repl.sh.pagesClean(r.lo, r.hi, maxGen)) return;
        repl::Inst::TexK k{t.tbp0, tbw, psm, tw, th, texaMatters ? texa : 0u};
        auto &tv = m_repl.texCache[k];
        if (!tv.ok || tv.gen != maxGen) { tv.hash = repl::hashTexture(m_repl.sh, t.tbp0, tbw, psm, tw, th, texa); tv.gen = maxGen; tv.ok = true; }
        const bool c16 = t.cpsm == repl::P_CT16 || t.cpsm == repl::P_CT16S;
        struct RK { uint64_t h; uint32_t cg, cpsm, csm, csa, texa, ig, bits; } rk{tv.hash, pal ? m_repl.sh.clutGen : 0u, pal ? uint32_t(t.cpsm) : 0u, pal ? uint32_t(t.csm) : 0u,
            pal ? uint32_t(t.csa) : 0u, (pal && (c16 || t.cpsm == repl::P_CT24)) ? texa : 0u, M.generation(), psm | (twl << 6) | (thl << 10)};
        const uint64_t key = XXH3_64bits(&rk, sizeof rk);
        auto it = m_repl.resCache.find(key);
        repl::Pic *pic;
        if (it != m_repl.resCache.end()) pic = it->second.pic;
        else
        {
            const uint64_t ch = pal ? repl::hashClut(m_repl.sh, psm, t.cpsm, t.csm, t.csa, texa) : 0ull;
            pic = M.find(repl::FileKey{tv.hash, ch, rk.bits});
            if (!pic) repl::dumpTexture(m_repl.sh, t.tbp0, tbw, psm, t.cpsm, t.csm, t.csa, texa, tw, th, tv.hash, ch, rk.bits);   // #62: TS2_GS_TEXDUMP only
            if (m_repl.resCache.size() > 200000u) m_repl.resCache.clear();
            m_repl.resCache[key] = repl::Inst::Res{pic, rk.ig, maxGen, rk.cg};
            static int logLeft = [] { const char *e = std::getenv("TS2GS_REPLLOG"); return e ? std::atoi(e) : 0; }();
            if (logLeft > 0) { --logLeft; std::fprintf(stderr, "[repl] %016llx-%016llx-%08x %s\n", (unsigned long long)tv.hash, (unsigned long long)ch, rk.bits, pic ? "found" : "-"); }
        }
        if (!pic) return;
        if (pic->state.load() != 2) { ++replPending; return; }
        auto pit = m_repl.pool.find(pic);
        uint32_t off;
        if (pit != m_repl.pool.end()) off = pit->second;
        else
        {
            const uint32_t n = pic->w * pic->h;
            if (m_repl.poolWords == 0u)
            {
                const char *e = std::getenv("TS2_GS_TEXPOOL_MB");
                const uint32_t mb = uint32_t(std::clamp(e ? std::atoi(e) : 384, 32, 2048));
                m_repl.poolWords = mb << 18;
                bData(15, size_t(m_repl.poolWords) * 4u, nullptr);
            }
            if (n > m_repl.poolWords) return;
            if (m_repl.poolUsed + n > m_repl.poolWords)
            {   // full: start over (queued primitives still name the old places, so they are drawn first)
                if (!m_prims.empty()) flush();
                m_repl.pool.clear(); m_repl.poolUsed = 0;
            }
            off = m_repl.poolUsed; m_repl.poolUsed += n;
            if (vk) vk->sub(bufs[15], size_t(off) * 4u, size_t(n) * 4u, pic->rgba.data());
            else glNamedBufferSubData(bufs[15], GLintptr(off) * 4, GLsizeiptr(n) * 4, pic->rgba.data());
            bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            m_repl.pool[pic] = off;
        }
        ++replHits;
        s[33] = off + 1u; s[34] = pic->w; s[35] = pic->h;
    }
    void newClutSlot(bool needFlush)
    {
        // slots are handed out by a ring cursor (the current slot may be an older one found again by the CLUT cache)
        const uint32_t next = (m_clutRing + 1u) % CLUT_SLOTS;
        if (needFlush || next == 0u) { if (!m_prims.empty()) ++flushWhy[3]; flush(); }   // wrap: queued primitives may still use slot 0
        if (next == 0u) { std::fill(m_slotH.begin(), m_slotH.end(), 0ull); m_clutByH.clear(); }   // a new lap: only slots ahead of reuse
        bCopy(bufs[1], bufs[1], size_t(m_clutSlot) * 2048, size_t(next) * 2048, 2048);
        bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        m_slotH[next] = 0ull;
        m_clutRing = next; m_clutSlot = next; m_cacheValid = false;   // the cached state still names the old slot
    }

    void upload(int b, const std::vector<uint32_t> &v)
    {
        if ((b == 2 || b == 3) && !v.empty() && streamUpload(b, v.data(), v.size() * 4u)) return;
        bData(b, std::max<size_t>(16, v.size() * 4), v.empty() ? nullptr : v.data());
        if ((b == 2 || b == 3) && !vk && m_stream[b - 2].curLen) { m_stream[b - 2].curLen = 0; glBindBufferBase(GL_SHADER_STORAGE_BUFFER, GLuint(b), bufs[b]); }
    }
    // 18 Dec 2026 (profile in a match: the renderer thread spent 54 %% of its time in libc, copies and allocation; every pass gave the
    // primitive and state lists new buffer storage through glNamedBufferData, so the driver allocated and copied each time): primitives
    // and states go into a persistently mapped ring instead (the stream buffer scheme of PCSX2's GL renderer), one memcpy, bound by
    // range. A fence after each pass keeps the GPU's part from being overwritten. TS2_GS_STREAM=0 = old way.
    struct StreamRing { GLuint buf = 0; uint8_t *map = nullptr; size_t cap = 0, off = 0; struct F { GLsync s; size_t lo, hi; }; std::deque<F> fences; size_t pendLo = 0, pendHi = 0, curOff = 0, curLen = 0; bool pend = false, dead = false; };
    StreamRing m_stream[2];
    uint64_t streamWaits = 0, streamBytes = 0;
    bool streamUpload(int b, const void *d, size_t n)
    {
        static const bool on = [] { const char *e = std::getenv("TS2_GS_STREAM"); return e && *e == '1'; }();   // 19 Dec: off by default until the fence fix is proven on the Deck (TS2_GS_STREAM=1 on)
        if (!on || vk || !glMapNamedBufferRange || !glBindBufferRange) return false;
        StreamRing &r = m_stream[b - 2];
        if (r.dead) return false;
        if (!r.buf)
        {
            r.cap = b == 2 ? (size_t(48) << 20) : (size_t(8) << 20);
            glCreateBuffers(1, &r.buf);
            const GLbitfield fl = 0x0002 /* MAP_WRITE */ | 0x0040 /* PERSISTENT */ | 0x0080 /* COHERENT */;
            glNamedBufferStorage(r.buf, GLsizeiptr(r.cap), nullptr, fl);
            r.map = static_cast<uint8_t *>(glMapNamedBufferRange(r.buf, 0, GLsizeiptr(r.cap), fl));
            std::fprintf(stderr, "[ts2gs] stream ring %d: %zu MB %s\n", b, r.cap >> 20, r.map ? "on" : "failed, old way");
            if (!r.map) { r.dead = true; return false; }
        }
        if (n > r.cap / 4u) return false;
        if (r.pend) { r.fences.push_back({glFenceSync(0x9117 /* GPU_COMMANDS_COMPLETE */, 0), r.pendLo, r.pendHi}); r.pend = false; }   // the previous pass is queued now
        size_t off = (r.off + 255u) & ~size_t(255);
        if (off + n > r.cap) off = 0;
        {   // 19 Dec 2026 (user test of Beta 2e: flicker, also in the menu, and hitches): only the OLDEST fence was checked, so a later
            // pass still reading this range could be overwritten. Now: the newest fence whose range overlaps is waited for (fences
            // finish in order, so every older one is done too) and all up to it are dropped.
            size_t last = SIZE_MAX;
            for (size_t k = 0; k < r.fences.size(); ++k) if (r.fences[k].lo < off + n && off < r.fences[k].hi) last = k;
            if (last != SIZE_MAX)
            {
                GLenum st = glClientWaitSync(r.fences[last].s, 0x1u, 0ull);
                if (st == 0x911B /* TIMEOUT */) { ++streamWaits; st = glClientWaitSync(r.fences[last].s, 0x1u, 1000000000ull); }
                for (size_t k = 0; k <= last; ++k) glDeleteSync(r.fences[k].s);
                r.fences.erase(r.fences.begin(), r.fences.begin() + std::ptrdiff_t(last + 1));
            }
        }
        while (r.fences.size() > 256u) { glDeleteSync(r.fences.front().s); r.fences.pop_front(); }   // (never reached normally: a whole ring of passes is older)
        std::memcpy(r.map + off, d, n);
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, GLuint(b), r.buf, GLintptr(off), GLsizeiptr(n));
        r.curOff = off; r.curLen = n;   // bindAll binds this range again (another renderer in the context rebinds its own)
        r.pendLo = off; r.pendHi = off + n; r.pend = true; r.off = off + n; streamBytes += n;
        return true;
    }
    void pixel(const GSDrawState &st, int x, int y, uint32_t z, uint32_t rgba, uint8_t fog)
    {
        if (x < 0 || y < 0 || x > 2047 || y > 2047) return;
        std::array<uint32_t, PS> rec{};
        rec[0] = 2; rec[2] = rec[4] = uint32_t(x); rec[3] = rec[5] = uint32_t(y); rec[20] = rgba; rec[23] = fog; rec[44] = z;
        add(st, rec);
    }
    std::vector<uint32_t> packState(const GSDrawState &st)
    {
        const auto &c = st.context;
        std::vector<uint32_t> s(SS, 0u);
        s[0] = c.frame.fbp << 5; s[1] = std::max<uint32_t>(c.frame.fbw, 1u); s[2] = c.frame.psm; s[3] = c.frame.fbmsk;
        s[4] = c.zbuf.zbp << 5; s[5] = c.zbuf.psm; s[6] = c.zbuf.zmask ? 1u : 0u;
        s[7] = c.scissor.x0; s[8] = c.scissor.x1; s[9] = c.scissor.y0; s[10] = c.scissor.y1;
        s[11] = uint32_t(c.test); s[12] = uint32_t(c.alpha); s[13] = uint32_t(c.alpha >> 32); s[14] = uint32_t(c.fba & 1u);
        s[15] = (st.prim.iip ? 1u : 0u) | (st.prim.tme ? 2u : 0u) | (st.prim.fge ? 4u : 0u) | (st.prim.abe ? 8u : 0u) | (st.prim.fst ? 16u : 0u);
        s[16] = st.pabe ? 1u : 0u; s[17] = uint32_t(st.fogR) | (uint32_t(st.fogG) << 8) | (uint32_t(st.fogB) << 16);
        s[18] = c.tex0.tbp0; s[19] = c.tex0.tbw; s[20] = c.tex0.psm; s[21] = c.tex0.tcc; s[22] = c.tex0.tfx; s[23] = c.tex0.cpsm; s[24] = c.tex0.csm; s[25] = c.tex0.csa;
        s[26] = uint32_t(c.clamp); s[27] = uint32_t(c.clamp >> 32);
        s[28] = uint32_t(st.texa.ta0) | (st.texa.aem ? 0x100u : 0u) | (uint32_t(st.texa.ta1) << 16);
        s[29] = st.textureWidth; s[30] = st.textureHeight; s[31] = st.linearFilter ? 1u : 0u;
        if (m_texFilter != 2u) s[31] |= (m_texFilter + 1u) << 4;          // menu texture filter (gs_raster.comp texLinear)
        if (st.prim.type == GS_PRIM_SPRITE) s[31] |= 0x80u;
        {   // 16 Dec: coarse shading of magnified / untextured inner pixels at 2x-4x (gs_raster.comp coarseOk). TS2_GS_COARSE=0 = off
            static const bool coarse = [] { const char *e = std::getenv("TS2_GS_COARSE"); return e && *e == '1'; }();   // experiment j4554/j4555: slower, off
            if (coarse) s[31] |= 0x400u;
        }
        s[32] = m_clutSlot;
        return s;
    }
    static long &presentCount() { static long n = 0; return n; }   // research logs: pictures read out so far
    // 17 Dec 2026, new own renderer step 1 (hardware path): can the GPU's fixed-function stages draw this primitive?
    // 0 = yes, else the first reason. Used for the pass statistics (TS2GS_HWPASS=1) that decide the build order.
    enum HwWhy : uint8_t { HW_OK = 0, HW_FPSM, HW_ZPSM, HW_ZTST, HW_ATST, HW_DATE, HW_BLEND, HW_FBMSK, HW_FEEDBACK, HW_KIND, HW_PABE, HW_CLUT, HW_N };
    static const char *hwWhyName(int i) { static const char *n[HW_N] = {"ok", "frame format", "depth format", "depth test", "alpha test fail mode", "dest alpha test", "blend mode", "frame mask", "reads its own target", "points/lines", "per-pixel blend", "palette texture"}; return n[i]; }
    bool m_cacheSelfHw = false; std::vector<int32_t> m_passRb;   // p50: the texel boxes of the pass being drawn
    uint8_t m_curHw = 0, m_cacheHw = 0; std::vector<uint8_t> m_primHw; uint64_t m_hwPass[2] = {0, 0}, m_hwPrim[2] = {0, 0}, m_hwWhyN[HW_N] = {}, m_culWhy[HW_N] = {};
    int32_t m_curRb[4] = {-1, -1, -1, -1}; std::vector<int32_t> m_primRb, m_hwCulRb; uint64_t culBoxKnown = 0, culBoxUnknown = 0;   // 17 Dec: texel box a self-reading primitive reads (frame pixels), -1 = unknown
    // 17 Dec 2026 (step 3): every GS blend (A-B)*C+D that fixed-function blending can express. Cs*fs + Cd*fd with
    // fs/fd = [D==X] + ([A==X]-[B==X])*C; factors ZERO, ONE, C, 1-C; a negative one via (reverse) subtract.
    // Packed: bit 31 set, bits 0-1 src factor, 4-5 dst factor, 8-9 equation (0 add, 1 src-dst, 2 dst-src), 12-13 C (As, Ad, FIX).
    // 23 Dec 2026 (p62): colour times alpha is done by the pixel shader, in whole numbers and cut off like the GS does it (>> 7); the blend unit
    // rounds up half of the time, and with the layers of a wall over each other dark places came out 2 to 3 of 255 too bright (NeoTokyo:
    // 14 %). Of 100 primitives 85 are Cs * As alone: they need no blending at all now. TS2_GS_HWMUL=0 = as before (tests).
    static bool hwMulOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWMUL"); return !(e && *e == '0'); }(); return on; }
    static bool hwMulKind(uint32_t al) { const uint32_t C = (al >> 4) & 3u, D = (al >> 6) & 3u; return (al & 15u) == 8u && (C == 0u || C == 2u) && (D == 1u || D == 2u); }   // (Cs - 0) * As or FIX, + 0 or + Cd
    static uint32_t hwBlendMap(uint32_t A, uint32_t B, uint32_t C, uint32_t D, uint32_t fpsm)
    {
        if (C == 1u && fpsm != 0u) return 0u;   // Ad of a 24-bit frame: no alpha stored
        // 23 Dec 2026 (p50; the lamp halos of four story levels, one sprite per picture, sent the WHOLE pass to the compute path:
        // Steam Deck 60 -> 23 fps in the opening of level 3): Cd * (1 + C) = C * Cd + Cd. The shader puts out C (As or FIX) as its
        // colour, the blend unit multiplies it with the target's colour and adds the target. Bit 16 = this kind.
        if (A == 1u && B == 2u && D == 1u && (C == 0u || C == 2u)) return 0x80010000u | (C << 12);
        int f[2], sg[2];
        for (uint32_t X = 0; X < 2; ++X)
        {
            const int a = D == X ? 1 : 0, b = A == B ? 0 : (A == X ? 1 : 0) - (B == X ? 1 : 0);
            if (a == 0 && b == 0) { f[X] = 0; sg[X] = 1; }
            else if (a == 1 && b == 0) { f[X] = 1; sg[X] = 1; }
            else if (a == 0 && b == 1) { f[X] = 2; sg[X] = 1; }
            else if (a == 1 && b == -1) { f[X] = 3; sg[X] = 1; }
            else if (a == 0 && b == -1) { f[X] = 2; sg[X] = -1; }
            else return 0u;
        }
        uint32_t eq = 0u;
        if (sg[0] < 0 && sg[1] < 0) return 0u;
        if (sg[0] < 0) eq = 2u; else if (sg[1] < 0) eq = 1u;
        return 0x80000000u | uint32_t(f[0]) | (uint32_t(f[1]) << 4) | (eq << 8) | (C << 12);
    }
    static uint8_t hwClass(const GSDrawState &st, uint32_t kind)
    {
        const auto &c = st.context;
        const uint32_t fpsm = uint32_t(c.frame.psm), zpsm = uint32_t(c.zbuf.psm), ztst = uint32_t((c.test >> 17) & 3u), zte = uint32_t((c.test >> 16) & 1u);
        const uint32_t ate = uint32_t(c.test & 1u), afail = uint32_t((c.test >> 12) & 3u), date = uint32_t((c.test >> 14) & 1u);
        const uint32_t A = uint32_t(c.alpha & 3u), B = uint32_t((c.alpha >> 2) & 3u), C = uint32_t((c.alpha >> 4) & 3u), D = uint32_t((c.alpha >> 6) & 3u);
        if (kind > 3u) return HW_KIND;   // triangles, sprites, points and whole lines (17 Dec: all kinds)
        if (fpsm != 0x00u && fpsm != 0x01u) return HW_FPSM;                                   // PSMCT32 / PSMCT24
        const bool zUsed = (zte && ztst != 1u) || !c.zbuf.zmask;
        if (zUsed && zpsm != 0x30u && zpsm != 0x31u) return HW_ZPSM;                           // PSMZ32 / PSMZ24
        if (zte && ztst == 0u) return HW_ZTST;                                                 // NEVER
        {   // 17 Dec: alpha test fail modes in hardware too (two draws: passing, then failing with the fail mode's masks); TS2_GS_HWAFAIL=0 off
            static const bool afOn = [] { const char *e = std::getenv("TS2_GS_HWAFAIL"); return !(e && *e == '0'); }();
            if (ate && afail != 0u && !afOn) return HW_ATST;
        }
        // 23 Dec 2026 (p50; the refraction in the space station, 75 sprites per picture that read the frame and test its alpha, each
        // a compute pass with a snapshot of its own): the draw shader tests the target's alpha itself, from the copy hwFlushPass
        // takes right before the draw. (A 24-bit frame has no alpha: the GS does not test then.) TS2_GS_HWDATE=0 = compute path.
        if (date && fpsm == 0u && ((ate && afail != 0u) || !hwDateOn())) return HW_DATE;
        if (st.prim.abe)
        {
            if (C == 3u || !hwBlendMap(A, B, C, D, fpsm)) return HW_BLEND;
            if (st.pabe) return HW_PABE;
        }
        const uint32_t m = uint32_t(c.frame.fbmsk);
        {   // 17 Dec: a frame mask of whole bytes = colour channels not written (glColorMaski); other masks need bit math
            bool bytes = true; for (int i = 0; i < 4; ++i) { const uint32_t b = (m >> (8 * i)) & 0xFFu; if (b != 0u && b != 0xFFu) bytes = false; }
            if (!bytes)
            {
                static int shown = 0; if (shown < 8 && std::getenv("TS2GS_HWPASS")) { ++shown; std::fprintf(stderr, "[hwpass] frame mask not in whole bytes: %08x\n", m); }
                return HW_FBMSK;
            }
        }
        if (st.prim.tme && c.tex0.tbp0 == (c.frame.fbp << 5)) return HW_FEEDBACK;
        // palette textures (step 3): the fragment shader runs the same palette lookup as the compute path, nothing to exclude
        return HW_OK;
    }
    // the texels (frame pixels) a primitive whose texture is the frame itself can read, +-1 for filtering; -1 = not known
    // 23 Dec 2026 (p55, the user's own match: the sight glass of the SBP90 reads a 32 x 32 texture at block 0 with a buffer width of 64
    // pixels, i.e. the upper left corner of the frame, in every picture; it ended the pass and went through the compute path each time):
    // inside the first page (64 x 32 pixels of a 32/24-bit format) the buffer width plays no part, the texels are the frame's own pixels.
    static bool inFirstPage(int tw, int th) { return tw <= 64 && th <= 32; }
    static bool sameTexels(uint32_t tbw, uint32_t fbw, int tw, int th) { return std::max<uint32_t>(tbw, 1u) == fbw || inFirstPage(tw, th); }
    static void texelBox(const GSDrawState &st, const std::array<uint32_t, PS> &rec, int32_t (&rb)[4])
    {
        const auto &c = st.context; const uint32_t fbw = std::max<uint32_t>(c.frame.fbw, 1u);
        rb[0] = rb[1] = rb[2] = rb[3] = -1;
        if (!st.prim.fst && uint32_t(c.tex0.tbp0) == (uint32_t(c.frame.fbp) << 5) && uint32_t(c.tex0.psm) <= 1u && uint32_t(c.frame.psm) <= 1u && (c.clamp & 3u) <= 1u && ((c.clamp >> 2) & 3u) <= 1u
            && sameTexels(c.tex0.tbw, fbw, int(st.textureWidth), int(st.textureHeight)))
        {   // STQ coordinates: repeat and clamp never leave the texture (one more texel for the filter)
            rb[0] = 0; rb[1] = 0; rb[2] = std::max(1, int(st.textureWidth)); rb[3] = std::max(1, int(st.textureHeight)); return;
        }
        if (st.prim.fst && (rec[0] == 0u || rec[0] == 1u) && uint32_t(c.tex0.tbp0) == (uint32_t(c.frame.fbp) << 5) &&
            std::max<uint32_t>(c.tex0.tbw, 1u) == fbw && uint32_t(c.tex0.psm) == uint32_t(c.frame.psm))
        {
            float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
            if (rec[0] == 0u) for (int i = 0; i < 3; ++i) { const float u = float(rec[33 + i] & 0xFFFFu) / 16.0f, v = float(rec[33 + i] >> 16) / 16.0f; u0 = std::min(u0, u); u1 = std::max(u1, u); v0 = std::min(v0, v); v1 = std::max(v1, v); }
            else { u0 = std::min(ffrom(rec[40]), ffrom(rec[42])); u1 = std::max(ffrom(rec[40]), ffrom(rec[42])); v0 = std::min(ffrom(rec[41]), ffrom(rec[43])); v1 = std::max(ffrom(rec[41]), ffrom(rec[43])); }
            const int tw = std::max(1, int(st.textureWidth)), th = std::max(1, int(st.textureHeight));
            int b[4] = {int(std::floor(u0)) - 1, int(std::floor(v0)) - 1, int(std::ceil(u1)) + 1, int(std::ceil(v1)) + 1};
            const uint32_t wu = c.clamp & 3u, wv = (c.clamp >> 2) & 3u;
            const bool fin = std::isfinite(u0) && std::isfinite(u1) && std::isfinite(v0) && std::isfinite(v1);
            bool ok = fin;
            if (ok && wu == 0u) ok = b[0] >= 0 && b[2] < tw;   // repeat: only when nothing wraps
            if (ok && wv == 0u) ok = b[1] >= 0 && b[3] < th;
            if (ok && wu == 1u) { b[0] = std::clamp(b[0], 0, tw - 1); b[2] = std::clamp(b[2], 0, tw - 1); }
            if (ok && wv == 1u) { b[1] = std::clamp(b[1], 0, th - 1); b[3] = std::clamp(b[3], 0, th - 1); }
            if (ok && wu >= 2u) { const int mn = int((c.clamp >> 4) & 0x3FFu), mx = int((c.clamp >> 14) & 0x3FFu); if (wu == 2u) { b[0] = std::clamp(b[0], mn, mx); b[2] = std::clamp(b[2], mn, mx); } else ok = false; }
            if (ok && wv >= 2u) { const int mn = int((c.clamp >> 24) & 0x3FFu), mx = int((c.clamp >> 34) & 0x3FFu); if (wv == 2u) { b[1] = std::clamp(b[1], mn, mx); b[3] = std::clamp(b[3], mn, mx); } else ok = false; }
            if (ok) { rb[0] = std::max(b[0], 0); rb[1] = std::max(b[1], 0); rb[2] = b[2]; rb[3] = b[3]; }
        }
    }
    void add(const GSDrawState &st, std::array<uint32_t, PS> &rec)
    {
        const auto &c = st.context;
        {   // TS2GS_MIPSTAT=1 (15 Dec, fir moire): does the game give mip levels (TEX1 MXL, MIPTBP1/2)? counts per 100k textured prims
            static const bool on = [] { const char *e = std::getenv("TS2GS_MIPSTAT"); return e && *e == '1'; }();
            if (on && st.prim.tme)
            {
                static uint64_t n = 0, mip = 0; static int shown = 0; ++n;
                const uint32_t mxl = uint32_t(c.tex1 >> 2) & 7u, mmin = uint32_t(c.tex1 >> 6) & 7u;
                if (mxl) { ++mip; if (shown < 40) { ++shown; std::fprintf(stderr, "[mip] tex1 %llx mxl %u mmin %u lcm %u L %u K %d tbp %u tbw %u psm %u tw %u th %u miptbp1 %llx miptbp2 %llx\n",
                    (unsigned long long)c.tex1, mxl, mmin, unsigned(c.tex1 & 1u), unsigned(c.tex1 >> 19) & 3u, int(int16_t(uint16_t((c.tex1 >> 32) & 0xFFFu) << 4) >> 4),
                    unsigned(c.tex0.tbp0), unsigned(c.tex0.tbw), unsigned(c.tex0.psm), st.textureWidth, st.textureHeight, (unsigned long long)c.miptbp1, (unsigned long long)c.miptbp2); } }
                if (n % 100000u == 0u) std::fprintf(stderr, "[mip] %llu textured prims, %llu with mip levels\n", (unsigned long long)n, (unsigned long long)mip);
            }
        }
        {   // TS2GS_HWSTAT=1 (13 Dec, hybrid renderer study): which depth formats, depth tests, blend and alpha-test modes the
            // primitives use (can the GPU's fixed-function depth and blend take them), printed every 200,000 primitives
            static const bool on = [] { const char *e = std::getenv("TS2GS_HWSTAT"); return e && *e == '1'; }();
            if (on)
            {
                static std::map<std::string, uint64_t> h; static uint64_t n = 0;
                char k[160];
                const uint32_t ztst = uint32_t((c.test >> 17) & 3u), ate = uint32_t(c.test & 1u), atst = uint32_t((c.test >> 1) & 7u), afail = uint32_t((c.test >> 12) & 3u), date = uint32_t((c.test >> 14) & 1u);
                const uint32_t A = uint32_t(c.alpha & 3u), B = uint32_t((c.alpha >> 2) & 3u), C = uint32_t((c.alpha >> 4) & 3u), D = uint32_t((c.alpha >> 6) & 3u);
                std::snprintf(k, sizeof k, "kind%u fpsm%02x zpsm%02x zmsk%u ztst%u ate%u/%u/%u date%u abe%u %u%u%u%u pabe%u fbmsk%s tme%u fb=tex%u",
                              rec[0], unsigned(c.frame.psm), unsigned(c.zbuf.psm), c.zbuf.zmask ? 1u : 0u, ztst, ate, atst, afail, date, st.prim.abe ? 1u : 0u, A, B, C, D, st.pabe ? 1u : 0u,
                              c.frame.fbmsk ? "!" : "0", st.prim.tme ? 1u : 0u, (st.prim.tme && c.tex0.tbp0 == (c.frame.fbp << 5)) ? 1u : 0u);
                ++h[k];
                if (++n % 200000u == 0u)
                {
                    std::vector<std::pair<uint64_t, std::string>> v; for (auto &e : h) v.push_back({e.second, e.first});
                    std::sort(v.rbegin(), v.rend());
                    std::fprintf(stderr, "[hwstat] %llu primitives, %zu kinds:\n", (unsigned long long)n, v.size());
                    for (size_t i = 0; i < v.size() && i < 25; ++i) std::fprintf(stderr, "[hwstat] %6.2f %% %s\n", 100.0 * double(v[i].first) / double(n), v[i].second.c_str());
                }
            }
        }
        {   // TS2GS_BOXLOG=n,x0,y0,x1,y1 (research): primitives whose box lies inside that rectangle of the frame
            static int left = 0; static int bx[4] = {0, 0, -1, -1};
            static const bool init = [] { if (const char *e = std::getenv("TS2GS_BOXLOG")) std::sscanf(e, "%d,%d,%d,%d,%d", &left, &bx[0], &bx[1], &bx[2], &bx[3]); return true; }();
            (void)init;
            static const long after = [] { const char *e = std::getenv("TS2GS_BOXLOG_AFTER"); return e ? std::atol(e) : 0L; }();
            if (left > 0 && presentCount() >= after && int(rec[2]) >= bx[0] && int(rec[3]) >= bx[1] && int(rec[4]) <= bx[2] && int(rec[5]) <= bx[3])
            { --left; std::fprintf(stderr, "[boxlog] type %u box %u,%u-%u,%u fbp %u fbmsk %08x tme %u tbp %u psm %u tw %d th %d abe %u alpha %08x%08x test %08x rgba %08x %08x %08x\n", rec[0], rec[2], rec[3], rec[4], rec[5],
                unsigned(c.frame.fbp), unsigned(c.frame.fbmsk), unsigned(st.prim.tme), unsigned(c.tex0.tbp0), unsigned(c.tex0.psm), st.textureWidth, st.textureHeight, unsigned(st.prim.abe),
                unsigned(c.alpha >> 32), unsigned(c.alpha), unsigned(c.test), rec[20], rec[21], rec[22]);
              std::fprintf(stderr, "[boxlog]   zbp %u zpsm %u zmsk %u z %u fbw %u\n", unsigned(c.zbuf.zbp), unsigned(c.zbuf.psm), unsigned(c.zbuf.zmask), rec[44], unsigned(c.frame.fbw)); g_mapZbp = int(c.zbuf.zbp); g_mapZpsm = int(c.zbuf.psm); g_mapFbw = int(std::max<uint32_t>(c.frame.fbw, 1u)); }
        }
        {   // TS2GS_PTLOG=n,x,y (15 Dec, soft floor): primitives whose box contains that frame pixel, with texture and mip state
            static int left = 0; static int px = -1, py = -1;
            static const bool init = [] { if (const char *e = std::getenv("TS2GS_PTLOG")) std::sscanf(e, "%d,%d,%d", &left, &px, &py); return true; }();
            (void)init;
            static const long ptAfter = [] { const char *e = std::getenv("TS2GS_PTLOG_AFTER"); return e ? std::atol(e) : 0L; }();
            if (left > 0 && presentCount() >= ptAfter && int(rec[2]) <= px && int(rec[4]) >= px && int(rec[3]) <= py && int(rec[5]) >= py)
            { --left; std::fprintf(stderr, "[ptlog] type %u tme %u tbp %u tbw %u psm %u tw %d th %d tex1 %llx mxl %u mmin %u mmag %u miptbp1 %llx clamp %llx abe %u alpha %08x%08x fbp %u rgba %08x %08x %08x test %08x fbmsk %08x box %u,%u-%u,%u n %ld\n", rec[0],
                unsigned(st.prim.tme), unsigned(c.tex0.tbp0), unsigned(c.tex0.tbw), unsigned(c.tex0.psm), st.textureWidth, st.textureHeight, (unsigned long long)c.tex1,
                unsigned(c.tex1 >> 2) & 7u, unsigned(c.tex1 >> 6) & 7u, unsigned(c.tex1 >> 5) & 1u, (unsigned long long)c.miptbp1, (unsigned long long)c.clamp, unsigned(st.prim.abe),
                unsigned(c.alpha >> 32), unsigned(c.alpha), unsigned(c.frame.fbp), rec[20], rec[21], rec[22], unsigned(c.test), unsigned(c.frame.fbmsk), rec[2], rec[3], rec[4], rec[5], presentCount()); }
        }
        {   // TS2GS_RADARTEX=n (16 Dec): draws that sample the console radar texture (0x2A00 as 32 bit colour)
            static int left = [] { const char *e = std::getenv("TS2GS_RADARTEX"); return e ? std::atoi(e) : 0; }();
            if (left > 0 && st.prim.tme && c.tex0.tbp0 == 10752u && c.tex0.psm == 0u)
            { --left; std::fprintf(stderr, "[radartex] n %ld type %u box %u,%u-%u,%u fbp %u tbw %u tw %d th %d tcc %u tfx %u abe %u alpha %08x test %08x fbmsk %08x rgba %08x %08x %08x clamp %llx\n", presentCount(), rec[0], rec[2], rec[3], rec[4], rec[5],
                unsigned(c.frame.fbp), unsigned(c.tex0.tbw), st.textureWidth, st.textureHeight, unsigned(c.tex0.tcc), unsigned(c.tex0.tfx), unsigned(st.prim.abe), unsigned(c.alpha), unsigned(c.test), unsigned(c.frame.fbmsk), rec[20], rec[21], rec[22], (unsigned long long)c.clamp); }
        }
        {   // TS2GS_TEXLOG_TBP=<block> (research): primitives that read a texture at this block, with their box
            static const long tbpLog = [] { const char *e = std::getenv("TS2GS_TEXLOG_TBP"); return e ? std::atol(e) : -1L; }();
            static int left = 40;
            static const int boxX = [] { const char *e = std::getenv("TS2GS_TEXLOG_X"); return e ? std::atoi(e) : -1; }();
            const bool hit = boxX >= 0 ? (st.prim.tme && int(rec[2]) >= boxX && int(rec[3]) >= 230 && int(rec[4]) <= 470 && int(rec[5]) <= 380 && rec[4] - rec[2] > 60u)
                                       : (tbpLog >= 0 && st.prim.tme && long(c.tex0.tbp0) == tbpLog && (!std::getenv("TS2GS_TEXLOG_TBW") || long(c.tex0.tbw) == std::atol(std::getenv("TS2GS_TEXLOG_TBW"))));
            static const long lowMax = [] { const char *e = std::getenv("TS2GS_TEXLOG_LOW"); return e ? std::atol(e) : -1L; }();
            static std::vector<uint64_t> seen;
            bool hitLow = false;
            if (lowMax >= 0 && st.prim.tme && long(c.tex0.tbp0) < lowMax)
            {
                const uint64_t k = (uint64_t(c.tex0.tbp0) << 40) ^ (uint64_t(c.tex0.psm) << 34) ^ (uint64_t(c.tex0.tbw) << 28) ^ (uint64_t(c.frame.fbp) << 16) ^ (uint64_t(rec[0]) << 12) ^ uint64_t(rec[2] >> 4);
                if (std::find(seen.begin(), seen.end(), k) == seen.end() && seen.size() < 4000) { seen.push_back(k); hitLow = true; }
            }
            if ((hit || hitLow) && left > 0)
            { --left; std::fprintf(stderr, "[texlog] type %u box %u,%u-%u,%u tex tbp %u psm %u tbw %u %dx%d fbp %u clamp %08x\n", rec[0], rec[2], rec[3], rec[4], rec[5],
                unsigned(c.tex0.tbp0), unsigned(c.tex0.psm), unsigned(c.tex0.tbw), st.textureWidth, st.textureHeight, unsigned(c.frame.fbp), unsigned(c.clamp)); }
        }
        // same draw state as the previous primitive of this pass (the usual case): reuse its state index and ranges
        const bool runSame = m_runSame;   // (see submit: this batch's state is m_cacheState)
        if (runSame)
        {
            ++runSkips;
            // TS2_GS_STATERUNS_CHECK=1 (tests): compare anyway and report a batch that was marked wrongly
            static const bool chk = [] { const char *e = std::getenv("TS2_GS_STATERUNS_CHECK"); return e && *e == '1'; }();
            if (chk && std::memcmp(&st, &m_cacheState, sizeof st) != 0) { static int n = 0; ++runWrong; if (n++ < 20) std::fprintf(stderr, "[runs] MISMATCH: a batch marked 'same draw state' differs from the cached state (picture %ld)\n", presentCount()); }
        }
        if (m_cacheValid && !m_cacheSelf && !m_cacheOne && (runSame || std::memcmp(&st, &m_cacheState, sizeof st) == 0))   // 1:1 redraws: every primitive checks its own coordinates
        {
            m_runEq = m_runStream;
            rec[1] = m_cacheSi;
            ++cachePrims;
            m_curHw = m_cacheHw;
            if (m_cacheSelfHw) texelBox(st, rec, m_curRb);
            addPrim(rec);
            if (singlePass) flush();
            return;
        }
        ++fullPrims;
        const auto tFull = phasen() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        // draw state first (12 Dec 2026): the decoded texture copy has to be known before the hazards
        auto s = packState(st);
        if (st.prim.tme && replOn()) replState(st, s);
        if (st.prim.tme && dtcAn() && s[33] == 0u) dtcState(st, s);
        else if (st.prim.tme) { if (s[33] != 0u) ++dtcWhy[5]; else ++dtcWhy[6]; }
        {   // TS2GS_TEXWHY=<tbp> (15 Dec, fir hatch): which sampling path a texture gets (replacement / decoded copy / sharper copy / mip words)
            static const long tb = [] { const char *e = std::getenv("TS2GS_TEXWHY"); return e ? std::atol(e) : -1L; }();
            static int left = [] { const char *e = std::getenv("TS2GS_TEXWHY_N"); return e ? std::atoi(e) : 6; }();
            static int leftFb = left;
            if (tb >= 0 && leftFb > 0 && long(c.frame.fbp) * 32 <= tb && tb < long(c.frame.fbp) * 32 + 32 * 70)
            { --leftFb; std::fprintf(stderr, "[texwhy] drawn into: type %u fbp %u fbw %u psm %u tme %u tex tbp %u scissor %d-%d %d-%d box %u,%u-%u,%u\n", rec[0], unsigned(c.frame.fbp), unsigned(c.frame.fbw), unsigned(c.frame.psm),
                unsigned(st.prim.tme), unsigned(c.tex0.tbp0), c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1, rec[2], rec[3], rec[4], rec[5]); }
            if (tb >= 0 && left > 0 && st.prim.tme && long(st.context.tex0.tbp0) == tb)
            {   // TS2GS_TEXWHY_PNG=<file>: the decoded copy (what the display samples read) of this texture, once
                static bool done = false; const char *pf = std::getenv("TS2GS_TEXWHY_PNG");
                if (!done && pf && s[36] != 0u && s[37] && s[38])
                {
                    done = true; flush();
                    std::vector<uint32_t> px(size_t(s[37]) * s[38]);
                    bRead(16, size_t(s[36] - 1u) * 4u, px.size() * 4u, px.data());
                    for (auto &v : px) { const uint32_t a = (v >> 24) & 0xFFu; v = (v & 0xFFFFFFu) | (std::min(255u, a * 2u) << 24); }
                    repl::writePng(pf, s[37], s[38], px);
                    std::fprintf(stderr, "[texwhy] decoded copy %ux%u written\n", s[37], s[38]);
                }
            }
            if (tb >= 0 && left > 0 && st.prim.tme && long(st.context.tex0.tbp0) == tb) { --left; std::fprintf(stderr, "[texwhy] tbp %ld: tme %u dtcAn %d repl s33 %u | copy s36 %u w %u h %u | sharper s39 %08x | own mips s40 %08x | game mips s41 %08x | filter s31 %08x clamp %08x %08x | why %llu %llu %llu %llu %llu\n",
                tb, unsigned(st.prim.tme), int(dtcAn()), s[33], s[36], s[37], s[38], s[39], s[40], s[41], s[31], s[26], s[27],
                (unsigned long long)dtcWhy[0], (unsigned long long)dtcWhy[1], (unsigned long long)dtcWhy[2], (unsigned long long)dtcWhy[3], (unsigned long long)dtcWhy[4]); }
        }
        // hazards: what this primitive writes and reads in GS memory
        auto &w = m_hw, &r = m_hr; w.clear(); r.clear();
        const uint32_t fbw = std::max<uint32_t>(c.frame.fbw, 1u), mx = c.scissor.x1, my = c.scissor.y1;
        w.push_back(pageRange(c.frame.psm, c.frame.fbp << 5, fbw, mx, my));
        const uint32_t ztm = uint32_t((c.test >> 17) & 3u);
        if (ztm >= 2u || !c.zbuf.zmask) w.push_back(pageRange(c.zbuf.psm, c.zbuf.zbp << 5, fbw, mx, my));
        if (st.prim.tme)
        {
            // 23 Dec 2026 (p53, PAL story: one or more primitives of every picture on the compute path, from the user's own session): a
            // region clamp used to count as "up to 1023 x 1023 texels". That reaches from one frame buffer into the other, so the game's
            // picture copies (texture = buffer A, target = buffer B) were taken for primitives that read their own target. The GS never
            // reads past MAXU / MAXV with a region clamp, nor past MINU | MAXU with a region repeat.
            const uint32_t wmu = uint32_t(c.clamp & 3u), wmv = uint32_t((c.clamp >> 2) & 3u);
            const auto last = [&](uint32_t wm, uint32_t mi, uint32_t ma, int size) { return wm == 2u ? ma : wm == 3u ? (mi | ma) : uint32_t(std::max<int>(1, size) - 1); };
            const uint32_t tx = last(wmu, uint32_t((c.clamp >> 4) & 0x3FFu), uint32_t((c.clamp >> 14) & 0x3FFu), int(st.textureWidth));
            const uint32_t ty = last(wmv, uint32_t((c.clamp >> 24) & 0x3FFu), uint32_t((c.clamp >> 34) & 0x3FFu), int(st.textureHeight));
            r.push_back(pageRange(c.tex0.psm, c.tex0.tbp0, c.tex0.tbw, tx, ty));
        }
        // a primitive that samples the area it draws into reads the memory as it was before the primitive (what the GS
        // hardware and PCSX2 give: the texture is read ahead of the writes), not its own fresh output row by row
        m_curRb[0] = m_curRb[1] = m_curRb[2] = m_curRb[3] = -1;
        bool self = false;
        for (auto &a : r) for (auto &b : w) if (overlaps(a, b)) self = true;
        // 12 Dec 2026 (PC: 150-300 per frame, each with its own pass and a copy of the whole frame, ~270 MB per frame at
        // 1x): TS2's screen effects redraw the frame onto itself in strips, every pixel reading exactly its own texel
        // (uv = xy * 16). A pixel's thread walks the primitives in order, so it reads its own pixel as the earlier
        // primitives left it: what the snapshot gave, without the snapshot and without ending the pass. The display
        // samples read their own sample (point). TS2_GS_EINS=0 = snapshot per primitive as before
        bool one = false;
        if (self && einsOn() && st.prim.fst && (rec[0] == 0u || rec[0] == 1u) && uint32_t(c.tex0.tbp0) == (uint32_t(c.frame.fbp) << 5) &&
            std::max<uint32_t>(c.tex0.tbw, 1u) == fbw && uint32_t(c.tex0.psm) == uint32_t(c.frame.psm))
        {
            one = true;
            if (rec[0] == 0u)
                for (int i = 0; i < 3 && one; ++i)
                {
                    const float x = ffrom(rec[6 + i * 2]), y = ffrom(rec[7 + i * 2]);
                    const float u = float(rec[33 + i] & 0xFFFFu), v = float(rec[33 + i] >> 16);
                    if (!(std::fabs(u - x * 16.0f) < 0.01f && std::fabs(v - y * 16.0f) < 0.01f)) one = false;
                }
            else
            {
                const float x0 = float(int(rec[36])), y0 = float(int(rec[37])), sx = ffrom(rec[38]), sy = ffrom(rec[39]);
                if (!(ffrom(rec[40]) == x0 && ffrom(rec[41]) == y0 && ffrom(rec[42]) == x0 + sx && ffrom(rec[43]) == y0 + sy)) one = false;
            }
            if (one)
            {   // the coordinates must reach the texel unchanged: clamp inside the texture, or region clamp around the box
                const uint64_t cl = c.clamp; const uint32_t wms = uint32_t(cl & 3u), wmt = uint32_t((cl >> 2) & 3u);
                const uint32_t minu = uint32_t((cl >> 4) & 0x3FFu), maxu = uint32_t((cl >> 14) & 0x3FFu), minv = uint32_t((cl >> 24) & 0x3FFu), maxv = uint32_t((cl >> 34) & 0x3FFu);
                const uint32_t bx0 = rec[2], by0 = rec[3], bx1 = rec[4], by1 = rec[5];
                const bool okU = (wms == 2u && bx0 >= minu && bx1 <= maxu) || (wms == 1u && bx1 < uint32_t(std::max(1, int(st.textureWidth))));
                const bool okV = (wmt == 2u && by0 >= minv && by1 <= maxv) || (wmt == 1u && by1 < uint32_t(std::max(1, int(st.textureHeight))));
                one = okU && okV;
            }
            if (one) { self = false; r.clear(); ++einsPrims; }
        }
        // 23 Dec 2026 (the Temporal Uplink map of every story picture): a primitive whose texture is the frame it draws into,
        // not 1:1, is drawn by the hardware path from a GPU copy of the target taken right before it (hwFlushPass). It reads
        // no GS memory then: no write-back, no memory snapshot, the pass goes on. TS2_GS_HWSELFTEX=0 = compute path as before.
        bool selfHw = false;
        if (self && !one && hwRtOn && hwSelfTexOn() && !hwMs && glCopyImageSubData && hwRtTexOn() && (rec[0] == 0u || rec[0] == 1u)
            && uint32_t(c.tex0.tbp0) == (uint32_t(c.frame.fbp) << 5) && sameTexels(c.tex0.tbw, fbw, int(st.textureWidth), int(st.textureHeight)) && uint32_t(c.tex0.psm) <= 1u && uint32_t(c.frame.psm) <= 1u
            && (c.clamp & 3u) != 3u && ((c.clamp >> 2) & 3u) != 3u && !((c.test & 1u) && ((c.test >> 12) & 3u)) && hwClass(st, rec[0]) == HW_FEEDBACK)
        { selfHw = true; self = false; r.clear(); }
        lastWasFeedback = self;
        // 17 Dec evening: the texel box a self-reading primitive can read, in frame pixels (texture = the frame itself, fst
        // coordinates, +-1 texel for filtering). Split passes then write back only this box and the drawn box, not all of it.
        // 23 Dec 2026 (p50): the same box says which part of the frame a primitive drawn from a copy needs (selfHw)
        if (self || selfHw) texelBox(st, rec, m_curRb);
        // 12 Dec 2026 (PC: 120-200 GPU passes per frame, 6.5 ms CPU per frame for them): a primitive whose texture comes
        // from the decoded copy (decoded in stream order, at its own place in the pool) does not read GS memory, so a later
        // upload into the same pages does not have to end the pass. TS2_GS_DTCPASS=0 = the old way
        if (!self && s[36] != 0u && dtcPass()) r.clear();
        // 12 Dec 2026 (PC: up to 190 primitives per frame that sample the frame they draw into, each in its own GPU pass with
        // its own snapshot copy): screen effects come as rows of sprites over the same frame. A sprite joins the running
        // batch (one snapshot, one pass) when the texels it can read were not written by an earlier sprite of the batch:
        // it then reads exactly what it would read alone. TS2_GS_FBBATCH=0 = one pass per primitive as before
        bool joinFb = false, fbOk = false; int rr[4] = {0, 0, -1, -1};
        if (self && rec[0] == 1u && fbBatchOn() && r.size() == 1u && uint32_t(c.tex0.tbp0) == (uint32_t(c.frame.fbp) << 5) &&
            std::max<uint32_t>(c.tex0.tbw, 1u) == fbw && uint32_t(c.tex0.psm) == uint32_t(c.frame.psm) && (w.size() < 2u || !overlaps(r[0], w[1])))
        {
            const uint32_t wu = c.clamp & 3u, wv = (c.clamp >> 2) & 3u;
            const float u0 = ffrom(rec[40]), v0 = ffrom(rec[41]), u1 = ffrom(rec[42]), v1 = ffrom(rec[43]);
            const int tw = std::max(1, int(st.textureWidth)), th = std::max(1, int(st.textureHeight));
            rr[0] = int(std::floor(std::min(u0, u1))) - 1; rr[2] = int(std::ceil(std::max(u0, u1))) + 1;
            rr[1] = int(std::floor(std::min(v0, v1))) - 1; rr[3] = int(std::ceil(std::max(v0, v1))) + 1;
            const bool inU = rr[0] >= 0 && rr[2] < tw, inV = rr[1] >= 0 && rr[3] < th;
            fbOk = std::isfinite(u0) && std::isfinite(u1) && std::isfinite(v0) && std::isfinite(v1) && (wu == 1u || (wu == 0u && inU)) && (wv == 1u || (wv == 0u && inV));
            if (fbOk && wu == 1u) { rr[0] = std::max(rr[0], 0); rr[2] = std::min(rr[2], tw - 1); }
            if (fbOk && wv == 1u) { rr[1] = std::max(rr[1], 0); rr[3] = std::min(rr[3], th - 1); }
            if (fbOk && m_fbB.on && m_fbB.key == r[0].key && m_fbB.n == m_prims.size() / PS && r[0].lo >= m_fbB.lo && r[0].hi <= m_fbB.hi)
            {
                joinFb = true;
                for (auto &q : m_fbB.wr) if (!(rr[2] < q[0] || rr[0] > q[2] || rr[3] < q[1] || rr[1] > q[3])) { joinFb = false; break; }
            }
        }
        if (self)
        {   // TS2GS_FBLOG=n (research): the primitives that sample the frame they draw into
            static int left = [] { const char *e = std::getenv("TS2GS_FBLOG"); return e ? std::atoi(e) : 0; }();
            static const long after = [] { const char *e = std::getenv("TS2GS_FBLOG_AFTER"); return e ? std::atol(e) : 0L; }();
            if (left > 0 && presentCount() >= after)
            { --left; std::fprintf(stderr, "[fblog] type %u box %u,%u-%u,%u tbp %u fbp32 %u tbw %u fbw %u tpsm %u fpsm %u tw %d th %d clamp %08x uv %.1f,%.1f-%.1f,%.1f wz %d ok %d join %d\n",
                rec[0], rec[2], rec[3], rec[4], rec[5], unsigned(c.tex0.tbp0), unsigned(c.frame.fbp) << 5, unsigned(c.tex0.tbw), fbw, unsigned(c.tex0.psm), unsigned(c.frame.psm),
                int(st.textureWidth), int(st.textureHeight), unsigned(c.clamp), ffrom(rec[40]), ffrom(rec[41]), ffrom(rec[42]), ffrom(rec[43]), int(w.size() > 1u && overlaps(r[0], w[1])), int(fbOk), int(joinFb));
              if (rec[0] == 0u) std::fprintf(stderr, "[fblog]   tri fst %u uv %u,%u %u,%u %u,%u stq %.3f,%.3f,%.3f %.3f,%.3f,%.3f %.3f,%.3f,%.3f xy %.1f,%.1f %.1f,%.1f %.1f,%.1f\n", unsigned(st.prim.fst),
                  rec[33] & 0xFFFFu, rec[33] >> 16, rec[34] & 0xFFFFu, rec[34] >> 16, rec[35] & 0xFFFFu, rec[35] >> 16, ffrom(rec[24]), ffrom(rec[25]), ffrom(rec[26]), ffrom(rec[27]), ffrom(rec[28]), ffrom(rec[29]),
                  ffrom(rec[30]), ffrom(rec[31]), ffrom(rec[32]), ffrom(rec[6]), ffrom(rec[7]), ffrom(rec[8]), ffrom(rec[9]), ffrom(rec[10]), ffrom(rec[11])); }
        }
        if (self && joinFb) { ++feedbackPrims; ++fbJoined; m_fbB.wr.push_back({int(rec[2]), int(rec[3]), int(rec[4]), int(rec[5])}); ++m_fbB.n; }
        else if (self)
        {
            flush(); hwResolvePending(nullptr);   // the snapshot below copies GS memory
            if (fbOk) { m_fbB.on = true; m_fbB.key = r[0].key; m_fbB.lo = r[0].lo; m_fbB.hi = r[0].hi; m_fbB.wr.clear(); m_fbB.wr.push_back({int(rec[2]), int(rec[3]), int(rec[4]), int(rec[5])}); m_fbB.n = 1; }
            // snapshot only the pages the texture can be read from
            const uint32_t lo = std::min<uint32_t>(r[0].lo, 512u), hi = std::min<uint32_t>(r[0].hi, 512u);
            if (hi > lo) bCopy(bufs[0], bufs[8], size_t(lo) * 8192, size_t(lo) * 8192, size_t(hi - lo) * 8192);
            if (ssk > 1u && hi > lo)
            {   // the samples and their expanded bits too (64 bit words per page)
                bCopy(bufs[11], bufs[12], size_t(lo) * 256, size_t(lo) * 256, size_t(hi - lo) * 256);
                for (uint32_t k = 0; k + 1u < ssk; ++k)
                    bCopy(bufs[9], bufs[10], size_t(k) * (4 << 20) + size_t(lo) * 8192, size_t(k) * (4 << 20) + size_t(lo) * 8192, size_t(hi - lo) * 8192);
            }
            bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            ++feedbackPrims;
        }
        int why = -1;
        for (auto &a : r) for (auto &b : m_writes) if (overlaps(a, b)) why = 0;                       // reads what the pass drew
        if (why < 0) for (auto &a : w) for (auto &b : m_reads) if (overlaps(a, b)) why = 1;          // draws over what the pass read
        if (why < 0) for (auto &a : w) for (auto &b : m_writes) if (overlaps(a, b) && a.key != b.key)
        {
            why = 2;   // other format/size, same memory
            static int shown = 0;
            if (std::getenv("TS2GS_WHY") && shown < 40) { ++shown; std::printf("alias: new bp %llu bw %llu psm %llu pages %u-%u | pass bp %llu bw %llu psm %llu pages %u-%u\n",
                (unsigned long long)(a.key >> 16), (unsigned long long)((a.key >> 8) & 0xFF), (unsigned long long)(a.key & 0xFF), a.lo, a.hi,
                (unsigned long long)(b.key >> 16), (unsigned long long)((b.key >> 8) & 0xFF), (unsigned long long)(b.key & 0xFF), b.lo, b.hi); }
        }
        if (joinFb) why = -1;   // the batch rule above already covers what the earlier sprites of the batch wrote
        if (why >= 0 && !m_prims.empty()) { ++flushWhy[why]; flush(); }
        // keep the range lists short (most primitives share frame, Z and texture): skip ranges already covered
        auto addRange = [](std::vector<Range> &v, const Range &x) {
            for (auto &e : v) if (e.key == x.key && e.lo <= x.lo && e.hi >= x.hi) return;
            for (auto &e : v) if (e.key == x.key && overlaps(e, x)) { e.lo = std::min(e.lo, x.lo); e.hi = std::max(e.hi, x.hi); return; }
            v.push_back(x);
        };
        for (auto &x : w) addRange(m_writes, x);
        for (auto &x : r) addRange(m_reads, x);
        if (shadowOn())
            for (auto &x : w)
            {   // pages a draw wrote: never hashed for a replacement (render targets)
                bool done = false;
                for (auto &m : m_replMarked) if (m.first <= x.lo && m.second >= x.hi) { done = true; break; }
                if (!done) { m_repl.sh.markDrawn(x.lo, x.hi); m_replMarked.emplace_back(x.lo, x.hi); }
            }
        if (self) s[31] |= 2u;
        if (one) s[31] |= 0x100u;   // gs_raster.comp: own sample, point (display samples)
        auto it = m_stateIdx.find(s);
        uint32_t si;
        if (it == m_stateIdx.end())
        {
            si = uint32_t(m_states.size() / SS); m_states.insert(m_states.end(), s.begin(), s.end()); m_stateIdx.emplace(std::move(s), si);
            if (hwRtOn)
            {   // hardware path: the fixed-function state of this draw state
                const uint32_t A = uint32_t(c.alpha & 3u), B = uint32_t((c.alpha >> 2) & 3u), C = uint32_t((c.alpha >> 4) & 3u), D = uint32_t((c.alpha >> 6) & 3u);
                uint32_t bl = 0u; if (st.prim.abe) { bl = C == 3u ? 0u : hwBlendMap(A, B, C, D, uint32_t(c.frame.psm)); if (!bl) bl = 9u; else if (hwMulOn() && hwMulKind(uint32_t(c.alpha))) bl = 0x80020000u | (C << 12) | (D == 1u ? 0x10u : 0u); }
                const uint32_t zte = uint32_t((c.test >> 16) & 1u), ztst = uint32_t((c.test >> 17) & 3u);
                m_hwGl.push_back({uint32_t(c.frame.fbp), uint32_t(std::max<uint32_t>(c.frame.fbw, 1u)), uint32_t(c.frame.psm), uint32_t(c.zbuf.zbp), uint32_t(c.zbuf.psm), bl, float(uint32_t((c.alpha >> 32) & 0xFFu)) / 128.0f,
                                  zte ? ztst : 1u, !c.zbuf.zmask, zte && ztst >= 2u, uint32_t(c.frame.fbmsk) == 0xFF000000u, uint32_t(std::min<int>(int(c.scissor.y1), 2047)),
                                  (c.test & 1u) ? uint32_t((c.test >> 12) & 3u) : 0u,
                                  [&] { const uint32_t fm = uint32_t(c.frame.fbmsk); uint32_t cm = 0u; for (int i = 0; i < 4; ++i) if (((fm >> (8 * i)) & 0xFFu) != 0xFFu) cm |= 1u << i; return cm; }()});
                if (uint32_t((c.test >> 14) & 1u) != 0u && uint32_t(c.frame.psm) == 0u) m_hwGl.back().date = uint8_t(1u + uint32_t((c.test >> 15) & 1u));
                // 19 Dec 2026 night (j4958: texture reads ~65 %% of the 4x draw time, half of it textures the game drew itself, read
                // swizzled from GS memory per texel and filtered by hand): a texture that is one of our colour targets (same start,
                // width, 32/24-bit) is sampled straight from that target by the GPU, like PCSX2's texture cache does with render
                // targets. Decided at draw time (the target must be fresh); otherwise the exact path as before. TS2_GS_HWRTTEX=0 off.
                const uint32_t tpsm = uint32_t(c.tex0.psm), wmu = uint32_t(c.clamp & 3u), wmv = uint32_t((c.clamp >> 2) & 3u);
                if (hwRtTexOn() && st.prim.tme && (tpsm == 0u || tpsm == 1u) && uint32_t(c.tex0.tbp0) != (uint32_t(c.frame.fbp) << 5) && wmu != 3u && wmv != 3u && !hwMs)
                {
                    HwGl &g = m_hwGl.back(); g.rtTbp = uint32_t(c.tex0.tbp0); g.rtTbw = std::max<uint32_t>(c.tex0.tbw, 1u); g.rtTpsm = tpsm;
                    g.rtTw = std::max(1, int(st.textureWidth)); g.rtTh = std::max(1, int(st.textureHeight));
                }
            }
        }
        else si = it->second;
        rec[1] = si;
        if (self) m_passHasFeedback = true;
        if (phasen()) fullMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tFull).count();
        std::memcpy(&m_cacheState, &st, sizeof st); m_cacheSi = si; m_cacheSelf = self; m_cacheOne = one; m_cacheSelfHw = selfHw; m_cacheValid = true;
        m_runEq = m_runStream;
        m_curHw = m_cacheHw = (hwPassOn() || hwRtOn) ? hwClass(st, rec[0]) : 0u;
        // 18 Dec 2026 night (Steam Deck: split passes, i.e. TS2's screen-effect strips that read their own pixel, cost a write-back
        // before and an upload after every one of them on the compute path; 5.4 s of sync at 4x): such a strip reads exactly the
        // pixel it writes, so the hardware path draws it itself and reads the colour target as its texture behind a texture
        // barrier (what PCSX2's hardware renderer does for "texture is the frame"). TS2_GS_HWFBFETCH=0 = compute path as before.
        if (m_curHw == HW_FEEDBACK && one && hwFbFetchOn() && !hwMs && !(c.test & 1u && ((c.test >> 12) & 3u)) && si < m_hwGl.size())
        { m_curHw = m_cacheHw = 0u; m_hwGl[si].fbRead = true; ++hwFbFetchPrims; }
        else if (m_curHw == HW_FEEDBACK && selfHw && si < m_hwGl.size())
        { m_curHw = m_cacheHw = 0u; m_hwGl[si].selfTex = true; ++hwSelfTexPrims; }
        if (hwRtOn && (m_curHw != 0u || self))
        {   // TS2GS_HWODD=1 (23 Dec): every primitive that keeps its pass off the hardware path, by its draw state
            static const bool on = [] { const char *e = std::getenv("TS2GS_HWODD"); return e && *e == '1'; }();
            if (on)
            {
                static std::map<std::string, uint64_t> h; static uint64_t n = 0; static long last = 0; char k[320]; const auto &q = st.context;
                std::snprintf(k, sizeof k, "%s kind %u abe %u alpha %llx fpsm %02x fbp %x fbmsk %08x zpsm %02x zbp %x zmask %u test %05x tme %u tbp %x tpsm %02x tbw %u tw %d th %d clamp %llx fst %u afix %u box %u,%u-%u,%u", self ? "SELF" : hwWhyName(m_curHw), rec[0], st.prim.abe ? 1u : 0u,
                    (unsigned long long)(q.alpha & 0xFFu), unsigned(q.frame.psm), unsigned(q.frame.fbp) << 5, unsigned(q.frame.fbmsk), unsigned(q.zbuf.psm), unsigned(q.zbuf.zbp) << 5, q.zbuf.zmask ? 1u : 0u, unsigned(q.test & 0xFFFFFu), unsigned(st.prim.tme), unsigned(q.tex0.tbp0),
                    unsigned(q.tex0.psm), unsigned(q.tex0.tbw), int(st.textureWidth), int(st.textureHeight), (unsigned long long)(q.clamp & 0xFFFFFFFFFFFull), unsigned(st.prim.fst), unsigned((q.alpha >> 32) & 0xFFu), rec[2] & ~31u, rec[3] & ~31u, rec[4] & ~31u, rec[5] & ~31u);
                ++h[k]; ++n;
                if (presentCount() - last >= 600)
                {
                    last = presentCount(); std::vector<std::pair<uint64_t, std::string>> v; for (auto &e : h) v.push_back({e.second, e.first}); std::sort(v.rbegin(), v.rend());
                    std::fprintf(stderr, "[hwodd] picture %ld: %llu primitives in 600 pictures, %zu kinds\n", last, (unsigned long long)n, v.size());
                    for (size_t i = 0; i < v.size() && i < 14; ++i) std::fprintf(stderr, "[hwodd] %7llu %s\n", (unsigned long long)v[i].first, v[i].second.c_str());
                    h.clear(); n = 0;
                }
            }
        }
        addPrim(rec);
        if (singlePass || (self && !m_fbB.on)) flush();
    }
    // 13 Dec (GPU load study: walking the tile lists = 77 % of the GPU work at 1x): a triangle goes only into the 16x16
    // tiles it really touches, not into every tile of its bounding box. Conservative edge test on the tile corners (the
    // weights are affine, so their largest value over the tile is at a corner). j4296: pixel-identical but no GPU gain
    // (1x 614 vs 616, 3x 1171 vs 1173), so off by default (costs CPU per primitive); TS2_GS_TILEBIN=1 switches it on.
    static bool tileBinExact() { static const bool on = [] { const char *e = std::getenv("TS2_GS_TILEBIN"); return e && *e == '1'; }(); return on; }
    static bool tileTouch(const uint32_t *rec, uint32_t tx, uint32_t ty)
    {
        if (rec[0] != 0u) return true;
        auto f = [&](int i) { float v; std::memcpy(&v, &rec[i], 4); return double(v); };
        const double fx0 = f(6), fy0 = f(7), fx1 = f(8), fy1 = f(9), fx2 = f(10), fy2 = f(11), w = f(12);
        const double den = std::fabs((fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2)), margin = 1.0e-3 * den + 1.0e-6;
        const double X[2] = {double(tx) * 16.0, double(tx) * 16.0 + 16.0}, Y[2] = {double(ty) * 16.0, double(ty) * 16.0 + 16.0};
        double m0 = -1e300, m1 = -1e300, m2 = -1e300;
        for (double px : X) for (double py : Y)
        {
            const double e0 = ((fy1 - fy2) * (px - fx2) + (fx2 - fx1) * (py - fy2)) * w;
            const double e1 = ((fy2 - fy0) * (px - fx2) + (fx0 - fx2) * (py - fy2)) * w;
            m0 = std::max(m0, e0); m1 = std::max(m1, e1); m2 = std::max(m2, den - e0 - e1);
        }
        return m0 >= -margin && m1 >= -margin && m2 >= -margin;
    }
    void addPrim(const std::array<uint32_t, PS> &rec)
    {
        struct TB { double *acc; std::chrono::steady_clock::time_point t; ~TB() { if (acc) *acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); } } tb{phasen() ? &binMs : nullptr, phasen() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}};
        m_prims.insert(m_prims.end(), rec.begin(), rec.end());
        if (hwPassOn() || hwRtOn) { m_primHw.push_back(m_curHw); m_primRb.insert(m_primRb.end(), m_curRb, m_curRb + 4); }
        m_curRb[0] = m_curRb[1] = m_curRb[2] = m_curRb[3] = -1;
        ++prims;
        const int x0 = int(rec[2]), y0 = int(rec[3]), x1 = std::min(int(rec[4]), 2047), y1 = std::min(int(rec[5]), 2047);
        if (x1 < x0 || y1 < y0 || x0 < 0 || y0 < 0) { m_primRect.insert(m_primRect.end(), {1u, 0u, 0u, 0u}); return; }
        const uint32_t tx0 = uint32_t(x0 >> 4), ty0 = uint32_t(y0 >> 4), tx1 = uint32_t(x1 >> 4), ty1 = uint32_t(y1 >> 4);
        // exact: rect flag 0x80000000 in the first word marks "test each tile" (more than 2 tiles, triangle)
        const bool exact = tileBinExact() && rec[0] == 0u && (tx1 - tx0 + 1u) * (ty1 - ty0 + 1u) > 2u;
        m_primRect.insert(m_primRect.end(), {tx0 | (exact ? 0x80000000u : 0u), ty0, tx1, ty1});
        // 18 Dec (CPU side, big chunk): on the hardware path almost every pass is drawn whole by OpenGL and its tile counts
        // were thrown away unread. Count the tiles only when a pass really goes to the compute path (binNow in flush).
        // TS2_GS_LAZYBIN=0 = count every primitive at once as before.
        if (hwRtOn && lazyBin()) { m_binLazy = true; return; }
        binOne(rec.data(), tx0, ty0, tx1, ty1, exact);
    }
    // 18 Dec 2026 (j4914 in a match, PC: binning -20 % but submit per primitive unchanged, and the runs with it showed fewer primitives
    // on the PC AND the Steam Deck, 2 of 2 each: not understood, so off by default until checked). TS2_GS_LAZYBIN=1 = on.
    static bool lazyBin() { static const bool on = [] { const char *e = std::getenv("TS2_GS_LAZYBIN"); return e && *e == '1'; }(); return on; }
    bool m_binLazy = false;
    void binNow()
    {
        if (!m_binLazy) return;
        m_binLazy = false;
        const uint32_t np = uint32_t(m_primRect.size() / 4u);
        for (uint32_t pi = 0; pi < np; ++pi)
        {
            const uint32_t *r = &m_primRect[pi * 4u];
            if (r[0] == 1u && r[1] == 0u && r[2] == 0u && r[3] == 0u) continue;   // empty rectangle
            binOne(&m_prims[size_t(pi) * PS], r[0] & 0x7FFFFFFFu, r[1], r[2], r[3], (r[0] & 0x80000000u) != 0u);
        }
    }
    void binOne(const uint32_t *rec, uint32_t tx0, uint32_t ty0, uint32_t tx1, uint32_t ty1, bool exact)
    {
        uint64_t n = 0;
        for (uint32_t ty = ty0; ty <= ty1; ++ty)
        {
            uint32_t *row = &m_tileCnt[ty * 128u];
            for (uint32_t tx = tx0; tx <= tx1; ++tx)
            {
                if (exact && !tileTouch(rec, tx, ty)) continue;
                if (row[tx]++ == 0u) m_tileOrder.push_back(tx | (ty << 16));
                ++n;
            }
        }
        tileEntries += n;
    }
};
} // namespace ts2gs
