// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>

#include <libbeam/engine.hpp>
#include "world.h"
#include <algorithm>
#include <limits>
#include <cstdint>
#include <thread>
#include <new>
#include <utility>

namespace libbeam {
namespace {
Error world_error(BeamWorldStatus status) {
    switch (status) {
    case BEAM_WORLD_INVALID: return {ErrorCode::invalid_argument, "invalid argument"};
    case BEAM_WORLD_INVALID_STATE: return {ErrorCode::invalid_state, "invalid Isolate state"};
    case BEAM_WORLD_CLOSED: return {ErrorCode::closed, "handle closed"};
    case BEAM_WORLD_FULL: return {ErrorCode::full, "call capacity exhausted"};
    case BEAM_WORLD_LIMIT: return {ErrorCode::limit, "transport limit exceeded"};
    case BEAM_WORLD_RESOURCE_LIMIT: return {ErrorCode::limit, "runtime resource limit exceeded"};
    case BEAM_WORLD_MEMORY_LIMIT: return {ErrorCode::memory_limit, "Isolate accounted memory limit exceeded"};
    case BEAM_WORLD_WORK_LIMIT: return {ErrorCode::work_limit, "invocation work limit exceeded"};
    case BEAM_WORLD_CAPABILITY_DENIED: return {ErrorCode::capability_denied, "guest capability denied"};
    case BEAM_WORLD_EXECUTION_REFUSED: return {ErrorCode::unsupported, "execution outside admitted ownership profile"};
    case BEAM_WORLD_ENVIRONMENT: return {ErrorCode::internal_error, "floating-point environment failure"};
    case BEAM_WORLD_NO_MEMORY: return {ErrorCode::limit, "out of memory"};
    case BEAM_WORLD_BAD_BEAM: return {ErrorCode::invalid_beam, "invalid BEAM image"};
    case BEAM_WORLD_UNSUPPORTED: return {ErrorCode::unsupported, "unsupported BEAM profile or import"};
    case BEAM_WORLD_NOT_FOUND: return {ErrorCode::invalid_argument, "unknown arity-one MFA"};
    case BEAM_WORLD_EXCEPTION: return {ErrorCode::exception, "guest exception"};
    case BEAM_WORLD_CANCELLED: return {ErrorCode::cancelled, "invocation cancelled"};
    case BEAM_WORLD_BAD_RESULT: return {ErrorCode::unsupported, "call did not return a binary"};
    default: return {ErrorCode::internal_error, "unexpected runtime status"};
    }
}
struct ControlThread { std::thread::id thread = std::this_thread::get_id(); };
template<class T> bool usable(const std::unique_ptr<T>& impl) {
    return impl && impl->thread == std::this_thread::get_id();
}
Error invalid_handle() { return {ErrorCode::invalid_state, "moved handle or wrong control thread"}; }
std::string diagnostic_name(const unsigned char* data, std::size_t size) {
    static const char hex[] = "0123456789abcdef";
    std::string result;
    for (std::size_t i = 0; i < size; ++i) {
        const auto byte = data[i];
        if (byte < 32 || byte == 127 || byte == '\\' || byte == '\"') {
            result += "\\x"; result += hex[byte >> 4]; result += hex[byte & 15];
        } else result += static_cast<char>(byte);
    }
    return result;
}
BeamBytesView bytes(ByteView view) { return {view.data, view.size}; }
BeamBytesView name(std::string_view view) {
    return {reinterpret_cast<const unsigned char*>(view.data()), view.size()};
}
Error load_error(BeamWorldStatus status, const BeamWorldLoadReport& report) {
    auto error = world_error(status);
    if (status == BEAM_WORLD_BAD_BEAM || status == BEAM_WORLD_UNSUPPORTED || status == BEAM_WORLD_MEMORY_LIMIT ||
        status == BEAM_WORLD_LIMIT) {
        const std::string stage = report.stage ? report.stage : "unknown";
        error.message += " (stage=" + stage +
            (stage == "unresolved import" ? ", import_index=" : ", offset=") +
            std::to_string(report.offset);
        if (report.has_import) error.message += ", mfa=\"" +
            diagnostic_name(report.module, report.module_size) + "\":\"" +
            diagnostic_name(report.function, report.function_size) + "\"/" + std::to_string(report.arity);
        if (report.has_module_index)
            error.message += ", module_index=" + std::to_string(report.module_index);
        error.message += ")";
    }
    return error;
}
// Time left until a steady_clock deadline, for the C waits on their own clock.
// Zero means poll; a far deadline saturates.
uint64_t timeout_ns(Deadline deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (deadline <= now) return 0; // compare first: Deadline::min() - now overflows
    if (deadline == Deadline::max()) return UINT64_MAX;
    const auto left = deadline - now;
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(left).count();
    return ns >= static_cast<long long>(UINT64_MAX / 2) ? UINT64_MAX : static_cast<uint64_t>(ns);
}
} // namespace

// The adapter owns one C handle, not a parallel runtime/ownership graph.
struct Engine::Impl : ControlThread {
    BeamEngine* runtime = nullptr;
    ~Impl() { beam_engine_release(runtime); }
};
struct Isolate::Impl : ControlThread {
    BeamWorld* runtime = nullptr;
    // The world calls these until it is released, which the destructor does first.
    std::vector<std::unique_ptr<NativeFunction>> natives;
    ~Impl() { beam_world_release(runtime); }
};
struct Call::Impl : ControlThread {
    BeamCall* runtime = nullptr;
    ~Impl() { beam_call_release(runtime); }
};
struct Reclamation::Impl : ControlThread {
    BeamReclamation* runtime = nullptr;
    ~Impl() { beam_reclamation_release(runtime); }
};

Engine::Engine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Engine::Engine(Engine&&) noexcept = default;
Engine::~Engine() = default;
Isolate::Isolate(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Isolate::Isolate(Isolate&&) noexcept = default;
Isolate::~Isolate() = default;
Call::Call(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Call::Call(Call&&) noexcept = default;
Call::~Call() = default;
Reclamation::Reclamation(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Reclamation::Reclamation(Reclamation&&) noexcept = default;
Reclamation::~Reclamation() = default;

Result<Engine> Engine::create(ResourceLimits limits, EngineOptions options) {
    // Preserved subtractive-experiment limitation (not this factory):
    // erl_prepare_shared_runtime now stops before diagnostic world tables.
    // Its remaining backend/thread-library state still prevents safe unwind.
    // Neither erl_prepare_runtime nor erl_start_embedded is a factory shortcut.
    try {
        if (!limits.memory_limit_bytes || !limits.invocation_work_limit)
            return Error{ErrorCode::invalid_argument, "resource limits must be finite and positive"};
        auto impl = std::make_unique<Impl>();
        const BeamResourceLimits selected{limits.memory_limit_bytes, limits.invocation_work_limit};
        if (options.worker_threads > 256)
            return Error{ErrorCode::invalid_argument, "at most 256 worker threads"};
        if (!options.settled && options.settled_context)
            return Error{ErrorCode::invalid_argument, "settled_context needs a settled callback"};
        const BeamEngineOptions engine_options{options.worker_threads, options.settled, options.settled_context};
        const auto status = beam_engine_create_with_options(nullptr, &selected, &engine_options, &impl->runtime);
        if (status == BEAM_ENGINE_NO_MEMORY)
            return Error{ErrorCode::limit, "out of memory"};
        if (status != BEAM_ENGINE_OK)
            return Error{ErrorCode::internal_error, "Engine construction failed"};
        return Engine(std::move(impl));
    } catch (const std::bad_alloc&) {
        // Even diagnostic allocation may fail. The empty string allocates no
        // storage; RAII has already unwound any constructed C ownership prefix.
        return Error{ErrorCode::limit, {}};
    }
}
Result<Isolate> Engine::create_isolate(ResourceOverrides overrides) {
    try {
        if (!usable(impl_)) return invalid_handle();
        if (overrides.virtual_time && overrides.virtual_time->epoch_milliseconds >
                std::numeric_limits<std::uint64_t>::max() / 1'000'000)
            return Error{ErrorCode::invalid_argument, "virtual-time epoch is out of range"};
        auto isolate = std::make_unique<Isolate::Impl>();
        const BeamResourceOverrides selected{
            overrides.memory_limit_bytes.has_value(), overrides.invocation_work_limit.has_value(),
            overrides.memory_limit_bytes.value_or(0), overrides.invocation_work_limit.value_or(0),
            overrides.virtual_time.has_value(),
            overrides.virtual_time ? overrides.virtual_time->epoch_milliseconds : 0,
            overrides.virtual_time && overrides.virtual_time->auto_advance};
        const auto status = beam_world_create_with_overrides(impl_->runtime, &selected, &isolate->runtime);
        if (status != BEAM_WORLD_OK) return world_error(status);
        return Isolate(std::move(isolate));
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Result<ResourceUsage> Isolate::resource_usage() {
    try {
        if (!usable(impl_)) return invalid_handle();
        BeamWorldResourceUsage usage;
        const auto status = beam_world_resource_usage(impl_->runtime, &usage);
        if (status != BEAM_WORLD_OK) return world_error(status);
        return ResourceUsage{{usage.limits.memory_bytes, usage.limits.invocation_work},
                             usage.current, usage.peak, usage.closed != 0};
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Status Isolate::advance_time(std::chrono::milliseconds amount) {
    if (!usable(impl_)) return invalid_handle();
    if (amount.count() < 0)
        return Error{ErrorCode::invalid_argument, "virtual time advance must be non-negative"};
    if (static_cast<std::uint64_t>(amount.count()) >
            std::numeric_limits<std::uint64_t>::max() / 1'000'000)
        return Error{ErrorCode::invalid_argument, "virtual time advance is out of range"};
    const auto status = beam_world_advance_time(
        impl_->runtime, static_cast<std::uint64_t>(amount.count()));
    if (status == BEAM_WORLD_OK) return std::nullopt;
    if (status == BEAM_WORLD_INVALID_STATE)
        return Error{ErrorCode::invalid_state, "Isolate was not created with virtual time"};
    if (status == BEAM_WORLD_INVALID)
        return Error{ErrorCode::invalid_argument, "virtual time advance is out of range"};
    return world_error(status);
}
std::uint64_t Engine::next_timer_ns() {
    if (!usable(impl_)) return std::numeric_limits<std::uint64_t>::max();
    return beam_engine_next_timer_ns(impl_->runtime);
}
Status Engine::shutdown(Deadline deadline) {
    try {
        if (!usable(impl_)) return invalid_handle();
        if (!beam_engine_is_open(impl_->runtime)) return Error{ErrorCode::closed, "Engine closed"};
        if (std::chrono::steady_clock::now() >= deadline)
            return Error{ErrorCode::timeout, "shutdown deadline expired"};
        switch (beam_engine_shutdown(impl_->runtime)) {
        case BEAM_ENGINE_OK: return std::nullopt;
        case BEAM_ENGINE_BUSY: return Error{ErrorCode::busy, "Engine has live children"};
        case BEAM_ENGINE_CLOSED: return Error{ErrorCode::closed, "Engine closed"};
        default: return Error{ErrorCode::internal_error, "Engine shutdown failed"};
        }
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Status Isolate::expose(std::string_view exposed) {
    if (!usable(impl_)) return invalid_handle();
    const auto status = beam_world_expose(impl_->runtime, name(exposed));
    if (status == BEAM_WORLD_OK) return std::nullopt;
    if (status == BEAM_WORLD_INVALID_STATE)
        return Error{ErrorCode::invalid_state, "names are exposed before start, once each"};
    if (status == BEAM_WORLD_INVALID) return Error{ErrorCode::invalid_argument, "invalid exposed name"};
    return world_error(status);
}
struct NativeCallAccess {
    static BeamNativeStatus call(void* context, BeamNativeCall* call) noexcept {
        NativeCall native{call};
        try {
            const auto answer = static_cast<NativeFunction*>(context)->fn(native);
            return answer == NativeAnswer::raised ? BEAM_NATIVE_RAISED : BEAM_NATIVE_RETURNED;
        } catch (...) {
            // A function that throws before it answers raises native_error.
            return BEAM_NATIVE_RAISED;
        }
    }
    static BeamNativeCall* of(const NativeCall& call) { return static_cast<BeamNativeCall*>(call.call_); }
};
ByteView NativeCall::arguments() const {
    const unsigned char* bytes = nullptr;
    std::size_t size = 0;
    beam_native_args(NativeCallAccess::of(*this), &bytes, &size);
    return {bytes, size};
}
static Status native_answer(BeamNativeCall* call, BeamNativeStatus status, ByteView term) {
    if (beam_native_answer(call, status, term.data, term.size) == 0) return std::nullopt;
    return Error{ErrorCode::invalid_state, "a native call answers once, with a term"};
}
Status NativeCall::answer(ByteView term) { return native_answer(NativeCallAccess::of(*this), BEAM_NATIVE_RETURNED, term); }
Status NativeCall::raise(ByteView term) { return native_answer(NativeCallAccess::of(*this), BEAM_NATIVE_RAISED, term); }

Status Isolate::add_natives(NativeLibrary library) {
    if (!usable(impl_)) return invalid_handle();
    try {
        std::vector<std::unique_ptr<NativeFunction>> functions;
        std::vector<BeamNativeFunctionSpec> specs;
        for (auto& function : library.functions) {
            if (!function.fn) return Error{ErrorCode::invalid_argument, "a native function needs a body"};
            functions.push_back(std::make_unique<NativeFunction>(std::move(function)));
            auto* owned = functions.back().get();
            specs.push_back(BeamNativeFunctionSpec{owned->name.c_str(), owned->arity, &NativeCallAccess::call, owned});
        }
        const BeamNativeLibrarySpec spec{library.name.c_str(), library.module.c_str(), specs.data(), specs.size()};
        const auto status = beam_world_add_natives(impl_->runtime, &spec);
        if (status == BEAM_WORLD_OK) {
            for (auto& function : functions) impl_->natives.push_back(std::move(function));
            return std::nullopt;
        }
        if (status == BEAM_WORLD_INVALID_STATE)
            return Error{ErrorCode::invalid_state, "natives are added before start, once per module, before it loads"};
        if (status == BEAM_WORLD_INVALID)
            return Error{ErrorCode::invalid_argument, "a native library needs a name, a module and distinct functions"};
        return world_error(status);
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Status Isolate::bind(std::string_view local, const Isolate& target, std::string_view exposed) {
    if (!usable(impl_) || !usable(target.impl_)) return invalid_handle();
    const auto status = beam_world_bind(impl_->runtime, name(local), target.impl_->runtime, name(exposed));
    if (status == BEAM_WORLD_OK) return std::nullopt;
    if (status == BEAM_WORLD_NOT_FOUND)
        return Error{ErrorCode::invalid_argument, "target Isolate does not expose " + diagnostic_name(
            reinterpret_cast<const unsigned char*>(exposed.data()), exposed.size())};
    if (status == BEAM_WORLD_INVALID_STATE)
        return Error{ErrorCode::invalid_state, "names are bound before start, once each"};
    if (status == BEAM_WORLD_INVALID)
        return Error{ErrorCode::invalid_argument, "bind needs another Isolate of the same Engine and valid names"};
    return world_error(status);
}
Status Isolate::load_module(ByteView input) {
    try {
        if (!usable(impl_)) return invalid_handle();
        return load_modules(std::vector<ByteView>{input});
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Status Isolate::load_modules(const std::vector<ByteView>& modules, ModuleLoadOptions options) {
    try {
        if (!usable(impl_)) return invalid_handle();
        std::vector<BeamBytesView> views;
        views.reserve(modules.size());
        for (const auto& module : modules) views.push_back(bytes(module));

        BeamWorldLoadReport report{};
        const auto policy=options.on_load==OnLoadPolicy::defer_denied_nif?
            BEAM_WORLD_ON_LOAD_DEFER_DENIED_NIF:BEAM_WORLD_ON_LOAD_REJECT;
        const auto status=beam_world_load_batch_report_with_policy(
            impl_->runtime,views.data(),views.size(),policy,&report);
        if (status != BEAM_WORLD_OK) return load_error(status, report);
        return std::nullopt;
    } catch (const std::bad_alloc&) {
        return Error{ErrorCode::limit, {}};
    }
}
Result<Call> Isolate::invoke(bool starting, std::string_view module, std::string_view function, ByteView input) {
    try {
        if (!usable(impl_)) return invalid_handle();
        auto call = std::make_unique<Call::Impl>();
        const auto status = starting
            ? beam_world_start(impl_->runtime, name(module), name(function), bytes(input), &call->runtime)
            : beam_world_call(impl_->runtime, name(module), name(function), bytes(input), &call->runtime);
        if (status != BEAM_WORLD_OK) return world_error(status);
        return Call(std::move(call));
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Result<Call> Isolate::start(std::string_view module, std::string_view function, ByteView input) {
    return invoke(true, module, function, input);
}
Result<Call> Isolate::call(std::string_view module, std::string_view function, ByteView input) {
    return invoke(false, module, function, input);
}
Result<Reclamation> Isolate::stop() {
    try {
        if (!usable(impl_)) return invalid_handle();
        auto reclamation = std::make_unique<Reclamation::Impl>();
        const auto status = beam_world_stop(impl_->runtime, &reclamation->runtime);
        if (status != BEAM_WORLD_OK) return world_error(status);
        return Reclamation(std::move(reclamation));
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Result<Bytes> Call::wait_until(Deadline deadline) {
    try {
        if (!usable(impl_)) return invalid_handle();
        BeamBytesView view{};
        BeamWorldStatus status;
        // The C wait sleeps until the call settles; loop only on its own clock's
        // early return, so the steady_clock deadline stays authoritative. A
        // host-driven wait returns early only when nothing can run before a
        // timer is due: the host has to let time pass, so it times out now.
        for (;;) {
            const uint64_t left = timeout_ns(deadline);
            status = beam_call_wait(impl_->runtime, left, &view);
            if (status != BEAM_WORLD_PENDING) break;
            if (beam_engine_host_driven())
                return Error{ErrorCode::timeout, "nothing runs until a timer is due"};
            if (!left || std::chrono::steady_clock::now() >= deadline)
                return Error{ErrorCode::timeout, "call deadline expired"};
        }
        if (status == BEAM_WORLD_OK) {
            Bytes result;
            if (view.size) result.assign(view.data, view.data + view.size);
            if (beam_call_consume(impl_->runtime) != BEAM_WORLD_OK)
                return Error{ErrorCode::internal_error, "completion consumption failed"};
            return result;
        }
        auto error = world_error(status);
        if (status == BEAM_WORLD_CAPABILITY_DENIED) {
            const auto* failure = beam_call_capability_failure(impl_->runtime);
            if (!failure) return Error{ErrorCode::internal_error, "missing capability diagnostic"};
            error.message = failure->message;
        }
        if (status != BEAM_WORLD_CLOSED) beam_call_consume(impl_->runtime);
        return error;
    } catch (const std::bad_alloc&) {
        // Host-copy failure is retryable: the terminal C completion is untouched.
        return Error{ErrorCode::limit, {}};
    }
}
Status Call::cancel() {
    try {
        if (!usable(impl_)) return invalid_handle();
        const auto status = beam_call_cancel(impl_->runtime);
        if (status != BEAM_WORLD_OK) return world_error(status);
        return std::nullopt;
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}
Status Reclamation::wait_until(Deadline deadline) {
    try {
        if (!usable(impl_)) return invalid_handle();
        BeamWorldStatus status;
        for (;;) {
            const uint64_t left = timeout_ns(deadline);
            status = beam_reclamation_wait(impl_->runtime, left);
            if (status != BEAM_WORLD_PENDING) break;
            if (!left || std::chrono::steady_clock::now() >= deadline)
                return Error{ErrorCode::timeout, "reclamation deadline expired"};
        }
        if (status != BEAM_WORLD_OK) return world_error(status);
        status = beam_reclamation_consume(impl_->runtime);
        if (status != BEAM_WORLD_OK) return world_error(status);
        return std::nullopt;
    } catch (const std::bad_alloc&) { return Error{ErrorCode::limit, {}}; }
}

} // namespace libbeam
