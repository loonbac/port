//! Contrato externo del SDK: las formas JSON que un plugin fuera del repo
//! (proceso separado, sin Rust del core) puede asumir en la versión 1.

use port_plugin_sdk::protocol::{Appearance, Binding, PROTOCOL_VERSION};
use port_plugin_sdk::{Capability, HostRequest, PluginReply};

#[test]
fn hello_wire_shape_is_stable() {
    let req = HostRequest::Hello {
        api: PROTOCOL_VERSION,
    };
    let line = serde_json::to_string(&req).unwrap();
    assert_eq!(line, r#"{"t":"hello","api":1}"#);
    let back: HostRequest = serde_json::from_str(&line).unwrap();
    let HostRequest::Hello { api } = back else {
        panic!("no es Hello: {back:?}")
    };
    assert_eq!(api, 1);
}

#[test]
fn ready_wire_shape_and_defaults_are_stable() {
    let reply = PluginReply::Ready {
        name: "browser".to_string(),
        version: "0.1.0".to_string(),
        capabilities: vec![Capability::Input],
        bindings: vec![Binding {
            key: "t".to_string(),
            ctrl: true,
            alt: false,
            shift: true,
            action: "new_tab".to_string(),
        }],
        appearance: Appearance::default(),
    };
    let line = serde_json::to_string(&reply).unwrap();
    assert!(
        line.contains(r#""t":"ready""#),
        "forma ready estable: {line}"
    );
    assert!(
        line.contains(r#""name":"browser""#),
        "nombre en el cable: {line}"
    );

    // Un Ready mínimo (solo nombre y versión) deserializa con defaults.
    let minimal: PluginReply =
        serde_json::from_str(r#"{"t":"ready","name":"x","version":"1"}"#).unwrap();
    let PluginReply::Ready {
        capabilities,
        bindings,
        appearance,
        ..
    } = minimal
    else {
        panic!("no es Ready: {minimal:?}")
    };
    assert!(capabilities.is_empty());
    assert!(bindings.is_empty());
    assert!(appearance.opacity.is_none());
}

#[test]
fn result_round_trips_with_its_sequence() {
    let reply = PluginReply::Result {
        seq: 7,
        ok: true,
        value: serde_json::json!({"ok": true}),
    };
    let line = serde_json::to_string(&reply).unwrap();
    let back: PluginReply = serde_json::from_str(&line).unwrap();
    let PluginReply::Result { seq, ok, value } = back else {
        panic!("no es Result: {back:?}")
    };
    assert_eq!(seq, 7);
    assert!(ok);
    assert_eq!(value["ok"], true);
}
