// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
#pragma once

// EXPERIMENTAL API: signatures express the target contract below.
// Engine construction/shutdown own the additive C execution substrate.
// Isolate/call/reclamation operate on the explicitly admitted BEAM profile;
// bounded stateful Erlang actors, messaging and local monitors are implemented.
// No implicit worlds or OTP startup; no stable public ABI claim.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace libbeam {

using Bytes = std::vector<std::uint8_t>;
using Deadline = std::chrono::steady_clock::time_point;

struct ByteView {
    const std::uint8_t* data;
    std::size_t size;
};

enum class ErrorCode {
    not_implemented, invalid_argument, invalid_beam, unsupported, invalid_state, full, limit,
    closed, cancelled, exception, timeout, busy, internal_error, memory_limit, work_limit,
    capability_denied
};
struct Error {
    ErrorCode code;
    std::string message; // Bounded diagnostic, never a raw VM term/pointer.
};
template<class T> using Result = std::variant<T, Error>;
using Status = std::optional<Error>; // No error means success.

struct ResourceLimits {
    std::size_t memory_limit_bytes = 256u * 1024u * 1024u;
    std::uint64_t invocation_work_limit = 10'000'000;
};
struct EngineOptions {
    // Worker threads that run Isolates. Each Isolate runs on one worker at a
    // time; different Isolates run in parallel. Zero means one per online CPU.
    // One runs a single thing at a time, as earlier versions did.
    unsigned worker_threads = 0;
    // Called with settled_context after one or more calls settle or an
    // Isolate's reclamation completes on a worker, so a host can wake its own
    // event loop instead of polling. It runs on that worker, outside every
    // libbeam lock, and may be coalesced or spurious; after each call the host
    // polls what it waits on (wait_until with a past deadline). What settles
    // inside the host's own calls (a cancel that finishes a call, a stop that
    // reclaims at once) isn't announced: poll after them. It must not call
    // libbeam or block. Both stay valid until shutdown succeeds. See RFD0004.
    void (*settled)(void* context) = nullptr;
    void* settled_context = nullptr;
};
struct VirtualTimeOptions {
    // Unix epoch in milliseconds. Virtual monotonic time starts at zero.
    std::uint64_t epoch_milliseconds = 0;
    // When enabled, advance to the next timer only when the Engine has no other runnable work.
    bool auto_advance = false;
};
struct ResourceOverrides {
    std::optional<std::size_t> memory_limit_bytes;
    std::optional<std::uint64_t> invocation_work_limit;
    std::optional<VirtualTimeOptions> virtual_time;
};
enum class OnLoadPolicy { reject, defer_denied_nif };
struct ModuleLoadOptions {
    // Explicit compatibility mode: publish a module with an on_load marker
    // only when it imports denied erlang:load_nif/2. Such a module remains
    // unavailable; calls to any of its exports terminate as capability denied.
    OnLoadPolicy on_load = OnLoadPolicy::reject;
};
struct ResourceUsage {
    ResourceLimits limits;
    std::size_t memory_current, memory_peak;
    bool closed;
};
// Finite positive policy resolved at creation. Accounted backing is not RSS.
// Invocation charging/causal cancellation covers the current admitted profile.
// New capabilities require corresponding charge and boundary tests; work units
// estimate native effort and do not impose a CPU-time guarantee.

class Call {
public:
    Call(Call&&) noexcept;
    Call(const Call&) = delete;
    Call& operator=(const Call&) = delete;
    ~Call();

    // Wait on this correlated completion; schedulers and other isolates proceed.
    // Success transfers host-owned bytes. Timeout does not cancel the invocation;
    // the same handle can be waited on again. A terminal result is consumed once.
    Result<Bytes> wait_until(Deadline);
    // Cancel a pending private family, or close its world after escaped effects.
    // Already-ready results are not rewritten; no guest-state rollback is promised.
    Status cancel();
private:
    friend class Isolate;
    struct Impl;
    explicit Call(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

class Reclamation {
public:
    Reclamation(Reclamation&&) noexcept;
    Reclamation(const Reclamation&) = delete;
    Reclamation& operator=(const Reclamation&) = delete;
    ~Reclamation();

    // Success means physical reclamation, not merely acknowledgement of stop.
    // Timeout retains safe ownership and permits another wait; never force-free.
    Status wait_until(Deadline);
private:
    friend class Isolate;
    struct Impl;
    explicit Reclamation(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

// Native libraries (RFD0005): functions the host implements for one stub
// module. Guest code still can't load native code. A module whose on_load
// loads a NIF, and which a library added to its Isolate names, is bound at
// load instead of running on_load: each export the library defines calls the
// host's function, and the others stay unavailable, as if the NIF were denied.
// A function gets its arguments as one list in external term format and
// answers once, with a term to return or to raise as an error. Terms hold data
// only: a pid, reference, port or fun raises badarg before the host sees it.
class NativeCall {
public:
    ByteView arguments() const; // [A1, ..., An], external term format
    Status answer(ByteView);    // the call returns this term
    Status raise(ByteView);     // the caller raises error with this term
private:
    friend struct NativeCallAccess;
    explicit NativeCall(void* call) : call_(call) {}
    void* call_;
};
enum class NativeAnswer { returned, raised };
struct NativeFunction {
    std::string name;
    unsigned arity = 0;
    // Runs on the thread running the Isolate, which nothing else runs on
    // meanwhile. It must answer, and must not call libbeam or wait on the Isolate.
    std::function<NativeAnswer(NativeCall&)> fn;
};
struct NativeLibrary {
    std::string name;   // what load_nif names
    std::string module; // the one module it binds
    std::vector<NativeFunction> functions;
};

class Isolate {
public:
    Isolate(Isolate&&) noexcept;
    Isolate(const Isolate&) = delete;
    Isolate& operator=(const Isolate&) = delete;
    ~Isolate();

    // Copies/consumes bytes before return, derives module names from BEAM,
    // and publishes only in this isolate. No filesystem aliases or renaming.
    // Group load resolves exact-name peers (including cycles) before an atomic
    // publication; failure rolls back unpublished state. Loading after start is rejected.
    Status load_module(ByteView);
    // Admit an exact-name eager dependency graph atomically. Modules may import
    // peers loaded later in this same group, including mutual dependencies.
    // defer_denied_nif is opt-in and does not execute or report successful
    // initialization: matching modules remain unavailable after publication.
    Status load_modules(const std::vector<ByteView>&, ModuleLoadOptions = {});
    Result<ResourceUsage> resource_usage(); // Read-only; retained closed controls are observable.
    // Advances an opted-in virtual clock and wakes the runtime worker. Real-time isolates refuse.
    Status advance_time(std::chrono::milliseconds);

    // Cross-isolate names, configured before start. expose publishes one of this
    // isolate's registered names to other isolates of the same Engine. bind makes
    // `local` here name `exposed` in `target`: send(local, Msg) copies Msg into
    // target's namespace and delivers it to whichever process target has
    // registered as `exposed`, or raises badarg like an unregistered name.
    // Messages carry data only (atoms, numbers, binaries, lists, tuples, maps of
    // up to 32 keys); PIDs, references, funs and ports raise badarg in the sender.
    // The receiving isolate pays for each delivery under a fresh invocation work
    // budget, and drops a message it lacks memory for. A binding never keeps
    // its target alive: once target stops, the name is unregistered.
    Status expose(std::string_view name);
    Status bind(std::string_view local, const Isolate& target, std::string_view exposed);
    // Before the library's module loads, and before start.
    Status add_natives(NativeLibrary);

    // Atomically enters running state and admits the initial binary arity-one
    // invocation. A failed admission leaves the isolate loaded, not half-started.
    Result<Call> start(std::string_view module, std::string_view function, ByteView);
    Result<Call> call(std::string_view module, std::string_view function, ByteView);

    // Closes admission synchronously, then asynchronously cancels/terminates and
    // drains the entire world, including processes outliving their invocations.
    // The handle remains a closed tombstone after reclamation; it never revives.
    Result<Reclamation> stop();
private:
    friend class Engine;
    struct Impl;
    explicit Isolate(std::unique_ptr<Impl>);
    Result<Call> invoke(bool starting, std::string_view, std::string_view, ByteView);
    std::unique_ptr<Impl> impl_;
};

class Engine {
public:
    Engine(Engine&&) noexcept;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    ~Engine();

    static Result<Engine> create(ResourceLimits = {}, EngineOptions = {});
    Result<Isolate> create_isolate(ResourceOverrides = {}); // Fresh world, not a pooled tenant context.
    // Requires reclaimed isolates and released handles; otherwise returns busy.
    // Success includes thread joins and engine resource release, without exit().
    Status shutdown(Deadline);
    // Nanoseconds until the earliest timer an Isolate waits on: 0 once one is
    // due, UINT64_MAX while none waits (or the handle is unusable). A host that
    // runs the Engine on its own thread (BEAM_HOST_DRIVEN) lets that much time
    // pass, then waits on its call again.
    std::uint64_t next_timer_ns();
private:
    struct Impl;
    explicit Engine(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

// All handles must be managed/destroyed on the Engine's host control thread;
// management/wait methods reject another thread. No host callbacks run under
// VM locks, EngineOptions::settled included. Inputs (including MFA names) are
// copied on admission. Guest calls run in ordinary isolate-owned Erlang processes.
// Target bounds: 64 KiB/call payload or result, 64 outstanding calls/isolate,
// 1 MiB queued payload/isolate, with terminal-status capacity reserved separately.
// These are NOT heap/CPU budgets. Accepted calls get one terminal completion.
// Dropping handles is not proof of shutdown: destructors must never force-free
// reachable VM state or terminate the host. Error-path draining remains an
// implementation obligation; the example's successful path explicitly reclaims.

} // namespace libbeam
