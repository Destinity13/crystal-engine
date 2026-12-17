// TS2 in-process CPU sampler (16 Dec 2026, CPU load study; perf/ptrace are not available on the dev machine).
// TS2_PROF=<name>[,<name>...]: every thread that calls ts2ProfThread(name) with a listed name gets a timer on its own
// CPU clock (CLOCK_THREAD_CPUTIME_ID, every TS2_PROF_US microseconds of CPU, default 500). The signal handler stores
// the interrupted instruction address; at exit the samples are written to /tmp/ts2prof_<name>.txt as
// "<count> <module> <offset> <symbol>" (symbol from dladdr when exported, else resolve the offset with addr2line).
#pragma once
#if defined(__linux__)
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <map>
#include <string>
#include <ucontext.h>
#include <unistd.h>
#include <pthread.h>
#include <thread>
#include <chrono>
#include <sys/syscall.h>

namespace ts2prof
{
struct Ring
{
    char name[32] = {};
    static constexpr size_t N = 1u << 20;
    uintptr_t *pc = nullptr;
    std::atomic<size_t> n{0};
};
inline Ring g_rings[8];
inline std::atomic<int> g_used{0};
inline thread_local Ring *t_ring = nullptr;

inline void onSig(int, siginfo_t *, void *uc)
{
    Ring *r = t_ring;
    if (!r || !r->pc) return;
    const size_t i = r->n.fetch_add(1, std::memory_order_relaxed);
    if (i < Ring::N) r->pc[i] = uintptr_t(static_cast<ucontext_t *>(uc)->uc_mcontext.gregs[REG_RIP]);
}

inline void dump(long tag = 0)
{
    { struct sigaction cur {}; sigaction(SIGPROF, nullptr, &cur); std::fprintf(stderr, "[ts2prof] dump %ld: handler %s\n", tag, cur.sa_sigaction == onSig ? "ours" : "REPLACED"); }
    for (int k = 0; k < g_used.load(); ++k)
    {
        Ring &r = g_rings[k];
        const size_t n = std::min(r.n.load(), Ring::N);
        std::map<uintptr_t, size_t> hits;
        for (size_t i = 0; i < n; ++i) ++hits[r.pc[i]];
        std::map<std::string, size_t> byKey;
        for (auto &h : hits)
        {
            Dl_info di{}; char key[600];
            if (dladdr(reinterpret_cast<void *>(h.first), &di) && di.dli_fname)
                std::snprintf(key, sizeof key, "%s %lx %s", di.dli_fname, (unsigned long)(h.first - uintptr_t(di.dli_fbase)), di.dli_sname ? di.dli_sname : "?");
            else std::snprintf(key, sizeof key, "? %lx ?", (unsigned long)h.first);
            byKey[key] += h.second;
        }
        char fn[128]; std::snprintf(fn, sizeof fn, "/tmp/ts2prof_%s_%d_%ld.txt", r.name, k, tag);
        if (FILE *f = std::fopen(fn, "w"))
        {
            std::fprintf(f, "# samples %zu\n", n);
            for (auto &e : byKey) std::fprintf(f, "%zu %s\n", e.second, e.first.c_str());
            std::fclose(f);
        }
    }
}

inline void ts2ProfThread(const char *name)
{
    const char *e = std::getenv("TS2_PROF");
    if (!e || !std::strstr(e, name)) return;
    const int k = g_used.fetch_add(1);
    if (k >= 8) return;
    Ring &r = g_rings[k];
    std::snprintf(r.name, sizeof r.name, "%s", name);
    r.pc = static_cast<uintptr_t *>(std::calloc(Ring::N, sizeof(uintptr_t)));
    t_ring = &r;
    { sigset_t m; sigemptyset(&m); sigaddset(&m, SIGPROF); pthread_sigmask(SIG_UNBLOCK, &m, nullptr); }
    static std::atomic<bool> once{false};
    if (!once.exchange(true))
    {
        struct sigaction sa {}; sa.sa_sigaction = onSig; sa.sa_flags = SA_SIGINFO | SA_RESTART; sigemptyset(&sa.sa_mask);
        sigaction(SIGPROF, &sa, nullptr);
        std::atexit([] { dump(0); });
        std::at_quick_exit([] { dump(0); });
        if (const char *ds = std::getenv("TS2_PROF_DUMP_S"))   // also dump after N seconds (the test harness may end with _exit)
        { long a = 0, b = 0; std::sscanf(ds, "%ld,%ld", &a, &b); std::thread([a, b] { std::this_thread::sleep_for(std::chrono::seconds(a)); dump(a); if (b > a) { std::this_thread::sleep_for(std::chrono::seconds(b - a)); dump(b); } std::fprintf(stderr, "[ts2prof] dumped\n"); }).detach(); }
    }
    sigevent sev{}; sev.sigev_notify = SIGEV_THREAD_ID; sev.sigev_signo = SIGPROF;
    sev._sigev_un._tid = pid_t(syscall(SYS_gettid));
    timer_t t;
    if (timer_create(CLOCK_THREAD_CPUTIME_ID, &sev, &t) != 0) return;
    const char *us = std::getenv("TS2_PROF_US"); const long v = us ? std::atol(us) : 500;
    itimerspec its{}; its.it_interval.tv_nsec = v * 1000; its.it_value.tv_nsec = v * 1000;
    timer_settime(t, 0, &its, nullptr);
    std::fprintf(stderr, "[ts2prof] sampling thread %s every %ld us of its CPU time\n", name, v);
}
} // namespace ts2prof
using ts2prof::ts2ProfThread;
#else
inline void ts2ProfThread(const char *) {}
#endif
