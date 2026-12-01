# RFD0005 - Native bindings from the host

- Feature Name: `native-bindings`
- Status: Draft
- Author: Leandro Ostera
- Start Date: 2026-12-01
- Updated: 2026-12-01

## Summary

The program that embeds libbeam can give an Isolate native functions of its own. It defines a **native library**: a name, the module it serves, and functions implemented in C, C++, Rust, or JavaScript through WebAssembly. Then it grants the library to the Isolates that may use it. Guest code reaches the library exactly as it reaches a NIF: an Erlang module with stub functions calls `erlang:load_nif/2` from its `on_load`, and libbeam binds the stubs to the host's functions instead of loading a shared object. Guest code still can't load native code, so `load_nif` succeeds only for libraries the host granted. Arguments and results cross as external term format and contain only data. A function can answer at once, raise, or answer later, in which case the calling process waits inside the call until the host completes it.

## Motivation

An Isolate can do nothing its embedder didn't build into libbeam. Its only ways in and out are a call's input and result, and messages between Isolates (RFD0004). Every host needs more:

- **Midgard on Cloudflare** (midgard RFD0012) needs an object's SQLite database, its alarms and calls to other objects. The Durable Object APIs behind them are JavaScript, reached through the WebAssembly shim.
- **The `midgard` runtime** will need the same functions, implemented in Rust, to run the same apps on a server.
- **OTP libraries with NIFs don't load.** `crypto`, `jiffy` and `exqlite` call `erlang:load_nif/2`, which libbeam denies (`NATIVE_LIBRARY`). A module whose `on_load` only loads a denied NIF is published unavailable (`LIBBEAM_ON_LOAD_DEFER_DENIED_NIF`). A host that can implement `crypto` (with WebCrypto, or `aws-lc`) has no way to offer it.

Loading arbitrary shared objects would answer all three, and would let any shipment run arbitrary native code in the host's process. libbeam's denial list exists to rule that out.

## Goals

- A host exposes named native functions to the Isolates it chooses, and nothing else.
- Guest code calls them as ordinary Erlang functions, through the NIF mechanism it already uses, so stub modules and existing NIF libraries work unchanged.
- One C API, usable from C, C++, Rust and the WebAssembly shim, the same in threaded and host-driven builds.
- Functions that finish at once, and functions that finish later without blocking the Isolate.
- No host pointer to an Erlang term, and no way for a native function to corrupt an Isolate's heap.

## Non-goals

- **Loading shared objects.** `load_nif` never opens a file.
- **The `erl_nif` API.** Native functions don't get `enif_*` or raw terms; existing NIF C code doesn't compile against this.
- **A sandbox.** Native functions run in the host's process with the host's privileges. libbeam is not a security boundary.
- **Resources and dirty schedulers.** Handles to host objects and long-running native work are future possibilities.

## Guide-level explanation

### The host defines a library

A Rust host (with the `libbeam` crate) offering SQL to an Isolate:

```rust
let mut sql = NativeLibrary::new("midgard_platform", "midgard_sqlite");
sql.function("query", 2, |args| {
    let [Term::Binary(sql), Term::List(params)] = args.as_slice() else { return Err(Term::atom("badarg")) };
    Ok(run_query(sql, params)?)          // a Term, encoded for the Isolate
});
engine.define_natives(sql)?;

let isolate = engine.create_isolate(IsolateOptions { natives: vec!["midgard_platform".into()], ..Default::default() })?;
```

The same in C:

```c
static libbeam_native_status query(void *context, libbeam_native_call *call)
{
    const uint8_t *args; size_t size;
    libbeam_native_args(call, &args, &size);          /* [Sql, Params], external term format */
    /* ... run it, encode the rows ... */
    return libbeam_native_return(call, rows, rows_size);
}

static const libbeam_native_function functions[] = {{"query", 2, query}};
libbeam_native_library library = {"midgard_platform", "midgard_sqlite", functions, 1, NULL, NULL, &db};
libbeam_engine_define_natives(engine, &library);

const char *natives[] = {"midgard_platform"};
libbeam_isolate_options options = libbeam_isolate_options_default();
options.natives = natives;
options.natives_count = 1;
libbeam_isolate_create(engine, &options, &isolate);
```

### The guest calls it

The guest's module is an ordinary NIF module. It ships in the guest's code, with its docs and specs:

```erlang
-module(midgard_sqlite).
-export([query/2]).
-on_load(init/0).

init() -> erlang:load_nif("midgard_platform", 0).

-spec query(binary(), [term()]) -> {ok, [[term()]]} | {error, term()}.
query(_Sql, _Params) -> erlang:nif_error(not_loaded).
```

`midgard_sqlite:query(<<"SELECT 1">>, [])` now runs the host's `query`. In an Isolate without `midgard_platform`, `load_nif` is denied as it is today, and `query/2` raises `not_loaded`.

### Answering later

A function whose work is asynchronous (a fetch, a call to another Durable Object) answers `pending` and keeps a ticket:

```c
static libbeam_native_status call_object(void *context, libbeam_native_call *call)
{
    libbeam_ticket ticket;
    libbeam_native_pending(call, &ticket);
    start_rpc(context, call, ticket);                 /* completes later, from anywhere */
    return LIBBEAM_NATIVE_PENDING;
}

/* later, when the RPC answers: */
libbeam_isolate_complete(isolate, ticket, reply, reply_size);
```

The calling process waits inside `midgard_object:call/3` as it would in a `receive`. Its Isolate keeps running every other process. When the host completes the ticket, the call returns the reply. Erlang code sees an ordinary blocking call, with no references or messages to match.

### Through WebAssembly

The Durable Object shim defines its libraries in C. Each function forwards to a JavaScript import, with the argument bytes and a call handle, and JavaScript answers through the shim's exports. The JavaScript side decodes and encodes external term format with a small codec in the npm package. A synchronous Durable Object API answers within the import; a Promise answers `pending` and completes when it settles.

## Reference-level explanation

### Libraries

```c
typedef uint64_t libbeam_ticket;

typedef enum libbeam_native_status {
    LIBBEAM_NATIVE_RETURNED = 0,
    LIBBEAM_NATIVE_RAISED = 1,
    LIBBEAM_NATIVE_PENDING = 2
} libbeam_native_status;

typedef struct libbeam_native_call libbeam_native_call;
typedef libbeam_native_status (*libbeam_native_fn)(void *context, libbeam_native_call *call);

typedef struct libbeam_native_function {
    const char *name;
    unsigned arity;
    libbeam_native_fn fn;
} libbeam_native_function;

typedef struct libbeam_native_library {
    const char *name;                   /* what load_nif names */
    const char *module;                 /* the only module that may load it */
    const libbeam_native_function *functions;
    size_t function_count;
    /* Optional: called when a module loads the library, with load_nif's
     * second argument. Returns 0 to accept; anything else fails the load. */
    int (*load)(void *context, const uint8_t *load_info, size_t size);
    /* Optional: called when a pending call's ticket is abandoned. */
    void (*cancel)(void *context, libbeam_ticket ticket);
    void *context;
} libbeam_native_library;

libbeam_error *libbeam_engine_define_natives(libbeam_engine *engine, const libbeam_native_library *library);
```

- A library is defined on the Engine, once, before any Isolate that is granted it is created. Names are unique per Engine. libbeam copies the definition, and `context` must stay valid until the Engine is shut down.
- `module` ties a library to one module, as `ERL_NIF_INIT` does. `load_nif` from any other module fails.
- An Isolate's options name the libraries it is granted (`natives`, `natives_count`). A name not defined on the Engine fails `libbeam_isolate_create`.

### Binding at `load_nif`

`erlang:load_nif(Path, LoadInfo)` from module `M`, in an Isolate:

1. The library's name is `Path`'s last component, without an extension, so `filename:join(code:priv_dir(crypto), "crypto")` names `crypto`.
2. If the Isolate holds a library by that name whose module is `M`, libbeam calls its `load` (if any) with `LoadInfo` in external term format. Then, for each function the library defines, it replaces `M`'s function of that name and arity, if `M` has one. `load_nif` returns `ok`.
3. If the library's module isn't `M`, `load_nif` returns `{error, {bad_lib, Message}}`. If its `load` refuses, it returns `{error, {load_failed, Message}}`, as in OTP.
4. If the Isolate holds no library by that name, `load_nif` is denied (`NATIVE_LIBRARY`), as today. `LIBBEAM_ON_LOAD_DEFER_DENIED_NIF` then publishes the module unavailable.

Library functions without a matching function in `M` are ignored, and `M`'s functions without a matching library function stay Erlang. A module loads its library once; later `load_nif` calls return `{error, {reload, Message}}`.

### Calls

Calling a bound function `M:F/A`:

1. libbeam encodes the argument list `[A1, ..., An]` in external term format. A pid, reference, port or fun anywhere in it raises `badarg` in the caller, before the host sees anything, as for messages between Isolates.
2. It calls the function on the thread running the Isolate, with the library's context and a call handle. While the function runs, it may call only `libbeam_native_args`, and exactly one of the following:
   - `libbeam_native_return(call, etf, size)`: the call returns that term.
   - `libbeam_native_raise(call, etf, size)`: the caller raises `error` with that term.
   - `libbeam_native_pending(call, &ticket)`: the caller waits until the ticket completes.

   It must then return the matching status. Anything else, including returning without answering, raises `{native_error, F, A}` in the caller.
3. The host's bytes are copied before the function returns. The result is decoded onto the caller's heap and counts against the Isolate's memory limit. Malformed bytes, or a result that isn't data, raise `{native_error, F, A}`.
4. The call costs reductions in proportion to the bytes it moved, so a busy native function can't starve the Isolate's other processes indefinitely.

### Tickets

```c
libbeam_error *libbeam_isolate_complete(libbeam_isolate *isolate, libbeam_ticket ticket,
                                        const uint8_t *etf, size_t size);
libbeam_error *libbeam_isolate_fail(libbeam_isolate *isolate, libbeam_ticket ticket,
                                    const uint8_t *etf, size_t size);
```

- A pending call suspends the calling process inside the call, like a `receive` with no timeout. Other processes keep running, and the process can still be killed, linked and monitored.
- `complete` makes the call return the term; `fail` makes it raise `error` with it. Both may be called from any thread, at any time after the function returned, except from inside a native function. In a threaded build they wake the process. In a host-driven build the process runs at the host's next wait.
- A ticket completes once. Completing an unknown, completed or abandoned ticket returns `LIBBEAM_ERROR_INVALID_STATE` and changes nothing.
- If the waiting process exits, or its Isolate stops, the ticket is **abandoned**. The library's optional `cancel(context, ticket)` callback tells the host, which may stop the work. A later `complete` is refused.
- A process waiting on a ticket counts as waiting on a message. To a host-driven host, which asks `libbeam_engine_next_timer` when to wait again (branch `exp/libbeam-durable-object`), it waits on nothing visible. The host knows the call is pending, because it holds the ticket.

### Threads

In a threaded build, an Isolate runs on one worker at a time, so the functions called for one Isolate never overlap. Functions called for different Isolates can run at the same time on different workers. A library's context must allow that. In a host-driven build every function runs on the host's thread, inside a wait. A function must not wait on anything that needs the Isolate to run, since nothing else runs while it does: that is what `pending` is for.

### Invariants

- No native code runs that the host didn't define and grant.
- Hosts never hold a pointer to a term. Everything crosses as copied bytes.
- No pid, reference, port or fun reaches a host or comes back from one.
- A native function never calls back into libbeam beyond its call handle.
- A ticket completes at most once, and never after it was abandoned.
- An Isolate's memory limit covers everything natives return to it.

## Testing

- **Unit tests, in threaded and host-driven builds:** define, grant, bind, return, raise and pending; completion from another thread; abandonment on exit and on stop; refusal of an ungranted name, a wrong module, a non-data argument or result, and a double answer.
- **Fixtures:** a stub module like `midgard_sqlite`, and OTP's `crypto` stubs bound to a small test library, to show an existing NIF module loading unchanged.
- **Fuzzing:** the external term format decoder for host results, with the existing fuzz replay corpus.

## Drawbacks

- **Copying.** Every call encodes and decodes its arguments and result. That is cheap next to a SQL query or an RPC, and expensive for a hot function on large terms.
- **No `enif_*`.** Existing NIF C code must be rewritten against bytes, though its Erlang side loads unchanged.
- **A wider engine.** libbeam has kept the host out of Isolates. This lets the host in, by name.

## Alternatives

### Load real NIFs

It would run every NIF library unchanged, and would let any shipment run any native code. The embedder couldn't control what runs in its process, and WebAssembly couldn't load shared objects anyway.

### Synthetic host modules

The host could define whole modules, with no Erlang stubs at all. That is simpler for one function, but there would be nowhere for docs, specs and Erlang-side argument checks to live. It also wouldn't help existing NIF modules, which already have stubs and an `on_load`.

### A term API like `erl_nif`

Raw terms and `enif_make_*` functions would avoid copying. They would expose libbeam's term representation and garbage collector to every host, across C, Rust and JavaScript. External term format is a stable contract every language already has a codec for. A term API can come later, for hot paths, beside it.

### Messages to a host port

The host could appear as a registered process that Erlang sends requests to and receives answers from. Every call, even a synchronous SQL query, would then be a message round trip through the host's event loop. Guest code would also match references by hand.

### Do nothing

Each host keeps patching libbeam with its own BIFs, as `capability_denials.def` already lists, and NIF libraries stay unavailable.

## Prior art

- **`erl_nif`:** the binding of stubs at `load_nif`, the library's module (`ERL_NIF_INIT`), and `load` with load info, kept here; raw terms and shared objects, left out.
- **AtomVM:** compiles its NIFs into the VM and resolves them by name, with no dynamic loading. That is the same trust model, fixed at build time instead of chosen by the embedder.
- **WebAssembly imports and the component model:** a guest calls named functions its host supplies, with values copied across a typed boundary. Here the names are Erlang's and the encoding is external term format.
- **Lua's and V8's embedding APIs:** the host registers named functions in each state or context it creates, and decides which contexts get which.

## Unresolved questions

- Whether `libbeam_native_raise` should also allow `throw` and `exit`, or only `error`.
- What reduction cost per byte keeps a busy native function from starving its Isolate without making cheap calls dear.
- Whether a library should be able to serve several modules, as some NIF libraries back a module and its helpers.
- Whether a module whose library isn't granted should load with `not_loaded` stubs instead of being published unavailable, so it can say what is missing.

## Future possibilities

- **Resources:** opaque terms that stand for host objects (a cursor, a connection), with a destructor libbeam calls when the last reference is collected or the Isolate stops.
- **A term API** for hot paths, beside external term format.
- **Libraries for OTP's NIF modules,** such as `crypto` on `aws-lc` or WebCrypto, so libraries that need them run unchanged.
