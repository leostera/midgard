use std::io::{IsTerminal, Read, Write};
use std::path::PathBuf;
use std::process::ExitCode;
use std::time::Duration;

use clap::{Args, Parser, Subcommand, ValueEnum};
use midgard::config::{WorkerConfig, WorkerSettings};
use midgard::manifest::Protocol;
use midgard::names::WorkerName;
use midgard::pack::{self, PackOptions, project::ProjectOptions, project::ToolchainOptions};
use midgard::serve::{self, ControlAddress, Runtime, ServeOptions};
use tracing::{error, info, warn};
use tracing_subscriber::EnvFilter;

/// Packs and runs Elixir, Erlang and Gleam workers on libbeam.
#[derive(Parser)]
#[command(name = "midgard", version, propagate_version = true)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand)]
enum Command {
    /// Deploy CONFIG's workers, if given, and serve them until interrupted.
    Serve(ServeArgs),
    /// Check CONFIG: verify each artifact, load each worker and probe it.
    Check(CheckArgs),
    /// Pack a compiled Mix, rebar3 or Gleam project into an artifact, then check it.
    Pack(PackArgs),
}

#[derive(Args)]
struct ServeArgs {
    /// A midgard.json to deploy at startup.
    config: Option<PathBuf>,
    /// Also serve WORKER on ADDRESS (host:port; port 0 picks one).
    #[arg(long, value_name = "ADDRESS=WORKER", value_parser = serve::parse_listen)]
    listen: Vec<midgard::config::SocketConfig>,
    /// Open the control API on unix:PATH, or on host:port with a token.
    #[arg(long, value_name = "ADDRESS", value_parser = ControlAddress::from_str_checked)]
    control: Option<ControlAddress>,
    /// Read the control API's bearer token from PATH instead of MIDGARD_CONTROL_TOKEN.
    #[arg(long, value_name = "PATH")]
    control_token_file: Option<PathBuf>,
    /// libbeam worker threads; 0 means one per CPU.
    #[arg(long, default_value_t = 0)]
    threads: u32,
    /// Memory for uploaded modules, in MiB.
    #[arg(long, value_name = "MIB", default_value_t = 1024)]
    module_cache_mib: usize,
    /// Shut down when stdin closes, as it does when a parent tool exits.
    #[arg(long)]
    exit_on_stdin_close: bool,
    #[command(flatten)]
    log: LogArgs,
}

#[derive(Args)]
struct CheckArgs {
    /// The midgard.json to check.
    config: PathBuf,
    /// libbeam worker threads; 0 means one per CPU.
    #[arg(long, default_value_t = 0)]
    threads: u32,
    #[command(flatten)]
    log: LogArgs,
}

#[derive(Args)]
struct PackArgs {
    /// The project directory.
    #[arg(default_value = ".")]
    project: PathBuf,
    /// The entry module, as an Elixir alias or Erlang atom [default: the application's name].
    #[arg(long, value_name = "MODULE")]
    entry: Option<String>,
    /// The entry function [default: __midgard_call__ for Elixir modules, handle otherwise].
    #[arg(long)]
    function: Option<String>,
    /// The worker protocol: midgard.bytes.v1 or raw.bytes.v1.
    #[arg(long, value_parser = parse_protocol, default_value = "midgard.bytes.v1")]
    protocol: Protocol,
    /// Where to write the artifact [default: PROJECT/APP.midgard].
    #[arg(long, short)]
    output: Option<PathBuf>,
    /// The application to pack, when the project doesn't say.
    #[arg(long)]
    app: Option<String>,
    /// The Mix environment or rebar3 profile [default: $MIX_ENV or dev; default].
    #[arg(long)]
    env: Option<String>,
    /// Pack from directories holding APP/ebin instead of a project's build output.
    #[arg(long = "lib", value_name = "DIR")]
    libs: Vec<PathBuf>,
    /// OTP's root directory [default: ask the erl on PATH].
    #[arg(long, value_name = "DIR")]
    otp_root: Option<PathBuf>,
    /// Elixir's home directory, holding lib/elixir/ebin [default: the elixir on PATH].
    #[arg(long, value_name = "DIR")]
    elixir_root: Option<PathBuf>,
    /// Write the artifact without loading it into libbeam.
    #[arg(long)]
    no_check: bool,
    /// libbeam worker threads for the check; 0 means one per CPU.
    #[arg(long, default_value_t = 0)]
    threads: u32,
    #[command(flatten)]
    log: LogArgs,
}

fn parse_protocol(value: &str) -> Result<Protocol, String> {
    match value {
        "midgard.bytes.v1" => Ok(Protocol::MidgardBytesV1),
        "raw.bytes.v1" => Ok(Protocol::RawBytesV1),
        other => Err(format!("unknown protocol {other:?}; expected midgard.bytes.v1 or raw.bytes.v1")),
    }
}

#[derive(Args)]
struct LogArgs {
    /// Log format on stderr. MIDGARD_LOG filters, as in MIDGARD_LOG=info,midgard::access=warn.
    #[arg(long, value_enum, default_value_t = LogFormat::Text)]
    log_format: LogFormat,
}

#[derive(Clone, Copy, ValueEnum)]
enum LogFormat {
    Text,
    Json,
}

trait FromStrChecked: Sized {
    fn from_str_checked(value: &str) -> Result<Self, String>;
}

impl FromStrChecked for ControlAddress {
    fn from_str_checked(value: &str) -> Result<Self, String> {
        value.parse()
    }
}

/// Logs to stderr. `default` applies unless MIDGARD_LOG says otherwise.
fn init_logging(args: &LogArgs, default: &str) {
    let filter = EnvFilter::try_from_env("MIDGARD_LOG").unwrap_or_else(|_| EnvFilter::new(default));
    let builder = tracing_subscriber::fmt().with_env_filter(filter).with_writer(std::io::stderr);
    match args.log_format {
        LogFormat::Text => builder.with_ansi(std::io::stderr().is_terminal()).init(),
        LogFormat::Json => builder.json().flatten_event(true).init(),
    }
}

fn tokio_runtime() -> tokio::runtime::Runtime {
    tokio::runtime::Builder::new_multi_thread().enable_all().thread_name("midgard-io").build().expect("tokio runtime")
}

fn main() -> ExitCode {
    let cli = Cli::parse();
    let runtime = tokio_runtime();
    let code = match cli.command {
        Command::Serve(args) => {
            init_logging(&args.log, "info");
            runtime.block_on(run_serve(args))
        }
        Command::Check(args) => {
            init_logging(&args.log, "info");
            runtime.block_on(run_check(args))
        }
        Command::Pack(args) => {
            // The check's Engine logs every load and reclaim; pack reports itself.
            init_logging(&args.log, "warn");
            runtime.block_on(run_pack(args))
        }
    };
    runtime.shutdown_timeout(Duration::from_secs(1));
    code
}

fn control_token(args: &ServeArgs) -> Result<Option<String>, String> {
    if let Some(path) = &args.control_token_file {
        let token = std::fs::read_to_string(path).map_err(|e| format!("cannot read {}: {e}", path.display()))?;
        return Ok(Some(token.trim().to_owned()));
    }
    Ok(std::env::var("MIDGARD_CONTROL_TOKEN").ok().filter(|token| !token.is_empty()))
}

async fn run_serve(args: ServeArgs) -> ExitCode {
    if args.config.is_none() && args.control.is_none() {
        error!("nothing to serve: pass a midgard.json, --control, or both");
        return ExitCode::from(2);
    }
    let control_token = match control_token(&args) {
        Ok(token) => token,
        Err(message) => {
            error!("{message}");
            return ExitCode::from(2);
        }
    };
    let options = ServeOptions {
        config: args.config.clone(),
        listen: args.listen.clone(),
        control: args.control.clone(),
        control_token,
        engine_threads: args.threads,
        module_cache_bytes: args.module_cache_mib.saturating_mul(1 << 20),
    };
    let runtime = match Runtime::start(options).await {
        Ok(runtime) => runtime,
        Err(failure) => {
            error!("{failure}");
            return ExitCode::FAILURE;
        }
    };
    let mut stdout = std::io::stdout().lock();
    let _ = writeln!(stdout, "{}", runtime.ready_line());
    let _ = stdout.flush();
    drop(stdout);

    let reason = stop_requested(args.exit_on_stdin_close).await;
    info!(reason, "shutting down");
    tokio::spawn(async {
        if signal().await.is_some() {
            warn!("second signal; exiting now");
            std::process::exit(130);
        }
    });
    runtime.shutdown().await;
    ExitCode::SUCCESS
}

/// Waits for SIGINT, SIGTERM or, when asked, stdin closing.
async fn stop_requested(watch_stdin: bool) -> &'static str {
    let stdin = async {
        if !watch_stdin {
            return std::future::pending().await;
        }
        let (closed, wait) = tokio::sync::oneshot::channel::<()>();
        // A plain thread: a blocked read must not hold up runtime shutdown.
        std::thread::spawn(move || {
            let mut buffer = [0u8; 512];
            let mut stdin = std::io::stdin();
            while matches!(stdin.read(&mut buffer), Ok(n) if n > 0) {}
            let _ = closed.send(());
        });
        let _ = wait.await;
    };
    tokio::select! {
        reason = signal() => reason.unwrap_or("signal"),
        () = stdin => "stdin closed",
    }
}

#[cfg(unix)]
async fn signal() -> Option<&'static str> {
    use tokio::signal::unix::{SignalKind, signal};
    let mut terminate = signal(SignalKind::terminate()).ok()?;
    tokio::select! {
        _ = tokio::signal::ctrl_c() => Some("SIGINT"),
        _ = terminate.recv() => Some("SIGTERM"),
    }
}

#[cfg(not(unix))]
async fn signal() -> Option<&'static str> {
    tokio::signal::ctrl_c().await.ok().map(|()| "ctrl-c")
}

async fn run_check(args: CheckArgs) -> ExitCode {
    let results = match serve::check(&args.config, args.threads).await {
        Ok(results) => results,
        Err(failure) => {
            error!("{failure}");
            return ExitCode::FAILURE;
        }
    };
    let mut failed = false;
    for checked in &results {
        match &checked.outcome {
            Ok(report) => println!(
                "ok     {}  version {}  {} modules, {} bytes  load {:.1} ms{}",
                checked.worker,
                report.version.0.short(),
                checked.modules,
                checked.bytes,
                report.load_ms,
                report.probe_ms.map(|ms| format!(", probe {ms:.1} ms")).unwrap_or_default(),
            ),
            Err(message) => {
                failed = true;
                println!("failed {}  {message}", checked.worker);
            }
        }
    }
    if results.is_empty() {
        println!("no workers to check");
    }
    if failed { ExitCode::FAILURE } else { ExitCode::SUCCESS }
}

async fn run_pack(args: PackArgs) -> ExitCode {
    let options = PackOptions {
        project: ProjectOptions { root: args.project.clone(), app: args.app.clone(), env: args.env.clone(), libs: args.libs.clone() },
        toolchain: ToolchainOptions { otp_root: args.otp_root.clone(), elixir_root: args.elixir_root.clone() },
        entry: args.entry.clone(),
        function: args.function.clone(),
        protocol: Some(args.protocol),
        output: args.output.clone(),
    };
    let packed = match tokio::task::spawn_blocking(move || pack::pack(&options)).await {
        Ok(Ok(packed)) => packed,
        Ok(Err(failure)) => {
            error!("{failure}");
            return ExitCode::FAILURE;
        }
        Err(panic) => {
            error!("packing panicked: {panic}");
            return ExitCode::FAILURE;
        }
    };
    let manifest = &packed.manifest;
    println!(
        "packed {}: {} modules, {} (stripped from {}), {} project",
        packed.path.display(),
        manifest.modules.len(),
        size(manifest.total_bytes()),
        size(packed.original_bytes),
        packed.kind.as_str(),
    );
    if args.no_check {
        return ExitCode::SUCCESS;
    }

    let name = manifest.application.parse::<WorkerName>().unwrap_or_else(|_| "pack".parse().unwrap());
    let worker = WorkerConfig { name, artifact: packed.path.clone(), settings: WorkerSettings::default() };
    let outcome = match serve::check_workers(std::slice::from_ref(&worker), args.threads).await {
        Ok(mut results) => results.pop().map(|checked| checked.outcome).unwrap_or_else(|| Err("nothing was checked".into())),
        Err(failure) => Err(failure.to_string()),
    };
    let entry = &manifest.entrypoint;
    match outcome {
        Ok(report) => {
            let answered = match report.probe_ms {
                Some(_) => format!("{}.{}/1 answered", entry.module, entry.function),
                None => format!("{} workers aren't probed", entry.protocol.as_str()),
            };
            println!("checked: loaded in {:.1} s; {answered}", report.load_ms / 1000.0);
            ExitCode::SUCCESS
        }
        Err(message) => {
            pack::discard(&packed);
            error!("{} doesn't run on libbeam, so it was removed: {message}", packed.path.display());
            ExitCode::FAILURE
        }
    }
}

/// Bytes as Packer prints them: decimal kB or MB with one decimal.
fn size(bytes: usize) -> String {
    if bytes < 1_000_000 { format!("{:.1} kB", bytes as f64 / 1e3) } else { format!("{:.1} MB", bytes as f64 / 1e6) }
}
