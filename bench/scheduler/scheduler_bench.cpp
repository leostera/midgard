// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//
// Does an Engine's Isolate throughput scale with cores, and what limits it?
// Every point uses a fresh Engine, warms up, then measures a fixed window
// through the public C++ API, as a host such as midgard does. See README.md.
#include <libbeam/engine.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <list>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#pragma comment(lib, "advapi32.lib") // RegGetValueA, for the CPU's name
#define popen _popen
#define pclose _pclose
#else
#include <sys/resource.h>
#include <sys/utsname.h>
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

namespace {
using namespace libbeam;
using Clock = std::chrono::steady_clock;

// ---- Configuration (all of it is written into the results) ----------------
struct Config {
    std::vector<std::string> suites{"cpu", "echo", "timers", "ping"};
    std::vector<unsigned> workers{1, 2, 4, 8, 12};
    std::vector<unsigned> in_flight{1, 16, 64, 256};
    std::vector<unsigned> timer_isolates{100, 1000};
    std::vector<unsigned> ping_pairs{1, 2, 4, 8};
    unsigned cpu_isolates = 0;       // 0: twice the most workers, so there is always work to take
    unsigned echo_isolates = 64;
    unsigned timer_period_ms = 10;
    unsigned ping_rounds = 1000;     // round trips per call
    unsigned spin_iterations = 2500; // about 2 ms per call on an M4 Pro P-core
    unsigned warmup_ms = 500;
    unsigned measure_ms = 3000;
    std::string out;
    std::string fixture;
    bool spin_wait = false; // --host-wait=spin: poll every call instead of blocking on the oldest
};
bool spin_wait = false;

std::vector<unsigned> parse_list(const std::string& text) {
    std::vector<unsigned> values;
    std::stringstream stream(text);
    for (std::string item; std::getline(stream, item, ',');) values.push_back(unsigned(std::stoul(item)));
    return values;
}
std::vector<std::string> parse_words(const std::string& text) {
    std::vector<std::string> values;
    std::stringstream stream(text);
    for (std::string item; std::getline(stream, item, ',');) values.push_back(item);
    return values;
}

// ---- Small helpers ---------------------------------------------------------
template<class T> T take(Result<T> result) {
    if (const auto* error = std::get_if<Error>(&result)) throw std::runtime_error(error->message);
    return std::get<T>(std::move(result));
}
void check(const Status& status) { if (status) throw std::runtime_error(status->message); }
Bytes bytes(const std::string& text) { return {text.begin(), text.end()}; }
ByteView view(const Bytes& b) { return {b.data(), b.size()}; }
Deadline later(std::chrono::milliseconds d = std::chrono::seconds(60)) { return Clock::now() + d; }
double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

#if defined(_WIN32)
double filetime_seconds(const FILETIME& time) {
    return double((std::uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime) / 1e7;
}
double process_cpu_seconds() {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    return filetime_seconds(kernel) + filetime_seconds(user);
}
double thread_cpu_seconds() {
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
    return filetime_seconds(kernel) + filetime_seconds(user);
}
#else
double process_cpu_seconds() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return double(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
           double(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
}
double thread_cpu_seconds() {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return double(now.tv_sec) + double(now.tv_nsec) / 1e9;
}
#endif

struct Latencies {
    std::vector<double> samples; // milliseconds
    void add(double value) { samples.push_back(value); }
    double quantile(double q) {
        if (samples.empty()) return 0;
        std::sort(samples.begin(), samples.end());
        return samples[std::min(samples.size() - 1, size_t(q * double(samples.size())))];
    }
};

// ---- Results as JSON -------------------------------------------------------
struct Json {
    std::ostringstream out;
    bool first = true;
    void key(const std::string& k) { out << (first ? "" : ",") << '"' << k << "\":"; first = false; }
    Json& num(const std::string& k, double v) { key(k); out << v; return *this; }
    Json& str(const std::string& k, const std::string& v) {
        key(k); out << '"';
        for (char c : v) { if (c == '"' || c == '\\') out << '\\'; if (c == '\n') out << "\\n"; else out << c; }
        out << '"'; return *this;
    }
    Json& raw(const std::string& k, const std::string& v) { key(k); out << v; return *this; }
    std::string object() const { return "{" + out.str() + "}"; }
};
std::string list(const std::vector<unsigned>& values) {
    std::string s = "[";
    for (size_t i = 0; i < values.size(); ++i) s += (i ? "," : "") + std::to_string(values[i]);
    return s + "]";
}
std::string words(const std::vector<std::string>& values) {
    std::string s = "[";
    for (size_t i = 0; i < values.size(); ++i) s += (i ? ",\"" : "\"") + values[i] + "\"";
    return s + "]";
}
std::string shell(const std::string& command) {
    std::string result;
    if (FILE* pipe = popen(command.c_str(), "r")) {
        char buffer[256];
        while (fgets(buffer, sizeof buffer, pipe)) result += buffer;
        pclose(pipe);
    }
    // Trim, as `cmd /c ver` starts with a blank line.
    const auto first = result.find_first_not_of(" \r\n");
    const auto last = result.find_last_not_of(" \r\n");
    return first == std::string::npos ? "" : result.substr(first, last - first + 1);
}
std::string first_line(const std::string& path, const std::string& prefix = "") {
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);)
        if (line.compare(0, prefix.size(), prefix) == 0) return line.substr(prefix.size());
    return "";
}
// What the run ran on, so stored results carry their provenance.
struct Host {
    std::string machine, os, load, power_mode;
    unsigned cpus = 0, performance_cores = 0, efficiency_cores = 0;
};
#if defined(__APPLE__)
std::string sysctl_string(const char* name) {
    char buffer[256]; size_t size = sizeof buffer;
    return sysctlbyname(name, buffer, &size, nullptr, 0) == 0 ? std::string(buffer) : "";
}
unsigned sysctl_unsigned(const char* name) {
    int value = 0; size_t size = sizeof value;
    return sysctlbyname(name, &value, &size, nullptr, 0) == 0 ? unsigned(value) : 0;
}
Host describe_host() {
    Host host;
    host.machine = sysctl_string("machdep.cpu.brand_string");
    host.cpus = sysctl_unsigned("hw.ncpu");
    host.performance_cores = sysctl_unsigned("hw.perflevel0.physicalcpu");
    host.efficiency_cores = sysctl_unsigned("hw.perflevel1.physicalcpu");
    host.os = "macOS " + shell("sw_vers -productVersion");
    host.load = shell("sysctl -n vm.loadavg");
    // Low Power Mode (powermode 1) coalesces timers more aggressively.
    host.power_mode = shell("pmset -g 2>/dev/null | awk '/powermode|lowpowermode/ {print $2}'");
    return host;
}
#elif defined(_WIN32)
Host describe_host() {
    Host host;
    char name[256]; DWORD size = sizeof name;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     "ProcessorNameString", RRF_RT_REG_SZ, nullptr, name, &size) == ERROR_SUCCESS)
        host.machine = name;
    host.cpus = unsigned(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    host.os = shell("cmd /c ver");
    host.power_mode = shell("powercfg /getactivescheme"); // no load average on Windows
    return host;
}
#else
Host describe_host() {
    Host host;
    host.machine = first_line("/proc/cpuinfo", "model name\t: ");
    host.cpus = std::thread::hardware_concurrency();
    utsname name{};
    std::string pretty = first_line("/etc/os-release", "PRETTY_NAME=");
    if (pretty.size() >= 2 && pretty.front() == '"' && pretty.back() == '"') pretty = pretty.substr(1, pretty.size() - 2);
    host.os = (pretty.empty() ? "Linux" : pretty) + (uname(&name) ? "" : std::string(" ") + name.release);
    host.load = first_line("/proc/loadavg");
    host.power_mode = first_line("/sys/firmware/acpi/platform_profile");
    if (host.power_mode.empty()) host.power_mode = first_line("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");
    return host;
}
#endif
std::string utc_now() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char text[32];
    std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return text;
}
// Tracked changes other than Bazel's lockfile churn.
bool dirty(const std::string& git) {
    std::istringstream status(shell(git + "status --porcelain --untracked-files=no"));
    for (std::string line; std::getline(status, line);)
        if (!line.empty() && line.find("MODULE.bazel.lock") == std::string::npos) return true;
    return false;
}

struct Results {
    std::string path, header;
    std::vector<std::string> points;
    void save() const {
        std::string body = header + ",\"points\":[";
        for (size_t i = 0; i < points.size(); ++i) body += (i ? ",\n" : "\n") + points[i];
        body += "\n]}\n";
        const auto temporary = path + ".tmp";
        std::ofstream(temporary, std::ios::binary) << body;
        // Replaces the last save; std::rename fails on Windows if it exists.
        std::error_code error;
        std::filesystem::rename(temporary, path, error);
        if (error) std::fprintf(stderr, "cannot save %s: %s\n", path.c_str(), error.message().c_str());
    }
};

// ---- Engine and Isolates ---------------------------------------------------
Bytes fixture_bytes;
Engine engine_with(unsigned workers) {
    ResourceLimits limits;
    limits.invocation_work_limit = 1'000'000'000'000ull;
    EngineOptions options;
    options.worker_threads = workers;
    return take(Engine::create(limits, options));
}
Isolate loaded(Engine& engine) {
    auto isolate = take(engine.create_isolate());
    check(isolate.load_module(view(fixture_bytes)));
    return isolate;
}
std::string wait(Call& call) {
    const auto out = take(call.wait_until(later()));
    return {out.begin(), out.end()};
}
std::string run(Isolate& isolate, Result<Call> call) { auto c = take(std::move(call)); return wait(c); }
void teardown(Engine& engine, std::vector<Isolate>& isolates) {
    std::vector<Reclamation> reclamations;
    for (auto& isolate : isolates) reclamations.push_back(take(isolate.stop()));
    for (auto& r : reclamations) check(r.wait_until(later()));
    reclamations.clear();
    isolates.clear();
    check(engine.shutdown(later()));
}

// A closed loop on the one host control thread: keeps `in_flight` calls
// outstanding, round-robin over the isolates. By default it blocks on the
// oldest call with Call::wait_until, as a host does, then collects any others
// already done without blocking. --host-wait=spin polls every call instead:
// that removes the host's wait from the latency, but contends for the locks
// under test (in serial mode the world lock is the Engine mutex).
struct LoopResult {
    size_t completed = 0, errors = 0;
    std::map<std::string, size_t> error_samples;
    Latencies latency;
    double seconds = 0, process_cpu = 0, host_cpu = 0;
};
LoopResult closed_loop(std::vector<Isolate>& isolates, unsigned in_flight,
                       const std::function<Result<Call>(Isolate&)>& submit,
                       const std::function<bool(const std::string&)>& valid,
                       unsigned warmup_ms, unsigned measure_ms,
                       unsigned per_isolate_cap = 15) { // a world queues at most 16 calls (1 MiB / 64 KiB reserved each)
    struct Pending { Call call; Clock::time_point started; size_t isolate; };
    std::list<Pending> pending; // Call moves but does not move-assign
    std::vector<unsigned> outstanding(isolates.size(), 0);
    size_t next = 0;
    auto fill = [&] {
        while (pending.size() < in_flight) {
            size_t tried = 0;
            while (outstanding[next] >= per_isolate_cap && tried++ < isolates.size()) next = (next + 1) % isolates.size();
            if (outstanding[next] >= per_isolate_cap) return;
            const auto index = next;
            next = (next + 1) % isolates.size();
            pending.push_back(Pending{take(submit(isolates[index])), Clock::now(), index});
            ++outstanding[index];
        }
    };
    LoopResult result;
    const auto began = Clock::now();
    const auto measure_from = began + std::chrono::milliseconds(warmup_ms);
    const auto measure_until = measure_from + std::chrono::milliseconds(measure_ms);
    bool measuring = false;
    double cpu0 = 0, host0 = 0;
    const Deadline poll = Clock::time_point::min();
    fill();
    for (;;) {
        const auto now = Clock::now();
        if (!measuring && now >= measure_from) {
            measuring = true; cpu0 = process_cpu_seconds(); host0 = thread_cpu_seconds();
        }
        if (now >= measure_until) break;
        bool first = true;
        for (auto it = pending.begin(); it != pending.end();) {
            auto outcome = it->call.wait_until(first && !spin_wait ? measure_until : poll);
            first = false;
            const auto* error = std::get_if<Error>(&outcome);
            if (error && error->code == ErrorCode::timeout) { ++it; continue; }
            const auto done = Clock::now();
            if (measuring && it->started >= measure_from) {
                std::string text;
                if (!error) { const auto& b = std::get<Bytes>(outcome); text.assign(b.begin(), b.end()); }
                if (error || !valid(text)) {
                    ++result.errors;
                    ++result.error_samples[error ? error->message : "unexpected result: " + text.substr(0, 40)];
                } else {
                    ++result.completed;
                    result.latency.add(ms(done - it->started));
                }
            }
            --outstanding[it->isolate];
            it = pending.erase(it);
        }
        fill(); // after the pass: refilling inside it would never let the pass end
    }
    result.seconds = ms(Clock::now() - measure_from) / 1000.0;
    result.process_cpu = process_cpu_seconds() - cpu0;
    result.host_cpu = thread_cpu_seconds() - host0;
    for (auto& p : pending) (void)p.call.wait_until(later()); // drain before teardown
    return result;
}

Json point_json(const std::string& suite, const LoopResult& r) {
    Json j;
    j.str("suite", suite)
        .num("completed", double(r.completed))
        .num("errors", double(r.errors))
        .num("seconds", r.seconds)
        .num("ops_per_second", double(r.completed) / r.seconds);
    Latencies l = r.latency;
    j.num("p50_ms", l.quantile(0.50)).num("p95_ms", l.quantile(0.95))
        .num("p99_ms", l.quantile(0.99)).num("max_ms", l.quantile(1.0));
    // Cores busy over the window, and how much of that was the generator itself.
    j.num("process_cores", r.process_cpu / r.seconds).num("host_thread_cores", r.host_cpu / r.seconds);
    std::string samples = "{";
    bool first = true;
    for (auto& [message, count] : r.error_samples) {
        Json e; e.num(message, double(count));
        samples += (first ? "" : ",") + e.out.str(); first = false;
    }
    j.raw("error_samples", samples + "}");
    return j;
}
void progress(const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); }

// ---- Suites ----------------------------------------------------------------
void cpu_suite(Config& config, Results& results, unsigned iterations) {
    const auto input = bytes(std::to_string(iterations));
    std::string expected;
    for (unsigned workers : config.workers) {
        auto engine = engine_with(workers);
        std::vector<Isolate> isolates;
        for (unsigned i = 0; i < config.cpu_isolates; ++i) {
            isolates.push_back(loaded(engine));
            run(isolates.back(), isolates.back().start("sched_work", "noop", {}));
        }
        if (expected.empty()) expected = run(isolates[0], isolates[0].call("sched_work", "spin", view(input)));
        auto r = closed_loop(isolates, config.cpu_isolates,
            [&](Isolate& i) { return i.call("sched_work", "spin", view(input)); },
            [&](const std::string& out) { return out == expected; }, config.warmup_ms, config.measure_ms);
        teardown(engine, isolates);
        auto j = point_json("cpu", r);
        j.num("workers", workers).num("isolates", config.cpu_isolates).num("in_flight", config.cpu_isolates)
            .num("spin_iterations", iterations);
        results.points.push_back(j.object()); results.save();
        progress("cpu      workers=" + std::to_string(workers) + " calls/s=" +
                 std::to_string(int(double(r.completed) / r.seconds)) + " p99=" +
                 std::to_string(r.latency.quantile(0.99)) + "ms cores=" + std::to_string(r.process_cpu / r.seconds));
    }
}

void echo_suite(Config& config, Results& results) {
    for (unsigned workers : config.workers) {
        for (unsigned in_flight : config.in_flight) {
            auto engine = engine_with(workers);
            std::vector<Isolate> isolates;
            for (unsigned i = 0; i < config.echo_isolates; ++i) {
                isolates.push_back(loaded(engine));
                run(isolates.back(), isolates.back().start("sched_work", "noop", {}));
            }
            auto r = closed_loop(isolates, in_flight,
                [&](Isolate& i) { return i.call("sched_work", "noop", {}); },
                [](const std::string& out) { return out.empty(); }, config.warmup_ms, config.measure_ms);
            teardown(engine, isolates);
            auto j = point_json("echo", r);
            j.num("workers", workers).num("isolates", config.echo_isolates).num("in_flight", in_flight);
            results.points.push_back(j.object()); results.save();
            progress("echo     workers=" + std::to_string(workers) + " in_flight=" + std::to_string(in_flight) +
                     " calls/s=" + std::to_string(int(double(r.completed) / r.seconds)) + " p50=" +
                     std::to_string(r.latency.quantile(0.5)) + "ms p99=" + std::to_string(r.latency.quantile(0.99)) +
                     "ms host=" + std::to_string(r.host_cpu / r.seconds));
        }
    }
}

void timers_suite(Config& config, Results& results) {
    const unsigned workers = config.workers.back();
    for (unsigned count : config.timer_isolates) {
        auto engine = engine_with(workers);
        std::vector<Isolate> isolates;
        const auto period = bytes(std::to_string(config.timer_period_ms));
        for (unsigned i = 0; i < count; ++i) {
            isolates.push_back(loaded(engine));
            run(isolates.back(), isolates.back().start("sched_work", "start_ticker", view(period)));
        }
        struct Ticks { double count = 0, late_us = 0, max_late_us = 0, now_us = 0; };
        size_t errors = 0;
        // All reads go out at once, so no Isolate's window waits on another's.
        auto read_all = [&] {
            std::vector<Call> calls;
            for (auto& isolate : isolates) calls.push_back(take(isolate.call("sched_work", "ticks", {})));
            std::vector<Ticks> all;
            for (auto& call : calls) {
                const auto out = wait(call);
                Ticks t;
                if (out.size() != 32) { ++errors; all.push_back(t); continue; }
                auto word = [&](size_t at) {
                    uint64_t v = 0; for (size_t b = 0; b < 8; ++b) v = (v << 8) | uint8_t(out[at + b]); return int64_t(v);
                };
                t.count = double(word(0)); t.late_us = double(word(8));
                t.max_late_us = double(word(16)); t.now_us = double(word(24));
                all.push_back(t);
            }
            return all;
        };
        // Idle except for the timers: the host sleeps through the window.
        std::this_thread::sleep_for(std::chrono::milliseconds(config.warmup_ms));
        const auto before = read_all();
        const auto began = Clock::now();
        const double cpu0 = process_cpu_seconds();
        // Not a correctness wait: the idle window under test.
        std::this_thread::sleep_for(std::chrono::milliseconds(config.measure_ms));
        const double seconds = ms(Clock::now() - began) / 1000.0;
        const double cores = (process_cpu_seconds() - cpu0) / seconds;
        const auto after = read_all();
        double ticks = 0, late_us = 0, max_late_us = 0, expected = 0;
        for (size_t i = 0; i < isolates.size(); ++i) {
            ticks += after[i].count - before[i].count;
            late_us += after[i].late_us - before[i].late_us;
            max_late_us = std::max(max_late_us, after[i].max_late_us);
            expected += (after[i].now_us - before[i].now_us) / 1000.0 / config.timer_period_ms;
        }
        teardown(engine, isolates);
        Json j;
        j.str("suite", "timers").num("workers", workers).num("isolates", count)
            .num("period_ms", config.timer_period_ms).num("seconds", seconds)
            .num("ticks", ticks).num("ticks_expected", expected)
            .num("mean_late_ms", ticks ? late_us / ticks / 1000.0 : 0).num("max_late_ms", max_late_us / 1000.0)
            .num("process_cores", cores).num("errors", double(errors));
        results.points.push_back(j.object()); results.save();
        progress("timers   isolates=" + std::to_string(count) + " ticks=" + std::to_string(int(ticks)) + "/" +
                 std::to_string(int(expected)) + " mean_late=" + std::to_string(ticks ? late_us / ticks / 1000.0 : 0) +
                 "ms max_late=" + std::to_string(max_late_us / 1000.0) + "ms cores=" + std::to_string(cores));
    }
}

void ping_suite(Config& config, Results& results) {
    const unsigned workers = config.workers.back();
    const auto rounds = bytes(std::to_string(config.ping_rounds));
    for (unsigned pairs : config.ping_pairs) {
        auto engine = engine_with(workers);
        std::vector<Isolate> clients, servers;
        for (unsigned i = 0; i < pairs; ++i) {
            servers.push_back(loaded(engine));
            clients.push_back(loaded(engine));
            check(servers.back().expose("pong"));
            check(clients.back().expose("ping_inbox"));
            check(clients.back().bind("pong", servers.back(), "pong"));
            check(servers.back().bind("ping_inbox", clients.back(), "ping_inbox"));
            run(servers.back(), servers.back().start("sched_work", "start_pong", {}));
            run(clients.back(), clients.back().start("sched_work", "noop", {}));
        }
        auto r = closed_loop(clients, pairs,
            [&](Isolate& i) { return i.call("sched_work", "ping", view(rounds)); },
            [](const std::string& out) { return out == "ok"; }, config.warmup_ms, config.measure_ms,
            1); // a client registers ping_inbox for its one call
        for (auto& s : servers) clients.push_back(std::move(s));
        teardown(engine, clients);
        auto j = point_json("ping", r);
        j.num("workers", workers).num("pairs", pairs).num("rounds_per_call", config.ping_rounds)
            .num("round_trips_per_second", double(r.completed) * config.ping_rounds / r.seconds);
        results.points.push_back(j.object()); results.save();
        progress("ping     pairs=" + std::to_string(pairs) + " round_trips/s=" +
                 std::to_string(int(double(r.completed) * config.ping_rounds / r.seconds)) +
                 " cores=" + std::to_string(r.process_cpu / r.seconds));
    }
}
} // namespace

int main(int argc, char** argv) {
    Config config;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&](const char* name) -> std::optional<std::string> {
            const std::string prefix = std::string("--") + name + "=";
            if (arg.rfind(prefix, 0) == 0) return arg.substr(prefix.size());
            return std::nullopt;
        };
        if (auto v = value("suites")) config.suites = parse_words(*v);
        else if (auto v = value("workers")) config.workers = parse_list(*v);
        else if (auto v = value("in-flight")) config.in_flight = parse_list(*v);
        else if (auto v = value("timer-isolates")) config.timer_isolates = parse_list(*v);
        else if (auto v = value("ping-pairs")) config.ping_pairs = parse_list(*v);
        else if (auto v = value("cpu-isolates")) config.cpu_isolates = unsigned(std::stoul(*v));
        else if (auto v = value("measure-ms")) config.measure_ms = unsigned(std::stoul(*v));
        else if (auto v = value("warmup-ms")) config.warmup_ms = unsigned(std::stoul(*v));
        else if (auto v = value("spin-iterations")) config.spin_iterations = unsigned(std::stoul(*v));
        else if (auto v = value("host-wait")) {
            if (*v != "block" && *v != "spin") { std::fprintf(stderr, "--host-wait is block or spin\n"); return 2; }
            config.spin_wait = *v == "spin";
        }
        else if (auto v = value("out")) config.out = *v;
        else if (auto v = value("fixture")) config.fixture = *v;
        else { std::fprintf(stderr, "unknown argument %s\n", arg.c_str()); return 2; }
    }
    const char* workspace = std::getenv("BUILD_WORKSPACE_DIRECTORY");
    if (config.out.empty()) {
        auto stamp = utc_now(); // basic ISO 8601: 20261128T150000Z
        stamp.erase(std::remove_if(stamp.begin(), stamp.end(), [](char c) { return c == '-' || c == ':'; }), stamp.end());
        config.out = std::string(workspace ? workspace : ".") + "/bench/results/scheduler-" + stamp + ".json";
    }
    if (!config.cpu_isolates) config.cpu_isolates = 2 * *std::max_element(config.workers.begin(), config.workers.end());
    spin_wait = config.spin_wait;
    std::ifstream input(config.fixture, std::ios::binary);
    if (!input) { std::fprintf(stderr, "cannot open fixture %s\n", config.fixture.c_str()); return 2; }
    fixture_bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());

    const std::string git = workspace ? "git -C \"" + std::string(workspace) + "\" " : "git ";
    const Host host = describe_host();
    Results results;
    results.path = config.out;
    const unsigned iterations = config.spin_iterations;
    Json header;
    header.num("schemaVersion", 1)
        .str("generatedAt", utc_now())
        .str("commit", shell(git + "rev-parse HEAD"))
        .raw("dirty", dirty(git) ? "true" : "false")
        .str("machine", host.machine)
        .num("cpus", host.cpus)
        .num("performance_cores", host.performance_cores)
        .num("efficiency_cores", host.efficiency_cores)
        .str("os", host.os)
        .str("load_average_at_start", host.load)
        .str("power_mode", host.power_mode)
        .raw("config", Json()
            .raw("suites", words(config.suites)).raw("workers", list(config.workers))
            .raw("in_flight", list(config.in_flight)).raw("timer_isolates", list(config.timer_isolates))
            .raw("ping_pairs", list(config.ping_pairs)).num("cpu_isolates", config.cpu_isolates)
            .num("echo_isolates", config.echo_isolates).num("timer_period_ms", config.timer_period_ms)
            .str("host_wait", config.spin_wait ? "spin" : "block")
            .num("ping_rounds", config.ping_rounds).num("spin_iterations", iterations).num("warmup_ms", config.warmup_ms)
            .num("measure_ms", config.measure_ms).object())
        .str("notes",
             "One host control thread drives every point (the C++ API is single-threaded per Engine). "
             "Calls go round-robin over the Isolates. host_wait=block waits on the oldest call with "
             "Call::wait_until, as a host does; host_wait=spin polls every call. Latency is submit to "
             "observed completion on steady_clock, so it includes the host's wait. host_thread_cores "
             "near 1.0 means the generator, not the Engine, is the limit. process_cores is process CPU "
             "time over the window. Timer lateness and each Isolate's window are measured inside the "
             "guest with erlang:monotonic_time(microsecond); ticks_expected is the sum of window/period.");
    results.header = "{" + header.out.str();
    results.save();
    progress("results: " + config.out);
    for (const auto& suite : config.suites) {
        if (suite == "cpu") cpu_suite(config, results, iterations);
        else if (suite == "echo") echo_suite(config, results);
        else if (suite == "timers") timers_suite(config, results);
        else if (suite == "ping") ping_suite(config, results);
        else { std::fprintf(stderr, "unknown suite %s\n", suite.c_str()); return 2; }
    }
    return 0;
}
