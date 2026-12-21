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
    X(void, glBlendEquationSeparate, (GLenum, GLenum)) X(void, glBlendColor, (float, float, float, float)) X(void, glDepthFunc, (GLenum)) \
    X(void, glDepthMask, (GLboolean)) X(void, glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) X(void, glDrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, glCreateVertexArrays, (GLsizei, GLuint *)) X(void, glBindVertexArray, (GLuint)) X(void, glUniform1f, (GLint, float)) \
    X(void, glUniform2f, (GLint, float, float)) X(void, glUniform1ui, (GLint, GLuint)) X(void, glBindImageTexture, (GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum)) \
    X(void, glClearNamedFramebufferfv, (GLuint, GLenum, GLint, const float *)) X(void, glDeleteTextures, (GLsizei, const GLuint *)) \
    X(void, glDeleteFramebuffers, (GLsizei, const GLuint *)) X(void, glBindTextureUnit, (GLuint, GLuint)) X(void, glScissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, glNamedFramebufferDrawBuffers, (GLuint, GLsizei, const GLenum *)) X(void, glColorMaski, (GLuint, GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, glEnablei, (GLenum, GLuint)) X(void, glDisablei, (GLenum, GLuint)) \
    X(void, glTextureSubImage2D, (GLuint, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, glTextureParameteri, (GLuint, GLenum, GLint)) X(void, glTextureParameterf, (GLuint, GLenum, float)) \
    X(void, glBindBuffer, (GLenum, GLuint)) X(void, glPixelStorei, (GLenum, GLint)) \
    X(void, glTextureStorage2DMultisample, (GLuint, GLsizei, GLenum, GLsizei, GLsizei, GLboolean)) X(void, glGetIntegerv, (GLenum, GLint *))
#define TS2GS_DECL(r, n, a) inline r (*n) a = nullptr;
TS2GS_GL_FUNCS(TS2GS_DECL)
TS2GS_GL_HW(TS2GS_DECL)
// optional (zero copy into memory the window's Vulkan device shares, GL_EXT_memory_object_fd); null = not offered
#define TS2GS_GL_EXT(X) \
    X(void, glTextureBarrier, ()) X(void, glCopyImageSubData, (GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei)) X(const GLubyte *, glGetStringi, (GLenum, GLuint)) X(void, glMaxShaderCompilerThreadsKHR, (GLuint)) \
    X(void, glCreateMemoryObjectsEXT, (GLsizei, GLuint *)) X(void, glMemoryObjectParameterivEXT, (GLuint, GLenum, const GLint *)) \
    X(void, glImportMemoryFdEXT, (GLuint, GLuint64, GLenum, GLint)) X(void, glNamedBufferStorageMemEXT, (GLuint, GLsizeiptr, GLuint, GLuint64)) \
    X(void, glGetUnsignedBytei_vEXT, (GLenum, GLuint, GLubyte *)) X(void, glDeleteMemoryObjectsEXT, (GLsizei, const GLuint *)) X(void, glDeleteBuffers, (GLsizei, const GLuint *)) \
    X(void *, glMapNamedBufferRange, (GLuint, GLintptr, GLsizeiptr, GLbitfield)) X(void, glBindBufferRange, (GLenum, GLuint, GLuint, GLintptr, GLsizeiptr))
TS2GS_GL_EXT(TS2GS_DECL)
#undef TS2GS_DECL
// the bridge's shared picture slots (set by gs_frontend from the bridge library, newer bridges only)
inline int (*&sharedAllocFn())(unsigned long long, int *, unsigned long long *, unsigned char *) { static int (*f)(unsigned long long, int *, unsigned long long *, unsigned char *) = nullptr; return f; }
inline void (*&sharedReadyFn())(int, int, int) { static void (*f)(int, int, int) = nullptr; return f; }
// 20 Dec 2026: text events to the bridge overlay (ps2xgs_text): id 10 = shader progress "done\ttotal", id 11 = notice line
inline void (*&textFn())(int, const char *) { static void (*f)(int, const char *) = nullptr; return f; }

// 19 Dec 2026: a second OpenGL context that shares objects with the renderer's, for a compiler thread (specialised draw
// shaders, ts2gs_core.h HwSpecCompiler). makeCurrent() is called once on that thread. Empty = no worker context.
struct GlWorkerCtx { std::function<bool()> makeCurrent; };
inline GlWorkerCtx &glWorkerCtx() { static GlWorkerCtx w; return w; }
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
        { std::lock_guard<std::mutex> l(m_mx); m_q.push_back({key, std::move(vs), std::move(fs)}); }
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
    struct Job { uint64_t key; std::string vs, fs; };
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
        struct Run { uint64_t key; GLuint sh[2]; GLuint pr; };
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
                Run r{j.key, {glCreateShader(0x8B31 /* VERTEX */), glCreateShader(0x8B30 /* FRAGMENT */)}, 0};
                const std::string src[2] = {"#version 450\n" + j.vs, "#version 450\n" + j.fs};
                for (int i = 0; i < 2; ++i) { const char *c = src[i].c_str(); glShaderSource(r.sh[i], 1, &c, nullptr); glCompileShader(r.sh[i]); }
                r.pr = glCreateProgram(); glAttachShader(r.pr, r.sh[0]); glAttachShader(r.pr, r.sh[1]); glLinkProgram(r.pr);
                runs.push_back(r);
            }
            for (Run &r : runs)
            {
                GLint ok = 0; glGetProgramiv(r.pr, GL_LINK_STATUS, &ok);   // waits for this one only; the others keep building
                if (ok && warmOn()) warmUp(r.pr);
                Done d{r.key, r.pr, ok != 0, {}, 0};
                if (!ok)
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
            glCreateTextures(0x0DE1, 1, &m_wCol); glTextureStorage2D(m_wCol, 1, 0x881A /* RGBA16F */, 4, 4);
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
#undef TS2GS_LOADOPT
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
#define TS2GS_LOAD(r, n, a) n = reinterpret_cast<r (*) a>(getProc(#n)); if (!n) { std::fprintf(stderr, "[ts2gs] missing %s\n", #n); return false; }
    TS2GS_GL_FUNCS(TS2GS_LOAD)
#undef TS2GS_LOAD
#define TS2GS_LOADOPT(r, n, a) n = reinterpret_cast<r (*) a>(getProc(#n));
    TS2GS_GL_EXT(TS2GS_LOADOPT)
    TS2GS_GL_HW(TS2GS_LOADOPT)
#undef TS2GS_LOADOPT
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
    GLuint hwDraw = 0, hwSync = 0, hwZfill = 0, hwVao = 0; bool hwRtOn = false; uint32_t hwMs = 0;
    // 19 Dec 2026 (Deck 0120/0122: texture reads 66 %% of the draw time, filter and texture size not the cause; one uber-shader for
    // every state = high register use, few pixel groups in flight, every fetch waits on memory): the draw shader specialised per
    // draw state like PCSX2's hardware renderer. The state's mode words become constants, the compiler drops the unused paths.
    // Compiled in the background (KHR_parallel_shader_compile); the generic program draws until a variant is ready (no hitch).
    // TS2_GS_HWSPEC=0 = generic only.
    struct HwProg { GLuint pr = 0; bool ready = false, failed = false; GLint first = -1, target = -1, scale = -1, tex = -1, zs = -1, at = -1, fb = -1, rt = -1, rtSz = -1; };
    std::string m_hwVsSrc, m_hwFsHead, m_hwFsBody;
    std::vector<std::array<int, 4>> m_stripBox;   
    GLuint m_fbCopyTex = 0; GLsizei m_fbCopyW = 0, m_fbCopyH = 0; uint64_t hwFbCopyRuns = 0;   // frame-fetch strips read a copy (non-Mesa)   // frame-fetch strips drawn since the last texture barrier
    std::unordered_map<uint64_t, HwProg> m_hwSpec; HwProg m_hwGen; bool m_hwPar = false; uint32_t m_hwSpecPending = 0; HwSpecCompiler *m_hwSpecC = nullptr; std::string m_hwSpecFile;
    // 20 Dec 2026 (user report RTX 3070, Linux, driver 620: fps fell to 12-23 exactly while variants were compiled, 59.9 once
    // they were done; user: "people must see what happens"): progress of the start-up compile goes to the overlay, and when a
    // compile holds up a frame during play, new variants are only remembered and built at the next start (behind the bar).
    uint32_t m_shTotal = 0, m_shDone = 0, m_shSent = ~0u; bool m_hwSpecDefer = false; std::chrono::steady_clock::time_point m_shLast{};
    void shProgress(bool force = false)
    {
        if (!textFn() || (!force && m_shDone == m_shSent)) return;
        m_shSent = m_shDone; char b[64]; std::snprintf(b, sizeof b, "%u\t%u", m_shDone, m_shTotal); textFn()(10, b);
    }
    uint64_t hwSpecDraws = 0, hwSpecGeneric = 0, hwSpecMade = 0, hwSpecFailed = 0;
    // 20 Dec 2026 (laptop GTX 1050, w005: with them 18 fps and freezes of up to 6 s, without them 22 fps and none; RTX 3070 player log:
    // the dips sat exactly where variants came in): the Nvidia/Windows drivers rebuild a program for the real draw state on the
    // drawing thread, the warm-up draw on the compiler thread does not cover it. So specialised shaders are off on Nvidia only (Mesa/AMD/Intel unchanged). TS2_GS_HWSPEC=1 forces them on, =0 off.
    static bool hwSpecOn()
    {
        static const bool e = []
        {
            const char *v = std::getenv("TS2_GS_HWSPEC");
            if (v && *v) return *v != '0';
            // only Nvidia changes (user: AMD must not change because of the Nvidia fix); every other driver keeps 1.6.3's behaviour
            // 21 Dec 2026: only on Mesa (Linux AMD/Intel, Steam Deck), where they were measured to help. Nvidia (freezes) and the
            // Windows AMD driver (1.6.4 report: endless shader building, crash) get the generic program like before 1.6.
            const char *ver = reinterpret_cast<const char *>(glGetString(GL_VERSION));
            return ver && std::strstr(ver, "Mesa") != nullptr;
        }();
        return e;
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
    struct HwGl { uint32_t fbp, fbw, psm, zbp, zpsm; uint32_t blend; float fix; uint32_t zfunc; bool zwrite, zread, amask; uint32_t y1; uint32_t afail; uint32_t cmask = 15u; bool fbRead = false; uint32_t rtTbp = ~0u, rtTbw = 0u, rtTpsm = 0u, rtTw = 0u, rtTh = 0u; };
    std::vector<HwGl> m_hwGl;   // per draw state of the open pass (same index as m_states / SS)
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
    static int einstellung(const char *k1, const char *k2)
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
        else if (const int st = skalaAusEinstellungen(); st >= 2) { hires = uint32_t(st); ssk = hires * hires + 1u; }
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
        raster = vk ? vk->program(spv + "gs_raster" + sk, "gs_raster") : makeProgram(common, readFile(dir + "/gs_raster.comp"), "gs_raster");
        // 17 Dec 2026: hardware rasterization (Vulkan with ordered pixel interlock): the GPU's rasterizer finds the covered PS2
        // pixels, the fragment shader runs the same drawPrim as the tiles. No tile binning on the CPU, no list walking on the GPU.
        // TS2_GS_HWRASTER=1 on (first the A/B phase), anything else = the compute tiles as before.
        // 17 Dec 2026, new own renderer step 1 (OpenGL first): real colour/depth targets, the GPU's rasterizer, depth test and
        // blending for whole passes of plain triangles; GS memory kept in step around them (hw_sync.comp). TS2_GS_HWRT=1 on.
        if (!vk && glCreateTextures && glNamedFramebufferDrawBuffers && glColorMaski && glEnablei)
            if (const char *e = std::getenv("TS2_GS_HWRT"); e && *e == '1')
            {
                // 18 Dec 2026: early-Z is the default (Deck 2x worst fps +28 %, in-game pictures checked); TS2_GS_HWZ=0 = exact double depth per fragment, 1 = float fma
            static const std::string hwz = [] { const char *e = std::getenv("TS2_GS_HWZ"); const char k = e && *e ? *e : '2'; return (k == '1' || k == '2') ? std::string("#define HWZ ") + k + "\n" : std::string(); }();   // 18 Dec: depth mode, see gs_hw_frag.glsl
                static const std::string vary = [] { const char *e = std::getenv("TS2_GS_HWVARY"); return (e && *e == '1') ? std::string("#define HW_VARY\n") : std::string(); }();   // 19 Dec 2026: weights from the rasterizer; off by default (PC -0.6 %%, Deck within noise: no gain for the risk)
                m_hwVsSrc = hwz + vary + readFile(dir + "/gs_hw_vert.glsl");
                m_hwFsHead = common + "\n#define HW_FRAG\n#define HW_FBFETCH\n" + hwz + vary + (hwZcopyOn() ? "" : "#define HW_NOZC\n") + (hwTexOn() ? (hwAnisoOn() ? "#define HW_TEX\n#define HW_ANISO\n" : "#define HW_TEX\n") : "") + (std::getenv("TS2_GS_HWABL") ? "#define HWABL " + std::string(std::getenv("TS2_GS_HWABL")) + "\n" : std::string());
                m_hwFsBody = readFile(dir + "/gs_raster.comp") + "\n" + readFile(dir + "/gs_hw_frag.glsl");
                hwDraw = makeGfxProgram(m_hwVsSrc, m_hwFsHead + m_hwFsBody, "gs_hw_draw");
                if (hwDraw) { m_hwGen.pr = hwDraw; m_hwGen.ready = true; hwProgLocs(m_hwGen); }
                if (hwSpecOn() && hwDraw)
                {
                    m_hwSpecC = new HwSpecCompiler();   // lives as long as the process (its thread is detached)
                    if (!m_hwSpecC->start()) { delete m_hwSpecC; m_hwSpecC = nullptr; }
                    // 19 Dec 2026 (Deck 0130: variants compiled only when first drawn came too late, < 1 %% used): the keys seen in
                    // earlier runs are kept in a small file and all compiled right at start (menus, loading), so a match has them.
                    if (m_hwSpecC)
                    {
                        const char *xc = std::getenv("XDG_CACHE_HOME"), *hm = std::getenv("HOME"), *la = std::getenv("LOCALAPPDATA");
                        const std::string dir = (xc && *xc) ? std::string(xc) + "/ts2-recomp" : (hm && *hm) ? std::string(hm) + "/.cache/ts2-recomp" : (la && *la) ? std::string(la) + "/ts2-recomp" : std::string();
                        if (!dir.empty())
                        {
                            std::error_code ec; std::filesystem::create_directories(dir, ec);
                            m_hwSpecFile = dir + "/hwspec_keys.txt";
                            std::ifstream f(m_hwSpecFile); std::string ln; uint32_t n = 0;
                            while (std::getline(f, ln) && n < 512u)
                            {
                                const uint64_t k = std::strtoull(ln.c_str(), nullptr, 16);
                                if (!(k >> 63) || m_hwSpec.count(k)) continue;
                                m_hwSpec.emplace(k, HwProg{}); ++m_hwSpecPending; ++n;
                                m_hwSpecC->push(k, m_hwVsSrc, m_hwFsHead + hwSpecDefs(k) + m_hwFsBody);
                            }
                            // shipped list (gs_shaders/hwspec_keys_default.txt): the variants a normal session needs, so even the very
                            // first start builds them behind the progress bar instead of during the first match
                            std::ifstream fd(m_shaderDir + "/hwspec_keys_default.txt");
                            while (std::getline(fd, ln) && n < 768u)
                            {
                                const uint64_t k = std::strtoull(ln.c_str(), nullptr, 16);
                                if (!(k >> 63) || m_hwSpec.count(k)) continue;
                                m_hwSpec.emplace(k, HwProg{}); ++m_hwSpecPending; ++n;
                                m_hwSpecC->push(k, m_hwVsSrc, m_hwFsHead + hwSpecDefs(k) + m_hwFsBody);
                            }
                            m_shTotal = n; m_shDone = 0; shProgress(true);
                            if (n) std::fprintf(stderr, "[ts2gs] specialised draw shaders: %u known (earlier runs and the package list), compiling now\n", n);
                        }
                    }
                }
                std::fprintf(stderr, "[ts2gs] specialised draw shaders: %s\n", !hwSpecOn() ? "off (only used on Mesa drivers; TS2_GS_HWSPEC=1 forces them on)" : m_hwSpecC ? "on (own compiler thread)" : "off (no second GL context)");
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
                hwSync = makeProgram(common, msDef + (hwZcopyOn() ? "" : "#define HW_NOZC\n") + readFile(dir + "/hw_sync.comp"), "hw_sync");
                hwZfill = makeGfxProgram(readFile(dir + "/hw_zfill.vert"), msDef + readFile(dir + "/hw_zfill.frag"), "hw_zfill");
                if (hwDraw && hwSync && hwZfill) { glCreateVertexArrays(1, &hwVao); hwRtOn = true; }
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
    void bindAll() { if (vk) return; for (int i = 0; i < 17; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, bufs[i]);
                     for (int k = 0; k < 2; ++k) if (m_stream[k].curLen) glBindBufferRange(GL_SHADER_STORAGE_BUFFER, GLuint(2 + k), m_stream[k].buf, GLintptr(m_stream[k].curOff), GLsizeiptr(m_stream[k].curLen));
                     boundRef() = this; }
    static GpuGs *&boundRef() { static GpuGs *b = nullptr; return b; }
    void bindMine() { if (boundRef() != this) bindAll(); }   // several renderers in one context (in-between frames)
    void setVram(const uint8_t *v) { if (vk) vk->sub(bufs[0], 0, 4u << 20, v); else glNamedBufferSubData(bufs[0], 0, 4u << 20, v); }
    void readVram(std::vector<uint8_t> &out) { hwResolvePending(nullptr); out.resize(4u << 20); bRead(0, 0, 4u << 20, out.data()); }

    // 16 Dec (research, missing radar): TS2_GS_RADARSTOP=1 drops every primitive of a frame after the radar rotation
    // triangles (the self-sampling triangles at full alpha), so the shown picture is the frame memory right after the radar
    bool m_radarSeen = false, m_radarStop = false; uint32_t m_radarFbp = 0;
    static bool radarStopOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_RADARSTOP"); return e && *e == '1'; }(); return on; }
    void radarFrameEnd() { m_radarSeen = false; m_radarStop = false; ++m_shownN; }
    // TS2GS_ORDERLOG=<shown frame number>: every primitive of that frame in drawing order (finds where the radar goes)
    long m_shownN = 0;
    // ---- draws ----
    void submit(const GSPrimitiveBatch &b)
    {
        TCat tcat_(this, 0);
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
        for (size_t i = 0; i < qUsed; ++i) { GLuint64 ns = 0; glGetQueryObjectui64v(queries[i], GL_QUERY_RESULT, &ns); if (qFeedback[i] == 2u) { gpuOpsMs += double(ns) / 1e6; continue; } if (qFeedback[i] == 3u) { gpuHwSyncMs += double(ns) / 1e6; continue; } if (qFeedback[i] == 4u) { gpuHwDrawMs += double(ns) / 1e6; continue; } if (qFeedback[i] >= 5u && qFeedback[i] <= 7u) { gpuHwMiscMs[qFeedback[i] - 5u] += double(ns) / 1e6; continue; } gpuRasterMs += double(ns) / 1e6; if (qFeedback[i]) gpuFeedbackMs += double(ns) / 1e6; }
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
        if (!hwPassOn()) { m_primHw.clear(); m_primRb.clear(); }
        if (hwPassOn())
        {   // TS2GS_HWPASS=1: how many passes (and their primitives) the hardware path could draw whole; reasons for the rest
            bool all = true; for (uint8_t w : m_primHw) { if (w) { all = false; ++m_hwWhyN[w]; } else ++m_hwWhyN[0]; }
            const int k = all ? 1 : 0; ++m_hwPass[k]; m_hwPrim[k] += m_primHw.size(); m_primHw.clear(); m_primRb.clear();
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
            for (const Range &wr : m_writes) markWritten(wr);
            if (m_hwLast) { m_hwLast->gen = m_pgCounter; if (m_hwLast->z && m_hwGlZ) m_hwLast->z->gen = m_pgCounter; }   // the target (and its depth, if this pass used it) and GS memory are in step again
            m_prims.clear(); m_states.clear(); m_stateIdx.clear(); m_tileOrder.clear(); m_writes.clear(); m_reads.clear(); m_cacheValid = false; m_passHasFeedback = false; m_fbB.on = false;
            m_hwGl.clear();
            static long shown = 0; if (presentCount() - shown >= 600) { shown = presentCount(); std::fprintf(stderr, "[hwrt] passes in hardware %llu, primitives %llu, uploads %llu (colour %llu, depth %llu), resolves %llu (memory ops: all %llu, targeted %llu, sample 0 only %llu), direct display reads %llu (missed %llu), GPU ms draw %.0f sync %.0f odd %.0f zfill %.0f tex %.0f present %.0f, GPU textures %llu (runs with one %llu)\n", (unsigned long long)hwPasses, (unsigned long long)hwPrimsDrawn, (unsigned long long)hwUploads, (unsigned long long)hwColUploads, (unsigned long long)hwZUploads, (unsigned long long)hwResolves, (unsigned long long)hwOpResolveAll, (unsigned long long)hwOpResolveHit, (unsigned long long)hwS0Resolves, (unsigned long long)hwDirectReads, (unsigned long long)hwDirectMiss, gpuHwDrawMs, gpuHwSyncMs, gpuHwMiscMs[0], gpuHwMiscMs[1], gpuHwMiscMs[2], gpuPresMs, (unsigned long long)hwTexMade, (unsigned long long)hwTexRuns);
                std::fprintf(stderr, "[hwrt] split passes %llu (odd primitives on the compute path %llu; write-back by box %llu, whole %llu, pending fixed %llu, alpha-fail passes not split %llu, frame-fetch strips %llu in %llu draws (%llu runs from a copy), target textures %llu runs (missed %llu))\n", (unsigned long long)hwSplitPasses, (unsigned long long)hwSplitPrims, (unsigned long long)culBoxKnown, (unsigned long long)culBoxUnknown, (unsigned long long)culPendingFix, (unsigned long long)hwSplitAfOff, (unsigned long long)hwFbFetchPrims, (unsigned long long)hwFbFetchDraws, (unsigned long long)hwFbCopyRuns, (unsigned long long)hwRtTexRuns, (unsigned long long)hwRtTexMiss);
                std::fprintf(stderr, "[hwrt] specialised shaders: %llu made, %llu failed, %zu known; draws with a variant %llu, with the generic one %llu\n", (unsigned long long)hwSpecMade, (unsigned long long)hwSpecFailed, m_hwSpec.size(), (unsigned long long)hwSpecDraws, (unsigned long long)hwSpecGeneric);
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
        h.fb = glGetUniformLocation(h.pr, "u_fbRead"); h.rt = glGetUniformLocation(h.pr, "u_rtTex"); h.rtSz = glGetUniformLocation(h.pr, "u_rtSz");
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
    // the program for this draw: the ready variant, else the generic one (a missing variant starts compiling in the background)
    void hwSpecCollect()
    {
        HwSpecCompiler::Done d;
        const auto jetzt = std::chrono::steady_clock::now();
        const double luecke = m_shLast.time_since_epoch().count() ? std::chrono::duration<double, std::milli>(jetzt - m_shLast).count() : 0.0;
        m_shLast = jetzt;
        bool neu = false;
        while (m_hwSpecC && m_hwSpecC->pop(d))
        {
            neu = true; if (m_shDone < m_shTotal) ++m_shDone;
            auto it = m_hwSpec.find(d.key); if (it == m_hwSpec.end()) continue;
            if (m_hwSpecPending) --m_hwSpecPending;
            HwProg &h = it->second; h.pr = d.pr;
            if (!d.ok)
            {
                h.failed = true; ++hwSpecFailed;
                if (hwSpecFailed <= 2u) std::fprintf(stderr, "[ts2gs] specialised draw shader failed (generic used)\n%s\n", d.log.c_str());
                continue;
            }
            h.ready = true; hwProgLocs(h); ++hwSpecMade;
            if (hwSpecMade <= 40u && std::getenv("TS2_GS_STATS")) std::fprintf(stderr, "[hwspec] variant %llu ready after %.0f ms compile\n", (unsigned long long)hwSpecMade, d.ms);
        }
        if (neu) shProgress(m_hwSpecPending == 0);
        // the start-up batch is done when nothing is pending any more; after that a compile that coincides with a frame gap
        // over 50 ms switches to "remember only" for the rest of the session (TS2_GS_HWSPEC_DEFER=0: never, =1: always)
        static const int deferEnv = [] { const char *e = std::getenv("TS2_GS_HWSPEC_DEFER"); return e && *e ? std::atoi(e) : -1; }();
        if (m_shTotal && m_shDone >= m_shTotal && m_hwSpecPending == 0) m_shTotal = 0;
        if (!m_hwSpecDefer && deferEnv != 0 && neu && m_shTotal == 0 && luecke > 50.0)
        {
            m_hwSpecDefer = true;
            std::fprintf(stderr, "[ts2gs] a shader compile held up a frame (%.0f ms): new variants are remembered and built at the next start\n", luecke);
            if (textFn()) textFn()(11, "New graphics shaders are saved and get prepared at the next start.");
        }
        if (deferEnv == 1) m_hwSpecDefer = true;
    }
    // the program for this draw: the ready variant, else the generic one (a missing variant is queued for the compiler thread)
    const HwProg &hwProgFor(uint64_t key)
    {
        if (!m_hwSpecC || m_hwSpecC->broken()) return m_hwGen;
        auto it = m_hwSpec.find(key);
        if (it == m_hwSpec.end())
        {
            if (m_hwSpecPending >= 600u || m_hwSpec.size() >= 1024u) { ++hwSpecGeneric; return m_hwGen; }
            m_hwSpec.emplace(key, HwProg{}); ++hwSpecGeneric;
            if (!m_hwSpecFile.empty()) if (std::FILE *kf = std::fopen(m_hwSpecFile.c_str(), "a")) { std::fprintf(kf, "%016llx\n", (unsigned long long)key); std::fclose(kf); }
            if (!m_hwSpecDefer) { ++m_hwSpecPending; m_hwSpecC->push(key, m_hwVsSrc, m_hwFsHead + hwSpecDefs(key) + m_hwFsBody); }
            return m_hwGen;
        }
        if (it->second.ready) { ++hwSpecDraws; return it->second; }
        ++hwSpecGeneric; return m_hwGen;
    }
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
            glCreateTextures(MS, 1, &r.col); glTextureStorage2DMultisample(r.col, GLsizei(hwMs), 0x881A, GLsizei(z.W * N), GLsizei(z.H * N), 1);
        }
        else
        {
            glCreateTextures(TEX2D, 1, &r.col); glTextureStorage2D(r.col, 1, 0x881A /* RGBA16F */, GLsizei(z.W * N), GLsizei(z.H * N));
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
    uint64_t hwDirectReads = 0, hwDirectMiss = 0, hwOpResolveAll = 0, hwOpResolveHit = 0;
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
                hwSyncRun(o, 0u, uint32_t(o.dx0), uint32_t(o.dy0), uint32_t(o.dx1 - o.dx0 + 1), uint32_t(o.dy1 - o.dy0 + 1), o.dz, true, true);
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
            glBindImageTexture(0, r.col, 0, 0, 0, 0x88B8, 0x881A); glBindImageTexture(1, r.zc, 0, 0, 0, 0x88B8, 0x822E);
            uint32_t P[16] = {3u, psm, fbpBlock, fbw, ox, oy, w, h, N};
            run(hwSync, P, (w * h + 63u) / 64u, 1, 1);
            glMemoryBarrier(0xFFFFFFFFu);
            return;
        }
        bindMine();
        glBindImageTexture(0, r.col, 0, 0, 0, 0x88B8 /* READ_ONLY */, 0x881A);
        glBindImageTexture(1, r.zc, 0, 0, 0, 0x88B8, 0x822E);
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
            glCreateTextures(MS, 1, &z.zc); glTextureStorage2DMultisample(z.zc, GLsizei(hwMs), 0x822E, GLsizei(W * N), GLsizei(H * N), 1);
            glCreateTextures(MS, 1, &z.dep); glTextureStorage2DMultisample(z.dep, GLsizei(hwMs), 0x8CAC, GLsizei(W * N), GLsizei(H * N), 1);
        }
        else
        {
            glCreateTextures(0x0DE1, 1, &z.zc); glTextureStorage2D(z.zc, 1, 0x822E /* R32F */, GLsizei(W * N), GLsizei(H * N));
            glCreateTextures(0x0DE1, 1, &z.dep); glTextureStorage2D(z.dep, 1, 0x8CAC /* DEPTH_COMPONENT32F */, GLsizei(W * N), GLsizei(H * N));
        }
        m_hwZs.push_back(z);
        return m_hwZs.back();
    }
    void hwSyncRun(HwRt &r, uint32_t dir, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, bool dep, bool col = true, bool s0 = false)
    {
        if (!w || !h) return;
        static const bool noSync = [] { const char *e = std::getenv("TS2_GS_HWABLSYNC"); return e && *e == '1'; }();
        if (noSync) return;   // research: wrong picture, measures what the sync costs
        glBindImageTexture(0, r.col, 0, 0, 0, 0x88BA /* READ_WRITE */, 0x881A);
        glBindImageTexture(1, r.zc, 0, 0, 0, 0x88BA, 0x822E);
        if (!hwZcopyOn()) glBindTextureUnit(5, r.dep);   // the resolve reads depth from the depth buffer
        uint32_t P[16] = {dir, r.psm, r.fbp << 5, r.fbw, x0, y0, w, h, std::max<uint32_t>(hires, 1u), r.zpsm, r.zbp << 5, dep ? 1u : 0u, col ? 1u : 0u, r.zpsm == 0x31u ? 1u : 0u, s0 ? 1u : 0u};
        run(hwSync, P, (w * h + 63u) / 64u, 1, 1);
        glMemoryBarrier(0xFFFFFFFFu);
        if (dir == 0u) ++hwResolves; else ++hwUploads;
    }
    void hwResolveOne(HwRt &r)
    {
        if (!r.dirty) return;
        r.dirty = false;
        bindMine();
        hwSyncRun(r, 0u, uint32_t(r.dx0), uint32_t(r.dy0), uint32_t(r.dx1 - r.dx0 + 1), uint32_t(r.dy1 - r.dy0 + 1), r.dz);
        r.dz = false;
    }
    void hwResolvePending(const HwRt *keep)
    {
        if (!hwRtOn) return;
        for (HwRt &r : m_hwRts) if (r.dirty && &r != keep) hwResolveOne(r);
    }
    static bool hwFbFetchOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWFBFETCH"); return !(e && *e == '0'); }() && glTextureBarrier; return on; }
    static bool hwRtTexOn() { static const bool on = [] { const char *e = std::getenv("TS2_GS_HWRTTEX"); return !(e && *e == '0'); }(); return on; }
    // the colour target a texture can be read from directly (fresh: GS memory has nothing newer there), or null
    HwRt *hwRtTexFind(const HwGl &g, const HwRt *drawing)
    {
        if (g.rtTbp == ~0u) return nullptr;
        for (HwRt &o : m_hwRts)
        {
            if (&o == drawing || (o.fbp << 5) != g.rtTbp || o.fbw != g.rtTbw || o.psm > 1u || o.gen == 0 || g.rtTw > o.W || g.rtTh > o.H) continue;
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
        bindMine();
        upload(2, m_prims); upload(3, m_states);
        glMemoryBarrier(0xFFFFFFFFu);
        glBindFramebuffer(0x8D40, rt.fbo); glViewport(0, 0, GLsizei(W * N), GLsizei(H * N)); glBindVertexArray(hwVao);
        if (stale)
        {
            glBindFramebuffer(0x8D40, 0);
            if (sharedZ) hwSyncRun(rt, 1u, 0u, 0u, W, H, zStale, colStale); else hwSyncRun(rt, 1u, 0u, 0u, W, H, zUsed);
            glBindFramebuffer(0x8D40, rt.fbo);
        }
        if (stale && (!sharedZ || zStale))
        {
            glUseProgram(hwZfill);
            glBindImageTexture(1, rt.zc, 0, 0, 0, 0x88B8 /* READ_ONLY */, 0x822E);
            glEnable(0x0B71 /* DEPTH_TEST */); glDepthFunc(0x0207 /* ALWAYS */); glDepthMask(1);
            glColorMaski(0, 0, 0, 0, 0); glColorMaski(1, 0, 0, 0, 0); glDisablei(0x0BE2, 0); glDisablei(0x0BE2, 1);
            { const bool tq = tqBegin(6); glDrawArrays(4 /* TRIANGLES */, 0, 3); if (tq) glEndQuery(GL_TIME_ELAPSED); }
        }
        glUseProgram(hwDraw);
        const HwProg *cur = &m_hwGen;   // 19 Dec 2026: the program in use (generic or a specialised variant, hwProgFor)
        hwSpecCollect();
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
                static const bool splitFix = [] { const char *e = std::getenv("TS2_GS_HWSPLITFIX"); return e && *e == '1'; }();   // j4947/j4949: did not remove the garbage, sync time 5.9 -> 14.1 s at 4x: off
                if (splitFix && rt.dirty)
                {
                    const uint32_t *pr0 = &m_prims[size_t(i) * PS];
                    const bool known = rb && rb[2] >= 0;
                    const int bxs[2][4] = {{known ? rb[0] : 0, known ? rb[1] : 0, known ? rb[2] : int(W) - 1, known ? rb[3] : int(H) - 1}, {int(pr0[2]), int(pr0[3]), int(pr0[4]), int(pr0[5])}};
                    for (const auto &q : bxs)
                    {
                        const int x0 = std::max({rt.dx0, q[0], 0}), y0 = std::max({rt.dy0, q[1], 0}), x1 = std::min({rt.dx1, q[2], int(W) - 1}), y1 = std::min({rt.dy1, q[3], int(H) - 1});
                        if (x1 >= x0 && y1 >= y0) { hwSyncRun(rt, 0u, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), rt.dz); ++culPendingFix; }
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
                        if (x1 >= x0 && y1 >= y0) hwSyncRun(rt, 0u, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), zUsed);
                    }
                }
                else if (px1 >= 0)
                {   // only what the hardware drew since the last write-back (j4831: the whole union each time cost 6x more than it saved)
                    ++culBoxUnknown;
                    const int x0 = std::max(px0, 0), y0 = std::max(py0, 0), x1 = std::min(px1, int(W) - 1), y1 = std::min(py1, int(H) - 1);
                    if (x1 >= x0 && y1 >= y0) hwSyncRun(rt, 0u, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), zUsed);
                    px0 = py0 = 1 << 30; px1 = py1 = -1;
                }
                computeOnePrim(i);
                const uint32_t *r = &m_prims[size_t(i) * PS];
                const int x0 = std::max(int(r[2]), 0), y0 = std::max(int(r[3]), 0), x1 = std::min(int(r[4]), int(W) - 1), y1 = std::min(int(r[5]), int(H) - 1);
                glBindVertexArray(hwVao);
                if (x1 >= x0 && y1 >= y0)
                {
                    hwSyncRun(rt, 1u, uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0 + 1), uint32_t(y1 - y0 + 1), zUsed);
                    glBindFramebuffer(0x8D40, rt.fbo); glViewport(0, 0, GLsizei(W * N), GLsizei(H * N));
                    glEnable(0x0C11 /* SCISSOR_TEST */); glScissor(GLint(x0 * N), GLint(y0 * N), GLsizei((x1 - x0 + 1) * N), GLsizei((y1 - y0 + 1) * N));
                    glUseProgram(hwZfill); glBindImageTexture(1, rt.zc, 0, 0, 0, 0x88B8, 0x822E);
                    glEnable(0x0B71); glDepthFunc(0x0207); glDepthMask(1); glColorMaski(0, 0, 0, 0, 0); glColorMaski(1, 0, 0, 0, 0); glDisablei(0x0BE2, 0);
                    { const bool tq = tqBegin(6); glDrawArrays(4, 0, 3); if (tq) glEndQuery(GL_TIME_ELAPSED); }
                    glDisable(0x0C11);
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
            {
                uint32_t kinds = 0; for (uint32_t k = i; k < j; ++k) kinds |= 1u << (m_prims[size_t(k) * PS] & 3u);
                const HwProg &P = hwProgFor(hwSpecKey(swp, kinds, texOn, rtSrc != nullptr, g.fbRead));
                if (&P != cur) { cur = &P; glUseProgram(P.pr); glUniform2f(P.target, float(W), float(H)); glUniform1f(P.scale, float(N)); glUniform1f(P.zs, zsVal); }
            }
            if (cur->tex >= 0) glUniform1ui(cur->tex, texOn ? 1u : 0u);
            if (g.blend == 0u) glDisablei(0x0BE2, 0);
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
            if (g.fbRead)
            {   // strips that read their own pixel: one by one, each behind a texture barrier (it sees what the strips before it wrote)
                glBindTextureUnit(2, rt.col);
                // 20 Dec 2026 (RTX 3070 player: sniper scope 60 -> 11 fps; ~30000 strips each with its own barrier and draw): strips
                // whose boxes do not overlap any strip since the last barrier read only pixels nobody wrote in between, so they go
                // in one draw (ARB_texture_barrier: one read and one write per texel is fine); a barrier only where boxes overlap.
                // Nvidia drivers drain the GPU on every barrier. TS2_GS_STRIPBATCH=0 = one by one as before.
                static const bool stripBatch = [] { const char *e = std::getenv("TS2_GS_STRIPBATCH"); return !(e && *e == '0'); }();
                // 20 Dec 2026 (RTX 3070 player, scope 60 -> 11 fps at ~27 strips per frame = ~2.5 ms per strip): a texture barrier on
                // a colour target the GPU keeps compressed makes the Nvidia driver decompress the WHOLE target (3x: 1920x1344
                // RGBA16F) every time, whatever the strip's size. Instead each strip's own box is copied into a scratch texture and
                // the strip samples that copy: no feedback loop, no barrier, only the strip's pixels move. Default on for Nvidia only
                // (every other driver keeps the barrier path, j5083: Mesa 62 -> 52 fps with the copy). TS2_GS_FBCOPY=1 forces it on, =0 off.
                static const bool fbCopy = [] { const char *e = std::getenv("TS2_GS_FBCOPY"); if (e && *e) return *e != '0';
                                                const char *ven = reinterpret_cast<const char *>(glGetString(0x1F00 /* GL_VENDOR */)); return ven && std::strstr(ven, "NVIDIA") != nullptr; }();
                if (fbCopy && glCopyImageSubData)
                {
                    const GLsizei tw = GLsizei(W * N), th = GLsizei(H * N);
                    if (!m_fbCopyTex || m_fbCopyW != tw || m_fbCopyH != th)
                    {
                        if (m_fbCopyTex) glDeleteTextures(1, &m_fbCopyTex);
                        glCreateTextures(0x0DE1, 1, &m_fbCopyTex); glTextureStorage2D(m_fbCopyTex, 1, 0x881A /* RGBA16F */, tw, th);
                        m_fbCopyW = tw; m_fbCopyH = th;
                    }
                    glBindTextureUnit(2, m_fbCopyTex);
                    m_stripBox.clear(); uint32_t run0 = i;
                    auto copyBox = [&](int x0, int y0, int x1, int y1)
                    {
                        x0 = std::max(x0, 0); y0 = std::max(y0, 0); x1 = std::min(x1, int(W) - 1); y1 = std::min(y1, int(H) - 1);
                        if (x1 < x0 || y1 < y0) return;
                        glCopyImageSubData(rt.col, 0x0DE1, 0, GLint(x0 * N), GLint(y0 * N), 0, m_fbCopyTex, 0x0DE1, 0, GLint(x0 * N), GLint(y0 * N), 0,
                                           GLsizei((x1 - x0 + 1) * N), GLsizei((y1 - y0 + 1) * N), 1);
                    };
                    for (uint32_t k = i; k < j; ++k)
                    {
                        const uint32_t *r = &m_prims[size_t(k) * PS];
                        const int x0 = int(r[2]), y0 = int(r[3]), x1 = int(r[4]), y1 = int(r[5]);
                        bool hit = false;
                        for (const auto &bx : m_stripBox) if (x0 <= bx[2] && bx[0] <= x1 && y0 <= bx[3] && bx[1] <= y1) { hit = true; break; }
                        if (hit)
                        {   // everything collected so far: copy its boxes, then one draw
                            for (const auto &bx : m_stripBox) copyBox(bx[0], bx[1], bx[2], bx[3]);
                            glDrawArrays(4, GLint((run0 - i) * 6u), GLsizei((k - run0) * 6u)); ++hwFbFetchDraws;
                            m_stripBox.clear(); run0 = k;
                        }
                        m_stripBox.push_back({x0, y0, x1, y1});
                    }
                    for (const auto &bx : m_stripBox) copyBox(bx[0], bx[1], bx[2], bx[3]);
                    glDrawArrays(4, GLint((run0 - i) * 6u), GLsizei((j - run0) * 6u)); ++hwFbFetchDraws;
                    ++hwFbCopyRuns;
                }
                else if (!stripBatch)
                    for (uint32_t k = i; k < j; ++k) { glTextureBarrier(); glDrawArrays(4, GLint((k - i) * 6u), 6); ++hwFbFetchDraws; }
                else
                {
                    m_stripBox.clear(); uint32_t run0 = i;
                    glTextureBarrier();
                    for (uint32_t k = i; k < j; ++k)
                    {
                        const uint32_t *r = &m_prims[size_t(k) * PS];
                        const int x0 = int(r[2]), y0 = int(r[3]), x1 = int(r[4]), y1 = int(r[5]);
                        bool hit = false;
                        for (const auto &b : m_stripBox) if (x0 <= b[2] && b[0] <= x1 && y0 <= b[3] && b[1] <= y1) { hit = true; break; }
                        if (hit)
                        {
                            glDrawArrays(4, GLint((run0 - i) * 6u), GLsizei((k - run0) * 6u)); ++hwFbFetchDraws;
                            glTextureBarrier(); m_stripBox.clear(); run0 = k;
                        }
                        m_stripBox.push_back({x0, y0, x1, y1});
                    }
                    glDrawArrays(4, GLint((run0 - i) * 6u), GLsizei((j - run0) * 6u)); ++hwFbFetchDraws;
                }
                if (!(fbCopy && glCopyImageSubData)) glTextureBarrier();
                if (cur->fb >= 0) glUniform1ui(cur->fb, 0u);
                for (uint32_t k = i; k < j; ++k) { const uint32_t *r = &m_prims[size_t(k) * PS]; bx0 = std::min(bx0, int(r[2])); by0 = std::min(by0, int(r[3])); bx1 = std::max(bx1, int(r[4])); by1 = std::max(by1, int(r[5]));
                                                   px0 = std::min(px0, int(r[2])); py0 = std::min(py0, int(r[3])); px1 = std::max(px1, int(r[4])); py1 = std::max(py1, int(r[5])); }
                i = j; continue;
            }
            const bool tq = timing; if (tq) { if (qUsed == queries.size()) { queries.resize(queries.size() + 256); qFeedback.resize(queries.size()); glGenQueries(256, queries.data() + qUsed); } qFeedback[qUsed] = 4; glBeginQuery(GL_TIME_ELAPSED, queries[qUsed++]); }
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
            const bool nf = touchesPass(src, true) || touchesPass(dst, false);
            m_opR[0] = &src; m_opR[1] = &dst; op(p, m_total, nf); p[0] = 2u; m_opR[0] = &src; m_opR[1] = &dst; op(p, m_total, false); markWritten(dst);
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
        m_opR[0] = &dsrc; op(p, words, false);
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
        m_opR[0] = &dsrc; op(p, words, false);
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
        if (bytes) glCopyNamedBufferSubData(bufs[src], r.buf, 0, 0, GLsizeiptr(bytes));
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
        glGetNamedBufferSubData(bufs[src], 0, GLsizeiptr(bytes), px.data());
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
    void gpuScopeBalken(int src, uint32_t w, uint32_t h)
    {
        if (vk || !::g_ps2xFovGezoomt.load(std::memory_order_relaxed) || w < 64u || h == 0u) return;
        const long long jetzt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (jetzt - ::g_ps2xScopeRingMs.load(std::memory_order_relaxed) > 100) return;
        const int x0 = ::g_ps2xScopeRingX0.load(std::memory_order_relaxed), x1 = ::g_ps2xScopeRingX1.load(std::memory_order_relaxed);
        if (x0 < 8 || x1 > 632 || x1 - x0 < 200) return;
        if (!m_balkenTried)
        {
            m_balkenTried = true;
            const char *src2 = "#version 450\nlayout(local_size_x = 64) in;\nlayout(std430, binding = 18) buffer B { uint px[]; };\n"
                               "layout(location = 0) uniform uint W; layout(location = 1) uniform uint H; layout(location = 2) uniform uint C0; layout(location = 3) uniform uint C1;\n"
                               "void main() { const uint x = gl_GlobalInvocationID.x, y = gl_GlobalInvocationID.y; if (x >= W || y >= H) return; if (x < C0 || x >= C1) px[y * W + x] &= 0xFF000000u; }\n";
            const GLuint sh = glCreateShader(GL_COMPUTE_SHADER); glShaderSource(sh, 1, &src2, nullptr); glCompileShader(sh);
            GLint ok = 0; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
            if (ok) { m_balkenProg = glCreateProgram(); glAttachShader(m_balkenProg, sh); glLinkProgram(m_balkenProg); glGetProgramiv(m_balkenProg, GL_LINK_STATUS, &ok); if (!ok) m_balkenProg = 0; }
            std::fprintf(stderr, "[ts2gs] scope side bars (zero copy): %s\n", m_balkenProg ? "ready" : "compile failed, off");
        }
        if (!m_balkenProg) return;
        // the 2D coordinates are centred on 320 with one unit = 1/512 of the shown width (TS2 draws a 512 wide frame; measured
        // j5112: the ring edges 152/488 lay at 110/530 of 640 on screen)
        auto spalte = [&](int x, bool hoch) { const double f = 0.5 + (double(x) - 320.0 + (hoch ? -1.5 : 1.5)) / 512.0;  /* 1.5 units inside: the sprite edge left a faint seam */ const double c = std::clamp(f, 0.0, 1.0) * double(w); return uint32_t(hoch ? std::ceil(c) : std::floor(c)); };
        const uint32_t c0 = spalte(x0, false), c1 = std::min<uint32_t>(w, spalte(x1, true));
        bBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 18, bufs[src]);
        glUseProgram(m_balkenProg); glUniform1ui(0, w); glUniform1ui(1, h); glUniform1ui(2, c0); glUniform1ui(3, c1);
        glDispatchCompute((w + 63u) / 64u, h, 1);
        bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    }
    int sharedStart(uint32_t psm, uint32_t fbpBlock, uint32_t fbw, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h, uint32_t &ow, uint32_t &oh)
    {
        TCat tcat_(this, 12);
        radarFrameEnd();
        int src = 7;
        presentEncode(psm, fbpBlock, fbw, ox, oy, w, h, true, ow, oh, src);
        const size_t bytes = size_t(ow) * oh * 4u;
        if (!sharedReady(bytes)) return -1;
        const int k = int(m_shNext); m_shNext = (m_shNext + 1u) % 3u;
        gpuScopeBalken(src, ow, oh);
        SharedSlot &sl = m_sh[k];
        if (sl.fence) { glClientWaitSync(sl.fence, 0x1u, 1000000000ull); glDeleteSync(sl.fence); sl.fence = nullptr; }
        bBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        glCopyNamedBufferSubData(bufs[src], sl.buf, 0, 0, GLsizeiptr(bytes));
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
        SharedSlot &sl = m_sh[k];
        if (!sl.fence) return false;
        const GLenum st = glClientWaitSync(sl.fence, wait ? 0x1u : 0u, wait ? 1000000000ull : 0ull);
        if (st != 0x911A && st != 0x911C) return false;
        glDeleteSync(sl.fence); sl.fence = nullptr;
        w = sl.w; h = sl.h;
        return true;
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
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
            q[0] = 1u;
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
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
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
            q[0] = 1u;
            run(fsr, q, (W + 7u) / 8u, (H + 7u) / 8u, 1);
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
        o.flush(); o.hwResolvePending(nullptr); flush(); hwResolvePending(nullptr);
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
        m_dtc.clear(); m_dtcUsed = 0; ++m_dtcEpoch;   // generations of the copied memory are not this renderer's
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
    bool dtcAn() const { static const bool e1 = [] { const char *e = std::getenv("TS2_GS_DTC1"); return e && e[0] == '1'; }(); return m_dtcOn && (ssk > 1u || e1 || dtcPass()); }
    static bool dtcPass() { static const bool e = [] { const char *v = std::getenv("TS2_GS_DTCPASS"); return v && v[0] == '1'; }(); return e; }
    bool shadowOn() const { return replOn() || dtcAn(); }
    // the texel data of the CPU copy is only needed for texture packs (content hashes); the decoded copies need pages only.
    // TS2_GS_SHADOWDATA=1 = always keep the full CPU copy (old way)
    bool shadowData() const { static const bool all = [] { const char *e = std::getenv("TS2_GS_SHADOWDATA"); return e && *e == '1'; }(); return replOn() || (all && dtcAn()); }
    bool m_dtcOn = true;
    // ---- decoded textures: the display samples (sub-pixels) read a plain RGBA copy of static textures instead of
    // un-swizzling GS memory and looking up the palette for every texel; sample 0 keeps the exact path ----
    struct DtcKey { uint32_t tbp, tbw, psm, w, h, cpsm, csm, csa, texa; uint64_t clut; bool operator==(const DtcKey &o) const { return std::memcmp(this, &o, sizeof o) == 0; } };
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
                                  const int v = einstellung("texturqualitaet", "texture_quality"); return std::clamp(v < 0 ? 2 : v, 0, 2); }();   // missing (e.g. file rewritten by the game menu): ultra, it costs nothing per frame
        static bool gemeldet = false; if (!gemeldet) { gemeldet = true; std::fprintf(stderr, "[ts2gs] texture quality: %s\n", q == 2 ? "ultra (4x)" : q == 1 ? "high (2x)" : "original"); }
        return hires > 1u ? uint32_t(q) : 0u;
    }
    std::unordered_map<DtcKey, DtcVal, DtcKeyH> m_dtc;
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
        static uint64_t n = 0; if ((++n % 50000u) != 0u) return;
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
        DtcKey k{t.tbp0, tbw, psm, W, H, pal ? uint32_t(t.cpsm) : 0u, pal ? uint32_t(t.csm) : 0u, pal ? uint32_t(t.csa) : 0u, s[28],
                 pal ? clutHash(psm, t.cpsm, t.csm, t.csa, s[28]) : 0ull};
        auto it = m_dtc.find(k);
        uint32_t off;
        uint32_t hiOff = 0u, nLev = 0u;
        const uint32_t lf = texUpLog2(), F = 1u << lf, mw = mipWort();
        const bool hiCopy = lf != 0u || mw != 0u;   // mipmaps need the chain behind a level-0 copy (F = 1 when no upscale)
        if (it != m_dtc.end() && it->second.gen == gen) { off = it->second.off; hiOff = it->second.hi; nLev = it->second.mips; ++dtcHits; }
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
                m_dtc.clear(); m_dtcUsed = 0; ++m_dtcEpoch;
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
                const uint32_t n = W * H;
                if (m_dtcUsed + n > m_dtcWords) break;   // full: level 0 only this time
                off = m_dtcUsed; m_dtcUsed += n;
                uint32_t p[16] = {11u, k0.psm, tbp, tbw, W, H, k0.cpsm, k0.csm, k0.csa, m_clutSlot, s[28], off};
                m_opR[0] = &r; op(p, n, false);
                m_dtc[k] = DtcVal{gen, off, 0u, 0u};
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
    uint8_t m_curHw = 0, m_cacheHw = 0; std::vector<uint8_t> m_primHw; uint64_t m_hwPass[2] = {0, 0}, m_hwPrim[2] = {0, 0}, m_hwWhyN[HW_N] = {}, m_culWhy[HW_N] = {};
    int32_t m_curRb[4] = {-1, -1, -1, -1}; std::vector<int32_t> m_primRb, m_hwCulRb; uint64_t culBoxKnown = 0, culBoxUnknown = 0;   // 17 Dec: texel box a self-reading primitive reads (frame pixels), -1 = unknown
    // 17 Dec 2026 (step 3): every GS blend (A-B)*C+D that fixed-function blending can express. Cs*fs + Cd*fd with
    // fs/fd = [D==X] + ([A==X]-[B==X])*C; factors ZERO, ONE, C, 1-C; a negative one via (reverse) subtract.
    // Packed: bit 31 set, bits 0-1 src factor, 4-5 dst factor, 8-9 equation (0 add, 1 src-dst, 2 dst-src), 12-13 C (As, Ad, FIX).
    static uint32_t hwBlendMap(uint32_t A, uint32_t B, uint32_t C, uint32_t D, uint32_t fpsm)
    {
        if (C == 1u && fpsm != 0u) return 0u;   // Ad of a 24-bit frame: no alpha stored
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
        if (date) return HW_DATE;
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
        if (m_cacheValid && std::memcmp(&st, &m_cacheState, sizeof st) == 0 && !m_cacheSelf && !m_cacheOne)   // 1:1 redraws: every primitive checks its own coordinates
        {
            rec[1] = m_cacheSi;
            ++cachePrims;
            m_curHw = m_cacheHw;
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
            const bool region = (c.clamp & 3u) >= 2u || ((c.clamp >> 2) & 3u) >= 2u;
            const uint32_t tx = region ? 1023u : uint32_t(std::max<int>(1, st.textureWidth) - 1);
            const uint32_t ty = region ? 1023u : uint32_t(std::max<int>(1, st.textureHeight) - 1);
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
        lastWasFeedback = self;
        // 17 Dec evening: the texel box a self-reading primitive can read, in frame pixels (texture = the frame itself, fst
        // coordinates, +-1 texel for filtering). Split passes then write back only this box and the drawn box, not all of it.
        if (self && st.prim.fst && (rec[0] == 0u || rec[0] == 1u) && uint32_t(c.tex0.tbp0) == (uint32_t(c.frame.fbp) << 5) &&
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
            if (ok) { m_curRb[0] = std::max(b[0], 0); m_curRb[1] = std::max(b[1], 0); m_curRb[2] = b[2]; m_curRb[3] = b[3]; }
        }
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
                uint32_t bl = 0u; if (st.prim.abe) { bl = C == 3u ? 0u : hwBlendMap(A, B, C, D, uint32_t(c.frame.psm)); if (!bl) bl = 9u; }
                const uint32_t zte = uint32_t((c.test >> 16) & 1u), ztst = uint32_t((c.test >> 17) & 3u);
                m_hwGl.push_back({uint32_t(c.frame.fbp), uint32_t(std::max<uint32_t>(c.frame.fbw, 1u)), uint32_t(c.frame.psm), uint32_t(c.zbuf.zbp), uint32_t(c.zbuf.psm), bl, float(uint32_t((c.alpha >> 32) & 0xFFu)) / 128.0f,
                                  zte ? ztst : 1u, !c.zbuf.zmask, zte && ztst >= 2u, uint32_t(c.frame.fbmsk) == 0xFF000000u, uint32_t(std::min<int>(int(c.scissor.y1), 2047)),
                                  (c.test & 1u) ? uint32_t((c.test >> 12) & 3u) : 0u,
                                  [&] { const uint32_t fm = uint32_t(c.frame.fbmsk); uint32_t cm = 0u; for (int i = 0; i < 4; ++i) if (((fm >> (8 * i)) & 0xFFu) != 0xFFu) cm |= 1u << i; return cm; }()});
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
        std::memcpy(&m_cacheState, &st, sizeof st); m_cacheSi = si; m_cacheSelf = self; m_cacheOne = one; m_cacheValid = true;
        m_curHw = m_cacheHw = (hwPassOn() || hwRtOn) ? hwClass(st, rec[0]) : 0u;
        // 18 Dec 2026 night (Steam Deck: split passes, i.e. TS2's screen-effect strips that read their own pixel, cost a write-back
        // before and an upload after every one of them on the compute path; 5.4 s of sync at 4x): such a strip reads exactly the
        // pixel it writes, so the hardware path draws it itself and reads the colour target as its texture behind a texture
        // barrier (what PCSX2's hardware renderer does for "texture is the frame"). TS2_GS_HWFBFETCH=0 = compute path as before.
        if (m_curHw == HW_FEEDBACK && one && hwFbFetchOn() && !hwMs && !(c.test & 1u && ((c.test >> 12) & 3u)) && si < m_hwGl.size())
        { m_curHw = m_cacheHw = 0u; m_hwGl[si].fbRead = true; ++hwFbFetchPrims; }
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
