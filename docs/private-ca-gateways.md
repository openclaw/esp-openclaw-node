# Private-CA Gateways and endpoint changes

To move a paired node from `ws://` to `wss://`, keep its identity storage,
install the private CA, test the new listener on a separate device, then
reprovision the paired node. **There is no automatic rollback.** The signing
identity can stay the same, but the Gateway may issue replacement credentials.
If you must preserve the exact saved token or require an atomic cutover, stop
before reprovisioning. The public API cannot guarantee either.

## Keep a way back

1. Record the working URI, device ID, expected commands and required roles
   through trusted administration tools. Verify a command on the old connection.
   Keep setup codes, tokens, keys and full frames out of logs and recordings.
2. Keep the old listener reachable from the board until the new saved sessions
   pass the reboot checks below. Restrict the existing plaintext route to the
   trusted maintenance network and the shortest practical window. Do not expose
   it publicly. Have local USB access and compatible recovery firmware ready.
3. Bring up WSS alongside it, for example `wss://gateway.example:8443`. Use a
   DNS name in the certificate's subject alternative names and serve the full
   intermediate chain. The route must accept a WebSocket upgrade and OpenClaw
   device authentication. A browser login or HTTP Basic challenge will block
   the node. Gateway password auth cannot answer an HTTP challenge. Never put
   credentials in the URI, which may appear in transport logs.

## Check the firmware before flashing

Check both the deployment and recovery builds. A CA bundle alone is
insufficient for some examples. If either prerequisite is missing, keep the
paired board on its working firmware until a suitable build is available.

- **Preserve nonvolatile storage (NVS) on startup.** Keep the layout and
  storage format compatible. The generic ESP32, ESP-BOX-3 and room-node
  examples erase NVS on `ESP_ERR_NVS_NO_FREE_PAGES` or
  `ESP_ERR_NVS_NEW_VERSION_FOUND`. That loses the signing seed before USB
  recovery is possible. For identity preservation, use builds that stop
  without erasing NVS on initialization errors. Stop the migration if storage
  needs recovery or the device ID changes.
- **Establish time after a cold boot.** Enable certificate date checks
  (`CONFIG_MBEDTLS_HAVE_TIME_DATE=y`). M5StickC and T-Embed start SNTP after
  Wi-Fi comes up. Wait for the clock synchronization message. The generic
  ESP32, ESP-BOX-3, M5Dial and shared room-node startup paths do not provide
  that synchronization. Use firmware that establishes correct time after
  power loss and verify it before relying on WSS. The shared USB console
  has no clock-setting command.

## Configure trust before connecting

Obtain the CA's public certificate through a trusted channel and verify its
fingerprint with the CA administrator. Never embed the CA private key.
Ensure the board can resolve the name. Keep chain, date and hostname
verification enabled throughout.

For the board examples, build a custom ESP-IDF certificate bundle containing
the private CA and any other required roots. Follow the
[bundle instructions](../certificates/README.md), selecting your combined
PEM in `CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE_PATH`. Check the actual
`sdkconfig`, which overrides defaults. Enable `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`,
leave `use_cert_bundle = true` and `tls_cert_pem = NULL`, then rebuild. The
shipped public roots alone cannot validate a private CA.

An application can instead embed a CA with
`EMBED_TXTFILES "gateway_root_ca.pem"` in its component and set these fields
after initializing the config and before `esp_openclaw_node_create()`:

```c
extern const char gateway_root_ca_pem_start[]
    asm("_binary_gateway_root_ca_pem_start");

node_config.tls_cert_pem = gateway_root_ca_pem_start;
node_config.tls_cert_len = 0; /* EMBED_TXTFILES supplies a NUL terminator. */
node_config.use_cert_bundle = false;
node_config.tls_common_name = NULL; /* Validate the URI hostname. */
node_config.skip_cert_common_name_check = false;
```

An explicit PEM takes precedence over the bundle. Clients copy their settings
at creation. There is no live CA replacement or USB CA import. Configure trust
for every connection, including any separate operator or reader client. See
[ESP-TLS verification](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/api-reference/protocols/esp_tls.html).

## Replace a CA without changing the endpoint

1. Build a custom bundle with **both** roots. Give a replacement root with
   a new key a distinct subject name. The [ESP-IDF bundle lookup](https://github.com/espressif/esp-idf/blob/v5.5.7/components/mbedtls/esp_crt_bundle/esp_crt_bundle.c#L180-L214)
   selects a single entry by subject. Two different keys under the same
   subject can leave one chain unusable even with both roots in the file.
2. **Before rollout**, test both chains on a spare board using the exact
   deployment firmware and SDK. Use the current listener and a staging
   listener with the new chain and a matching hostname. Check that no
   explicit PEM masks the bundle. Stop if either verified connection fails.
3. Deploy the overlap build and verify saved reconnects to the old chain
   on every affected board. Then switch the server certificate. Keep the
   old chain available for recovery.
4. Verify every device and role through a saved reconnect to the new chain.
   Only then remove the old root in a later build and repeat the checks.
   Rotation alone needs no URI change or setup code if the session still works.

## Changing an already paired node's endpoint

### Test before changing the paired node

From the board's network, check the listener using the intended CA and name.
For example, with OpenSSL 3 or later:

```sh
openssl s_client -connect gateway.example:8443 -servername gateway.example \
  -verify_hostname gateway.example -verify_return_error \
  -CAfile gateway_root_ca.pem -no-CApath -no-CAstore -brief </dev/null
```

Require a successful connection and verification. Repeat with an unrelated
`-CAfile`, then restore the CA and change only `-verify_hostname` to an
unrelated name. Each negative check must fail. This tests TLS only.
On a spare board with **its own identity**, the candidate firmware and the
same network, run the setup and reboot checks below with its own fresh code.
Exercise the failure cases in the qualification table there. Stop if any check
fails. Do not clone the paired board's NVS or use its setup material for this
test. There is no dry run on the paired node.

### Reprovision once and verify

1. Install the tested build on the paired board **without erasing flash,
   replacing NVS or moving its partitions**. A valid stored signing seed
   preserves the device ID. Check the ID and existing connection again before
   proceeding. Installing trust alone leaves the saved URI unchanged.
2. On the intended Gateway host, issue a fresh short-lived code for the exact
   WSS URL. Before submitting it, check that the effective roles and scopes
   match the board's authorization, including any operator handoff. For
   example, for a voice node authorized for read and Talk, use
   `openclaw qr --url wss://gateway.example:8443 --voice-node --setup-code-only`.
   The [QR profiles](https://docs.openclaw.ai/cli/qr) differ. `--limited`
   can still grant write and approval access. For a node-only deployment
   obtain a node-only bootstrap code from the administrator. If the Gateway
   cannot issue the appropriate profile, stop. Do not broaden access to migrate.
3. On a trusted, unrecorded USB console with Wi-Fi and the clock ready, enter
   `gateway setup-code <code>` once. The code contains the URI. This starts
   the real replacement attempt and can disconnect the previous session.
   Do not follow it with `gateway connect`. A request acknowledgement only
   means the attempt was queued. Wait for the new handshake or failure and
   [check any pending approvals](getting-started.md#approve-a-manual-connection)
   against the expected device and command surface.
4. Confirm the new WSS route in the listener's connection metadata. On the
   Gateway, run `openclaw nodes status --json`, match the original ID and
   expected commands, then run
   `openclaw nodes invoke --node <node-id> --command device.info --json`
   or another allowed, read-only command. A successful command alone cannot
   tell which listener the board used. For a second role, independently check
   its connection through WSS and exercise an authorized operation such as
   reading the conversation list. See the [compact reader instructions](../examples/esp32-node/README.md)
   if separate reader setup is needed.
5. Reboot with storage intact. Without supplying another code, repeat the
   route, signed connection, ID, role and command checks. Verify saved
   reconnect after a planned Gateway restart as well. Retire the old listener
   only after every affected device passes.

## Recovery after failure or power loss

Before the first credential write, the attempt has not changed the local
saved session. This does not guarantee the Gateway still accepts its token.
During `hello-ok`, a handed-off role can be stored **before**
the connecting role. Each role's URI and token are separate NVS writes. An
interruption can leave roles on different endpoints or a URI and token that
do not work together. The loader discards malformed records. A present record
still needs a successful signed reconnect. Power can also fail after both
writes but before the success event reaches the application.

1. Restore power and local access. The examples may retry a saved session
   automatically. The component itself has no reconnect loop. The shared
   USB `status` reports saved-session availability and Wi-Fi state. Check
   which listener actually saw each role. Reconcile grants on the Gateway
   even if the attempt was cancelled.
2. If the old session remains valid, keep or restore its original listener
   and verify the original ID and command there. If the new session works,
   repeat the WSS checks. On an idle node, `gateway connect` retries only
   the currently saved session. It cannot select the previous URI.
3. If a session is missing, mixed or rejected, repair trust or reachability
   and repeat local setup with a fresh code for the verified WSS endpoint.
   Restoring the old listener or reflashing earlier firmware cannot recover
   overwritten credentials. Never edit private NVS keys or replay a setup code.
4. If WSS remains unavailable, a temporary return to the original `ws://`
   listener requires a still-valid saved session or fresh enrollment.
   Plaintext exposes credentials to observers. Only re-enroll if authorized
   on an isolated, trusted maintenance network. Repeat the setup steps with
   the **original private LAN URI** and the same authorized profile. For
   voice nodes keep `--voice-node`. Before submitting a fresh code over USB,
   confirm the Gateway can issue exactly the required grants over that route.
   If the URI is refused or the effective grants differ or are uncertain,
   stay offline and repair WSS. Otherwise verify the original ID and required
   roles, then reboot and verify saved reconnect. Keep verification enabled
   and retire the temporary route once the WSS checks pass.

## Application-managed recovery contract

- `ESP_OPENCLAW_NODE_CONNECT_SOURCE_SAVED_SESSION` requires both `gateway_uri`
  and `value` to be `NULL`. It reloads that role from NVS and can use its
  in-memory copy on a read error. The API does not export the saved token.
  `esp_openclaw_node_dup_gateway_uri()` returns a copy of the active transport
  URI or cached session URI. Free the copy after inspecting it. It cannot
  prove persistence. Compare `esp_openclaw_node_get_device_id()` before and
  after the move.
- For explicit setup, `esp_openclaw_node_validate_bootstrap_code(code, uri)`
  checks the bootstrap format and exact URI locally. It cannot test the
  listener, TLS or approval. Submit `SETUP_CODE` with `gateway_uri = NULL`
  and the code as `value` via `esp_openclaw_node_request_connect()`.
  `DEVICE_TOKEN` requires an explicit URI and a role token the application
  already holds legitimately. Both paths can replace saved credentials.
- For a correlated result, suppress competing reconnects, acquire the
  [connection-control lease](../components/esp-openclaw-node/README.md#async-control)
  and use `esp_openclaw_node_connect_begin()` instead of the ordinary request.
  Keep the attempt ID and use `esp_openclaw_node_connect_snapshot()` until
  terminal. `credentials_saved` records a successful role write. A false
  value cannot rule out partial writes. Cancellation must drain and cannot
  undo earlier writes or grants. Release the lease once settled and wake
  the suppressed reconnect owner.
- If interruption detection is needed, persist a non-secret pending marker
  with the endpoints and roles in application storage **before** submitting.
  Clear it only after the reboot checks. The examples provide no such journal.
  An outstanding marker calls for local recovery, never automatic replay.

## Qualification before retiring an old endpoint

Run these checks with the intended firmware and SDK. This checklist describes
expected outcomes. Hardware qualification remains deployment-specific.

| Case | Required observation |
| --- | --- |
| Valid private CA and matching hostname | TLS, signed OpenClaw handshake, expected roles and commands, and a successful invocation. |
| Wrong CA or hostname | Each fails independently before an authenticated session is established. |
| Unreachable endpoint | Bounded attempt failure and a usable local recovery route. |
| Overlapping CA rotation | Both server chains validate during the overlap. |
| Cancel or power loss during replacement | Inspect each saved role after reboot and demonstrate manual recovery, including return through a still-valid old session. |
| Reboot and Gateway restart after success | Saved reconnect works without re-enrollment and the signing identity and expected grants remain intact. |
