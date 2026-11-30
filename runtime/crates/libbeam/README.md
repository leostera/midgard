# libbeam

Run Erlang, Elixir and Gleam code inside your Rust program, without starting
an Erlang VM. Each Isolate has its own modules, processes and atoms, and its
own memory and work limits, so one runaway call can't take the rest down.

```rust,no_run
use std::time::Duration;
use libbeam::{Engine, EngineOptions, IsolateOptions, OnLoad};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let engine = Engine::new(EngineOptions::default())?;
    let mut isolate = engine.create_isolate(&IsolateOptions::default())?;

    // echo.erl: -module(echo). -export([echo/1]). echo(Input) -> Input.
    let echo = std::fs::read("echo.beam")?;
    isolate.load_modules(&[&echo], OnLoad::Reject)?;

    let mut call = isolate.start("echo", "echo", b"Hello Joe!")?;
    match call.wait(Duration::from_secs(5)) {
        Some(Ok(output)) => println!("{}", String::from_utf8_lossy(output)),
        Some(Err(error)) => eprintln!("the call failed: {error}"),
        None => eprintln!("no answer within 5 seconds"),
    }
    Ok(())
}
```

Building it compiles libbeam from source, so you need a C11 and C++17
compiler. Compile your modules with OTP 29's `erlc`.

libbeam runs a subset of OTP, and checks every module before it loads it.
It isn't a hardened sandbox: run code you trust.

- [The API](https://docs.rs/libbeam): Engines, Isolates, calls, limits and
  virtual time.
- [libbeam itself](https://github.com/leostera/midgard/tree/main/libbeam):
  what it supports, and its C and C++ APIs.
- [`midgard`](https://github.com/leostera/midgard/tree/main/runtime), an HTTP
  server for workers, built on this crate.
