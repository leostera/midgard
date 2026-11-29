// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! Messages between Isolates, through names one exposes and another binds.
//! Binding an Isolate to itself can't be written against the Rust bindings;
//! c_api_test checks that libbeam refuses it.

use libbeam::{Engine, ErrorCode, Isolate, IsolateOptions};
use libbeam_tests::beam;
use libbeam_tests::engine::{engine, isolate, load, ok, reclaim, shutdown};

fn text(bytes: Vec<u8>) -> String {
    String::from_utf8(bytes).expect("UTF-8")
}

fn start(isolate: &mut Isolate, module: &str, function: &str) -> String {
    text(ok(&mut isolate.start(module, function, &[]).unwrap()))
}

fn call(isolate: &mut Isolate, module: &str, function: &str, input: &[u8]) -> String {
    text(ok(&mut isolate.call(module, function, input).unwrap()))
}

fn service_and_client(engine: &Engine, service_options: &IsolateOptions) -> (Isolate, Isolate) {
    let mut service = engine.create_isolate(service_options).unwrap();
    let mut client = isolate(engine);
    load(&mut service, &[&beam("binding_service")]);
    load(&mut client, &[&beam("binding_client")]);
    (service, client)
}

/// A service Isolate exposing `my_service`, and a client bound to it.
struct Pair {
    service: Isolate,
    client: Isolate,
}

impl Pair {
    fn new(engine: &Engine, service_options: IsolateOptions) -> Pair {
        let (mut service, mut client) = service_and_client(engine, &service_options);
        service.expose("my_service").unwrap();
        client.bind("my_service", &service, "my_service").unwrap();
        Pair { service, client }
    }

    fn start_both(&mut self, service_start: &str) {
        assert_eq!(start(&mut self.service, "binding_service", service_start), "");
        assert_eq!(start(&mut self.client, "binding_client", "noop"), "");
    }

    fn client(&mut self, function: &str, input: &[u8]) -> String {
        call(&mut self.client, "binding_client", function, input)
    }

    fn service(&mut self, function: &str, input: &[u8]) -> String {
        call(&mut self.service, "binding_service", function, input)
    }

    fn reclaim(mut self) {
        reclaim(&mut self.client);
        reclaim(&mut self.service);
    }
}

/// Runs `test` on a started pair, then reclaims both and shuts down.
fn with_pair(service_options: IsolateOptions, test: impl FnOnce(&mut Pair)) {
    let engine = engine();
    let mut pair = Pair::new(&engine, service_options);
    pair.start_both("start");
    test(&mut pair);
    pair.reclaim();
    shutdown(engine);
}

#[test]
fn delivers_data_to_the_bound_name() {
    with_pair(IsolateOptions::default(), |pair| {
        // Large enough to live off-heap in the sender, so the target needs its own copy.
        let payload = vec![b'x'; 8192];
        assert_eq!(pair.client("send", &payload), "sent");
        assert_eq!(pair.service("check", &payload), "ok");
    });
}

#[test]
fn the_receiver_pays_for_its_mailbox() {
    with_pair(IsolateOptions::default(), |pair| {
        let before = pair.service.resource_usage().unwrap().memory_current;
        assert_eq!(pair.client("send", &vec![b'y'; 60000]), "sent");
        assert!(pair.service.resource_usage().unwrap().memory_current >= before + 60000);
    });
}

#[test]
fn only_data_and_bound_names_cross() {
    with_pair(IsolateOptions::default(), |pair| {
        assert_eq!(pair.client("send_pid", &[]), "badarg");
        assert_eq!(pair.client("missing", &[]), "badarg");
        assert_eq!(pair.client("register_bound", &[]), "badarg");
    });
}

#[test]
fn replies_travel_through_a_binding_back() {
    let engine = engine();
    let mut pair = Pair::new(&engine, IsolateOptions::default());
    pair.client.expose("client_inbox").unwrap();
    pair.service.bind("client_inbox", &pair.client, "client_inbox").unwrap();
    pair.start_both("start");
    assert_eq!(pair.client("ping", b"hi"), "pong:hi");
    pair.reclaim();
    shutdown(engine);
}

#[test]
fn an_unregistered_or_stopped_target_is_an_unregistered_name() {
    let engine = engine();
    {
        let mut pair = Pair::new(&engine, IsolateOptions::default());
        pair.start_both("start_idle");
        assert_eq!(pair.client("send", b"early"), "badarg");
        pair.reclaim();
    }
    {
        let mut pair = Pair::new(&engine, IsolateOptions::default());
        pair.start_both("start");
        reclaim(&mut pair.service);
        assert_eq!(pair.client("send", b"late"), "badarg");
        reclaim(&mut pair.client);
    }
    shutdown(engine);
}

/// The delivery's own budget runs out: the receiving server dies, and its
/// Isolate goes on serving.
#[test]
fn runaway_work_kills_only_the_receiving_process() {
    let small = IsolateOptions { invocation_work_limit: Some(200_000), ..IsolateOptions::default() };
    with_pair(small, |pair| {
        assert_eq!(pair.client("burn", &[]), "sent");
        let mut state = String::from("alive");
        for _ in 0..1000 {
            state = pair.service("alive", &[]);
            if state != "alive" {
                break;
            }
        }
        assert_eq!(state, "gone");
        assert_eq!(pair.client("noop", &[]), "");
    });
}

#[test]
fn names_are_configured_before_start() {
    let engine = engine();
    let other_engine = libbeam_tests::engine::engine();
    {
        let (mut service, mut client) = service_and_client(&engine, &IsolateOptions::default());
        let mut stranger = isolate(&other_engine);
        let code = |result: Result<(), libbeam::Error>| result.unwrap_err().code;

        assert_eq!(code(client.bind("my_service", &service, "my_service")), ErrorCode::InvalidArgument, "not exposed");
        service.expose("my_service").unwrap();
        assert_eq!(code(service.expose("my_service")), ErrorCode::InvalidState, "exposed twice");
        assert_eq!(
            code(stranger.bind("my_service", &service, "my_service")),
            ErrorCode::InvalidArgument,
            "another Engine's Isolate"
        );
        client.bind("my_service", &service, "my_service").unwrap();
        assert_eq!(code(client.bind("my_service", &service, "my_service")), ErrorCode::InvalidState, "bound twice");

        assert_eq!(start(&mut service, "binding_service", "start"), "");
        assert_eq!(start(&mut client, "binding_client", "noop"), "");
        assert_eq!(code(service.expose("later")), ErrorCode::InvalidState, "exposed after start");
        assert_eq!(code(client.bind("other", &service, "my_service")), ErrorCode::InvalidState, "bound after start");
        reclaim(&mut client);
        reclaim(&mut service);
        reclaim(&mut stranger);
    }
    shutdown(other_engine);
    shutdown(engine);
}

#[test]
fn bindings_in_both_directions_do_not_keep_each_other_alive() {
    let engine = engine();
    {
        let mut first = isolate(&engine);
        let mut second = libbeam_tests::engine::isolate(&engine);
        first.expose("a").unwrap();
        second.expose("b").unwrap();
        first.bind("b", &second, "b").unwrap();
        second.bind("a", &first, "a").unwrap();
        reclaim(&mut first);
        reclaim(&mut second);
    }
    shutdown(engine);
}
