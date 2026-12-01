use std::io::{IsTerminal, Read, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Duration;

use clap::{Args, Parser, Subcommand, ValueEnum};
use midgard::config::{self, WorkerConfig, WorkerSettings};
use midgard::deploy::{self, DeployError, Progress, Shipment};
use midgard::dev::{self, DevEvent, DevOptions};
use midgard::login::{self, LoggedOut, Login};
use midgard::manifest::{Entrypoint, Protocol};
use midgard::names::WorkerName;
use midgard::pack::{self, PackOptions, Packed, project::Project, project::ProjectOptions, project::ToolchainOptions};
use midgard::platform::{self, Credentials, Endpoint};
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
    /// Build, pack and serve a project, and redeploy it whenever its sources change.
    Dev(DevArgs),
    /// Build, pack and check a project, then deploy it to the hosted platform.
    Deploy(DeployArgs),
    /// Sign this machine in to the hosted platform, through the browser.
    Login(LoginArgs),
    /// Revoke the saved sign-in and forget it.
    Logout(LogoutArgs),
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

/// Which project to pack, and how to find its entrypoint and toolchain.
#[derive(Args)]
struct ProjectArgs {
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
}

impl ProjectArgs {
    fn pack_options(&self, output: Option<PathBuf>) -> PackOptions {
        PackOptions {
            project: ProjectOptions {
                root: self.project.clone(),
                app: self.app.clone(),
                env: self.env.clone(),
                libs: self.libs.clone(),
            },
            toolchain: ToolchainOptions { otp_root: self.otp_root.clone(), elixir_root: self.elixir_root.clone() },
            entry: self.entry.clone(),
            function: self.function.clone(),
            protocol: Some(self.protocol),
            output,
        }
    }
}

#[derive(Args)]
struct PackArgs {
    #[command(flatten)]
    source: ProjectArgs,
    /// Where to write the artifact [default: PROJECT/APP.midgard].
    #[arg(long, short)]
    output: Option<PathBuf>,
    /// Write the artifact without loading it into libbeam.
    #[arg(long)]
    no_check: bool,
    /// libbeam worker threads for the check; 0 means one per CPU.
    #[arg(long, default_value_t = 0)]
    threads: u32,
    #[command(flatten)]
    log: LogArgs,
}

#[derive(Args)]
struct DevArgs {
    #[command(flatten)]
    source: ProjectArgs,
    /// Where to serve the worker (host:port; port 0 picks one).
    #[arg(long, value_name = "ADDRESS", default_value = "127.0.0.1:8080")]
    listen: String,
    /// libbeam worker threads; 0 means one per CPU.
    #[arg(long, default_value_t = 0)]
    threads: u32,
    /// Shut down when stdin closes, as it does when a parent tool exits.
    #[arg(long)]
    exit_on_stdin_close: bool,
    #[command(flatten)]
    log: LogArgs,
}

#[derive(Args)]
struct DeployArgs {
    #[command(flatten)]
    source: ProjectArgs,
    /// Deploy this artifact as it is, instead of building and packing PROJECT.
    #[arg(long, value_name = "DIR", conflicts_with = "output")]
    artifact: Option<PathBuf>,
    /// Where to write the artifact [default: PROJECT/APP.midgard].
    #[arg(long, short)]
    output: Option<PathBuf>,
    /// The platform to deploy to. MIDGARD_DEPLOY_TOKEN, or the sign-in saved for it, authorizes the upload.
    #[arg(long, env = "MIDGARD_ENDPOINT", value_name = "URL", default_value = platform::PUBLIC_ENDPOINT, value_parser = parse_endpoint)]
    endpoint: Endpoint,
    /// Upload without loading the artifact into libbeam first.
    #[arg(long)]
    no_check: bool,
    /// libbeam worker threads for the check; 0 means one per CPU.
    #[arg(long, default_value_t = 0)]
    threads: u32,
    #[command(flatten)]
    log: LogArgs,
}

#[derive(Args)]
struct LoginArgs {
    /// The platform to sign in to.
    #[arg(long, env = "MIDGARD_ENDPOINT", value_name = "URL", default_value = platform::PUBLIC_ENDPOINT, value_parser = parse_endpoint)]
    endpoint: Endpoint,
    /// Print the URL that authorizes this machine instead of opening a browser.
    #[arg(long)]
    no_browser: bool,
    #[command(flatten)]
    log: LogArgs,
}

#[derive(Args)]
struct LogoutArgs {
    #[command(flatten)]
    log: LogArgs,
}

fn parse_endpoint(value: &str) -> Result<Endpoint, String> {
    value.parse().map_err(|error: platform::EndpointError| error.to_string())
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
        Command::Dev(args) => {
            // dev reports its own builds and deploys; requests are worth seeing.
            init_logging(&args.log, "warn,midgard::access=info");
            runtime.block_on(run_dev(args))
        }
        Command::Deploy(args) => {
            // As for pack: deploy reports each step itself.
            init_logging(&args.log, "warn");
            runtime.block_on(run_deploy(args))
        }
        Command::Login(args) => {
            init_logging(&args.log, "warn");
            runtime.block_on(run_login(args))
        }
        Command::Logout(args) => {
            init_logging(&args.log, "warn");
            runtime.block_on(run_logout())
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
    let Some(packed) = pack_project(args.source.pack_options(args.output.clone())).await else {
        return ExitCode::FAILURE;
    };
    if args.no_check {
        return ExitCode::SUCCESS;
    }
    let manifest = &packed.manifest;
    match check_artifact(&packed.path, &manifest.application, &manifest.entrypoint, args.threads).await {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            pack::discard(&packed);
            error!("{} doesn't run on libbeam, so it was removed: {message}", packed.path.display());
            ExitCode::FAILURE
        }
    }
}

/// Packs a project, writes the artifact and says what it holds.
async fn pack_project(options: PackOptions) -> Option<Packed> {
    let packed = match tokio::task::spawn_blocking(move || pack::pack(&options)).await {
        Ok(Ok(packed)) => packed,
        Ok(Err(failure)) => {
            error!("{failure}");
            return None;
        }
        Err(panic) => {
            error!("packing panicked: {panic}");
            return None;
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
    Some(packed)
}

/// Loads an artifact into libbeam and probes its entrypoint, as `check` does.
async fn check_artifact(path: &Path, application: &str, entry: &Entrypoint, threads: u32) -> Result<(), String> {
    let name = application.parse::<WorkerName>().unwrap_or_else(|_| "pack".parse().unwrap());
    let worker = WorkerConfig { name, artifact: path.to_owned(), settings: WorkerSettings::default() };
    let report = match serve::check_workers(std::slice::from_ref(&worker), threads).await {
        Ok(mut results) => {
            results.pop().map(|checked| checked.outcome).unwrap_or_else(|| Err("nothing was checked".into()))
        }
        Err(failure) => Err(failure.to_string()),
    }?;
    let answered = match report.probe_ms {
        Some(_) => format!("{}.{}/1 answered", entry.module, entry.function),
        None => format!("{} workers aren't probed", entry.protocol.as_str()),
    };
    println!("checked: loaded in {:.1} s; {answered}", report.load_ms / 1000.0);
    Ok(())
}

async fn run_deploy(args: DeployArgs) -> ExitCode {
    let endpoint = &args.endpoint;
    let token = std::env::var("MIDGARD_DEPLOY_TOKEN")
        .ok()
        .filter(|token| !token.is_empty())
        .or_else(|| Credentials::path().and_then(|path| Credentials::token_for(&path, endpoint)));
    if token.is_none() && endpoint.needs_token() {
        error!("{}", DeployError::TokenRequired(endpoint.clone()));
        return ExitCode::FAILURE;
    }

    let (path, packed) = match &args.artifact {
        Some(path) => (path.clone(), None),
        None => {
            let options = args.source.pack_options(args.output.clone());
            if !build_project(&options).await {
                return ExitCode::FAILURE;
            }
            let Some(packed) = pack_project(options).await else { return ExitCode::FAILURE };
            (packed.path.clone(), Some(packed))
        }
    };
    let shipment = match Shipment::read(&path) {
        Ok(shipment) => shipment,
        Err(failure) => {
            error!("{failure}");
            return ExitCode::FAILURE;
        }
    };
    if !args.no_check
        && let Err(message) = check_artifact(&path, &shipment.application, &shipment.entrypoint, args.threads).await
    {
        // A fresh pack that doesn't run is removed, as `pack` removes it;
        // an artifact the caller named is theirs to keep.
        match &packed {
            Some(packed) => {
                pack::discard(packed);
                error!("{} doesn't run on libbeam, so it was removed and not deployed: {message}", path.display());
            }
            None => error!("{} doesn't run on libbeam, so it wasn't deployed: {message}", path.display()),
        }
        return ExitCode::FAILURE;
    }

    println!("uploading {} modules, {} to {}", shipment.module_count(), size(shipment.total_bytes()), endpoint);
    let progress = |progress: Progress| match progress {
        Progress::Waiting { attempt, attempts, reason } => {
            println!("{} isn't ready ({reason}); trying again ({attempt}/{attempts})", endpoint.host())
        }
    };
    match deploy::upload(endpoint, token.as_deref(), &shipment, progress).await {
        Ok(deployed) => {
            let url = deployed.url(endpoint);
            println!("deployed {} to {url}", deployed.slug);
            match shipment.entrypoint.protocol {
                Protocol::MidgardBytesV1 => println!("try it: curl {url}"),
                Protocol::RawBytesV1 => println!("try it: curl --data-binary hello {url}"),
            }
            ExitCode::SUCCESS
        }
        Err(failure) => {
            error!("{failure}");
            ExitCode::FAILURE
        }
    }
}

async fn run_login(args: LoginArgs) -> ExitCode {
    let Some(path) = Credentials::path() else {
        error!("there's nowhere to save a sign-in: set HOME, or APPDATA on Windows");
        return ExitCode::FAILURE;
    };
    let machine = login::machine_name();
    let pending = match Login::start(&args.endpoint, &machine).await {
        Ok(pending) => pending,
        Err(failure) => {
            error!("{failure}");
            return ExitCode::FAILURE;
        }
    };
    let url = pending.url();
    if args.no_browser {
        println!("to authorize {machine}, open\n  {url}");
    } else {
        match login::open_browser(url) {
            Ok(()) => println!("opened your browser to authorize {machine}; if it didn't open, visit\n  {url}"),
            Err(reason) => println!("can't open a browser ({reason}); to authorize {machine}, open\n  {url}"),
        }
    }
    println!("waiting up to {} minutes for you to authorize it", login::CALLBACK_TIMEOUT.as_secs() / 60);
    let credentials = match pending.finish().await {
        Ok(credentials) => credentials,
        Err(failure) => {
            error!("{failure}");
            return ExitCode::FAILURE;
        }
    };
    if let Err(failure) = credentials.write(&path) {
        error!("can't save the sign-in to {}: {failure}", path.display());
        return ExitCode::FAILURE;
    }
    println!("signed in to {} as {}", credentials.endpoint, credentials.email);
    ExitCode::SUCCESS
}

async fn run_logout() -> ExitCode {
    let Some(path) = Credentials::path() else {
        println!("not signed in");
        return ExitCode::SUCCESS;
    };
    match login::logout(&path).await {
        Ok(LoggedOut::NotSignedIn) => println!("not signed in"),
        Ok(LoggedOut::Forgot { credentials, revoked: true }) => {
            println!("signed out of {} as {}", credentials.endpoint, credentials.email)
        }
        Ok(LoggedOut::Forgot { credentials, revoked: false }) => println!(
            "forgot the sign-in to {} as {}, but couldn't reach it to revoke the token",
            credentials.endpoint, credentials.email
        ),
        Err(failure) => {
            error!("can't remove {}: {failure}", path.display());
            return ExitCode::FAILURE;
        }
    }
    ExitCode::SUCCESS
}

/// Builds the project as `dev` does, saying how long it took.
async fn build_project(options: &PackOptions) -> bool {
    let project = match Project::locate(&options.project) {
        Ok(project) => project,
        Err(failure) => {
            error!("{failure}");
            return false;
        }
    };
    let env = options.project.env.clone();
    match tokio::task::spawn_blocking(move || dev::build(project.kind, &project.root, env.as_deref())).await {
        Ok(Ok(Some(built))) => {
            println!("built with {} in {:.1} s", built.command, built.elapsed.as_secs_f64());
            true
        }
        Ok(Ok(None)) => true,
        Ok(Err(failure)) => {
            error!("{failure}");
            false
        }
        Err(panic) => {
            error!("the build panicked: {panic}");
            false
        }
    }
}

/// Bytes as Packer prints them: decimal kB or MB with one decimal.
fn size(bytes: usize) -> String {
    if bytes < 1_000_000 { format!("{:.1} kB", bytes as f64 / 1e3) } else { format!("{:.1} MB", bytes as f64 / 1e6) }
}

async fn run_dev(args: DevArgs) -> ExitCode {
    if let Err(message) = config::check_address(&args.listen) {
        error!("--listen {}: {message}", args.listen);
        return ExitCode::from(2);
    }
    let options = DevOptions {
        pack: args.source.pack_options(None),
        listen: args.listen.clone(),
        settings: WorkerSettings::default(),
        engine_threads: args.threads,
        module_cache_bytes: 1 << 30,
    };
    let (events, mut received) = tokio::sync::mpsc::unbounded_channel();
    let printer = tokio::spawn(async move {
        while let Some(event) = received.recv().await {
            print_dev_event(event);
        }
    });
    let stop = async {
        let reason = stop_requested(args.exit_on_stdin_close).await;
        info!(reason, "shutting down");
        tokio::spawn(async {
            if signal().await.is_some() {
                warn!("second signal; exiting now");
                std::process::exit(130);
            }
        });
    };
    let result = dev::run(options, events, stop).await;
    let _ = printer.await;
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(failure) => {
            error!("{failure}");
            ExitCode::FAILURE
        }
    }
}

/// A path as people write it: a canonical Windows path, `\\?\C:\...`,
/// without its verbatim prefix.
fn shown(path: &Path) -> String {
    let text = path.display().to_string();
    match text.strip_prefix(r"\\?\") {
        Some(rest) if rest.as_bytes().get(1) == Some(&b':') => rest.to_owned(),
        _ => text,
    }
}

fn print_dev_event(event: DevEvent) {
    let seconds = |elapsed: Duration| format!("{:.1} s", elapsed.as_secs_f64());
    match event {
        DevEvent::Serving { address, worker } => println!("serving {worker} on http://{address}"),
        DevEvent::Watching { paths } => {
            let paths: Vec<String> = paths.iter().map(|p| shown(p)).collect();
            println!("watching {}", paths.join(", "));
        }
        DevEvent::Changed { paths } => match paths.as_slice() {
            [only] => println!("changed {}", shown(only)),
            [first, rest @ ..] => println!("changed {} and {} more", shown(first), rest.len()),
            [] => {}
        },
        DevEvent::Built { command, elapsed } => println!("built with {command} in {}", seconds(elapsed)),
        DevEvent::BuildFailed { command, output, serving } => {
            println!("{command} failed:\n{}", output.trim_end());
            if let Some(version) = serving {
                println!("still serving {}", version.0.short());
            }
        }
        DevEvent::Packed { modules, bytes, changed, elapsed } => {
            println!("packed {modules} modules, {} in {}; {changed} changed", size(bytes), seconds(elapsed))
        }
        DevEvent::Deployed { version, previous: None, load_ms } => {
            println!("deployed {} (loaded in {:.1} s)", version.0.short(), load_ms / 1000.0)
        }
        DevEvent::Deployed { version, previous: Some(previous), load_ms } => {
            println!("redeployed {} -> {} (loaded in {:.1} s)", previous.0.short(), version.0.short(), load_ms / 1000.0)
        }
        DevEvent::Unchanged { version } => println!("nothing changed; still serving {}", version.0.short()),
        DevEvent::Failed { stage, message, serving } => match serving {
            Some(version) => println!("{stage} failed: {message}\nstill serving {}", version.0.short()),
            None => println!("{stage} failed: {message}"),
        },
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn shows_windows_paths_without_their_verbatim_prefix() {
        assert_eq!(shown(Path::new(r"\\?\C:\Users\me\worker")), r"C:\Users\me\worker");
        assert_eq!(shown(Path::new(r"\\?\UNC\server\share")), r"\\?\UNC\server\share");
        assert_eq!(shown(Path::new("/home/me/worker")), "/home/me/worker");
    }
}
