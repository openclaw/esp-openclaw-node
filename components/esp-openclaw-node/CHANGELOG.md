# This file contains the list of changes across different versions

## Unreleased

- Build the Tab5 example with ESP-IDF 5.5.7 and `esp_video` 2.6.0. Start with a clean SDK and component tree. The SDK handles internal SPM stacks and the camera component selects the post-ISP format. CI still applies NVS and SDIO diagnostics.

## 1.4.1 - 2026-12-22

**Highlights:** USB commands now show usage for `--help` without rebooting the board or sending a Gateway request. Blank test filters no longer run every test, and empty output paths no longer write to the working directory. Example firmware drops two deprecated emSign roots.

**USB console** — From the 1.0.0 example sources through 1.4.0, `reboot --help` could restart the board. On updated firmware, use `help` to list commands or append `--help` to see usage. The console can treat `-h` and `help` in argument positions as data.

**Existing devices** — Rebuild and flash the example firmware to apply the console and trust fixes. If your private server chains only to emSign C1 or C3, switch to a supported certificate chain before flashing.

- Keep USB command help from rebooting the board, starting Talk or saving Wi-Fi settings. Reject blank targets and extra Wi-Fi arguments.
- Reject blank host tool paths and test filters before writing files or running unintended tests. Show help without starting builds or publishing.
- Align example firmware with ESP-IDF 5.5.7 by removing the deprecated emSign C1 and C3 roots. Rebuild and flash to apply the change. Gateways relying solely on these roots will need a different chain.
- Document how to move a paired node to private-CA WSS, rotate trust and recover manually after an interruption. Thanks to @DonnieFi (#236).
- Link the unsupported Waveshare 1.75C community port and document its Talk limitations. Thanks to @erazor83 for the hardware measurements (#92, #102).
- Close registry error responses promptly so release checks on Python 3.14 do not emit delayed resource warnings.

## 1.4.0 - 2026-12-21

**Highlights:** Browse conversations and compose messages on M5StickC and T-Embed, review handwritten replies on Watch and Tab5, and set up Watch and M5Dial from a compatible phone. ESP-IDF 5.5.7 fixes truncated Security2 salts during setup.

**Before upgrading** — Rebuild applications against the updated Node header. Use a clean ESP-IDF 5.5.7 checkout for Watch and M5Dial. Tab5 keeps its separate SDK requirements. The registry package contains the core component. Use the tagged repository with its submodules for board examples and Talk.

### M5StickC and T-Embed

- Add a compact on-device workspace with physical button/encoder navigation, shared agent and conversation browsing, reviewed replies, device inventory, Activity, and saved display settings. Compact profiles retain NVS offsets and use a 3 MiB factory app partition.
- Add a compact message editor with character groups, draft preview, deletion, and explicit Send/Edit/Cancel review on both button and encoder boards.
- Add compact device Identify review and confirmation screens, and retain the latest target-bound result in Activity.
- Add a target-checked Check conversation action to compact Activity, and cancel held selections when reply access changes.
- Add explicit M5StickC and LILYGO T-Embed example profiles with board identity, flash size, and the matching USB console transport.
- Let M5StickC and T-Embed nodes accept bounded display messages, report completed display generations, and return their board identity from `device.info`.
- Show Wi-Fi, IP, and Gateway status on the M5StickC and T-Embed displays, with board-specific power control and CI builds for both profiles.
- Show USB setup and command hints on compact displays before the first message, and keep the Gateway footer offline when Wi-Fi is lost.
- Add optional large text to compact display messages while keeping the heading and connection footer visible.
- Wrap compact display messages at word boundaries so sentences remain readable on M5StickC and T-Embed screens.
- Correct the compact displays' landscape orientation and the T-Embed's RGB channel order.
- Show compact device-list loading and failure states, and report content-free diagnostics for failed device requests.
- Refresh compact loading screens when an agent, conversation, preview or device request completes, and reject presses held across the result change.
- Repaint compact Home actions and Connection status when readiness changes, and cancel stale Home presses.
- Preserve saved Wi-Fi and identity on compact boards when NVS initialization needs recovery; report the error instead of erasing storage automatically.
- Add a one-attempt compact reader setup command with hidden USB input and connection-generation checks through token persistence.
- Add revision-checked USB workspace navigation with delivery receipts and counters separate from physical input.
- Report the pending messaging approval ID in USB reader status for exact request matching.
- Include the selected workspace row in local USB diagnostics without exposing conversation titles through Gateway display commands.
- Distinguish Create from Open in local USB workspace status and invalidate stale inputs when the creation action changes.
- Yield the compact display task at low FreeRTOS tick rates and limit Wi-Fi status polling to four times per second.

### Watch, M5Dial and Tab5

- Add on-device English letter/digit handwriting candidates to the Watch and Tab5 text composer, with explicit candidate acceptance and a separate Review/Send step.
- Record a voice draft on Watch, review the transcription, and send it to the selected agent with messaging access (#154, #155, #157).
- Browse agents, conversations and devices on Watch, M5Dial and Tab5. Watch and Tab5 can show live conversation text during calls (#109, #115, #121, #123, #140, #143, #211, #212, #214).
- Add local M5Dial phone setup with QR/manual discovery, painted comparison confirmation, fresh encoder/touch input, and cancellation before navigation or screen-off. USB setup remains available.
- Add local native Watch phone setup with QR/manual discovery, painted comparison confirmation, fresh touch/BOOT input, and cancellation before screen replacement or sleep. Tab5 keeps USB setup.
- Let Tab5 users hide Live Talk transcripts in Display settings and retry saving the preference without changing it. Thanks @barbarhan (#283).
- Show Turkish and other Latin-1 and Latin Extended-A characters in Tab5 conversations and draft review at both reading sizes. Thanks @barbarhan (#281, #282).
- Let the configuring agent session report a M5Dial action outcome with `dial.complete`; correlate replies with the latest press and reject stale, duplicate, reconfigured, or reconnected results.
- Use the mobile app's animated OpenClaw lobster on the 1.8-inch watch, with blinking, claw and antenna movement, mood expressions, and speech-reactive mouth animation. Other board displays are unchanged.
- Reveal long conversation titles on the focused M5Dial row and reader heading, keeping neighboring rows still and selection unchanged.
- Honor the Watch's reading-size preference in agent names, IDs, and directory status messages while preserving compact or comfortable row spacing.
- Keep long Watch agent identities readable in a scrollable detail view, with reading-size-aware text and fixed actions above the live-call footer.
- Honor the Watch's reading size in conversation titles and summaries, keeping long text within separate single-line rows in both list densities.
- Follow reading size in Watch and Dial conversation-reader headings, revealing long titles while preserving menu styles and reading space.
- Use the PSRAM-enabled system heap for Tab5 LVGL allocations to avoid exhausting its default private pool during room UI startup; verify the resolved firmware allocator in CI. Thanks @barbarhan (#278).

### Talk and audio

- Add room/watch `talk.say` to queue a bounded spoken confirmation on the current voice call through `talk.client.say`, with visible Gateway failures and no retargeting after call replacement.
- Fix room recording with 20 ms G.711 encoders by retaining incomplete frames between reads and padding the final frame on stop. Thanks @barbarhan (#279).
- Reduce watch voice-call display load by skipping unchanged mascot redraws, resting large image transforms during calls, and separating audio codec work from display timing.
- Defer room/watch call-timeout cancellation and logging to the Talk worker, preventing timer-service stack exhaustion while preserving stale-call protection.
- Count discarded AFE input frames as errors and expose capture-read and fetch timing in room/watch audio diagnostics.
- Give the watch's capture-copy pipeline equal priority with audio decoding while preserving its core and stack.

### Connections, access and memory use

- Reduce memory use during Gateway handshakes and reject Gateway JSON strings that cannot be decoded without losing data (#107, #108).
- Preserve a current WebSocket disconnect when the worker queue is full, so saved-session recovery still receives its terminal event; check retained transport failures while draining busy queues.
- Handle empty initial WebSocket data notifications without restarting a frame, and report inbound allocation failures with their original memory error and numeric diagnostics.
- Restore previously granted reader write access after reboot or primary reconnect, including retryable local URI-copy failures, with a read-only fallback and no automatic approval request.
- Let applications prepare custom UTF-8 reader drafts with the existing recipient, review and single-send checks.
- Share the Dial's agent, conversation, reviewed-reply, and device-reader backend with other board applications, including configurable reader identity and TLS server name.
- Add a reviewed Identify command lifecycle for supported compact displays, with current inventory and write-access checks and separate accepted, rendered and unknown outcomes.
- Validate remote display receipts against the target, command, content and render generation before reporting completion.
- Retain advertised display commands in device inventory, and apply the shared bounded JSON validation before decoding device identities.
- Parse device inventories one node at a time to reduce peak memory when opening Devices after composing a message.
- Avoid temporary RPC payload trees and reserialization in the compact reader, reducing memory needed to open device lists while preserving callback ownership and validation. The opt-in Node configuration field is appended; consumers must rebuild against the updated header.
- Request compact Gateway health and startup snapshots, without duplicate assistant-text events, on the compact boards' operator connection to reduce inbound memory pressure.
- Request two conversations per page on compact boards to reduce temporary response memory, with a configurable reader page size and unchanged pagination.
- Request the Gateway's smaller session-list projection so conversation pickers do not receive unrelated runtime metadata.
- Report bounded, content-free diagnostics for reader request, response-copy, and parse failures, including Gateway response serialization allocation failures.
- Release idle TLS buffers on T-Embed so concurrent node and reader sessions leave larger free heap blocks.
- Let the T-Embed display share the system heap so its reserved GUI pool cannot prevent a reader connection.
- Let the M5StickC display share the system heap instead of reserving a separate 32 KiB pool, and report internal heap headroom through a USB reader diagnostic.
- Release idle TLS buffers in the M5StickC profile to reduce memory held by concurrent node and reader connections.
- Synchronize M5StickC and T-Embed clocks asynchronously after Wi-Fi connects and validate TLS certificate dates without blocking serial provisioning. Allow an explicit certificate/SNI name for end-to-end TLS passthrough relays.
- Add an optional macOS LAN TLS passthrough helper with exact node source admission, router identity checks, bounded connections, and automatic rebinding within the configured LAN.
- Document private-CA trust configuration, staged CA replacement, and the current limits of saved-token endpoint migration and rollback.
- Define application-managed private-CA endpoint recovery, separating operator reprovisioning from saved-token migration and transactional rollback. Thanks @DonnieFi (#236).
- Add credential-free validation of bounded bootstrap codes for one exact Gateway, and wipe temporary decoded authentication material.
- Allow an idle client to remove a locally advertised scope before reconnecting, without changing stored Gateway grants or credentials.

### Setup and credential handling

- Recheck live setup authority on tracked Gateway requests before connection and credential side effects.
- Cancel exact queued or active Gateway setup attempts independently of queue capacity. Keep cancellation pending until credentials or transport drain, and fence later token writes while preserving earlier saved effects.
- Bind confirmed Gateway setup operations to native connection ownership, live authority, exact outcomes, cancellation draining, and explicit reconnect handback.
- Add lease-bound Gateway connection attempts with exact request IDs, bounded outcome snapshots, and saved-credential effects. Old connection events cannot complete a queued replacement.
- Add an opt-in connection-control lease for setup owners, excluding competing console and saved-session requests without disconnecting the current Gateway. Revalidate ownership after credential loading and keep replacement work reserved through old-session callbacks.
- Bind confirmed setup sessions to native Wi-Fi attempts, retaining ownership between operations and until cancellation drains, with correlated failure and recovery receipts.
- Add native-radio Wi-Fi setup attempts with correlated outcomes, authority checks, cancellation draining, and explicit recovery after drain failures. Remote-radio backends remain unsupported by this API.
- Keep Wi-Fi status and connection waiters disconnected after Disconnect or Forget, even when an older IP notification arrives afterward.
- Serialize explicit Wi-Fi credential, connect, disconnect, and scan operations so concurrent commands cannot change station configuration during an active scan.
- Provide native setup bootstrap entropy under existing Wi-Fi ownership, requiring active nonsleeping RF without changing radio configuration or reconnect policy. Down, busy and remote radios fail without producing a seed.

### Builds and browser installation

- Add staged browser USB firmware manifests for ESP32-S3, ESP-BOX-3, and M5Dial, with exact stable-release CI provenance and opt-in Pages publication that rechecks release eligibility before each remote write.
- Stage original M5StickC and T-Embed browser-install images with checked board, console, chip and flash profiles; preserve distinct artifact IDs for their shared source example.
- Package original ESP32 firmware for the M5StickC CI build while retaining each example's target restrictions and flash offsets.
- Use WebSocket client 1.9.0 across examples and the component, update the room WebRTC stack to v1.3.0, and build non-Tab5 examples with ESP-IDF 5.5.7. Watch and Dial now require a clean 5.5.7 SDK and no longer patch it during setup.
- Explain saved `sdkconfig` precedence and safe selective updates or backed-up regeneration for repeat example builds. Thanks @DonnieFi (#235).
- Bound reader-test fixture formatting before advancing buffer offsets, and refresh CodeQL and artifact-upload actions.
- Batch main CodeQL security scans every six hours while retaining pull request and manual analysis.
- Use the standard GitHub Actions runtime budget for CodeQL instead of the rollout-specific 20-minute job cap.

### Phone setup development history

These entries describe intermediate steps. The final Watch and M5Dial builds include the setup screens and use the fix in ESP-IDF 5.5.7. Do not apply the earlier 5.5.6 patch.

- Add shared local phone-setup presentation with QR/manual details and comparison confirmation gated on completed painting and fresh physical input. Board entries remain separate work.
- Add a shared native Watch/Dial phone-setup runtime with ephemeral Security2 credentials, bounded local controls, synchronous cancel and owner-task BLE/native-operation draining. Device screens and phone integration remain separate work.
- Guard native Watch/Dial Security2 callbacks with exclusive transport admission, authenticated peer revocation, bounded application crypto buffers, and checked sensitive-log suppression. BLE server, endpoint and phone integration remain separate work.
- Route bounded phone-setup requests through the canonical session, transfer, Wi-Fi and Gateway owners, with immediate admission receipts, explicit observation mapping, and cancellation draining. BLE/mobile adapters remain separate work.
- Define bounded phone-setup responses with explicit public result codes, operation receipts, exact-attempt save observations, and scan truncation. Dispatch and BLE/mobile integration remain separate work.
- Define bounded phone-setup application requests with exact generation/operation IDs and allocation-free decoding of Wi-Fi credentials and setup codes. Response messages, dispatch, and BLE/mobile integration remain separate work.
- Add bounded phone-setup transfer assembly with checked retries, repeatable response pulls, live peer authorization, and credential-buffer wiping. BLE and mobile integration remain separate work.
- Add a shared setup-session API for Watch and Dial integrations, with local confirmation, live peer checks, bounded operation receipts, and cancellation draining. BLE/mobile adapters and device setup screens remain separate work.
- Add exclusive Wi-Fi setup admission with fenced scan access, deferred automatic reconnects, and rejection of competing console mutations. This preserves the current link; asynchronous setup joins and BLE integration remain separate work.
- Add a bounded phone-setup endpoint mailbox with explicit fragment/pull retries, canonical owner dispatch, peer/generation fencing and cached-reply expiry. BLE server, device screens and phone integration remain separate work.
- Define a shared bounded setup-frame codec for future Watch/Dial phone provisioning, with explicit request, response, acknowledgment, pull, and error shapes. BLE transport and device pairing remain separate work.
- Guard native Watch and M5Dial Security2 salt generation against short SDK allocations with a pinned, source-verified ESP-IDF patch, recording its identity in firmware bundles. Short salts fail safely before use; BLE setup presentation remains separate work.
- Update non-Tab5 builds to ESP-IDF 5.5.6 and requalify the source-verified Security2 salt guard while retaining the separate Tab5 SDK contract.

**Qualification scope** — Host checks, the component test application build and all eight example firmware builds in CI. Physical board tests, BLE pairing, live Gateway recovery, audio, display and peripheral checks remain outside this release verification.

## 1.3.1 - 2026-10-23

**Highlights:** Security: remove affected CA roots from the examples' trust bundle; a firmware rebuild is required to apply the trust change.

- Remove the affected AAA Certificate Services and emSign ECC Root CA - G3 roots from the maintained examples' public CA bundle; existing firmware must be rebuilt with the updated bundle to apply the trust change. Thanks @joshavant. (#91)

Qualification scope: host checks and CI firmware builds only. Publication requires all seven firmware builds to pass on the release commit. No hardware flashing, on-device Unity execution, live Gateway pairing/reconnect, acoustic wake/Talk, display/Canvas, camera/DMA, SD-card removal, or C6 coprocessor qualification is claimed for this release.

## 1.3.0 - 2026-10-20

**Highlights:** Local Start/Stop Talk controls, opt-in voice-agent owner actions, and safer gestures and connection recovery for room, watch, and M5Dial nodes.

- Add local Start Talk / Stop Talk controls over the room/watch home screen, face, and Canvas, using the existing Talk admission and teardown lifecycle.
- Add an opt-in room/watch setting for voice-agent owner actions, including other-node control, requiring separate Gateway approval and preserving read-only voice access by default.
- Wake a dark room/watch display before accepting local Talk input, so an invisible control cannot start a call on the first touch.
- Keep room/watch Talk presses bound to the displayed action; cancel held gestures when Start/Stop availability changes instead of sending the opposite action.
- Cancel held M5Dial button and touch gestures when commands replace the view or control, preventing a release from confirming a newly configured action.
- Bind queued Gateway RPCs and M5Dial agent actions to their active connection; reject stale work and replies, retain controls across same-Gateway reconnects, and clear action destinations when the Gateway changes.
- Reuse the room supervisor for NVS-backed node/operator reconnects, avoiding temporary internal stacks that can prevent WebSocket tasks from starting.
- Reserve the AFE worker's internal stack for the audio source lifetime so repeated Talk transitions cannot lose microphone capture to fragmented RAM.
- Reduce watch display DMA buffers to leave internal RAM for Talk capture transitions and both Gateway connections; include the error code when AFE initialization fails.
- Suppress speaker feedback on single-microphone room/watch boards during playback and its acoustic tail.
- Include the visible M5Dial message heading and text in status readback.
- Explain the separate device and node command approvals required by manual Gateway enrollment, including recovery when a connected node reports `PAIRING_CHANGED`.
- Clarify voice-node pairing for room/watch profiles and document live Talk verification without assuming an automatic greeting.

Qualification scope: host checks and CI firmware builds only. Publication requires all seven firmware builds to pass on the release commit. No hardware flashing, on-device Unity execution, live Gateway pairing/reconnect, acoustic wake/Talk, display/Canvas, camera/DMA, SD-card removal, or C6 coprocessor qualification is claimed for this release.

## 1.2.0 - 2026-10-16

**Highlights:** New Waveshare watch and M5Dial profiles, USB Wi-Fi discovery, reliable dial gestures, and resilient connection recovery.

- Add a Waveshare 1.8-inch watch profile with CO5300/CST816S display support and shared-ES8311 microphone/speaker lifecycles for the full room-node feature set.
- Add an M5Dial example with touch/rotary controls, session-bound agent actions, an animated face, text display, and bounded buzzer playback.
- Add a bounded USB `wifi scan` command for provisioning disconnected nodes without changing saved credentials.
- Keep the M5Dial encoder editable after confirmation, recognize stationary button holds, and prevent touch drags from submitting actions or returning home.
- Retry saved-session requests rejected before admission so temporary memory pressure cannot strand a node waiting for an event that will never arrive.
- Preserve the 12-second handshake deadline through transport startup and check it while draining queued messages so stalled connections can retry. Thanks @DonnieFi. (#67)
- Update the registry WebSocket client to 1.8.0 for upstream stop/destroy race, error-handling, and close-state fixes.

Qualification scope: host checks and CI firmware builds only. Publication requires all seven firmware builds to pass on the release commit. No hardware flashing, on-device Unity execution, live Gateway pairing/reconnect, acoustic wake/Talk, display/Canvas, camera/DMA, SD-card removal, or C6 coprocessor qualification is claimed for this release.

## 1.1.1 - 2026-10-01

**Highlights:** Refreshed room-node speech dependencies, a stable CI toolchain, and reliable component publication verification.

- Update both room examples to ESP-SR 2.5.2 and pin their CI toolchain to ESP-IDF 5.5.5 while preserving the qualified Tab5 SDK image. Thanks @steipete. (#34)
- Allow bounded registry propagation time during post-upload artifact verification instead of failing immediately after a successful component upload.

Qualification scope: host checks and CI firmware builds only. Publication requires all five firmware builds to pass on the release commit. No hardware flashing, on-device Unity execution, live Gateway pairing/reconnect, acoustic wake/Talk, display/Canvas, camera/DMA, SD-card removal, or C6 coprocessor qualification is claimed for this release.

## 1.1.0 - 2026-09-24

**Highlights:** Safer teardown and Talk signaling, role-aware Gateway sessions, refreshed surface URLs, and reliable room-node builds.

- Keep Talk SDP credentials on the direct offer endpoint by refusing HTTP redirects, and fail before sending if request headers or body cannot be configured. Thanks @SebTardif for reporting the redirect risk. (#32)
- Preserve teardown when queued disconnect or connect-failure completions run during destruction, preventing reconnect admission on a shutting-down node. Thanks @SebTardif. (#60)
- Keep file parent creation inside the path when the storage root disappears, and allow side-effect-free write preflight beneath existing roots. Thanks @SebTardif for reporting the parent-walk overflow. (#31)
- Add role-keyed sessions, explicit device-token auth, operator scope advertisement, Gateway events, and correlated asynchronous RPCs for voice-room clients.
- Advertise gateway protocol `minProtocol 3` / `maxProtocol 4`. Current gateways strip plugin-owned capabilities (for example `canvas`) and withhold `pluginSurfaceUrls` from legacy v3-only node sessions.
- Capture `hello-ok` plugin surface URLs and expose `esp_openclaw_node_dup_plugin_surface_url()` for application URL resolution.
- Add `esp_openclaw_node_store_plugin_surface_url()` so applications can adopt refreshed capability-scoped surface URLs (for example from a `plugin.surface.refresh` RPC) into the component's canonical store.
- Add authoritative Gateway URI inspection and bound assembled inbound WebSocket messages to 2 MiB by default.
- Cancel room Talk on authoritative operator loss or exact Gateway session closure, and drain prepared-call callbacks before WebRTC teardown without changing public configuration layouts.
- Require Gateway-owned realtime control for room Talk and fail visibly before peer creation when the Gateway contract is unavailable.
- Keep directory pagination from repeating entries after unreadable file metadata is skipped.
- Keep room-node Canvas builds working with LVGL 9.6 by using its private-header umbrella instead of a moved internal header.
- Restore fresh Tab5 builds by pinning ESP Video to the 2.4.1 source required by the qualified CSI compatibility patch.
- Allow the Tab5 camera compatibility patch to discover standalone source trees across filesystem boundaries while still rejecting invalid Git metadata.
- Boost Tab5 and Waveshare playback with bounded PCM gain and tone compensation, preserve positional audio-port initializers, and bind room Talk calls to the configured agent. (#33)
- Update ESP-IDF component dependencies and the CI checkout action while preserving the vendored WebRTC stack and Tab5 firmware compatibility pins.
- Point component manifest `url`/`repository` at the repo's new home under the `openclaw` GitHub org.

Qualification: host checks and all five CI firmware builds passed. No hardware flashing, on-device Unity execution, live Gateway pairing/reconnect, acoustic wake/Talk, display/Canvas, camera/DMA, SD-card removal, or C6 coprocessor qualification was performed for this release.

## v1.0.0

- Initial public release of the `esp-openclaw-node` ESP-IDF component.
