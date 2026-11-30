# Private-CA Gateways and endpoint changes

An ESP node can connect to a `wss://` Gateway signed by a private CA. The
application must supply that CA before it creates the node. Installing a CA,
changing the Gateway endpoint, and recovering a saved session are separate
operations.

The current public API does not provide a saved-token endpoint migration,
runtime CA replacement, or transactional rollback. This guide describes the
available building blocks and their limits; it does not qualify a migration
on hardware. See [issue #236](https://github.com/openclaw/esp-openclaw-node/issues/236)
for the remaining migration work.

## Configure trust before connecting

Use a Gateway DNS name covered by its server certificate, for example
`wss://gateway.example:443`. Configure the device's clock before TLS validation.
The endpoint must accept the node's WebSocket upgrade and OpenClaw device
authentication. A browser-only sign-in page or reverse proxy that requires
HTTP Basic authentication is not a replacement for that endpoint.
Gateway password authentication is a different protocol. The public node
configuration has no HTTP Basic/header option; do not put credentials in the
URI, which can appear in transport logs.

Choose one trust path:

- Supply the private CA certificate through `tls_cert_pem`. This takes
  precedence over the certificate bundle.
- Include the private CA in the application's custom ESP-IDF certificate
  bundle. See the [certificate bundle instructions](../certificates/README.md).
  A public CA bundle alone does not trust a private CA.

For an explicit PEM, add a CA certificate file to the application's component
with `EMBED_TXTFILES "gateway_root_ca.pem"`. Apply these fields to its existing
node configuration before `esp_openclaw_node_create()`:

```c
extern const char gateway_root_ca_pem_start[]
    asm("_binary_gateway_root_ca_pem_start");

node_config.tls_cert_pem = gateway_root_ca_pem_start;
node_config.tls_cert_len = 0; /* EMBED_TXTFILES supplies a NUL terminator. */
node_config.use_cert_bundle = false;
node_config.tls_common_name = NULL; /* Validate the URI hostname. */
node_config.skip_cert_common_name_check = false;
```

Embed the CA's public certificate, never its private key. Keep hostname
verification enabled. Do not enable ESP-IDF's insecure/skip-server-verification
settings to make an untrusted certificate connect. See the
[ESP-TLS verification contract](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/api-reference/protocols/esp_tls.html).

The node copies these fields at initialization. Editing the caller's
configuration afterward does not change the live node's trust. For a compact
board with a separate operator reader, configure trust for both connections;
changing the node connection alone does not update the reader.

## Replace a CA without changing the endpoint

Plan an overlap period: deploy firmware trusting both the old and new CA,
verify its connection, then change the server certificate. Remove the old CA
in a later firmware update after verifying every affected device. Use the
custom bundle path when the application needs multiple public/private roots.

Preserve the device's identity and saved-session storage when updating
firmware. Do not erase flash or rewrite an NVS partition to install a CA.
Retain a trusted local recovery route and the prior compatible firmware.
A successful firmware build does not prove that either certificate chain or
hostname validation works on the board.

## Changing an already paired node's endpoint

`ESP_OPENCLAW_NODE_CONNECT_SOURCE_SAVED_SESSION` and the USB `gateway connect`
command use the saved URI and role token. `SAVED_SESSION` rejects a supplied
URI override. `esp_openclaw_node_dup_gateway_uri()` reports the active or saved
URI; it cannot change it. The public API does not export the saved token.
Do not edit private NVS keys or extract a token as a migration procedure.

An application can submit a new setup code or explicit device-token request
for another URI using `esp_openclaw_node_request_connect()`. Those are real
connection attempts, not a dry run: they can replace the active connection,
and a successful handshake stores returned role credentials at the new URI.
A setup code can require approval or grant changes; it does not promise to
reuse the exact old token. The separate node and operator sessions must each
be accounted for. Retaining the identity partition preserves the signing
identity, but does not guarantee the destination Gateway has approved it.

There is no separate validate-then-commit endpoint operation. A failed or
cancelled attempt does not guarantee that the old session is still usable:
credential writes may already have occurred, including a handed-off role
token. `credentials_saved` records successful writes, not an atomic commit or
rollback result. Power loss and a failed NVS write must not be interpreted as
restoration of the previous endpoint. Cancellation drains the attempt; it
does not undo Gateway grants or saved credentials.

If exact token preservation, power-loss recovery, or automatic rollback is
required, keep the existing endpoint reachable while the migration operation
is designed and qualified. Do not substitute a plaintext proxy or disable
certificate checks as the permanent solution. The current examples' USB
provisioning commands are not a transactional migration tool.

## Qualification before retiring an old endpoint

Use a non-production device with the exact application and SDK versions that
will be deployed. Keep secrets, full frames, setup codes and device tokens out
of shared logs. Record the signing identity and role metadata through trusted
administration tools without exporting secret values.

| Case | Required observation |
| --- | --- |
| Valid private CA and matching hostname | TLS, signed OpenClaw handshake, expected role/commands and a successful invocation. |
| Wrong CA or hostname | Connection fails; no authenticated session is reported. |
| Unreachable endpoint | Bounded failure and a usable local recovery route. |
| Overlapping CA rotation | Old and new server chains both validate during the overlap. |
| Cancel or power loss during replacement | Inspect the actual saved state after recovery; do not infer rollback from a cancelled receipt. |
| Reboot and Gateway restart after success | Saved reconnect works without re-enrollment; signing identity and expected grants remain intact. |

Test node and operator connections separately. A node invocation does not prove
reader access, and an HTTP health check does not prove a signed node session.
Retire the old endpoint or CA only after the required device results pass.
