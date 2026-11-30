//! `midgard dev` end to end on a `--lib` project: the loop packs what is in
//! the library directories, serves it, and redeploys when a BEAM file there
//! changes, keeping the last good version through a broken one.

mod common;

use std::net::SocketAddr;
use std::path::Path;
use std::time::Duration;

use midgard::config::WorkerSettings;
use midgard::dev::{self, DevEvent, DevOptions};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::sync::{mpsc, oneshot};

/// How long one step of the loop may take before the test gives up.
const STEP: Duration = Duration::from_secs(60);

async fn next(events: &mut mpsc::UnboundedReceiver<DevEvent>, wanted: impl Fn(&DevEvent) -> bool) -> DevEvent {
    loop {
        let event = tokio::time::timeout(STEP, events.recv())
            .await
            .expect("the dev loop went quiet")
            .expect("the dev loop ended");
        if wanted(&event) {
            return event;
        }
    }
}

async fn get(address: SocketAddr) -> String {
    let mut stream = tokio::net::TcpStream::connect(address).await.unwrap();
    stream.write_all(b"GET / HTTP/1.1\r\nhost: test\r\nconnection: close\r\n\r\n").await.unwrap();
    let mut response = String::new();
    stream.read_to_string(&mut response).await.unwrap();
    response.split_once("\r\n\r\n").map(|(_, body)| body.to_owned()).unwrap_or_default()
}

/// Replaces dep.beam in one rename, as a build tool would.
fn rebuild_dep(root: &Path, defines: &[&str]) {
    let out = root.join("rebuild");
    common::compile("dep", &out, defines);
    std::fs::rename(out.join("dep.beam"), root.join("lib/dep/ebin/dep.beam")).unwrap();
}

#[tokio::test(flavor = "multi_thread")]
async fn redeploys_when_the_build_output_changes() {
    let root = common::demo_project("dev");
    let mut pack = common::options(&root, "demo");
    pack.output = None;
    let options = DevOptions {
        pack,
        listen: "127.0.0.1:0".into(),
        settings: WorkerSettings::default(),
        engine_threads: 2,
        module_cache_bytes: 64 << 20,
    };
    let (sender, mut events) = mpsc::unbounded_channel();
    let (stop, stopped) = oneshot::channel::<()>();
    let task = tokio::spawn(dev::run(options, sender, async {
        let _ = stopped.await;
    }));

    let DevEvent::Serving { address, .. } = next(&mut events, |e| matches!(e, DevEvent::Serving { .. })).await else {
        unreachable!()
    };
    let DevEvent::Deployed { version: first, previous: None, .. } =
        next(&mut events, |e| matches!(e, DevEvent::Deployed { .. })).await
    else {
        panic!("the first deploy has no previous version");
    };
    assert_eq!(get(address).await, "hello");

    rebuild_dep(&root, &["-DNAME=\"dlrow\""]);
    let DevEvent::Deployed { version: second, previous, .. } =
        next(&mut events, |e| matches!(e, DevEvent::Deployed { .. })).await
    else {
        unreachable!()
    };
    assert_eq!(previous, Some(first));
    assert_ne!(second, first);
    assert_eq!(get(address).await, "world");

    // A broken build output: the pack fails and the last version keeps serving.
    let scratch = root.join("garbage.beam");
    std::fs::write(&scratch, b"not a BEAM file").unwrap();
    std::fs::rename(&scratch, root.join("lib/dep/ebin/dep.beam")).unwrap();
    let DevEvent::Failed { stage, serving, .. } = next(&mut events, |e| matches!(e, DevEvent::Failed { .. })).await
    else {
        unreachable!()
    };
    assert_eq!((stage, serving), ("pack", Some(second)));
    assert_eq!(get(address).await, "world");

    // Back to the original: the same content is the same version.
    rebuild_dep(&root, &[]);
    let DevEvent::Deployed { version, .. } = next(&mut events, |e| matches!(e, DevEvent::Deployed { .. })).await else {
        unreachable!()
    };
    assert_eq!(version, first);
    assert_eq!(get(address).await, "hello");

    stop.send(()).unwrap();
    tokio::time::timeout(STEP, task).await.expect("dev stops when asked").unwrap().unwrap();
}
