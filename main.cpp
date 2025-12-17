#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <thread>
#include <algorithm>
#include <ranges>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <unordered_map>
#include <unistd.h>
#include <sched.h>
#include <sys/mman.h>
#include <time.h>
#include <cerrno>
#include <x86intrin.h>

static  void pin_cpu(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        perror("sched_setaffinity");
        std::exit(1);
    }
}

static  bool set_realtime_priority(int priority = 50) {
    sched_param param{};
    param.sched_priority = priority;
    if (sched_setscheduler(0, SCHED_FIFO, &param) != 0) {
        return false;
    }
    sched_yield();
    return true;
}

static  void unpin_cpu(int online_cpus) {
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < online_cpus; ++i) {
        CPU_SET(i, &set);
    }
    sched_setaffinity(0, sizeof(set), &set);
}

static  void spin_pause() { _mm_pause(); }

static  uint64_t rdtscp() {
    unsigned aux;
    return __rdtscp(&aux);
}

static  void lfence() { _mm_lfence(); }

static bool has_invariant_tsc() {
    unsigned eax, ebx, ecx, edx;
    __asm__ volatile("cpuid"
        : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
        : "a"(0x80000007), "c"(0));
    return (edx & (1u << 8)) != 0;
}

static double estimate_tsc_ghz(int pin_to_cpu = 0) {
    pin_cpu(pin_to_cpu);
    constexpr int num_samples = 7;
    constexpr int sleep_us = 50000;
    double samples[num_samples];
    for (int s = 0; s < num_samples; ++s) {
        timespec t0{}, t1{};
        clock_gettime(CLOCK_MONOTONIC_RAW, &t0);
        lfence();
        uint64_t c0 = rdtscp();
        usleep(sleep_us);
        lfence();
        uint64_t c1 = rdtscp();
        clock_gettime(CLOCK_MONOTONIC_RAW, &t1);
        double dt = static_cast<double>(t1.tv_sec - t0.tv_sec) +
                    static_cast<double>(t1.tv_nsec - t0.tv_nsec) * 1e-9;
        if (dt <= 0.0) dt = static_cast<double>(sleep_us) / 1e6;
        samples[s] = static_cast<double>(c1 - c0) / dt / 1e9;
    }
    std::ranges::nth_element(samples, samples + num_samples / 2);
    return samples[num_samples / 2];
}

struct alignas(64) CacheLine {
    std::atomic<uint64_t> v;
    char pad[64 - sizeof(std::atomic<uint64_t>)];
};

static_assert(sizeof(CacheLine) == 64, "CacheLine must be exactly 64 bytes");

struct alignas(128) SenderSide {
    CacheLine line1;
    CacheLine line2;
};

struct alignas(128) ReceiverSide {
    CacheLine ts;
    CacheLine ack;
};

struct Shared {
    alignas(128) SenderSide sender;
    alignas(128) ReceiverSide receiver;
};

static_assert(sizeof(Shared) >= 256, "Shared must have proper padding");

struct SharedAlloc {
    Shared *ptr;
    void *raw_ptr;
    size_t size;
};

static SharedAlloc g_shared_alloc{nullptr, nullptr, 0};

static Shared *alloc_shared() {
    constexpr size_t alignment = 4096;
    const size_t alloc_size = sizeof(Shared) + alignment;
    void *raw = mmap(nullptr, alloc_size,
                     PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS,
                     -1, 0);
    if (raw == MAP_FAILED) {
        std::cerr << "ERROR: mmap failed: " << strerror(errno) << "\n";
        return nullptr;
    }
    auto aligned = reinterpret_cast<Shared *>(
        (reinterpret_cast<uintptr_t>(raw) + alignment - 1) & ~(alignment - 1));
    g_shared_alloc = {aligned, raw, alloc_size};
    return aligned;
}

static void free_shared() {
    if (g_shared_alloc.raw_ptr != nullptr) {
        munmap(g_shared_alloc.raw_ptr, g_shared_alloc.size);
        g_shared_alloc = {nullptr, nullptr, 0};
    }
}

static std::string read_string_file(const std::string &path) {
    std::ifstream f(path);
    if (!f) return "";
    std::string s;
    std::getline(f, s);
    return s;
}

static bool check_cpu_governor(const std::vector<int> &cpus) {
    bool all_performance = true;
    for (int cpu: cpus) {
        std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                           "/cpufreq/scaling_governor";
        std::string gov = read_string_file(path);
        if (!gov.empty() && gov != "performance") {
            if (all_performance) {
                std::cerr << "ERROR: CPU frequency governor is not 'performance':\n";
                all_performance = false;
            }
            std::cerr << "       cpu" << cpu << ": " << gov << "\n";
        }
    }
    if (!all_performance) {
        std::cerr << "       Fix: sudo cpupower frequency-set -g performance\n";
    }
    return all_performance;
}

static int read_int_file(const std::string &path) {
    std::ifstream f(path);
    if (!f) return -1;
    int x = -1;
    f >> x;
    return x;
}

struct CpuTopo {
    int cpu;
    int pkg;
    int core;
};

static std::vector<CpuTopo> read_topology(int online) {
    std::vector<CpuTopo> t;
    t.reserve(online);
    for (int c = 0; c < online; ++c) {
        std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(c) + "/topology/";
        int pkg = read_int_file(base + "physical_package_id");
        int core = read_int_file(base + "core_id");
        if (pkg >= 0 && core >= 0) t.push_back({c, pkg, core});
    }
    return t;
}

static std::vector<int> select_no_smt(const std::vector<CpuTopo> &topo) {
    std::unordered_map<uint64_t, int> seen;
    seen.reserve(topo.size() * 2);
    for (const auto &x: topo) {
        uint64_t key = (uint64_t(uint32_t(x.pkg)) << 32) | uint32_t(x.core);
        if (!seen.count(key) || seen[key] > x.cpu)
            seen[key] = x.cpu;
    }
    std::vector<int> cpus;
    cpus.reserve(seen.size());
    for (const auto &kv: seen) cpus.push_back(kv.second);
    std::ranges::sort(cpus);
    return cpus;
}

static void measure_oneway_A_to_B(int cpuA, int cpuB,
                                  bool two_lines,
                                  Shared &sh,
                                  int warmup,
                                  std::vector<int64_t> &out_cycles) {
    const int iters = static_cast<int>(out_cycles.size());
    std::atomic<bool> start{false};
    std::atomic<bool> ready{false};
    sh.sender.line1.v.store(0, std::memory_order_relaxed);
    sh.sender.line2.v.store(0, std::memory_order_relaxed);
    sh.receiver.ack.v.store(0, std::memory_order_relaxed);
    sh.receiver.ts.v.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    std::jthread thrB([&](std::stop_token stoken) {
        pin_cpu(cpuB);
        set_realtime_priority();
        ready.store(true, std::memory_order_release);
        while (!start.load(std::memory_order_acquire)) spin_pause();
        uint64_t last = 0;
        while (!stoken.stop_requested()) [[likely]] {
            uint64_t s1, s2;
            if (two_lines) {
                s1 = sh.sender.line1.v.load(std::memory_order_acquire);
                s2 = sh.sender.line2.v.load(std::memory_order_acquire);
                if (s1 != s2 || s1 == last) [[unlikely]] {
                    spin_pause();
                    continue;
                }
            } else {
                s1 = sh.sender.line1.v.load(std::memory_order_acquire);
                if (s1 == last) [[unlikely]] {
                    spin_pause();
                    continue;
                }
            }
            lfence();
            uint64_t t_recv_B = rdtscp();
            sh.receiver.ts.v.store(t_recv_B, std::memory_order_relaxed);
            sh.receiver.ack.v.store(s1, std::memory_order_release);
            last = s1;
        }
    });
    pin_cpu(cpuA);
    set_realtime_priority();
    while (!ready.load(std::memory_order_acquire)) spin_pause();
    start.store(true, std::memory_order_release);
    auto send = [&](uint64_t seq) -> int64_t {
        lfence();
        uint64_t t_send = rdtscp();
        sh.sender.line1.v.store(seq, std::memory_order_release);
        if (two_lines) {
            sh.sender.line2.v.store(seq, std::memory_order_release);
        }
        while (sh.receiver.ack.v.load(std::memory_order_acquire) != seq) spin_pause();
        uint64_t t_recv_B = sh.receiver.ts.v.load(std::memory_order_relaxed);
        return static_cast<int64_t>(t_recv_B) - static_cast<int64_t>(t_send);
    };
    for (int i = 0; i < warmup; ++i) {
        (void) send(static_cast<uint64_t>(i + 1));
    }
    for (int i = 0; i < iters; ++i) {
        out_cycles[i] = send(static_cast<uint64_t>(warmup + i + 1));
    }
    thrB.request_stop();
}

static void dump_matrix(const char *name,
                        const std::vector<int> &cpus,
                        const std::vector<std::vector<double> > &m) {
    const int n = (int) cpus.size();
    std::cout << "\n" << name << "\n";
    std::cout << "cpu";
    for (int j = 0; j < n; ++j) std::cout << "," << cpus[j];
    std::cout << "\n";
    std::cout << std::fixed << std::setprecision(2);
    for (int i = 0; i < n; ++i) {
        std::cout << cpus[i];
        for (int j = 0; j < n; ++j) {
            if (i == j) {
                std::cout << ",-";
                continue;
            }
            double v = m[i][j];
            if (v < 0) std::cout << ",-";
            else std::cout << "," << v;
        }
        std::cout << "\n";
    }
}

static void dump_selected_cpus(const std::vector<int> &cpus,
                               const std::vector<int> &cpu_to_pkg,
                               const std::vector<int> &cpu_to_core) {
    std::cout << "nosmt_cpu_map:";
    for (int c: cpus) {
        std::cout << " " << c << "(p" << cpu_to_pkg[c] << "c" << cpu_to_core[c] << ")";
    }
    std::cout << "\n";
}

int main(int argc, char **argv) {
    int warmup = 100000;
    int iters = 500000;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--warmup") && i + 1 < argc) warmup = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--iters") && i + 1 < argc) iters = std::atoi(argv[++i]);
    }
    if (!has_invariant_tsc()) {
        std::cerr << "ERROR: Invariant TSC not available; one-way measurement is unreliable.\n";
        std::cerr << "       Cross-core TSC synchronization requires invariant TSC.\n";
        return 1;
    }
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        std::cerr << "ERROR: mlockall failed: " << strerror(errno) << "\n";
        std::cerr << "       Run with sudo or set CAP_IPC_LOCK capability.\n";
        std::cerr << "       Page faults during measurement will corrupt results.\n";
        return 1;
    }
    if (!set_realtime_priority()) {
        std::cerr << "ERROR: Failed to set SCHED_FIFO priority.\n";
        std::cerr << "       Run with sudo or set CAP_SYS_NICE capability.\n";
        return 1;
    }
    const int online = (int) sysconf(_SC_NPROCESSORS_ONLN);
    const auto topo = read_topology(online);
    if (topo.empty()) {
        std::cerr << "ERROR: Could not read CPU topology from /sys/devices/system/cpu/\n";
        std::cerr << "       This may happen in containers without access to sysfs.\n";
        return 1;
    }
    const auto cpus = select_no_smt(topo);
    const int n = (int) cpus.size();
    if (n < 2) {
        std::cerr << "ERROR: Need at least 2 physical cores, found " << n << "\n";
        return 1;
    }
    std::vector<int> cpu_to_pkg(online, -1);
    std::vector<int> cpu_to_core(online, -1);
    for (const auto &x: topo) {
        cpu_to_pkg[x.cpu] = x.pkg;
        cpu_to_core[x.cpu] = x.core;
    }
    const double tsc_ghz = estimate_tsc_ghz();
    unpin_cpu(online);
    std::cout << "online=" << online
            << " nosmt=" << n
            << " tsc_ghz=" << std::fixed << std::setprecision(4) << tsc_ghz
            << " warmup=" << warmup
            << " iters=" << iters
            << "\n";
    dump_selected_cpus(cpus, cpu_to_pkg, cpu_to_core);
    if (!check_cpu_governor(cpus)) {
        return 1;
    }
    auto mat = [&](double init) {
        return std::vector<std::vector<double> >(n, std::vector<double>(n, init));
    };
    auto med1 = mat(-1), p901 = mat(-1), p951 = mat(-1);
    auto med2 = mat(-1), p902 = mat(-1), p952 = mat(-1);
    Shared *sh_ptr = alloc_shared();
    if (!sh_ptr) {
        return 1;
    }
    Shared &sh = *sh_ptr;
    std::vector<int64_t> cycles((size_t) iters);
    std::vector<double> ns((size_t) iters);
    for (int ai = 0; ai < n; ++ai) {
        for (int bi = 0; bi < n; ++bi) {
            if (ai == bi) continue;
            const int a = cpus[ai];
            const int b = cpus[bi];
            std::cerr << "measuring " << a << " -> " << b << "\n";
            for (int mode = 1; mode <= 2; ++mode) {
                const bool two = (mode == 2);
                measure_oneway_A_to_B(a, b, two, sh, warmup, cycles);
                for (int i = 0; i < iters; ++i) {
                    ns[i] = static_cast<double>(cycles[i]) / tsc_ghz;
                }
                std::ranges::sort(ns);
                auto percentile_idx = [&](double p) -> size_t {
                    return static_cast<size_t>((iters - 1) * p);
                };
                const double med = ns[percentile_idx(0.50)];
                const double p90 = ns[percentile_idx(0.90)];
                const double p95 = ns[percentile_idx(0.95)];
                if (!two) {
                    med1[ai][bi] = med;
                    p901[ai][bi] = p90;
                    p951[ai][bi] = p95;
                } else {
                    med2[ai][bi] = med;
                    p902[ai][bi] = p90;
                    p952[ai][bi] = p95;
                }
            }
        }
    }
    dump_matrix("1CL median ns", cpus, med1);
    dump_matrix("1CL p90 ns", cpus, p901);
    dump_matrix("1CL p95 ns", cpus, p951);
    dump_matrix("2CL median ns", cpus, med2);
    dump_matrix("2CL p90 ns", cpus, p902);
    dump_matrix("2CL p95 ns", cpus, p952);
    free_shared();
    return 0;
}
