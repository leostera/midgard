# RFD0012 - Midgard on Cloudflare

- Feature Name: `midgard-cloudflare`
- Status: Draft
- Author: Leandro Ostera
- Start Date: 2026-12-01
- Updated: 2026-12-01

## Summary

Midgard apps written in Erlang, Elixir or Gleam deploy to Cloudflare as Workers and as Durable Objects, with the `cf` CLI, the way any Workers project does. An npm package carries libbeam compiled to WebAssembly and the code that runs an app's Isolate in a Worker or a Durable Object; `npm create midgard` scaffolds a project in any of the three languages. Inside a Durable Object, an app gets the object's platform from Erlang: its SQLite database, as SQL and as a store of Erlang terms, durable timers, point-in-time restores, its name and calls to other objects. This RFD fixes how those behave, above all when storage writes become atomic and durable and what survives an object's eviction. The `midgard` binary stays the way to run the same apps on your own machines, and the APIs are designed so it can offer the same object model.

## Motivation

The experiment on branch `exp/libbeam-durable-object` ran a libbeam Isolate, compiled to wasm64, in a Durable Object and in local workerd. It served a midgard worker correctly in production: timers, calls side by side in one Isolate, and two requests messaging each other through processes. libbeam is 708 KB of wasm (246 KB gzipped), the Worker starts in 4 ms, and a small app boots in about 15 ms. Cloudflare is now a place midgard apps can run, but only as an experiment:

- **Nothing but the experiment can build or deploy one.** It is a hand-made directory of scripts, a C shim and TypeScript that one person can drive.
- **An app can't use its platform.** A Durable Object's value is its storage, alarms and identity. Today the Isolate can't reach any of them: libbeam has no way for Erlang code to call into the program that embeds it. The only way in is a call, and the only way out is its result.
- **What an app may rely on is undefined.** An object can be evicted at any moment; Cloudflare commits writes in batches and holds responses until writes are durable; time doesn't pass while a Worker runs code. None of this is written down for Erlang code, which assumes processes and timers live until stopped.
- **The self-hosted story is separate.** The `midgard` binary runs workers on your machines (RFD0006). An app written for Cloudflare should run there too, and not be rewritten.

## Goals

- An Erlang, Elixir or Gleam developer creates a project with `npm create midgard`, runs it with `cf dev`, and deploys it with `cf deploy`, without writing JavaScript.
- One app model with two kinds of entry: a **worker** handles requests and keeps nothing; an **object** is a named instance with its own storage.
- An object stores data in its SQLite database from Erlang, as SQL or as Erlang terms, with documented atomicity, durability and failure behavior.
- Durable timers, restores, identity and calls between objects, from Erlang.
- The same APIs in the three languages, implemented once in Erlang with thin Elixir and Gleam wrappers.
- APIs that don't name Cloudflare, so the `midgard` runtime can implement the same object model.

## Non-goals

- **Self-hosted objects now.** The runtime implementing objects is a separate RFD; this one only keeps the APIs portable.
- **Hiding Cloudflare's limits.** An object has 128 MB of memory and one thread. Apps that need more don't fit.
- **Every binding.** KV, R2, D1, Queues, WebSockets and Workflows come later, as more native functions.
- **Durable processes.** Processes are not persisted or migrated. An object's processes live only as long as its Isolate.
- **A security boundary.** libbeam is not one. Durable Objects isolate objects from each other; nothing in this design isolates code within an app.

## Guide-level explanation

### The pieces

Midgard is four things:

- **libbeam**, the engine. It runs BEAM code in Isolates, with threads on a server or driven by its host where there are no threads, as in WebAssembly.
- **Two places to run.** On Cloudflare, an app runs in Workers and Durable Objects (this RFD). On your own machines, the `midgard` binary serves it, with the control API and UI (RFD0006, RFD0011).
- **The SDKs**, on Hex: the request API every worker uses, and the platform API objects use (`midgard_sql`, `midgard_store`, `midgard_alarm`, `midgard_backup`, `midgard_object`).
- **The tools.** The `midgard` binary builds and packs apps (RFD0007). Each ecosystem reaches it through its own front door (RFD0010); npm becomes one more.

### Starting a project

```sh
npm create midgard@latest chat -- --lang elixir
cd chat
npm run dev        # cf dev: builds, packs and serves, and reloads on change
npm run deploy     # cf deploy
```

The project is an ordinary Mix project (or rebar3, or Gleam) with three generated files beside it: `package.json`, `cloudflare.config.ts` and `src/index.ts`. The last is three lines, and nobody edits it.

### A worker and an object

```elixir
# midgard.exs
defmodule Chat.Midgard do
  use Midgard.Project

  def project do
    [
      workers: [chat: [entry: Chat.Edge]],
      objects: [rooms: [entry: Chat.Room]]
    ]
  end
end
```

The worker answers every request. It keeps nothing, so Cloudflare runs as many copies as traffic needs, close to the people sending it. It forwards each room's traffic to that room's object:

```elixir
defmodule Chat.Edge do
  use Midgard.Worker

  def handle_request(%Midgard.Request{path: "/rooms/" <> rest} = request) do
    [room | _] = String.split(rest, "/", parts: 2)
    Midgard.Object.forward(:rooms, room, request)
  end

  def handle_request(_request), do: {404, "Not found\n"}
end
```

An object is one instance per name: every request for room `"lobby"` reaches the same Isolate, wherever it comes from. It has its own SQLite database. On Cloudflare, each object is a Durable Object and its database is the Durable Object's. The `midgard` runtime will fulfill the same API on your own machines, so the code doesn't change:

```elixir
defmodule Chat.Room do
  use Midgard.Object

  # Runs when the object starts, before anything else reaches it.
  def init(_name) do
    Midgard.SQL.query!("""
    CREATE TABLE IF NOT EXISTS messages (
      id INTEGER PRIMARY KEY, author TEXT NOT NULL, body TEXT NOT NULL, at INTEGER NOT NULL)
    """)
    :ok
  end

  def handle_request(%Midgard.Request{method: "POST", body: body}, _room) do
    %{"author" => author, "body" => text} = JSON.decode!(body)
    Midgard.SQL.query!("INSERT INTO messages (author, body, at) VALUES (?, ?, ?)",
      [author, text, System.os_time(:millisecond)])
    {201, "sent\n"}
  end

  def handle_request(%Midgard.Request{method: "GET"}, _room) do
    rows = Midgard.SQL.query!("SELECT author, body FROM messages ORDER BY id DESC LIMIT 50")
    {200, JSON.encode!(for [author, body] <- rows, do: %{author: author, body: body})}
  end
end
```

The `201` reaches the client only once the insert is durable. If the object is evicted a second later, the message is still there, and the next request starts a fresh Isolate that runs `init/1` first.

### Storing terms

When the data is Erlang's own, there's no schema to write:

```elixir
Midgard.Store.put({:member, "ana"}, %{joined: ~U[2026-12-01 10:00:00Z], role: :admin})
{:ok, %{role: :admin}} = Midgard.Store.fetch({:member, "ana"})
Midgard.Store.range({:member, ""}, {:member, <<0xFF>>})   # every member, in term order
Midgard.Store.delete({:member, "ana"})
```

Keys and values are any terms made of data: numbers, atoms, binaries, lists, tuples and maps. Keys sort in Erlang's term order, so a range of keys reads like an `ordered_set`. Pids, references, ports and funs can't be stored: they name things that won't exist after a restart.

### Things that happen later

An object's BEAM timers run only while it is busy (see below), so anything that must happen on its own, hours later, is an alarm:

```elixir
Midgard.Alarm.schedule({:in, :timer.hours(24)}, {:expire, "invite-42"})

def handle_alarm({:expire, invite}, _room) do
  Midgard.Store.delete({:invite, invite})
  :ok
end
```

### Going back in time

Cloudflare keeps 30 days of each object's history. An object can restore itself to a point in that history:

```elixir
{:ok, bookmark} = Midgard.Backup.bookmark_at(~U[2026-11-30 09:00:00Z])
{:ok, undo} = Midgard.Backup.restore(bookmark)   # the object restarts on the old data
```

`undo` restores the data as it was just before, if the restore was a mistake.

### Erlang and Gleam

Erlang uses the modules the Elixir ones wrap: `midgard_sql:query/2`, `midgard_store:put/2`, `midgard_alarm:schedule/2`, with `-behaviour(midgard_object)`. Gleam gets typed versions: `sql.query(db, "SELECT ...", [sql.int(1)], decoder)`, as `sqlight` does.

## Reference-level explanation

### What ships where

| Package | Registry | Holds |
|---|---|---|
| `midgard` (Elixir), `midgard_erlang`, `midgard_gleam` | Hex | The request API and the platform API, in each language |
| The runtime package (name open, see below) | npm | `libbeam.wasm`, the Worker and Durable Object classes, the host bridge, the Vite plugin |
| `create-midgard` | npm | The scaffolder behind `npm create midgard` |
| `midgard` | Homebrew, release archives, crates.io | The binary, which builds and packs apps |

Everything ships at one MAJOR.MINOR from one release, as RFD0010 set out.

### How an app runs on Cloudflare

The runtime package exports two things for `src/index.ts`:

```ts
import { worker, objects } from "midgard-runtime";   // name open
import app from "./app.midgard";                      // the Vite plugin packs it
export const { Rooms } = objects(app);                 // one Durable Object class per object
export default worker(app);
```

A **worker** instantiates libbeam once per Worker (a module-scope global, on its first request), boots one Isolate from the app's shipment, and keeps it while the Worker stays warm. Each request becomes a `midgard.bytes.v1` frame and a call into the Isolate, as in the experiment.

An **object** class does the same per Durable Object: its constructor boots an Isolate inside `blockConcurrencyWhile`, then calls the object's `init/1`. Requests, alarms and calls from other objects become calls into that Isolate.

Calls run side by side as processes. The host drives libbeam's scheduler (`BEAM_HOST_DRIVEN`, built in the experiment): it runs the Isolate until nothing can run, then steps out to the event loop until the next BEAM timer or call deadline, since time doesn't pass while a Worker runs code. A call fails after the object's request timeout, 10 s by default as in the `midgard` runtime.

### When an object runs

This is the contract apps rely on, and the core of the design:

1. **An object runs only while something from outside is in flight:** a request, an alarm, a call from another object, or `init/1`. While at least one is, every process runs normally, BEAM timers included.
2. **When nothing is in flight, the object is suspended.** No process runs and no BEAM timer fires. A timer that comes due while suspended fires at the next event, late. Suspended objects cost nothing to keep, and a timer can't keep one in memory.
3. **A suspended object may be evicted at any moment.** Cloudflare hibernates an idle object after 10 seconds if nothing holds it in memory (no `setTimeout`, I/O or WebSocket), and a suspended object holds nothing. Cloudflare also restarts objects on deploys and runtime updates. Eviction loses every process, every ETS table and every message. Storage survives.
4. **The next event boots a fresh Isolate** and runs `init/1` before anything else reaches it.

So **the Isolate is a cache, and storage is the truth.** Processes are for work within and between requests, not for state that must outlive them. An object idle for more than 10 seconds boots again on its next event, which makes boot time part of every app's latency: about 15 ms for a small app, and 1.2 s today for `hello_worker` shaken.

Workers follow rules 1 and 2. A Worker has no storage and no `init/1`, and Cloudflare may run many copies of it.

### Turns, atomicity and durability

A **turn** is one uninterrupted run of an object's Isolate: from an event (a request arriving, a timer coming due, a pending native call completing) until nothing can run. A turn is synchronous JavaScript, so Cloudflare's rules for writes with no `await` between them apply to it:

- **All the writes of one turn commit atomically,** across every process that ran in it.
- **Every response sent after a turn waits until its writes are durable** (Cloudflare's output gates). A client never sees an answer that depends on a write that could still be lost.
- **Each statement is atomic and immediately visible** to every process in the object. There is one database and one thread.

What a turn doesn't give is **isolation between processes.** libbeam preempts processes by reductions, so two processes can interleave between their statements, within one turn. A read-then-write in one process can lose an update made by another. Erlang's answer applies: one process owns each piece of state, as a `gen_server` does. For writes that must happen together, `midgard_sql:transaction/1` takes a list of statements and runs them in one native call, inside Cloudflare's `transactionSync`. No Erlang code runs between them, and any failure rolls them all back.

A transaction that runs Erlang code, `midgard_sql:transaction(fun() -> ... end)`, would need the host to start the transaction from its event loop and libbeam to run only that process until the fun returns. This is planned for a later phase (see Rollout). The fun could not wait on a message or a timer.

### Native bindings

The platform API reaches the host through native bindings (libbeam [RFD0005](../../libbeam/docs/rfds/RFD0005-native-bindings.md)). Guest code still can't load native code. The program embedding libbeam defines native libraries and grants each Isolate the ones it may use:

- **The SDK modules are ordinary NIF modules.** `midgard_sql`, `midgard_store`'s low level, `midgard_alarm`, `midgard_backup` and `midgard_object` ship in `midgard_erlang` as Erlang code. Each has stub functions and an `on_load` that calls `erlang:load_nif("midgard_platform", 0)`. Elixir and Gleam wrap them.
- **The host answers that `load_nif`.** The runtime package's shim defines `midgard_platform` and its functions. Each forwards to JavaScript, which calls the Durable Object API. Arguments and results cross as external term format and hold only data.
- **What is granted depends on the entry.** An object's Isolate gets storage, alarms, restores and calls. A Worker's gets calls and the environment, so in a Worker `midgard_sql` isn't loaded and its functions raise `not_loaded`. The `midgard` runtime grants what it implements, and later defines the same library in Rust.
- **Synchronous functions answer at once.** SQL, the term store, alarms, identity and the environment do, because the Durable Object APIs behind them are synchronous. A native function blocks the whole Isolate while it runs, which is fine for a Durable Object's SQLite: it's in-process, and answers in microseconds to milliseconds.
- **Asynchronous functions answer later.** Calls to other objects and `fetch` answer `pending`, and the runtime completes the ticket when the Promise settles. The calling process waits inside the call, and the rest of its Isolate keeps running. A process waiting on a ticket keeps the object busy, and the call's deadline still applies.

Apps can add their own: a native library defined in `src/index.ts` and a stub module in the app, for a binding Midgard doesn't cover.

### SQL

```erlang
midgard_sql:query(Sql, Params) -> {ok, [Row]} | {error, {sql, Message}}
midgard_sql:query(Sql, Params, #{columns => true}) -> {ok, {[Column], [Row]}} | {error, ...}
midgard_sql:transaction([{Sql, Params}]) -> {ok, [[Row]]} | {error, {sql, Message}}
```

A row is a list of values in column order. Values cross as follows:

| Erlang | SQLite | Back to Erlang |
|---|---|---|
| integer within ±(2^53 − 1) | `INTEGER` | integer |
| float | `REAL` | float |
| binary (UTF-8) | `TEXT` | binary |
| `{blob, Binary}` | `BLOB` | binary |
| `null` (Elixir: `nil`) | `NULL` | `null` (Elixir: `nil`) |
| `true`, `false` | `INTEGER` 1, 0 | 1, 0 |

Anything else is `badarg`. Binaries bind as `TEXT` because in Elixir they are strings, and `exqlite` binds them the same way. Comparing a `TEXT` column with a `BLOB` parameter never matches, so blobs are explicit. The integer range is what the JavaScript API carries without loss. Larger integers raise `badarg`; store them as terms.

Cloudflare's limits apply and surface as `{error, {sql, Message}}`: statements of at most 100 KB, at most 100 parameters, values and rows of at most 8 MB, and no `BEGIN` or `SAVEPOINT` statements, which is what `transaction/1` is for. Tables whose names start with `_midgard_` belong to Midgard. Apps must not touch them.

### The term store

```erlang
midgard_store:put(Key, Value) -> ok
midgard_store:get(Key) -> {ok, Value} | not_found
midgard_store:delete(Key) -> ok
midgard_store:range(From, To, #{limit => N, reverse => Bool}) -> [{Key, Value}]
```

It is Erlang code over `midgard_sql`, in one table:

```sql
CREATE TABLE IF NOT EXISTS _midgard_store (key BLOB PRIMARY KEY, value BLOB NOT NULL) WITHOUT ROWID
```

- **Keys** are encoded so that SQLite's byte order is Erlang's term order: numbers, then atoms, then tuples, maps, lists and bitstrings, as `sext` does. That makes `range/3` an index scan in term order. Keys compare with exact equality (`=:=`), so `1` and `1.0` are different keys. Unlike in an ETS `ordered_set`, a map can't be a key.
- **Values** are `term_to_binary/2`, compressed above a size threshold.
- **Only data:** a pid, reference, port or fun anywhere in a key or value is `badarg`.
- **Atoms are created on read.** Data written by the app's own code is trusted, and after a restart the atoms it holds may not exist yet.
- **Writes follow the turn rules above,** and a `put` that exceeds the 8 MB row limit is `{error, too_large}`.

Because it is built on SQL, the store works wherever `midgard_sql` does, including a future self-hosted implementation on SQLite. Its atomicity is the same.

### Alarms

```erlang
midgard_alarm:schedule(When, Message) -> {ok, Id}       % When: Unix milliseconds or {in, Milliseconds}
midgard_alarm:cancel(Id) -> ok | not_found
```

A Durable Object has one alarm, so Midgard keeps its own in `_midgard_alarms (id, at, message, attempts)` and sets the object's alarm to the earliest after every turn that changes them. When it fires, the object starts if it wasn't running, runs `init/1`, then calls `handle_alarm(Message, Name)` once for each due alarm, side by side.

An alarm whose handler returns is deleted when the handler's call settles, in the same turn. A handler that finishes within one turn therefore commits its writes and its own deletion together. A handler that raises stays scheduled and is retried with backoff, then dropped after a fixed number of attempts, with a log line each time. Delivery is at least once: a handler that waits on something, and so spans turns, may run again after its writes committed. Such a handler must be idempotent.

### Restores

```erlang
midgard_backup:bookmark() -> {ok, Bookmark}
midgard_backup:bookmark_at(UnixMilliseconds) -> {ok, Bookmark}
midgard_backup:restore(Bookmark) -> {ok, UndoBookmark}
```

These map to Cloudflare's point-in-time recovery. `restore/1` takes effect when the object restarts, which Midgard forces at the end of the current turn: every process dies, calls still in flight fail with 503, and the next event boots on the restored data. It restores the whole database, including the term store and the alarms.

Cloudflare offers no way to read an old version without restoring it. "Reading a backup" therefore means restoring, then using the undo bookmark. These functions are unavailable in local development, where Cloudflare keeps no history.

### Identity and other objects

```erlang
midgard_object:name() -> binary()
midgard_object:call(Namespace, Name, Term) -> {ok, Term} | {error, Reason}   % handled by handle_call/2
midgard_object:forward(Namespace, Name, Request) -> Response                 % handled by handle_request/2
```

`Namespace` is an object from `midgard.exs`. `call/3` sends a term to the named object's `handle_call(Term, Name)` and returns its reply. Terms cross as data only, as above. It is a host completion: the caller's process waits and the rest of its Isolate keeps running. Workers and objects can both call objects.

### Configuration

`midgard.exs` (or `rebar.config`'s `midgard` section, or `gleam.toml`) gains `objects`, next to the `workers` RFD0010 defined. `cloudflare.config.ts` must declare a Durable Object class and binding for each object. The scaffolder writes both, and the runtime package's config helper derives the Cloudflare side from the project. `midgard describe --json`, from the binary, prints the project's workers and objects. Adding an object then means editing only `midgard.exs`.

### The Vite plugin

The runtime package's Vite plugin (`cf dev` and `cf deploy` are built on Vite) asks the binary to build and pack the project. It hands the shipment to the bundle as `./app.midgard`, a binary module. It rebuilds when the project's sources change, then reloads, as `midgard dev` does. It finds the binary the way the other front doors do: the version the project pins, from `MIDGARD_BIN` or a checked download (RFD0010's `midgard_bin`, in JavaScript). A Worker bundle can be 64 MiB uncompressed, so size isn't the limit; memory is.

### Invariants

- The Isolate is a cache, and storage is the truth. Nothing in memory survives an eviction, and no API pretends otherwise.
- A response never depends on a write that could still be lost.
- The writes of one turn commit atomically.
- Stored and transferred terms contain no pids, references, ports or funs.
- A native function never calls back into libbeam.
- App code sees Midgard's APIs, never Cloudflare's. Only the runtime package talks to Cloudflare.
- The three SDKs behave the same, because Elixir and Gleam wrap the Erlang implementation.

### Security and privacy

Each object's storage is private to it, as Cloudflare guarantees. Native libraries are granted per Isolate, and an app gets only the functions its kind of entry needs. Secrets come from the Worker's environment through a native function and are never in the shipment. libbeam remains no security boundary within an app.

### Observability

`logger` and `io` output becomes `console.log` lines through a native function: JSON with the object's name and the request's ID. Workers Logs then show them with the invocation. Native calls record their duration and failures the same way.

### Rollout

1. **libbeam:** the host-driven mode, from the experiment, and native bindings (libbeam RFD0005), with tests in threaded and host-driven builds.
2. **The runtime package and `create-midgard`:** workers and objects serving requests, the Vite plugin, and the three languages, from the experiment's code.
3. **Storage:** `midgard_sql`, `midgard_store` and `midgard_alarm` in the three SDKs, and their native functions.
4. **Between objects:** `midgard_object`, restores, the environment and `fetch`.
5. **Transactions over Erlang code:** `midgard_sql:transaction/1` with a fun.

Apps beyond a few dozen modules need RFD0007's shaking and a libbeam load that doesn't peak at four times what it keeps. `hello_worker` keeps 35 MB after shaking but peaks at 142 MB while loading. Those land independently, before phase 2 reaches users.

## Drawbacks

- **Two implementations of the object model to keep alike,** once the runtime offers objects too, and Cloudflare's shape constrains both: one alarm per object, whole-database restores, 128 MB.
- **Erlang developers need Node** to deploy to Cloudflare, though not to write JavaScript.
- **A synchronous native function stalls the whole Isolate.** That is cheap for SQLite and a trap for anything slower that someone makes synchronous.
- **libbeam lets the host in,** through native libraries, in an engine whose denial list exists to keep native code out.
- **Each object is its own wasm instance and loads its own copy of the app's code,** so objects of a class that share a V8 isolate share its 128 MB. How many fit together is unknown.
- **Objects boot often.** Hibernation after 10 idle seconds is what makes idle objects free, and it means a bursty object pays its boot again and again.

## Rationale and alternatives

### Proposed design

Workers and objects, an Isolate as a cache with storage as the truth, and a small Erlang API over native bindings. This matches what Cloudflare guarantees, says it in BEAM terms, and leaves the runtime free to implement the same contract.

### Expose Cloudflare's JavaScript APIs to Erlang directly

A general bridge that calls any JavaScript function would be less work and cover every binding at once. It would tie every app to Cloudflare, put JavaScript values in Erlang code, and make the turn rules something each app rediscovers. A narrow API can define its behavior. Native bindings leave room for an app's own, defined in `src/index.ts`, as an escape hatch.

### Store terms with Cloudflare's key-value API

SQLite-backed Durable Objects have a synchronous key-value API. Its keys are strings and its values JavaScript values, so terms would need converting both ways, and string order isn't term order. One table over SQL is one mechanism. PITR already covers it, and SQLite exists self-hosted too.

### Encode keys with `term_to_binary`

External term format doesn't sort in term order: small and large integers use different tags, and lengths come before contents. Ranges would come out wrong. Hence an order-preserving encoding.

### A process per Durable Object

Mapping each Erlang process to a Durable Object would make processes durable. Processes are cheap and Durable Objects aren't: every message would cross the network. An object holds an Isolate and many processes, the way a node holds many processes.

### Name the APIs after Cloudflare

`Cloudflare.DurableObject.forward/3` would say plainly where the app runs. The same code is meant to run on the `midgard` runtime too, where nothing is a Durable Object, so it would be misnamed there, or every call would need a second name. Midgard's names describe the model, and each place to run fulfills it. Cloudflare stays visible where it is the fact: the docs and generated config say that each object is a Durable Object, each worker a Worker, and that Cloudflare's limits, pricing and guarantees apply.

### Route in JavaScript

The Worker could pick each request's object in `src/index.ts`, without booting an Isolate. That would make every developer write JavaScript, and split the app's logic in two. Routing in Erlang costs one boot per Worker instance; shaking per entry point makes that small.

### Do nothing

Cloudflare stays an experiment, and midgard apps run only on machines someone operates.

## Prior art

- **Orleans' virtual actors and Akka's cluster sharding:** an actor per key, activated on demand and deactivated when idle, with state persisted outside it. Durable Objects are the same model, and Orleans' rule that activation state is a cache is the one adopted here.
- **Cloudflare's Agents SDK and PartyKit:** stateful servers per name on Durable Objects, with SQL helpers inside the object. They show the shape an app wants. This RFD gives it to BEAM languages.
- **`exqlite` and `sqlight`:** SQLite from Elixir and Gleam. Their value conventions (binaries as `TEXT`, explicit blobs, typed decoders in Gleam) are the ones users will expect.
- **`sext`:** the sortable external term format, Ulf Wiger's order-preserving encoding of Erlang terms, used for the store's keys.
- **Mnesia, DETS and ETS `ordered_set`:** Erlang terms in tables, read in term order. The store is a small, durable cousin, without their distribution or match specs.
- **Popcorn (Elixir in the browser on AtomVM) and Lumen/Firefly:** other routes to BEAM code in WebAssembly. Neither runs OTP's own compiled BEAM files, which libbeam does.

## Unresolved questions

### Decided before acceptance

- **npm names.** `midgard` is taken but dormant since 2022 (7 versions, 28 downloads a month), and could be requested from its owner, as the crate name was. The `@midgard` organization exists. `create-midgard` is free. Which name does the runtime package take?
- **Routing.** Is Erlang routing in the Worker the default, with JavaScript routing as an option, or the reverse?
- **Binaries in SQL.** Do binaries bind as `TEXT`, with `{blob, B}` for blobs, or the reverse?
- **Staying resident.** Should an object be able to stay in memory while idle (a pending `setTimeout` prevents hibernation), trading Cloudflare's idle duration charges and eviction after 70–140 seconds for fewer boots?

### During implementation

- Whether the Durable Object SQL API accepts BigInts, which would lift the ±(2^53 − 1) limit.
- The key encoding's exact form, and how prefix ranges are written.
- Whether objects of one class share a V8 isolate, and so one libbeam Engine and its memory. One wasm instance per V8 isolate, with a libbeam Isolate per object, would save the per-object instance, and code shared between Isolates would save the per-object code.
- The retry schedule and attempt limit for alarms.

### Out of scope

- WebSockets, and hibernation with them.
- KV, R2, D1, Queues and Workflows bindings.
- Placement and jurisdiction of objects.
- Migrating object classes and their storage between app versions.

## Future possibilities

- **WebSockets as processes:** each socket a process in its object, with hibernation as eviction and attachments as the state that survives.
- **Code shared between Isolates,** so many objects of one app cost one copy of its code.
- **Boot from a snapshot:** a booted Isolate's loaded code, saved once per app version, so an object restarts without decoding, verifying and loading every module again.
- **An Ecto adapter** over `midgard_sql`, and `Midgard.Store` as a cache backend.
- **Objects in the `midgard` runtime:** an Isolate per name and SQLite per object on disk, so `midgard dev` runs objects locally and the same app runs self-hosted.
- **Exports** of an object's storage to R2, as backups that can be read without restoring.
