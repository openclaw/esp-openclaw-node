# esp-openclaw-node

`esp-openclaw-node` is the ESP-IDF component package in this repository for
running an ESP32 application as an OpenClaw Node over WebSocket.
The public C API is declared in
[esp_openclaw_node.h](./include/esp_openclaw_node.h) and uses the
`esp_openclaw_node_*` prefix.

The component provides:

- Device identity generation and persistence
- OpenClaw `connect.challenge` signing and `connect` request construction
- setup-code, shared-token, password, no-auth, and saved-session connect paths
- explicit role-scoped device-token connections and role-keyed node/operator sessions
- capability and command advertisement
- generic post-connect Gateway events and bounded asynchronous Gateway RPCs
- Handling `node.invoke.request` commands and sending `node.invoke.result` replies

Inbound text messages are assembled across real WebSocket TEXT/CONTINUATION
frames with a configurable 2 MiB default ceiling. The ceiling is checked
cumulatively before buffer growth. Oversize or malformed continuation ordering
closes only the affected transport and reports `ESP_ERR_INVALID_SIZE` through
`CONNECT_FAILED` during handshake or `DISCONNECTED` after the session is ready.
An empty progress notification does not restart an active frame. Buffer
allocation failure closes the transport with `ESP_ERR_NO_MEM`; later chunks
cannot replace that first failure with an ordering error. Numeric
`receive_diag` records describe the frame, configured limit and internal heap
headroom without including message content.

During connection, the SDK validates the complete JSON frame before retaining
only the fields used for the challenge, response correlation, authentication,
role-token handoff and plugin surface URLs. Unused initial snapshots and feature
catalogs do not consume a second allocation as a JSON tree. Handshake JSON is
limited to 64 nested containers; the transport's frame-size limit still applies.
Connected RPC and event payloads use the ordinary JSON parser by default.
Set `compact_gateway_responses` to retain a validated RPC payload as JSON text
instead of building a temporary payload tree and serializing it again. This
option is copied when the node is created. Payload strings remain borrowed for
the duration of the request callback and may preserve wire whitespace and
numeric spelling. The compact path validates up to 64 nested containers;
recognized invalid responses do not fall back to the larger parser. Events,
node invocations, and connection handshakes keep their existing paths.
All received JSON strings must contain valid UTF-8 and fit the SDK's C-string
representation. Embedded NUL escapes are rejected before parsing and payload
reserialization, so identifiers cannot silently lose their suffixes.
`gateway_response_diag` stage 1 reports response serialization allocation
failures; stage 2 reports compact response allocation failures. Neither includes
the payload or credentials.

## Contents

- [Requirements](#requirements)
- [Overview](#overview)
  - [What The Component Handles](#what-the-component-handles)
  - [What The Application Handles](#what-the-application-handles)
- [Public API](#public-api)
  - [Lifecycle](#lifecycle)
  - [Registration](#registration)
  - [Async Control](#async-control)
  - [Inspection](#inspection)
- [Usage](#usage)
  - [Basic Lifecycle](#basic-lifecycle)
  - [Quick Start](#quick-start)
  - [Configuration And Defaults](#configuration-and-defaults)
  - [Registering Capabilities And Commands](#registering-capabilities-and-commands)
  - [Command Handlers](#command-handlers)
- [Connect and Session Model](#connect-and-session-model)
  - [Connect Model](#connect-model)
  - [Supported Connect Sources](#supported-connect-sources)
  - [Setup Codes](#setup-codes)
  - [Events](#events)
  - [Stored State](#stored-state)
- [Reference](#reference)
  - [Invoke Reply Diagnostics](#invoke-reply-diagnostics)
  - [TLS](#tls)
  - [Examples and Reconnect Policy](#examples-and-reconnect-policy)
  - [Component Tests](#component-tests)

## Requirements

- ESP-IDF `5.x`
- a board that can reach the OpenClaw Gateway
- application-managed network setup, such as Wi-Fi or Ethernet
- `nvs_flash_init()`, `esp_netif_init()`, and the default event loop before the
node is created or connected

## Overview

### What The Component Handles

- Generating or loading the device seed from NVS
- Deriving the Ed25519 keypair and stable `device_id`
- Opening one WebSocket transport at a time
- Handling `connect.challenge`
- Building and signing the OpenClaw `connect` request
- Advertising capabilities and commands
- Dispatching `node.invoke.request` into registered handlers
- Sending `node.invoke.result`
- Persisting the final `{ gateway_uri, device_token }` reconnect session after a
successful `hello-ok`

### What The Application Handles

- Wi-Fi, Ethernet, PPP, or any other route to the gateway
- Local UI, REPL, or provisioning flows
- How setup codes, gateway URIs, tokens, or passwords reach the board
- Deciding whether the next attempt should use a saved session or explicit auth
- Deciding whether and when to retry after `CONNECT_FAILED` or `DISCONNECTED`
- Any factory reset, identity reset, or saved-session clear workflow
- The actual device-specific command handlers

## Public API

### Lifecycle

- `esp_openclaw_node_config_init_default()`
- `esp_openclaw_node_create()`
- `esp_openclaw_node_destroy()`

### Registration

- `esp_openclaw_node_register_capability()`
- `esp_openclaw_node_register_scope()`
- `esp_openclaw_node_register_command()`
- `esp_openclaw_node_register_command_v2()` for immutable invocation metadata,
  including the optional bounded `sessionKey`

### Async Control

- `esp_openclaw_node_request_connect()`
- `esp_openclaw_node_request_disconnect()`
- `esp_openclaw_node_connect_lease_acquire()` / `esp_openclaw_node_connect_lease_release()`
- `esp_openclaw_node_request_connect_with_lease()` / `esp_openclaw_node_request_disconnect_with_lease()`
- `esp_openclaw_node_connect_begin()` / `esp_openclaw_node_connect_snapshot()`
- `esp_openclaw_node_connect_cancel()`
- `esp_openclaw_node_gateway_request()`
- `esp_openclaw_node_gateway_request_on_connection()`

Queued Gateway RPCs stay bound to the connection that accepted them. A
disconnect or reconnect before transmission completes the request with
`STALE_CONNECTION`; it is never replayed on the replacement connection, even
when the Gateway URI is unchanged. A request already transmitted completes
normally or fails with `DISCONNECTED` when its connection closes.

For work queued by the application, capture
`esp_openclaw_node_get_connection_id()` while the request is authorized and
pass it to `esp_openclaw_node_gateway_request_on_connection()`. A zero ID means
no connection is ready. A replaced connection is rejected before submission;
the callback runs only when submission succeeds. IDs are scoped to one node
handle and identify transport lifetimes, not Gateway identities.

A locally confirmed setup session can acquire a connection-control lease while
the client is idle or ready with no pending control request. Acquisition preserves
the current connection. Until release, ordinary connect/disconnect calls,
including saved-session reconnect, are rejected with `ESP_ERR_INVALID_STATE`.
The owner uses the matching `_with_lease` APIs; released or superseded IDs are
rejected. Ownership is checked again after request preparation and NVS loading.

Release is allowed only when connection control is settled (idle or ready, with
no queued request). The application must then wake its suppressed reconnect
worker explicitly: a rejected request produces no terminal event. Leases govern
admission, not result correlation or local confirmation, and do not change the
existing events. The disconnect API still cannot cancel a connect request before
the component task dequeues it. A setup adapter must not treat an unrelated
terminal event from the replaced connection as its own result.

For a correlated setup outcome, call `esp_openclaw_node_connect_begin()` with
that lease and retain the returned attempt ID. `esp_openclaw_node_connect_snapshot()`
reports queued, connecting, succeeded, or failed for that exact ID. An old
connection's failure, disconnect, or late handshake cannot complete its queued
replacement. Success records the connection ID after the handshake and session
store finish; it remains a successful attempt even if that link later drops.

Only the latest tracked request is retained per node and it is cleared when a
new lease is acquired. A newer tracked request makes an older ID return
`ESP_ERR_NOT_FOUND`; rejected admission preserves the previous record. `credentials_saved` records a successful current-role or
handoff token store and remains true if a later stage fails. False does not
prove that a failed storage write had no effect. The snapshot contains no
credentials, Gateway messages, or unbounded strings. Release still requires
settled control, and a failed result does not itself end the setup lease.

Use `esp_openclaw_node_connect_cancel()` for an exact tracked request, including
one still waiting in the work queue. Cancellation does not need a free queue
slot. The snapshot sets `cancel_requested` but remains queued or connecting
until the node worker discards its credentials or stops its transport. During
that interval, replacement requests and disconnect requests are rejected.
Repeated cancellation is harmless; old IDs, stale leases and already-terminal
attempts are rejected.

Cancelling before the worker starts the request preserves the previous link.
Once replacement begins, cancellation cannot restore that link. The worker
checks cancellation before each credential write; accepted cancellation prevents
later writes, while an earlier completed write remains visible through
`credentials_saved`. A blocked startup or cleanup must return before cancellation
can finish. Wait for `FAILED` with reason `CANCELED` before releasing the lease.

### Inspection

- `esp_openclaw_node_get_device_id()`
- `esp_openclaw_node_has_saved_session()`
- `esp_openclaw_node_dup_gateway_uri()`
- `esp_openclaw_node_dup_plugin_surface_url()`

`hello-ok` may include `payload.pluginSurfaceUrls`, an object that maps plugin
surface names to authenticated absolute URLs. The component retains that map
for the current node instance. Call
`esp_openclaw_node_dup_plugin_surface_url(node, "canvas")` to receive a
`malloc()`-allocated copy of the active connection's Canvas surface URL, or
`NULL` when the Gateway did not advertise one or the node is disconnected. The
caller must free the returned string.

The component is driven through registration, one explicit connect request at a
time, and terminal events.

## Usage

### Basic Lifecycle

1. Initialize NVS, `esp_netif`, and the default event loop.
2. Bring up networking, or arrange to wait for it before connecting.
3. Initialize `esp_openclaw_node_config_t` with
  `esp_openclaw_node_config_init_default()`.
4. Create the node with `esp_openclaw_node_create()`.
5. Register capabilities and commands before the first accepted connect request.
6. Submit one connect request with `esp_openclaw_node_request_connect()`.
7. Wait for a terminal event before submitting the next control request.
8. Destroy the node with `esp_openclaw_node_destroy()` when finished.

### Quick Start

```c
#include <string.h>
#include "esp_openclaw_node.h"

static esp_err_t handle_device_info(
    esp_openclaw_node_handle_t node,
    void *context,
    const char *params_json,
    size_t params_len,
    char **out_payload_json,
    esp_openclaw_node_error_t *out_error)
{
    (void)node;
    (void)context;
    (void)params_json;
    (void)params_len;
    (void)out_error;

    *out_payload_json = strdup("{\"status\":\"ok\"}");
    return *out_payload_json != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}

static void handle_node_event(
    esp_openclaw_node_handle_t node,
    esp_openclaw_node_event_t event,
    const void *event_data,
    void *user_ctx)
{
    (void)node;
    (void)event_data;
    (void)user_ctx;

    if (event == ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED) {
        /* Decide whether and when to retry in application code. */
    }
}

void app_main(void)
{
    esp_openclaw_node_config_t config = {0};
    esp_openclaw_node_handle_t node = NULL;
    const char *setup_code = "<setup-code>";

    esp_openclaw_node_config_init_default(&config);
    config.event_cb = handle_node_event;

    ESP_ERROR_CHECK(esp_openclaw_node_create(&config, &node));
    ESP_ERROR_CHECK(esp_openclaw_node_register_capability(node, "device"));

    esp_openclaw_node_command_t cmd = {
        .name = "device.info",
        .handler = handle_device_info,
    };
    ESP_ERROR_CHECK(esp_openclaw_node_register_command(node, &cmd));

    esp_openclaw_node_connect_request_t request = {
        .source = ESP_OPENCLAW_NODE_CONNECT_SOURCE_SETUP_CODE,
        .gateway_uri = NULL,
        .value = setup_code,
    };
    ESP_ERROR_CHECK(esp_openclaw_node_request_connect(node, &request));
}
```

### Configuration And Defaults

`esp_openclaw_node_config_init_default()` sets:

- `display_name = "OpenClaw ESP32"`
- `platform = "esp32"`
- `device_family = "ESP32"`
- `client_id = "node-host"`
- `client_mode = "node"`
- `role = "node"`
- `model_identifier = CONFIG_IDF_TARGET`
- `locale = "en-US"`
- `use_cert_bundle = true`
- `tls_common_name = NULL`
- `tls_cert_pem = NULL`
- `skip_cert_common_name_check = false`

### Registering Capabilities And Commands

Register everything before the first connect request.

```c
ESP_ERROR_CHECK(esp_openclaw_node_register_capability(node, "display"));

esp_openclaw_node_command_t cmd = {
    .name = "display.show",
    .handler = handle_display_show,
    .context = &display_state,
};
ESP_ERROR_CHECK(esp_openclaw_node_register_command(node, &cmd));
```

Rules:

- capabilities are plain strings
- commands are plain strings plus a handler and optional context pointer
- Duplicate capability or command names are ignored and return `ESP_OK`
- Registration is allowed only when no session is active and no connect or
  disconnect request is in flight
- Registration and transport resource limits default to
`ESP_OPENCLAW_NODE_MAX_CAPABILITIES`, `ESP_OPENCLAW_NODE_MAX_COMMANDS`,
the internal work-queue length, and the component/WebSocket task and buffer
sizes. These can be tuned in `menuconfig` under
`Component config -> ESP OpenClaw Node`.

Current `menuconfig` options and defaults:

- `CONFIG_ESP_OPENCLAW_NODE_MAX_CAPABILITIES` = `16`
- `CONFIG_ESP_OPENCLAW_NODE_MAX_COMMANDS` = `32`
- `CONFIG_ESP_OPENCLAW_NODE_WORK_QUEUE_LENGTH` = `32`
- `CONFIG_ESP_OPENCLAW_NODE_TASK_STACK_SIZE` = `8192`
- `CONFIG_ESP_OPENCLAW_NODE_TRANSPORT_TASK_STACK_SIZE` = `8192`
- `CONFIG_ESP_OPENCLAW_NODE_TRANSPORT_BUFFER_SIZE` = `2048`
- `CONFIG_ESP_OPENCLAW_NODE_MAX_INBOUND_MESSAGE_SIZE` = `2097152`

The component advertises capability names and command names only. It does not
currently send parameter schemas to the gateway.

### Command Handlers

Handler signature:

```c
typedef esp_err_t (*esp_openclaw_node_command_handler_t)(
    esp_openclaw_node_handle_t node,
    void *context,
    const char *params_json,
    size_t params_len,
    char **out_payload_json,
    esp_openclaw_node_error_t *out_error);
```

Handler behavior:

- handlers run synchronously on the component task
- `params_json` is the raw UTF-8 JSON string from `payload.paramsJSON`
- when the request omits `paramsJSON`, the component passes `"{}"`
- the component always passes `out_payload_json` and initializes
`*out_payload_json` to `NULL` before calling the handler
- on success, return `ESP_OK` and either leave `*out_payload_json` as `NULL`
to send no payload or assign a UTF-8 JSON string to `*out_payload_json`
- on failure, return a non-`ESP_OK` code and populate `out_error` with a stable
error `code` and human-readable `message`
- any non-`NULL` `*out_payload_json` buffer must be `malloc()`-compatible; the
component sends it as `payloadJSON` and then frees it

Because handlers run on the component task, long-running work should be handed
off to another task if it cannot complete quickly.

## Connect and Session Model

An application can narrow its next connection request with
`esp_openclaw_node_unregister_scope(node, "operator.write")` while the client
is idle and has no pending connect or disconnect request. Removing a missing
scope succeeds. This only changes the locally advertised scopes; it does not
revoke previously approved Gateway scopes or alter the saved credential.

### Connect Model

The component performs one connection attempt at a time. It does not run an
automatic reconnect loop and it does not choose between saved-session reconnect
and explicit auth input on behalf of the application.

An unfinished handshake times out after 12 seconds from the start of the attempt,
including when transport startup succeeds but no valid `hello-ok` arrives. The
worker checks this deadline while processing queued messages as well as when
idle. It emits `CONNECT_FAILED` with reason `TRANSPORT_START_FAILED` and local
error `ESP_ERR_TIMEOUT`, allowing the application's saved-session retry policy
to recover. Synchronous handlers and callbacks must return before the worker can
check the deadline.

Request rules:

- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_SAVED_SESSION` is valid only while idle and
returns `ESP_ERR_NOT_FOUND` when no saved reconnect session is present. The
persisted session is reloaded from NVS on every saved-session request, so a
handoff token stored by a sibling-role client is picked up without recreating
the handle.
- explicit connect requests (setup code, token, password, no-auth) preempt: an
in-flight connect attempt ends with a `CONNECT_FAILED(CANCELED)` event and an
established session ends with `DISCONNECTED(REQUESTED)` before the new attempt
starts. Automatic reconnect loops must use `SAVED_SESSION` so they can never
displace an operator-issued request.
- `esp_openclaw_node_request_disconnect()` disconnects a ready session or
cancels an in-flight connect attempt (`CONNECT_FAILED(CANCELED)`)
- once destroy begins, new async requests are rejected; queued disconnect and
connect-failure completions preserve teardown instead of returning the node to
idle. Shutdown owns the remaining transport cleanup and pending-request cancellation.

For each accepted connect request, wait for exactly one terminal outcome before
submitting another control request.

### Supported Connect Sources

The public API exposes six caller-chosen connect sources:

- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_SAVED_SESSION`
- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_SETUP_CODE`
- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_DEVICE_TOKEN`
- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_GATEWAY_TOKEN`
- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_GATEWAY_PASSWORD`
- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_NO_AUTH`

Field requirements for `esp_openclaw_node_connect_request_t`:

- `SAVED_SESSION`: `gateway_uri = NULL`, `value = NULL`
- `SETUP_CODE`: `gateway_uri = NULL`, `value = <setup code>`
- `DEVICE_TOKEN`: `gateway_uri = <ws://...|wss://...>`, `value = <role-scoped device token>`
- `GATEWAY_TOKEN`: `gateway_uri = <ws://...|wss://...>`, `value = <token>`
- `GATEWAY_PASSWORD`: `gateway_uri = <ws://...|wss://...>`,
`value = <password>`
- `NO_AUTH`: `gateway_uri = <ws://...|wss://...>`, `value = NULL`

When a connect attempt begins, the component resolves auth material like this:

- saved session or explicit device token: send `auth.deviceToken`
- explicit gateway token: send `auth.token`
- explicit gateway password: send `auth.password`
- explicit no-auth: omit the `auth` object
- setup code: depends on the decoded credential field

This selection is per attempt. The component does not fall back from one auth
mode to another automatically.

### Setup Codes

In the current component, a setup code is base64url-encoded JSON that must
contain:

- `url`
- exactly one of:
  - `bootstrapToken`
  - `token`
  - `password`

Example decoded payload:

```json
{
  "url": "ws://192.168.1.10:19001",
  "bootstrapToken": "oc_bootstrap_example_token"
}
```

<details>
<summary>Pairing Flow</summary>

The usual first-pairing path is one explicit setup-code connect attempt. The
component does not stage setup-code state for a later `connect` call.

```mermaid
sequenceDiagram
    participant App as ESP-IDF App
    participant Node as esp_openclaw_node
    participant NVS as NVS
    participant GW as OpenClaw Gateway

    App->>Node: esp_openclaw_node_create()
    Node->>NVS: load or create device_seed
    Node->>NVS: load saved reconnect session
    App->>Node: register capabilities and commands
    App->>Node: esp_openclaw_node_request_connect(SETUP_CODE)
    Node->>Node: decode setup code
    Node->>GW: open websocket to setup-code url
    GW-->>Node: connect.challenge
    Node->>Node: resolve auth material and sign payload
    Node->>GW: connect(auth..., device signature)
    alt hello-ok with auth.deviceToken
        GW-->>Node: hello-ok
        Node->>NVS: store {session_v, session_uri, session_dev_tok}
        Node-->>App: ESP_OPENCLAW_NODE_EVENT_CONNECTED
    else auth rejected or finalization fails
        GW-->>Node: error or incomplete hello-ok
        Node-->>App: ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED
    end
    GW-->>Node: node.invoke.request
    Node->>App: registered handler(paramsJSON)
    App-->>Node: payloadJSON or error
    Node->>GW: node.invoke.result
```

</details>


### Events

The component emits these events through `esp_openclaw_node_event_cb_t`:

- `ESP_OPENCLAW_NODE_EVENT_CONNECTED`
- `ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED`
- `ESP_OPENCLAW_NODE_EVENT_DISCONNECTED`

`ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED` carries
`esp_openclaw_node_connect_failed_event_t` with:

- `ESP_OPENCLAW_NODE_CONNECT_FAILURE_TRANSPORT_START_FAILED`
- `ESP_OPENCLAW_NODE_CONNECT_FAILURE_CONNECTION_LOST`
- `ESP_OPENCLAW_NODE_CONNECT_FAILURE_AUTH_REJECTED`
- `ESP_OPENCLAW_NODE_CONNECT_FAILURE_SESSION_FINALIZATION_FAILED`

`ESP_OPENCLAW_NODE_EVENT_DISCONNECTED` carries
`esp_openclaw_node_disconnected_event_t` with:

- `ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED`
- `ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST`

Event callback rules:

- callbacks run on the component task
- keep callback code short and non-blocking
- callbacks may call the async request APIs
- callbacks must not call `esp_openclaw_node_destroy()`

### Stored State

The component stores internal state in NVS namespace `openclaw`.

Identity:

- `device_seed`: 32-byte Ed25519 seed

Saved node-role reconnect session:

- `session_v`
- `session_uri`
- `session_dev_tok`

Saved operator-role reconnect session:

- `op_v`
- `op_uri`
- `op_dev_tok`

The two roles share the device identity but keep separate reconnect sessions.

Derived at runtime from `device_seed`:

- `device_id = hex(sha256(public_key))`
- `public_key`
- `private_key`

Persistence rules:

- setup-code bootstrap tokens are never persisted
- explicit shared gateway tokens are never persisted
- explicit gateway passwords are never persisted
- explicit no-auth selections are never persisted
- final `{ gateway_uri, device_token }` reconnect sessions are persisted per role,
including valid other-role handoff tokens returned in `hello-ok`

## Reference

<details>
<summary>Example Wire Messages</summary>

Example `connect.challenge` from the gateway:

```json
{
  "type": "event",
  "event": "connect.challenge",
  "payload": {
    "nonce": "M2QxYjBiNDItYzJlZS00YzA3LWFkMWMtMmE4NGJmZTg4M2E5",
    "ts": 1774830385123
  }
}
```

Example `connect` from the node:

```json
{
  "type": "req",
  "id": "connect-1774830385140123",
  "method": "connect",
  "params": {
    "minProtocol": 3,
    "maxProtocol": 4,
    "client": {
      "id": "node-host",
      "displayName": "OpenClaw ESP32",
      "version": "1.0.0",
      "platform": "esp32",
      "deviceFamily": "ESP32",
      "modelIdentifier": "esp32c6",
      "mode": "node"
    },
    "role": "node",
    "scopes": [],
    "caps": ["device", "wifi", "gpio"],
    "commands": [
      "device.info",
      "device.status",
      "wifi.status",
      "gpio.mode",
      "gpio.read",
      "gpio.write"
    ],
    "auth": {
      "deviceToken": "<saved-device-token>"
    },
    "userAgent": "esp-openclaw-node/1.0.0",
    "locale": "en-US",
    "device": {
      "id": "<device-id>",
      "publicKey": "<base64url-public-key>",
      "signature": "<base64url-signature>",
      "signedAt": 1774830385123,
      "nonce": "M2QxYjBiNDItYzJlZS00YzA3LWFkMWMtMmE4NGJmZTg4M2E5"
    }
  }
}
```

`params.auth` variants by connect source:

```json
{ "bootstrapToken": "<bootstrap-token>" }
```

```json
{ "token": "<gateway-token>" }
```

```json
{ "password": "<gateway-password>" }
```

For explicit no-auth, the component omits the `auth` object entirely.

Successful `hello-ok` response:

```json
{
  "type": "res",
  "id": "connect-1774830385140123",
  "ok": true,
  "payload": {
    "type": "hello-ok",
    "protocol": 3,
    "server": {
      "version": "2026.4.9",
      "connId": "<gateway-connection-id>"
    },
    "pluginSurfaceUrls": {
      "canvas": "http://192.168.1.10:19100/__openclaw__/cap/<token>"
    },
    "auth": {
      "deviceToken": "<node-device-token>",
      "role": "node",
      "scopes": [],
      "deviceTokens": [
        {
          "deviceToken": "<bounded-operator-token>",
          "role": "operator",
          "scopes": [
            "operator.approvals",
            "operator.read",
            "operator.talk.secrets",
            "operator.write"
          ]
        }
      ]
    }
  }
}
```

The gateway may return the primary node reconnect token in
`payload.auth.deviceToken` plus additional tokens in
`payload.auth.deviceTokens`. The component persists the primary token for the
connecting role. It also persists non-empty handoff tokens for the other
supported role (`node` or `operator`) against the connected Gateway URI.
Entries with missing or blank roles/tokens, unsupported roles, or the connecting
role are skipped. A handoff persistence failure fails connection finalization.
Each saved-session request reloads its role's NVS record, so a sibling-role
client can use a newly handed-off token without recreating its handle.

Example `node.invoke.request` from the gateway:

```json
{
  "type": "event",
  "event": "node.invoke.request",
  "payload": {
    "id": "inv_01JV0A7X9S1ZQY7V5NXJYQ5V8K",
    "nodeId": "<node-id>",
    "command": "display.show",
    "paramsJSON": "{\"heading\":\"OpenClaw\",\"text\":\"Hello from the gateway.\"}"
  }
}
```

Successful `node.invoke.result` from the node:

```json
{
  "type": "req",
  "id": "esp32-1774830401987123",
  "method": "node.invoke.result",
  "params": {
    "id": "inv_01JV0A7X9S1ZQY7V5NXJYQ5V8K",
    "nodeId": "<node-id>",
    "ok": true,
    "payloadJSON": "{\"heading\":\"OpenClaw\",\"text\":\"Hello from the gateway.\",\"renderCount\":1}"
  }
}
```

Error `node.invoke.result` from the node:

```json
{
  "type": "req",
  "id": "esp32-1774830402987001",
  "method": "node.invoke.result",
  "params": {
    "id": "inv_01JV0AA4J2QJ4V4X1R7W43G6CE",
    "nodeId": "<node-id>",
    "ok": false,
    "error": {
      "code": "INVALID_PARAMS",
      "message": "display params must include string heading and text fields"
    }
  }
}
```

</details>

### Invoke Reply Diagnostics

The shared JSON sender accepts success only when the SDK reports the full,
nonempty serialized byte count. Negative, zero, and short returns follow the
existing send-failure paths. This corrects zero/short success classification;
it does not identify the cause of any particular camera RPC timeout.

Validated `camera.snap` and `device.info` invocations emit at most nine INFO
records under the existing `esp_openclaw_node` tag:

```text
invoke_reply_diag command=<u> stage=<u> rc=<d> payload_present=<u> alloc_failed=<u> bytes=<u64> requested=<d> returned=<d> elapsed_ms=<u64>
```

Command `1` is `camera.snap`; `2` is `device.info`. Other commands and
non-invoke uses of the shared sender emit no new diagnostic records.
Existing compiled and runtime log-level controls apply; no verbosity or
WebRTC logging setting is changed.

| Stage | Boundary |
| --- | --- |
| 1, 2 | Handler entry and return |
| 3, 4 | Result-envelope construction entry and return |
| 5, 6 | JSON serialization entry and return |
| 7, 8 | SDK `send_text` entry and return |
| 9 | Local completion after envelope, serialized-buffer, and handler-payload frees |

`rc` is the handler's native result, and `payload_present` reports a non-null
handler output pointer, both available from stage 2 onward. At stage 6,
`bytes` is the serialized length excluding NUL; `alloc_failed=1` means
`cJSON_PrintUnformatted` returned NULL. This flag identifies an absent
serialized buffer, not an independently localized heap failure. Envelope
construction returning does not certify that every child allocation succeeded.
Serialization failure omits stages 7 and 8.

`requested` is the actual signed integer length passed to the SDK, available
from stage 7; `returned` is the unmodified SDK return, available from stage 8.
Both and `rc` are signed 32-bit values. Boolean fields are 0/1; byte counts
and elapsed milliseconds use unsigned 64-bit decimal. Fields initialize to
zero before their owning stage, so a zero without that stage is not an outcome.

Begin stages use `elapsed_ms=0`; paired end stages measure their synchronous
region, while stage 9 measures elapsed time since handler entry. Return
records precede cleanup; stage 9 follows cleanup. SDK acceptance and local
completion are not Gateway acknowledgement or camera delivery. The existing
SDK timeout is unchanged and is not an aggregate RPC deadline.

Records contain no request IDs, payloads, dynamic command names, session
material, or remote error text. Do not infer request association from adjacent
records or diagnose a failure from an absent record when INFO is disabled.

### TLS

The component supports both `ws://` and `wss://`.

To [move a paired node to private-CA WSS](../../docs/private-ca-gateways.md),
test the new endpoint before reprovisioning. A saved-session request cannot
override its URI, and firmware does not roll back the change automatically.

For `wss://`, one of these trust paths must be configured:

- set `tls_cert_pem` to a PEM trust anchor, or
- leave `use_cert_bundle = true` and build with
`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`

If neither is true, `wss://` connect requests are rejected before transport
startup.

Useful fields in `esp_openclaw_node_config_t`:

- `tls_cert_pem`
- `tls_cert_len`
- `use_cert_bundle`
- `tls_common_name`
- `skip_cert_common_name_check`

Keep `skip_cert_common_name_check = false` to verify the server hostname.

### Examples and Reconnect Policy

The component itself does not implement automatic reconnect policy.

This repository's examples provide that behavior outside the component in
[esp-openclaw-node-provisioning](../esp-openclaw-node-provisioning/README.md).
That helper:

- waits for Wi-Fi to be online
- checks `esp_openclaw_node_has_saved_session()`
- retries only the saved-session path
- retries after retryable `CONNECT_FAILED` and `DISCONNECTED` outcomes

The application keeps network policy and retry policy, while the component focuses on node identity, protocol, and one attempt  
at a time.

### Component Tests

Component tests live under  
[components/esp-openclaw-node/test_apps](./test_apps/README.md).

Run `python3 components/esp-openclaw-node/tests/run_connect_lease_host_tests.py`
from the repository root for the sanitized host admission tests. They execute
the production public API and queue/worker transitions against fake platform
boundaries; on-device transport timing remains separate qualification.

### Live authority for setup requests

Use `esp_openclaw_node_connect_begin_authorized` when authority can expire or
be revoked while a request is queued or connecting. The node worker calls the
supplied authorizer before replacing the old link, starting the transport,
sending the connect handshake, and writing role tokens. It rechecks after
blocking preparation. Denial latches the existing cancellation path; restoring
authority cannot revive the request. Earlier completed writes remain visible in
`credentials_saved`. While the authorized request is pending, new connect
requests are rejected; cancel or disconnect it and wait for completion first.

The callback runs under the node state mutex. It must be bounded, thread-safe,
and read current peer/deadline state without calling node or serialized
UI/setup APIs. Keep its context alive until the matching request is terminal
or the node is destroyed. The existing setup-session object is not thread-safe;
do not call its APIs from this callback. Local setup exit must also call
`connect_cancel` promptly. An already-started operation can finish before
revocation is observed; cancellation does not undo a remote grant or saved token.

This API is a lifecycle boundary for the forthcoming setup binding. No BLE
endpoint or Watch/Dial setup screen invokes it yet.
