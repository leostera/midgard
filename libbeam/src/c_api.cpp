// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>

// The C API (RFD0004), on top of the C++ API: every function is its C++
// counterpart, so checks, limits and diagnostics are the same. This file only
// converts values, owns handles and keeps C++ exceptions inside.
#include <libbeam/libbeam.h>
#include <libbeam/engine.hpp>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

struct libbeam_error {
    libbeam_error_code code;
    std::string message;
};
struct libbeam_engine {
    explicit libbeam_engine(libbeam::Engine handle) : engine(std::move(handle)) {}
    libbeam::Engine engine;
};
struct libbeam_isolate {
    explicit libbeam_isolate(libbeam::Isolate handle) : isolate(std::move(handle)) {}
    libbeam::Isolate isolate;
};
struct libbeam_native_call {
    libbeam::NativeCall& call;
};
// The C++ handle hands over a settled completion once. The C one keeps it, so
// a host that waits, is woken and waits again sees the same outcome.
struct libbeam_call {
    enum class State { pending, succeeded, failed };
    explicit libbeam_call(libbeam::Call handle) : call(std::move(handle)) {}
    libbeam::Call call;
    State state = State::pending;
    libbeam::Bytes result;
    libbeam::Error error{libbeam::ErrorCode::internal_error, {}};
};
struct libbeam_reclamation {
    explicit libbeam_reclamation(libbeam::Reclamation handle) : reclamation(std::move(handle)) {}
    libbeam::Reclamation reclamation;
    bool reclaimed = false;
};

namespace {
// Returned when an error can't be allocated; libbeam_error_delete ignores it.
// Short enough for the small-string buffer, so it allocates nothing either.
libbeam_error out_of_memory{LIBBEAM_ERROR_LIMIT, "out of memory"};

libbeam_error_code code_of(libbeam::ErrorCode code) {
    using libbeam::ErrorCode;
    switch (code) {
    case ErrorCode::not_implemented: return LIBBEAM_ERROR_NOT_IMPLEMENTED;
    case ErrorCode::invalid_argument: return LIBBEAM_ERROR_INVALID_ARGUMENT;
    case ErrorCode::invalid_beam: return LIBBEAM_ERROR_INVALID_BEAM;
    case ErrorCode::unsupported: return LIBBEAM_ERROR_UNSUPPORTED;
    case ErrorCode::invalid_state: return LIBBEAM_ERROR_INVALID_STATE;
    case ErrorCode::full: return LIBBEAM_ERROR_FULL;
    case ErrorCode::limit: return LIBBEAM_ERROR_LIMIT;
    case ErrorCode::closed: return LIBBEAM_ERROR_CLOSED;
    case ErrorCode::cancelled: return LIBBEAM_ERROR_CANCELLED;
    case ErrorCode::exception: return LIBBEAM_ERROR_EXCEPTION;
    case ErrorCode::timeout: return LIBBEAM_ERROR_TIMEOUT;
    case ErrorCode::busy: return LIBBEAM_ERROR_BUSY;
    case ErrorCode::internal_error: return LIBBEAM_ERROR_INTERNAL;
    case ErrorCode::memory_limit: return LIBBEAM_ERROR_MEMORY_LIMIT;
    case ErrorCode::work_limit: return LIBBEAM_ERROR_WORK_LIMIT;
    case ErrorCode::capability_denied: return LIBBEAM_ERROR_CAPABILITY_DENIED;
    }
    return LIBBEAM_ERROR_INTERNAL;
}

libbeam_error* make_error(libbeam_error_code code, const char* message) noexcept {
    try {
        return new libbeam_error{code, message};
    } catch (...) {
        return &out_of_memory;
    }
}
libbeam_error* make_error(const libbeam::Error& error) noexcept {
    try {
        // The C++ API reports a failed allocation as limit with no message.
        return new libbeam_error{code_of(error.code), error.message.empty() && error.code == libbeam::ErrorCode::limit
            ? std::string("out of memory") : error.message};
    } catch (...) {
        return &out_of_memory;
    }
}
libbeam_error* make_error(const libbeam::Status& status) noexcept {
    return status ? make_error(*status) : nullptr;
}
libbeam_error* invalid(const char* message) noexcept {
    return make_error(LIBBEAM_ERROR_INVALID_ARGUMENT, message);
}
// Anything the C++ API doesn't already turn into an Error.
libbeam_error* caught() noexcept {
    try {
        throw;
    } catch (const std::bad_alloc&) {
        return &out_of_memory;
    } catch (...) {
        return make_error(LIBBEAM_ERROR_INTERNAL, "unexpected C++ exception");
    }
}

// 0 polls, UINT64_MAX (or anything past steady_clock's range) waits forever.
libbeam::Deadline deadline_after(std::uint64_t timeout_ns) {
    using namespace std::chrono;
    if (timeout_ns == 0) return libbeam::Deadline::min();
    const auto now = steady_clock::now();
    const auto left = duration_cast<nanoseconds>(libbeam::Deadline::max() - now).count();
    if (timeout_ns >= static_cast<std::uint64_t>(left)) return libbeam::Deadline::max();
    return now + duration_cast<steady_clock::duration>(nanoseconds(static_cast<std::int64_t>(timeout_ns)));
}

bool bytes_ok(const void* data, std::size_t size) { return data || !size; }
std::string_view text(const char* data, std::size_t size) { return {data ? data : "", size}; }
libbeam::ByteView view(const std::uint8_t* data, std::size_t size) { return {data, size}; }

// Errors a later wait can still change: an expired deadline, the wrong
// thread, or a host-side copy that ran out of memory. Everything else is the
// call's terminal outcome, which the C++ handle has consumed.
bool retryable(const libbeam::Error& error) {
    using libbeam::ErrorCode;
    return error.code == ErrorCode::timeout || error.code == ErrorCode::invalid_state ||
           (error.code == ErrorCode::limit && error.message.empty());
}

libbeam_error* invoke(bool starting, libbeam_isolate* isolate, const char* module, std::size_t module_size,
                      const char* function, std::size_t function_size, const std::uint8_t* input,
                      std::size_t input_size, libbeam_call** out) noexcept {
    if (!out) return invalid("out is NULL");
    *out = nullptr;
    if (!isolate) return invalid("isolate is NULL");
    if (!bytes_ok(module, module_size) || !bytes_ok(function, function_size) || !bytes_ok(input, input_size))
        return invalid("NULL data with a non-zero size");
    try {
        auto result = starting
            ? isolate->isolate.start(text(module, module_size), text(function, function_size), view(input, input_size))
            : isolate->isolate.call(text(module, module_size), text(function, function_size), view(input, input_size));
        if (auto* error = std::get_if<libbeam::Error>(&result)) return make_error(*error);
        *out = new libbeam_call(std::move(std::get<libbeam::Call>(result)));
        return nullptr;
    } catch (...) {
        return caught();
    }
}
} // namespace

extern "C" {

uint32_t libbeam_c_api_version(void) { return LIBBEAM_C_API_VERSION; }

libbeam_error_code libbeam_error_code_of(const libbeam_error* error) {
    return error ? error->code : LIBBEAM_ERROR_INVALID_ARGUMENT;
}
const char* libbeam_error_message(const libbeam_error* error, size_t* size) {
    if (!error) {
        if (size) *size = 0;
        return "";
    }
    if (size) *size = error->message.size();
    return error->message.c_str();
}
void libbeam_error_delete(libbeam_error* error) {
    if (error != &out_of_memory) delete error;
}

libbeam_engine_options libbeam_engine_options_default(void) {
    const libbeam::ResourceLimits limits;
    const libbeam::EngineOptions options;
    libbeam_engine_options result{};
    result.memory_limit_bytes = limits.memory_limit_bytes;
    result.invocation_work_limit = limits.invocation_work_limit;
    result.worker_threads = options.worker_threads;
    result.settled = options.settled;
    result.settled_context = options.settled_context;
    return result;
}
libbeam_error* libbeam_engine_create(const libbeam_engine_options* options, libbeam_engine** out) {
    if (!out) return invalid("out is NULL");
    *out = nullptr;
    try {
        const auto selected = options ? *options : libbeam_engine_options_default();
        libbeam::ResourceLimits limits;
        limits.memory_limit_bytes = selected.memory_limit_bytes;
        limits.invocation_work_limit = selected.invocation_work_limit;
        libbeam::EngineOptions engine_options;
        engine_options.worker_threads = selected.worker_threads;
        engine_options.settled = selected.settled;
        engine_options.settled_context = selected.settled_context;
        auto result = libbeam::Engine::create(limits, engine_options);
        if (auto* error = std::get_if<libbeam::Error>(&result)) return make_error(*error);
        *out = new libbeam_engine(std::move(std::get<libbeam::Engine>(result)));
        return nullptr;
    } catch (...) {
        return caught();
    }
}
libbeam_error* libbeam_engine_shutdown(libbeam_engine* engine) {
    if (!engine) return invalid("engine is NULL");
    try {
        return make_error(engine->engine.shutdown(libbeam::Deadline::max()));
    } catch (...) {
        return caught();
    }
}
uint64_t libbeam_engine_next_timer(libbeam_engine* engine) {
    if (!engine) return UINT64_MAX;
    try {
        return engine->engine.next_timer_ns();
    } catch (...) {
        return UINT64_MAX;
    }
}
void libbeam_engine_delete(libbeam_engine* engine) { delete engine; }

libbeam_isolate_options libbeam_isolate_options_default(void) { return libbeam_isolate_options{}; }
libbeam_error* libbeam_isolate_create(libbeam_engine* engine, const libbeam_isolate_options* options,
                                      libbeam_isolate** out) {
    if (!out) return invalid("out is NULL");
    *out = nullptr;
    if (!engine) return invalid("engine is NULL");
    try {
        libbeam::ResourceOverrides overrides;
        if (options) {
            if (options->has_memory_limit) overrides.memory_limit_bytes = options->memory_limit_bytes;
            if (options->has_invocation_work_limit) overrides.invocation_work_limit = options->invocation_work_limit;
            if (options->virtual_time)
                overrides.virtual_time = libbeam::VirtualTimeOptions{options->virtual_epoch_milliseconds,
                                                                     options->virtual_auto_advance != 0};
        }
        auto result = engine->engine.create_isolate(overrides);
        if (auto* error = std::get_if<libbeam::Error>(&result)) return make_error(*error);
        *out = new libbeam_isolate(std::move(std::get<libbeam::Isolate>(result)));
        return nullptr;
    } catch (...) {
        return caught();
    }
}
void libbeam_isolate_delete(libbeam_isolate* isolate) { delete isolate; }

libbeam_error* libbeam_isolate_load_modules(libbeam_isolate* isolate, const libbeam_bytes* modules, size_t count,
                                            libbeam_on_load_policy policy) {
    if (!isolate) return invalid("isolate is NULL");
    if (!modules && count) return invalid("modules is NULL");
    // A C caller can pass any value, and loading one that is not an
    // enumerator as the C++ enum is undefined: check its bytes instead.
    std::underlying_type_t<libbeam_on_load_policy> raw;
    std::memcpy(&raw, &policy, sizeof raw);
    if (raw != LIBBEAM_ON_LOAD_REJECT && raw != LIBBEAM_ON_LOAD_DEFER_DENIED_NIF)
        return invalid("unknown on_load policy");
    try {
        std::vector<libbeam::ByteView> views;
        views.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            if (!bytes_ok(modules[i].data, modules[i].size)) return invalid("module with NULL data");
            views.push_back(view(modules[i].data, modules[i].size));
        }
        libbeam::ModuleLoadOptions options;
        options.on_load = policy == LIBBEAM_ON_LOAD_DEFER_DENIED_NIF ? libbeam::OnLoadPolicy::defer_denied_nif
                                                                     : libbeam::OnLoadPolicy::reject;
        return make_error(isolate->isolate.load_modules(views, options));
    } catch (...) {
        return caught();
    }
}
libbeam_error* libbeam_isolate_add_natives(libbeam_isolate* isolate, const libbeam_native_library* library) {
    if (!isolate) return invalid("isolate is NULL");
    if (!library || !library->name || !library->module || (!library->functions && library->function_count))
        return invalid("a native library needs a name, a module and its functions");
    try {
        libbeam::NativeLibrary native{library->name, library->module, {}};
        for (size_t i = 0; i < library->function_count; ++i) {
            const libbeam_native_function& function = library->functions[i];
            if (!function.name || !function.fn) return invalid("a native function needs a name and a body");
            const auto fn = function.fn;
            void* const context = library->context;
            native.functions.push_back({function.name, function.arity, [fn, context](libbeam::NativeCall& call) {
                libbeam_native_call handle{call};
                return fn(context, &handle) == LIBBEAM_NATIVE_RAISED ? libbeam::NativeAnswer::raised
                                                                      : libbeam::NativeAnswer::returned;
            }});
        }
        return make_error(isolate->isolate.add_natives(std::move(native)));
    } catch (...) {
        return caught();
    }
}
void libbeam_native_args(const libbeam_native_call* call, const uint8_t** etf, size_t* size) {
    const libbeam::ByteView arguments = call ? call->call.arguments() : libbeam::ByteView{nullptr, 0};
    if (etf) *etf = arguments.data;
    if (size) *size = arguments.size;
}
libbeam_error* libbeam_native_return(libbeam_native_call* call, const uint8_t* etf, size_t size) {
    if (!call || !etf || !size) return invalid("a native call answers with a term");
    return make_error(call->call.answer({etf, size}));
}
libbeam_error* libbeam_native_raise(libbeam_native_call* call, const uint8_t* etf, size_t size) {
    if (!call || !etf || !size) return invalid("a native call answers with a term");
    return make_error(call->call.raise({etf, size}));
}
libbeam_error* libbeam_isolate_expose(libbeam_isolate* isolate, const char* name, size_t name_size) {
    if (!isolate) return invalid("isolate is NULL");
    if (!bytes_ok(name, name_size)) return invalid("NULL name with a non-zero size");
    try {
        return make_error(isolate->isolate.expose(text(name, name_size)));
    } catch (...) {
        return caught();
    }
}
libbeam_error* libbeam_isolate_bind(libbeam_isolate* isolate, const char* local, size_t local_size,
                                    const libbeam_isolate* target, const char* exposed, size_t exposed_size) {
    if (!isolate || !target) return invalid("isolate or target is NULL");
    if (!bytes_ok(local, local_size) || !bytes_ok(exposed, exposed_size))
        return invalid("NULL name with a non-zero size");
    try {
        return make_error(isolate->isolate.bind(text(local, local_size), target->isolate, text(exposed, exposed_size)));
    } catch (...) {
        return caught();
    }
}
libbeam_error* libbeam_isolate_advance_time(libbeam_isolate* isolate, uint64_t milliseconds) {
    if (!isolate) return invalid("isolate is NULL");
    if (milliseconds > static_cast<std::uint64_t>(std::numeric_limits<std::chrono::milliseconds::rep>::max()))
        return invalid("virtual time advance is out of range");
    try {
        return make_error(isolate->isolate.advance_time(
            std::chrono::milliseconds(static_cast<std::chrono::milliseconds::rep>(milliseconds))));
    } catch (...) {
        return caught();
    }
}
libbeam_error* libbeam_isolate_resource_usage(libbeam_isolate* isolate, libbeam_resource_usage* out) {
    if (!isolate || !out) return invalid("isolate or out is NULL");
    try {
        auto result = isolate->isolate.resource_usage();
        if (auto* error = std::get_if<libbeam::Error>(&result)) return make_error(*error);
        const auto& usage = std::get<libbeam::ResourceUsage>(result);
        out->memory_limit_bytes = usage.limits.memory_limit_bytes;
        out->invocation_work_limit = usage.limits.invocation_work_limit;
        out->memory_current = usage.memory_current;
        out->memory_peak = usage.memory_peak;
        out->closed = usage.closed ? 1 : 0;
        return nullptr;
    } catch (...) {
        return caught();
    }
}
libbeam_error* libbeam_isolate_start(libbeam_isolate* isolate, const char* module, size_t module_size,
                                     const char* function, size_t function_size, const uint8_t* input,
                                     size_t input_size, libbeam_call** out) {
    return invoke(true, isolate, module, module_size, function, function_size, input, input_size, out);
}
libbeam_error* libbeam_isolate_call(libbeam_isolate* isolate, const char* module, size_t module_size,
                                    const char* function, size_t function_size, const uint8_t* input,
                                    size_t input_size, libbeam_call** out) {
    return invoke(false, isolate, module, module_size, function, function_size, input, input_size, out);
}
libbeam_error* libbeam_isolate_stop(libbeam_isolate* isolate, libbeam_reclamation** out) {
    if (!out) return invalid("out is NULL");
    *out = nullptr;
    if (!isolate) return invalid("isolate is NULL");
    try {
        auto result = isolate->isolate.stop();
        if (auto* error = std::get_if<libbeam::Error>(&result)) return make_error(*error);
        *out = new libbeam_reclamation(std::move(std::get<libbeam::Reclamation>(result)));
        return nullptr;
    } catch (...) {
        return caught();
    }
}

libbeam_error* libbeam_call_wait(libbeam_call* call, uint64_t timeout_ns) {
    if (!call) return invalid("call is NULL");
    try {
        if (call->state == libbeam_call::State::succeeded) return nullptr;
        if (call->state == libbeam_call::State::failed) return make_error(call->error);
        auto outcome = call->call.wait_until(deadline_after(timeout_ns));
        if (auto* error = std::get_if<libbeam::Error>(&outcome)) {
            if (!retryable(*error)) {
                call->error = *error;
                call->state = libbeam_call::State::failed;
            }
            return make_error(*error);
        }
        call->result = std::move(std::get<libbeam::Bytes>(outcome));
        call->state = libbeam_call::State::succeeded;
        return nullptr;
    } catch (...) {
        return caught();
    }
}
void libbeam_call_result(const libbeam_call* call, const uint8_t** data, size_t* size) {
    const bool ready = call && call->state == libbeam_call::State::succeeded;
    if (data) *data = ready && !call->result.empty() ? call->result.data() : nullptr;
    if (size) *size = ready ? call->result.size() : 0;
}
libbeam_error* libbeam_call_cancel(libbeam_call* call) {
    if (!call) return invalid("call is NULL");
    try {
        return make_error(call->call.cancel());
    } catch (...) {
        return caught();
    }
}
void libbeam_call_delete(libbeam_call* call) { delete call; }

libbeam_error* libbeam_reclamation_wait(libbeam_reclamation* reclamation, uint64_t timeout_ns) {
    if (!reclamation) return invalid("reclamation is NULL");
    try {
        if (reclamation->reclaimed) return nullptr;
        auto status = reclamation->reclamation.wait_until(deadline_after(timeout_ns));
        if (!status) reclamation->reclaimed = true;
        return make_error(status);
    } catch (...) {
        return caught();
    }
}
void libbeam_reclamation_delete(libbeam_reclamation* reclamation) { delete reclamation; }

} // extern "C"
