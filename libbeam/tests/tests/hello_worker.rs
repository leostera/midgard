// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! A real Elixir application on libbeam: the hello_worker snapshot (its
//! worker SDK, Jason and its packer) built into a bundle with the Elixir on
//! the PATH, twice, at test time, and its whole static closure run in an
//! Isolate. BoundaryWorker exercises the SDK's failure paths.
//!
//! Loading the closure takes seconds, so most tests share one Worker, as
//! jobs on the thread that owns it; the tests that check reclamation and the
//! default budget make their own.

use libbeam::{Engine, ErrorCode, Isolate, IsolateOptions, OnLoad};
use libbeam_tests::engine::{DEADLINE, engine, shutdown};
use libbeam_tests::{run, run_program, source};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
use std::panic::{AssertUnwindSafe, catch_unwind, resume_unwind};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;
use std::sync::mpsc;

const MIB: usize = 1024 * 1024;

/// What the Elixir builds produce, once per test run.
struct Built {
    bundle: PathBuf,
    repeat: PathBuf,
    boundary_worker: PathBuf,
}

fn elixir(args: &[&Path]) {
    // Command finds programs, not Windows batch files, by bare name.
    let program = if cfg!(windows) { "elixir.bat" } else { "elixir" };
    let run = run(Command::new(program).args(args).env("ERL_COMPILER_OPTIONS", "deterministic"));
    assert!(run.success(), "elixir {args:?} failed: {}", run.output());
}

fn built() -> &'static Built {
    static BUILT: OnceLock<Built> = OnceLock::new();
    BUILT.get_or_init(|| {
        let directory = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("hello_worker-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&directory);
        std::fs::create_dir_all(directory.join("sdk_boundary")).unwrap();
        let built = Built {
            bundle: directory.join("hello_worker.bundle"),
            repeat: directory.join("hello_worker_repeat.bundle"),
            boundary_worker: directory.join("sdk_boundary/Elixir.BoundaryWorker.beam"),
        };
        let script = source("libbeam/tests/fixtures/hello_worker/build.exs");
        let sources = source("libbeam/tests/fixtures/hello_worker");
        let compile = directory.join("compile.exs");
        std::fs::write(
            &compile,
            "[output | sources] = System.argv()\n\
             {:ok, _, _} = Kernel.ParallelCompiler.compile_to_path(sources, output, return_diagnostics: true)\n",
        )
        .unwrap();
        let sdk = [
            "sdk_boundary_worker.ex",
            "hello_worker/midgard/worker.ex",
            "hello_worker/midgard/protocol.ex",
            "hello_worker/midgard/request.ex",
        ]
        .map(|file| source(&format!("libbeam/tests/fixtures/{file}")));
        std::thread::scope(|scope| {
            scope.spawn(|| elixir(&[&script, &sources, &built.bundle]));
            scope.spawn(|| elixir(&[&script, &sources, &built.repeat]));
            scope.spawn(|| {
                let output = directory.join("sdk_boundary");
                let mut args: Vec<&Path> = vec![&compile, &output];
                args.extend(sdk.iter().map(PathBuf::as_path));
                elixir(&args);
            });
        });
        built
    })
}

fn sha256(bytes: &[u8]) -> String {
    Sha256::digest(bytes).iter().map(|byte| format!("{byte:02x}")).collect()
}

/// An `LBAPP001` bundle: a JSON manifest, then named modules.
struct Bundle {
    manifest: Value,
    modules: BTreeMap<String, Vec<u8>>,
}

struct Reader<'a>(&'a [u8]);

impl<'a> Reader<'a> {
    fn bytes(&mut self, count: usize) -> Result<&'a [u8], String> {
        if count > self.0.len() {
            return Err("truncated bundle".into());
        }
        let (taken, rest) = self.0.split_at(count);
        self.0 = rest;
        Ok(taken)
    }

    fn integer(&mut self, width: usize) -> Result<usize, String> {
        Ok(self.bytes(width)?.iter().fold(0, |value, byte| value << 8 | usize::from(*byte)))
    }
}

fn parse_bundle(bytes: &[u8]) -> Result<Bundle, String> {
    let mut input = Reader(bytes);
    if input.bytes(8)? != b"LBAPP001" {
        return Err("wrong format".into());
    }
    let manifest_size = input.integer(4)?;
    if manifest_size > MIB {
        return Err("oversized manifest".into());
    }
    let manifest = serde_json::from_slice(input.bytes(manifest_size)?).map_err(|e| e.to_string())?;
    let count = input.integer(4)?;
    if count == 0 || count > 4096 {
        return Err("invalid module count".into());
    }
    let mut modules = BTreeMap::new();
    let mut total = 0;
    for _ in 0..count {
        let length = input.integer(2)?;
        let name = String::from_utf8(input.bytes(length)?.to_vec()).map_err(|e| e.to_string())?;
        let size = input.integer(4)?;
        if name.is_empty() || size == 0 || size > 64 * MIB - total {
            return Err("invalid module record".into());
        }
        total += size;
        if modules.insert(name, input.bytes(size)?.to_vec()).is_some() {
            return Err("duplicate module".into());
        }
    }
    if !input.0.is_empty() {
        return Err("trailing bytes".into());
    }
    Ok(Bundle { manifest, modules })
}

fn bundle() -> &'static Bundle {
    static BUNDLE: OnceLock<Bundle> = OnceLock::new();
    BUNDLE.get_or_init(|| parse_bundle(&std::fs::read(&built().bundle).unwrap()).unwrap())
}

#[test]
fn independent_builds_produce_identical_bundles() {
    let built = built();
    assert_eq!(sha256(&std::fs::read(&built.bundle).unwrap()), sha256(&std::fs::read(&built.repeat).unwrap()));
}

/// A snapshot of the real sibling project, not a replacement application.
#[test]
fn unchanged_worker_sdk_jason_and_packer_sources() {
    let sources = [
        ("app/greeter.ex", "dd028bc6a5c8b7d965905d6baab2a47910f9fd1e416f29a2127f51c50aa2d028"),
        ("app/hello_worker.ex", "d3a99918aeace1055c5b41355827b3c1fe1a84c42edbcb8b3b3a69e7c1b92a5a"),
        ("jason/codegen.ex", "825cfa6ecf2fb91f8e285e8a9af91ed0679d08839dfab00339d27b6c310df70c"),
        ("jason/decoder.ex", "592372fb9b69ae0095a66a53a05e557416e1bc85f91ba7641a17e78c53d4e5e9"),
        ("jason/encode.ex", "9e8551342f2df4c15f929856bc26f13b9a8bdd49c07092dd6d4702f0cdda782b"),
        ("jason/encoder.ex", "8398c2e091bcd1853348221208eee145f2840552a9cf51f11183b36e0192bb39"),
        ("jason/formatter.ex", "99ee20b490a72990711fd169d92c4a3e30fed868feabeda24a4b376cfdb550d3"),
        ("jason/fragment.ex", "41c4676bc50827ffd10b0fe5d104549e27af4d6c0699fb7325df55337cd0a3a6"),
        ("jason/helpers.ex", "a5e925022ce35d92d179e334d214ffedcc6b1f23b2e4795307b4d35be3ac0f9a"),
        ("jason/jason.ex", "83061d55899b1d3afe4aa2b2968acefd57253419e57022c24e0455d953e9a331"),
        ("jason/ordered_object.ex", "beee914d382826d3839e2e83a85d9cacac7d548409f78d4234ae15ce2577900f"),
        ("jason/sigil.ex", "c5d69419ca806dd870fce232a873779af9ecc350f92b9abd6e5e7116e386bc28"),
        ("midgard/protocol.ex", "625db673d5c111d685a115fef1e30a0031c0ddbe48d02ea4dcdfed2371e59732"),
        ("midgard/request.ex", "42dbd03f09c9315623da709a0011bbabdb3a0c1c7e5c1c067937f175ded37fd4"),
        ("midgard/worker.ex", "f5888db27064089cc5bda24ad202314634c3b9d9a7ab0ec8969ecb638ba67098"),
        ("packer/artifact.ex", "b8faa724a8b99b46dbc0b28c27fdaad4ca0a7adeabc01ee7d0155d23c39f7e24"),
        ("packer/json.ex", "e1db271341c58ecd6d7ba3eb54a78ce9e0f6e28846d5fab54004a879c3abfd08"),
        ("packer/profile.ex", "83b473d3515585f435f98be33a41867ec1e25907922c00f06e4e7b73607e4785"),
        ("packer/verifier.ex", "a2c8db0a5855b23700f432e5ab5d7fff12f5186f556a63ac095e28d92b91f67a"),
    ];
    for (file, digest) in sources {
        let bytes = std::fs::read(source(&format!("libbeam/tests/fixtures/hello_worker/{file}"))).unwrap();
        assert_eq!(sha256(&bytes), digest, "{file}");
    }
}

#[test]
fn rejects_truncated_and_trailing_bundle_data() {
    let bytes = std::fs::read(&built().bundle).unwrap();
    assert!(parse_bundle(&bytes[..7]).is_err());
    assert!(parse_bundle(&bytes[..bytes.len() - 1]).is_err());
    let mut longer = bytes.clone();
    longer.push(b'x');
    assert!(parse_bundle(&longer).is_err());
}

/// The module names a hex-encoded atom line names.
fn unhex(hex: &str) -> String {
    let bytes: Vec<u8> = (0..hex.len()).step_by(2).map(|i| u8::from_str_radix(&hex[i..i + 2], 16).unwrap()).collect();
    String::from_utf8(bytes).unwrap()
}

#[test]
fn exact_application_identity_and_complete_static_closure() {
    let data = bundle();
    let manifest = &data.manifest;
    assert_eq!(manifest["format"], "midgard.beam");
    assert_eq!(manifest["format_version"], 1);
    assert_eq!(manifest["application"], "hello_worker");
    assert_eq!(
        manifest["entrypoint"],
        json!({"module": "Elixir.HelloWorker", "function": "__midgard_call__", "arity": 1, "protocol": "midgard.bytes.v1"})
    );
    let roots = manifest["modules"].as_array().unwrap();
    assert_eq!(roots.len(), 32);
    let dependencies = manifest["dependencies"].as_array().unwrap();
    assert_eq!(dependencies.len(), 2);
    assert_eq!((&dependencies[0]["app"], &dependencies[0]["version"]), (&json!("jason"), &json!("1.4.5")));
    assert_eq!((&dependencies[1]["app"], &dependencies[1]["version"]), (&json!("midgard"), &json!("0.1.0")));
    let mut names = BTreeSet::new();
    for module in roots {
        let name = module["name"].as_str().unwrap();
        assert!(names.insert(name), "{name} twice");
        let beam = data.modules.get(name).unwrap_or_else(|| panic!("{name} is not in the bundle"));
        assert_eq!(module["path"], format!("modules/{name}.beam"));
        assert_eq!(module["size"], beam.len());
        assert_eq!(module["sha256"], sha256(beam));
    }
    for name in [
        "Elixir.HelloWorker",
        "Elixir.HelloWorker.Greeter",
        "Elixir.Midgard.Protocol",
        "Elixir.Midgard.Request",
        "Elixir.Midgard.Worker",
        "Elixir.Jason",
        "Elixir.Jason.Decoder",
    ] {
        assert!(names.contains(name), "{name} is not a root");
    }
    assert!(data.modules.len() > names.len());
    for name in ["Elixir.URI", "Elixir.Enum", "Elixir.Dict"] {
        assert!(data.modules.contains_key(name), "{name} is not in the closure");
    }
    assert!(!data.modules.contains_key("Dict"));

    // libbeam's own reader: every module decodes, is named what the bundle
    // says, and imports only `erlang` or modules in the bundle.
    let directory = tempfile::tempdir().unwrap();
    let mut paths = Vec::new();
    for (i, beam) in data.modules.values().enumerate() {
        let path = directory.path().join(format!("{i}.beam"));
        std::fs::write(&path, beam).unwrap();
        paths.push(path);
    }
    let probe = run_program("core_metadata_probe", &paths);
    assert!(probe.success(), "{}", probe.output());
    let mut files = probe.stdout.split("FILE ").skip(1);
    for name in data.modules.keys() {
        let lines = files.next().expect("one report per module");
        let atom = lines.lines().find_map(|line| line.strip_prefix("ATOM 1 ")).expect("a module name");
        assert_eq!(unhex(atom), *name);
        for import in lines.lines().filter_map(|line| line.strip_prefix("IMPORT_NAME ")) {
            let dependency = unhex(import.split(' ').next().unwrap());
            assert!(dependency == "erlang" || data.modules.contains_key(&dependency), "{name} imports {dependency}");
        }
    }
    assert!(files.next().is_none());
}

/// A worker request in the midgard.bytes.v1 wire format.
fn request(method: &str, path: &str, query: &str, body: &[u8], headers: &[(&[u8], &[u8])]) -> Vec<u8> {
    let u16 = |value: usize| u16::try_from(value).expect("a test wire length").to_be_bytes();
    let mut bytes = vec![1, u8::try_from(method.len()).unwrap()];
    bytes.extend(u16(path.len()));
    bytes.extend(u16(query.len()));
    bytes.push(u8::try_from(headers.len()).unwrap());
    bytes.extend(u16(body.len()));
    bytes.extend_from_slice(method.as_bytes());
    bytes.extend_from_slice(path.as_bytes());
    bytes.extend_from_slice(query.as_bytes());
    for (name, value) in headers {
        bytes.push(u8::try_from(name.len()).unwrap());
        bytes.extend(u16(value.len()));
        bytes.extend_from_slice(name);
        bytes.extend_from_slice(value);
    }
    bytes.extend_from_slice(body);
    bytes
}

fn get(path: &str, query: &str) -> Vec<u8> {
    request("GET", path, query, &[], &[])
}

fn post(path: &str, body: &[u8]) -> Vec<u8> {
    request("POST", path, "", body, &[])
}

fn with_header(name: &[u8], value: &[u8]) -> Vec<u8> {
    request("GET", "/hello", "", &[], &[(name, value)])
}

fn response(status: u16, body: &[u8]) -> Vec<u8> {
    let mut bytes = vec![2];
    bytes.extend(status.to_be_bytes());
    bytes.extend(u16::try_from(body.len()).unwrap().to_be_bytes());
    bytes.extend_from_slice(body);
    bytes
}

fn hello(name: &str) -> Vec<u8> {
    response(200, format!("Hello, {name}!\n").as_bytes())
}

fn worker_error() -> Vec<u8> {
    response(400, b"worker error\n")
}

fn not_found() -> Vec<u8> {
    response(404, b"Not found\n")
}

fn load_bundle(isolate: &mut Isolate) {
    let modules: Vec<&[u8]> = bundle().modules.values().map(Vec::as_slice).collect();
    isolate.load_modules(&modules, OnLoad::DeferDeniedNif).unwrap_or_else(|e| panic!("cannot load the bundle: {e}"));
}

/// Stops `isolate`, waits for it, and checks it holds nothing and kept its limits.
fn reclaim(isolate: &mut Isolate, memory_limit: usize) {
    let mut receipt = isolate.stop().unwrap();
    assert!(matches!(receipt.wait(std::time::Duration::from_secs(60)), Some(Ok(()))));
    let usage = isolate.resource_usage().unwrap();
    assert!(usage.closed);
    assert_eq!(usage.memory_current, 0);
    assert_eq!(usage.memory_limit_bytes, memory_limit);
    assert_eq!(usage.invocation_work_limit, 10_000_000);
}

/// The bundle and BoundaryWorker in an Isolate with room for diagnostics.
struct Worker {
    engine: Option<Engine>,
    isolate: Option<Isolate>,
    started: bool,
}

const WORKER_MEMORY: usize = 512 * MIB;

impl Worker {
    fn new() -> Worker {
        let engine = engine();
        // A finite override keeps closure admission apart from the default
        // budget, which closure_fits_default_memory_budget checks.
        let options = IsolateOptions { memory_limit_bytes: Some(WORKER_MEMORY), ..IsolateOptions::default() };
        let mut isolate = engine.create_isolate(&options).unwrap();
        load_bundle(&mut isolate);
        let boundary = std::fs::read(&built().boundary_worker).unwrap();
        isolate.load_modules(&[&boundary], OnLoad::Reject).unwrap();
        Worker { engine: Some(engine), isolate: Some(isolate), started: false }
    }

    fn engine(&self) -> &Engine {
        self.engine.as_ref().unwrap()
    }

    fn settle_entry(&mut self, entry: &str, input: &[u8]) -> Result<Vec<u8>, libbeam::Error> {
        let isolate = self.isolate.as_mut().unwrap();
        let call = if self.started {
            isolate.call(entry, "__midgard_call__", input)
        } else {
            isolate.start(entry, "__midgard_call__", input)
        };
        self.started = true;
        let mut call = call?;
        match call.wait(DEADLINE) {
            Some(outcome) => outcome.map(<[u8]>::to_vec),
            None => panic!("the call didn't settle within {DEADLINE:?}"),
        }
    }

    fn settle(&mut self, input: &[u8]) -> Result<Vec<u8>, libbeam::Error> {
        self.settle_entry("Elixir.HelloWorker", input)
    }

    /// A HelloWorker request's response.
    fn invoke(&mut self, input: &[u8]) -> Vec<u8> {
        self.settle(input).unwrap_or_else(|e| panic!("the call failed: {e}"))
    }

    /// A BoundaryWorker request's response.
    fn boundary(&mut self, input: &[u8]) -> Vec<u8> {
        self.settle_entry("Elixir.BoundaryWorker", input).unwrap_or_else(|e| panic!("the call failed: {e}"))
    }
}

type Job = Box<dyn FnOnce(&mut Worker) + Send>;

/// Runs `job` on the shared Worker's thread, one job at a time, and returns
/// what it returns; a failing job fails the calling test. The Worker lives
/// as long as the test process.
fn shared<R: Send + 'static>(job: impl FnOnce(&mut Worker) -> R + Send + 'static) -> R {
    static JOBS: OnceLock<mpsc::Sender<Job>> = OnceLock::new();
    let jobs = JOBS.get_or_init(|| {
        let (sender, receiver) = mpsc::channel::<Job>();
        std::thread::spawn(move || {
            let mut worker = Worker::new();
            for job in receiver {
                job(&mut worker);
            }
            // Never reached: the test process exits with the Worker alive.
            std::mem::forget(worker);
        });
        sender
    });
    let (done, outcome) = mpsc::channel();
    let job: Job = Box::new(move |worker| {
        let _ = done.send(catch_unwind(AssertUnwindSafe(|| job(worker))));
    });
    jobs.send(job).expect("the shared Worker's thread is running");
    match outcome.recv().expect("the shared Worker finished the job") {
        Ok(result) => result,
        Err(panic) => resume_unwind(panic),
    }
}

impl Drop for Worker {
    fn drop(&mut self) {
        if std::thread::panicking() {
            return;
        }
        reclaim(self.isolate.as_mut().unwrap(), WORKER_MEMORY);
        drop(self.isolate.take());
        shutdown(self.engine.take().unwrap());
    }
}

/// Also the check that a Worker with the whole closure is reclaimed.
#[test]
fn default_greeting() {
    assert_eq!(Worker::new().invoke(&get("/hello", "")), hello("world"));
}

#[test]
fn closure_fits_default_memory_budget() {
    let engine = engine();
    {
        let mut peer = libbeam_tests::engine::isolate(&engine);
        load_bundle(&mut peer);
        let mut call = peer.start("Elixir.HelloWorker", "__midgard_call__", &get("/hello", "")).unwrap();
        assert!(matches!(call.wait(std::time::Duration::from_secs(60)), Some(Ok(result)) if result == hello("world")));
        drop(call);
        reclaim(&mut peer, 256 * MIB);
    }
    shutdown(engine);
}

#[test]
fn query_string_decoding() {
    shared(|worker| {
        assert_eq!(worker.invoke(&get("/hello", "name=Leo")), hello("Leo"));
        assert_eq!(worker.invoke(&get("/hello", "name=")), hello(""));
        assert_eq!(worker.invoke(&get("/hello", "name=a+b")), hello("a b"));
    });
}

#[test]
fn regex_input_boundaries() {
    shared(|worker| {
        assert_eq!(worker.invoke(&with_header(b"x-test", b"value")), hello("world"));
        for name in [&b""[..], b"x_test", b"X-Test", "x-é".as_bytes()] {
            assert_eq!(worker.invoke(&with_header(name, b"value")), worker_error(), "{name:?}");
        }
    });
}

#[test]
fn real_jason_json() {
    shared(|worker| {
        assert_eq!(
            worker.invoke(&post("/json", br#"{"name":"Leo"}"#)),
            response(200, br#"{"greeting":"Hello, Leo!\n"}"#)
        );
        assert_eq!(
            worker.invoke(&post("/json", br#"{"name":"a\"b"}"#)),
            response(200, br#"{"greeting":"Hello, a\"b!\n"}"#)
        );
    });
}

#[test]
fn invalid_json_missing_and_non_string_names() {
    shared(|worker| {
        for body in ["", "{", "{}", "null", "[]", r#"{"name":3}"#, r#"{"name":null}"#] {
            assert_eq!(worker.invoke(&post("/json", body.as_bytes())), response(400, b"Invalid JSON\n"), "{body}");
        }
    });
}

#[test]
fn binary_echo_and_body_boundary() {
    shared(|worker| {
        let bytes: Vec<u8> = (0..32768u32).map(|i| i as u8).collect();
        assert_eq!(worker.invoke(&post("/echo", &bytes)), response(200, &bytes));
        assert_eq!(worker.invoke(&post("/echo", b"")), response(200, b""));
        let mut longer = bytes.clone();
        longer.push(b'x');
        assert_eq!(worker.invoke(&post("/echo", &longer)), worker_error());
    });
}

#[test]
fn missing_routes_and_wrong_methods() {
    shared(|worker| {
        for path in ["/missing", "/json", "/echo"] {
            assert_eq!(worker.invoke(&get(path, "")), not_found(), "{path}");
        }
        assert_eq!(worker.invoke(&post("/hello", b"")), not_found());
    });
}

#[test]
fn malformed_protocol() {
    shared(|worker| {
        let valid = get("/hello", "");
        for length in 0..valid.len() {
            assert_eq!(worker.invoke(&valid[..length]), worker_error(), "first {length} bytes");
        }
        let mut longer = valid.clone();
        longer.push(b'x');
        assert_eq!(worker.invoke(&longer), worker_error());
        let mut version = valid.clone();
        version[0] = 3;
        assert_eq!(worker.invoke(&version), worker_error());
        assert_eq!(worker.invoke(&request("get", "/hello", "", &[], &[])), worker_error());
        assert_eq!(worker.invoke(&get("hello", "")), worker_error());
    });
}

/// 64 KiB is the most a call carries: the worker sees that and refuses it as
/// a protocol error; one byte more and libbeam refuses the call itself.
#[test]
fn transport_boundary_is_distinct_from_protocol_errors() {
    shared(|worker| {
        assert_eq!(worker.invoke(&vec![b'x'; 65536]), worker_error());
        assert_eq!(worker.settle(&vec![b'x'; 65537]).unwrap_err().code, ErrorCode::Limit);
        assert_eq!(worker.invoke(&get("/hello", "")), hello("world"));
    });
}

#[test]
fn method_path_and_query_boundaries() {
    shared(|worker| {
        let x = |count: usize| "x".repeat(count);
        assert_eq!(worker.invoke(&request(&"G".repeat(16), "/hello", "", &[], &[])), not_found());
        assert_eq!(worker.invoke(&request(&"G".repeat(17), "/hello", "", &[], &[])), worker_error());
        assert_eq!(worker.invoke(&request("", "/hello", "", &[], &[])), worker_error());
        assert_eq!(worker.invoke(&get(&format!("/{}", x(2047)), "")), not_found());
        assert_eq!(worker.invoke(&get(&format!("/{}", x(2048)), "")), worker_error());
        assert_eq!(worker.invoke(&get("", "")), worker_error());
        assert_eq!(worker.invoke(&get("/hello", &format!("name={}", x(2043)))), hello(&x(2043)));
        assert_eq!(worker.invoke(&get("/hello", &format!("name={}", x(2044)))), worker_error());
    });
}

#[test]
fn header_count_size_and_syntax_boundaries() {
    shared(|worker| {
        let headers = |list: &[(&[u8], &[u8])]| request("GET", "/hello", "", &[], list);
        let mut many: Vec<(&[u8], &[u8])> = vec![(b"x", b"v"); 32];
        assert_eq!(worker.invoke(&headers(&many)), hello("world"));
        many.push((b"x", b"v"));
        assert_eq!(worker.invoke(&headers(&many)), worker_error());
        assert_eq!(worker.invoke(&with_header(&[b'x'; 128], b"")), hello("world"));
        assert_eq!(worker.invoke(&with_header(&[b'x'; 129], b"")), worker_error());
        for name in [&b""[..], b"X", b"bad name", b"bad\rname"] {
            assert_eq!(worker.invoke(&with_header(name, b"v")), worker_error(), "{name:?}");
        }
        for value in [&b"bad\rvalue"[..], b"bad\nvalue"] {
            assert_eq!(worker.invoke(&with_header(b"x", value)), worker_error(), "{value:?}");
        }
        assert_eq!(worker.invoke(&with_header(b"x", &[b'v'; 4096])), hello("world"));
        assert_eq!(worker.invoke(&with_header(b"x", &[b'v'; 4097])), worker_error());
        let (long, longer) = (vec![b'v'; 4096], vec![b'v'; 4088]);
        assert_eq!(worker.invoke(&headers(&[(b"x", &long), (b"y", &longer)])), hello("world"));
        let longest = vec![b'v'; 4089];
        assert_eq!(worker.invoke(&headers(&[(b"x", &long), (b"y", &longest)])), worker_error());
        let valid = with_header(b"x", b"v");
        assert_eq!(worker.invoke(&valid[..valid.len() - 1]), worker_error());
    });
}

#[test]
fn repeated_mixed_requests() {
    shared(|worker| {
        for _ in 0..40 {
            assert_eq!(worker.invoke(&get("/hello", "name=again")), hello("again"));
            assert_eq!(worker.invoke(&post("/json", b"bad")), response(400, b"Invalid JSON\n"));
            assert_eq!(worker.invoke(&post("/echo", b"owned")), response(200, b"owned"));
        }
    });
}

#[test]
fn two_isolates_share_an_engine_not_application_state() {
    let mut worker = Worker::new();
    let mut peer = libbeam_tests::engine::isolate(worker.engine());
    load_bundle(&mut peer);
    let mut pending = peer.start("Elixir.HelloWorker", "__midgard_call__", &get("/hello", "name=peer")).unwrap();
    assert_eq!(worker.invoke(&post("/echo", b"first")), response(200, b"first"));
    assert!(matches!(pending.wait(DEADLINE), Some(Ok(result)) if result == hello("peer")));
    drop(pending);
    reclaim(&mut peer, 256 * MIB);
    drop(peer);
    assert_eq!(worker.invoke(&get("/hello", "")), hello("world"));
}

#[test]
fn sdk_callback_exception_becomes_500_and_allows_reuse() {
    shared(|worker| {
        assert_eq!(worker.boundary(&get("/raise", "")), response(500, b"worker error\n"));
        assert_eq!(worker.boundary(&get("/ok", "")), response(200, b"still usable\n"));
    });
}

#[test]
fn sdk_invalid_callback_response_becomes_500_and_allows_reuse() {
    shared(|worker| {
        assert_eq!(worker.boundary(&get("/invalid", "")), response(500, b"worker error\n"));
        assert_eq!(worker.boundary(&get("/ok", "")), response(200, b"still usable\n"));
    });
}

#[test]
fn sdk_rescue_cannot_convert_a_host_denial_into_500() {
    shared(|worker| {
        let denied = worker.settle_entry("Elixir.BoundaryWorker", &get("/deny", "")).unwrap_err();
        assert_eq!(denied.code, ErrorCode::CapabilityDenied);
        assert_eq!(denied.message, "erlang:load_nif/2 denied: NATIVE_LIBRARY");
        assert_eq!(worker.boundary(&get("/ok", "")), response(200, b"still usable\n"));
    });
}
