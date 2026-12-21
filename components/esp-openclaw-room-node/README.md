# esp-openclaw-room-node

The canonical OpenClaw room-node product component. It owns dual node/operator
sessions, reconnect and setup-code fallback, Talk lifecycle, ambient wake,
Canvas/A2UI, the responsive face, command registration, and startup policy.

Board examples provide three required narrow ports: display/input,
board-tested audio handles and AFE topology, and board services. An optional
storage port exposes an approved file root. Codec models, pins, panel
controllers, remote-Wi-Fi transport, and scheduler profiles remain outside
this component.

Non-animated displays use a static OpenClaw home with board identity, separate
Wi-Fi/Gateway/Talk facts, and bounded setup guidance or error details. Canvas and Diagnostics
cover the home without replacing those facts. The optional trailing
`display.idle_brightness` field accepts 0-100; omitted or zero preserves idle
display sleep, and explicit off requests remain unchanged. A nonzero value
keeps the backlight dimly lit and consumes more idle power. The home is a
status surface, not evidence that touch, camera, networking or Talk has been
qualified on a particular board.

Tab5 uses the PSRAM-enabled system heap instead of LVGL's private 64 KiB pool.
The 1.8-inch Watch allocates LVGL objects, styles, and render data in PSRAM.
This preserves internal RAM for the radio and task stacks as menus grow; other
boards retain their configured LVGL allocator.

The local **Start Talk / Stop Talk** control uses the same admission and cleanup
as wake-word and remote Talk commands. Readiness comes from the operator and
media state; unavailable and stopping states disable the control. On Watch,
browsing Home, menus, settings, agents, conversations, or Canvas during an active call
shows **Return to call** instead of Stop. That action opens **Live call**
without ending it; **End call** on that page ends it deliberately. Diagnostics
hide the control. **Menu → Live call** opens a dedicated Watch page with an
explicit **Start call** / **End call** control and current connection/audio
guidance. Opening the page does not start a call; Back keeps an active call
running. USB `menu call` opens the same page. Other idle Watch menus, readers,
and Canvas hide the Talk control and use its space for content. On boards that sleep the display, the first touch on a dark Talk control only wakes the
display; tap the visible control again to start or stop Talk. If the
button's action changes during a press, release and press again; a held Start
press cannot become Stop when wake word or a remote command starts Talk.

On the Watch, **Settings → Display** contains **Brightness** and **Reading
text**. Standard and Larger resize menu and settings labels, agent and conversation
pickers, conversation previews,
reviewed voice drafts, and scrollable Connection details. Menu touch targets and
status icons keep their size; list spacing remains a separate choice. The
preference is saved locally and restored after restart. **This Watch → Display**
opens the same controls. USB `menu brightness` and `menu reading` open the
corresponding subpages.

**Display → List spacing** switches between Compact and Comfortable. It changes
row height and spacing in menus, agent and conversation pickers, and device lists;
font size stays separate. Longer lists scroll within their content area, keeping
Back and the Talk control available. Compact is the default. The choice is local
to this Watch and survives restart; USB `menu density` opens the same control.

Awake brightness, reading size, and list spacing use the shared UI NVS namespace on
Watch, Tab5, and Dial. Missing or invalid stored values use the board default.
A storage error remains visible on its preference page. Choose the value again
to retry. A failed text or spacing save keeps the previous selection. A brightness
change can work for this boot even if saving fails. Its page reports that limit.
The saved awake level does not replace idle sleep or the camera minimum.

**Settings → Help** and **This Watch → Help** contain Navigation, Messages,
USB setup, and Status topics. Each opens a scrollable reading page that follows
the text-size preference and keeps **Return to call** available during a call.
Back returns to the topic list, then to the page that opened Help. USB `menu help`
opens the same guide. The USB instructions remain available under Other ways.

The native 1.8-inch Watch adds **Settings → Phone setup**. Start explicitly
opens the shared Security2 runtime; the local screen shows ephemeral QR/manual
details and a comparison code for a compatible OpenClaw phone client. Confirmation
requires completed painting, new released touch/BOOT samples, then a fresh touch.
BOOT cancels; it never confirms. Cancel, navigation, screen-off, Camera,
Diagnostics, and Canvas takeover revoke setup before covering or replacing it.
The existing BOOT task copies runtime snapshots and samples GPIO under the display
lock. No remote menu or Canvas command can open or confirm phone setup.
Tab5 keeps USB setup. Physical panel, BLE exchange, and companion-phone validation
remain required on the actual boards.

On the 1.8-inch Watch, **Menu → Agents** opens the agent directory.
Swipe the list to browse up to eight agents per page; use the arrows for more
pages, and tap a row to inspect its name and exact ID. Initials replace emoji
that the embedded font cannot display. Back returns to the list or menu.
Idle pages use the full content area; open Live call to start Talk. An active call
offers **Return to call** without covering the page content.
**Use for next Talk** chooses the
agent without starting a call or changing an active conversation. The button
confirms the choice after the room owner accepts it; Home shows the next
agent. The Home agent capsule opens the directory directly and shows that
accepted agent's configured fox/lobster avatar or initials. **Automatic** means
Gateway-default routing. A short Home headline shows availability rather than
repeating the selected agent or the action below it. The capsule hides during calls and voice drafts so it
cannot be mistaken for their recipient. While selection is pending, Start Talk is disabled. A lost operator
connection expires the choice and disables Start until an agent is chosen
again, or **Use default** restores Gateway-default routing for the next call.
The default action is available on the agent list and detail screens, including
after a choice expires. USB `agents default` performs the same reset.
Start carries the displayed recipient through queued admission. If selection
changes before admission, the request asks you to start again; it never moves
silently to the new recipient. Stop still applies to the active call.
Returning Home keeps the screen awake for ten seconds before the configured
idle display policy resumes. Loading, offline, empty, denied, oversized, and
timed-out requests have visible outcomes. USB `menu agents` opens this screen
for hardware inspection.

Watch Home has one primary action below the mascot and headline. It offers
**Hold to record** when capture is ready. Without capture, a retained reader
offers **Continue conversation** with its own agent name; otherwise Home offers
**Choose agent**. Offline and setup states offer **Connection**. Continue does
not change the next Talk recipient shown in the agent capsule. During a live
call the primary action is **Return to call**. Draft review keeps its explicit
Edit / Review and Discard actions.

The local USB command `agents refresh [offset]` reads a page of up to eight
agents through the existing operator connection. `agents` reports its state
and copied identities; `agents close` releases the page. Browsing does not
change the Talk target. The Gateway currently returns the entire roster, so responses larger than 32 KiB are
rejected before parsing.

`agents select <id>` chooses a current-page agent for the next Talk session.
The selection uses the exact `agents.list.mainKey` returned by the Gateway;
missing routing metadata leaves the roster browsable but prevents selection.
The admitted session keeps its target when another agent is chosen or the
browser closes. `agents selection` reports the next target, and `agents default`
explicitly restores Gateway-default routing. A lost or replaced operator
connection, or a changed Gateway URI, expires the selection: choose again
from a refreshed roster before starting Talk. This choice is not persisted.

Directory requests wait during Talk startup and teardown. A 15-second
directory timeout does not disconnect the shared operator or interrupt Talk
and Canvas. Only one request can remain outstanding; a new refresh waits for
its predecessor to complete or be drained by disconnection. Reconnection or
a Gateway change invalidates the old page and late responses.

`talk.say {"text":"Set to 23 degrees."}` sends a short confirmation into the
current connected voice call. Text is limited to 1024 UTF-8 bytes. The response
`{"queued":true}` confirms local submission; a Gateway rejection appears on
the display without ending the call. A stopped, disconnected, or busy call
rejects the command. Add `talk.say` to the Gateway command allowlist and approve
the updated node surface. The Gateway must support `talk.client.say`.

The audio port's input gain override is optional. Boards that set
`configure_input_gain` also provide `input_gain_db`; otherwise shared media
initialization preserves the codec or board default.

The board-owned `playback_gain_db` is an optional 0–12 dB post-decode PCM16
boost; zero leaves playback samples unchanged. The shared renderer applies it
with fixed-point saturation immediately before diagnostics and I2S output.
Compressed media is never mutated. Boards with a physical speaker-reference
channel retain it for AEC. Boards without a reference channel, such as the
single-microphone `M` watch, use half-duplex capture: microphone PCM is replaced
with silence during non-silent speaker writes and for 300 ms of capture afterward.
Silent playback frames do not extend this tail. The
AFE and capture clock keep running, including ambient wake, but spoken
interruptions during playback are suppressed. Wait until the speaker finishes
before replying or confirming an action. This is turn-taking protection, not
acoustic echo cancellation; analog audibility and recognition still need a
physical check. Samples above the remaining digital
headroom saturate at PCM16 full scale; this is not a limiter or a guarantee
against analog distortion. Diagnostics shows the configured volume and boost.

Storage is explicitly optional. A board that supplies a canonical file root
gets the bounded file-transfer commands and storage metrics; boards such as the
Waveshare adapter advertise no file surface.

`dir.list` page tokens track directory entries visited, including entries skipped
because their metadata could not be read. Pass `nextPageToken` unchanged to
continue a listing. Pagination is not a snapshot; directory changes between
requests can still change the results.

`file.write` with `createParents: true` creates missing parent directories,
including the configured root if it disappeared after registration. Adding
`preflightOnly: true` validates a proposed write beneath an existing safe
ancestor without creating directories or files. A missing root or a disallowed
symlink still fails preflight.

`room_aec_src.c` carries the pinned `esp_capture` AEC/wake-event closure needed
by the current media stack: WakeNet only advances while its AFE fetch path is
drained. It lives here once, alongside the shared capture orchestration, until
the upstream capture component exposes the equivalent wake callback contract.
AFE/model open and close operations run on one 8 KiB internal-stack worker,
reserved when the audio source is created and retained across ambient/Talk
transitions. This avoids allocating a fresh contiguous stack after network and
playback activity has fragmented internal RAM. Include the worker in the board's
internal-RAM budget alongside both Gateway connections and playback; PSRAM
cannot serve these stack operations. If reservation fails, audio initialization
returns an error instead of postponing allocation until a call.
Node reconnects and operator startup/reconnects share the existing 6 KiB
internal-stack room supervisor with Talk teardown. Their timers are reserved
at startup and queue work without allocating another task. Teardown releases
an interrupted call before the next operator attempt; node reconnects remain
independent of active operator calls. The supervisor must stay in internal RAM
because client creation and saved-session reloads access NVS.

The closure retains Espressif's modified-MIT notice in
`LICENSE.ESPRESSIF-MODIFIED-MIT`. The OpenClaw home image retains its MIT notice
and source provenance in [assets/NOTICE.md](assets/NOTICE.md); the remaining
component source is Apache-2.0.

Long-press the status screen or an empty Canvas background to open the shared
Diagnostics overlay. The overlay keeps the current screen loaded beneath a
blocking, scrollable modal;
tap the large Close button (or long-press the modal) to return. Audio is shown
first: live MIC, post-AFE, and RX/SPK PCM meters include freshness, counters,
capture ownership, AFE/WakeNet mode, and renderer results.
“Renderer accepted” means the production renderer accepted PCM; it does not
prove that the codec, amplifier, or analog speaker produced audible sound.

The local speaker test queues a 1 second, 1 kHz PCM tone through the same
`av_render` → render FIFO → render tap → I2S renderer → codec/I2S TX path as
Talk playback. It is serialized against the complete Talk media lifetime and
runs from a worker task. Its result reports queued frames and renderer
acceptance only; the person at the device remains the audibility check.
Its input amplitude is reduced by the inverse board gain before entering that
same path, preserving tone level and headroom without a separate playback route.
Diagnostics presents this test as a lightweight six-object “tone buddy” card.
It updates on the existing 75 ms diagnostics refresh, reacts only while the
tone is running or during its eight-tick success bounce, and does not enable
the full-screen procedural face on boards that disable it.

The local recording backend copies mono PCM from the existing ambient drain;
it leaves that sink running and suppresses wake-triggered calls until recording
cleanup finishes. A worker converts 16 kHz PCM to 8 kHz G.711 mu-law, retaining
at most 30 seconds (240,000 encoded bytes) in PSRAM. It carries partial encoder
frames across microphone reads and pads the last frame with silence on stop.
Stop preserves the draft. Cancel, queue overflow, malformed input, codec failure, or a stalled source
discards it. Recording, the speaker test, and Live Talk share one media owner;
busy Talk startup fails visibly without opening a peer or contacting the Gateway.
On Watch, hold **Record** for 250 ms to start, release to transcribe, or slide
up to cancel. The 30-second limit ends capture automatically. A transcription-only
Gateway session receives bounded audio chunks on the original operator connection;
it never starts an agent turn. The review screen shows final text only after the
provider finishes, with scrolling for long drafts. **Discard**, leaving Home,
changing the recipient, or losing the connection clears the draft. Empty speech,
provider failures, and timeouts offer re-recording.

With [voice actions](#voice-agent-actions) enabled and approved, select an agent
before recording. **Edit / Review** opens the same editor used for typed replies.
Edit the transcription, then choose **Review**. **Send** submits it to that agent's
existing main conversation. It uses the session and branch captured when recording began.
A changed or missing conversation must be opened and recorded again. Default
firmware still permits local recording and transcription, with Send disabled;
it retains the read-only Live Talk permissions.

Watch and Tab5 readers have a **Write reply** action for an available conversation.
It opens a local text draft for that exact agent and conversation. Browsing and
typing do not change the next Talk recipient. Text entry does not need a microphone
or a ready Talk session. Watch uses paged English letter, number, and punctuation
keys with cursor, space, and delete controls. Tab5 uses a QWERTY keyboard. Drafts
accept at most 2047 UTF-8 bytes. Insertion never splits a character at the limit.

Choose **Review** to see the full scrollable draft and recipient, **Edit** to make
changes, or **Cancel** to discard an unsent draft. Only **Send** submits a message.
Characters that the installed font cannot draw appear as Unicode escapes in
review, with an explanatory notice. Literal backslashes are doubled in that
view. The editor buffer and sent message keep their original UTF-8 bytes.
Malformed transcription text fails before it reaches the editor. Messaging access
must still be enabled at submission. A changed reader or connection invalidates
the unsent draft. Open the conversation again. Drafts do not survive a reboot.

Send is explicit and single-use: **Sending** waits for Gateway acceptance,
**Accepted** means the turn is running, and **Sent** means this turn finished
(or handed work off). **Check delivery** means the connection or acknowledgement
was lost; inspect **Conversations** before trying again. No message is replayed
automatically. Leaving Home preserves submitted status; **Done** releases the
local view without aborting an accepted turn. **Conversations** refreshes the
agent directory and opens that agent's conversation list when present on the
first page, otherwise it leaves the directory available for navigation. Replies
are read through the existing conversation reader, not spoken by this flow.

Room endpoints request 400 ms of provider server-VAD post-speech silence for
each Talk session. The player uses the pinned 4 KiB raw and 6 KiB render queue
capacities: they start playback immediately and bound stale audio backlog under
stalls, but they do not measure or promise total speech-to-response time.
Talk WebRTC is audio-only. A compatible Gateway must own realtime control and
return the negotiated Gateway-control descriptor; older Gateways fail visibly
before the room creates a peer.

Session routing uses the Gateway's existing Talk configuration. On an explicit
multi-agent Gateway, select the intended agent with `talk.agentId`; the shared
[Talk adapter](../esp-openclaw-talk/README.md) prepares an owned main-session key
and retains it until the call closes. No firmware-specific agent setting is
needed, and a configuration change affects the next call rather than an active
one.

The USB REPL also exposes one local-only command with four exact forms:
`diagnostics open`, `diagnostics close`, `diagnostics tone`, and
`diagnostics status`. Open/close queue the modal operation onto the LVGL task;
tone queues the same asynchronous speaker test as the button. These are not
OpenClaw node commands and require no gateway allowlist entries. The open and
close commands report that work was queued; `diagnostics status` reports the
state after the LVGL task has executed it.

Audio diagnostics count an AFE feed as accepted only for a positive vendor
return; a full-ring drop returns zero and counts as an error. The console
and overlay also report the maximum interval between capture read calls and the
maximum time inside AFE fetch, in microseconds. These maxima reset when AFE starts
a new run. A long read interval with short fetches points to downstream scheduling
or queue backpressure; the values identify where to investigate, not its cause.

Talk admission freezes the authoritative operator handle, its authenticated
connection incarnation, the Gateway origin, and a monotonically increasing
call generation before the wake/command worker or media gate can run. Losing
that operator, deliberately rebinding its Gateway, or receiving an exactly
matched Gateway `session.closed` event cancels the admitted call. Reconnecting
never revives it. A node-role disconnect alone keeps the quiet reconnect path;
recoverable final errors do not terminate Talk.

All stop causes share a durable cancellation latch and a one-slot coalesced
worker wakeup. Media callbacks, setup failures, and per-call timeout IDs carry
the generation, so a reused WebRTC address cannot give an old action authority
over a replacement call. Teardown seals/drains the reusable Talk callback owner
before SDK close, restores ambient capture, releases the media gate, and updates
UI before making another call admissible. It runs only on the worker, including
canceled starts and failed setup. The operator Node is reused across reconnects
and remains alive for pending RPC cleanup.

The source-only [lifetime tests](tests/README.md) exercise these boundaries with
synthetic transports. Verify operator control loss and acoustic teardown on the
target board as well; host results do not establish audible continuation or
hardware behavior.

## Tab5 Home and navigation

The 1280 × 720 landscape Tab5 uses a dedicated Home with agent identity, live
connection facts and **Talk to agent**. **Menu** opens Talk, Connection, Canvas,
Agents, Conversations, Devices, and Settings.
Tab5 reading text uses Montserrat at 28 or 36 px with Latin-1 Supplement and
Latin Extended-A glyphs. The [font license](assets/montserrat/OFL.txt) also
ships in the Tab5 firmware bundle. The smaller displays retain their built-in
fonts and the composer escapes unsupported characters during review.

Connection explains the existing USB setup route; QR and Bluetooth pairing are
not implemented. The next Talk recipient stays fenced through touch admission;
an active call keeps its own recipient. **Return to call** opens its End control
without starting or stopping a call while navigating.

Navigation targets are at least 96 native pixels tall (about 8.3 mm on the
nominal 110.69 mm display width); the primary control is 104 pixels. Host LVGL
captures validate geometry and behavior, not touch ergonomics or audible speech.
**Menu → Agents** provides native-size directory rows, configured avatars and
explicit selection for the next Talk. Open an agent's **Conversations** to browse
and read that agent's history or create an empty conversation. **Menu →
Conversations** resumes the retained reader. Returning Home hides conversation
excerpts; it does not replace the selected Talk recipient. Pending, offline,
empty and failed requests use the same guarded state owners as Watch.

Tab5 also exposes [native settings](#tab5-settings) through the shared settings owner.
Watch and Dial retain their own layouts and input behavior.

## Messaging access

Default Watch and room-node firmware can request messaging access without a
rebuild. Finish Live Talk, discard any unsent voice draft, and wait for pending
chats to finish. On Watch, open **Settings → Messaging → Request access**, then
approve the exact device request on the Gateway. The screen distinguishes
waiting for approval, reconnecting, enabled, declined, and expired requests.
You can go Back while approval continues; **Try again** is available when the
supervisor permits it. **This Watch → Messaging** opens the same screen.
The USB equivalents are `messaging request` and `messaging` for status.
This requests `operator.read`, `operator.talk`, and `operator.write`; it does
not request `operator.admin` or enable owner-level voice tools.

The supervisor waits for approval, disconnects only the operator, adds write
to its declared scopes while idle, and reconnects with the approved token to
the original Gateway. `enabled` appears only after that handshake succeeds.
The existing SDK saves the credential; this flow adds no token store. If the
handoff fails, `messaging request` retries that approved credential without a
new approval request. Keep the device powered until it reports enabled.
An expired local wait can still accept a late approval; it never resubmits on
its own. Changing Gateways invalidates the previous pending approval.

Messaging enables explicit new-chat creation and reviewed text or voice-draft Send.
The runtime selection resets after a reboot; default firmware again declares
only read/talk until access is requested. Previously granted Gateway scopes
are not revoked by rebooting. The Settings interface for this flow is separate
from the current USB command.

## Voice agent actions

Default firmware requests `operator.read` and `operator.talk`. Conversation and
the Gateway's read-only voice tools are available; spoken requests cannot run
mutating agent tools. Receiving authorized node commands, such as Canvas or
`talk.start`, is a separate capability.

To allow voice actions, prepare the credential **before** enabling the build
setting. Use a Gateway that supports `device.scopes.requestUpgrade` and
`device.scopes.waitUpgrade`:

1. Flash the default firmware and pair with a voice-node setup code. Wait for
   `operator Talk session ready` and stop any active call.
2. Run `voice-actions request` in the USB console. On the Gateway, run
   `openclaw devices list`, verify the exact request ID and device identity,
   and approve its `operator.read`, `operator.talk`, `operator.write`, and
   `operator.admin` scopes with `openclaw devices approve <requestId>`.
3. Run `voice-actions complete <requestId>` in the USB console. Wait for the
   new `operator Talk session ready` message: queued completion alone does
   not mean the replacement token has been saved.
4. Enable **OpenClaw room node → Request owner access for voice agent actions**
   (`CONFIG_OPENCLAW_ROOM_VOICE_ACTIONS=y`) in `idf.py menuconfig`, rebuild,
   and flash. Verify a real spoken action with an enabled agent tool. When the
   Gateway asks for confirmation of a high-impact action, answer aloud; owner
   access does not bypass that confirmation.

**This grants owner access**, including the configured agent's `nodes` tool
for spoken control of other devices and Gateway administration tools. It is
not limited to the paired watch or a single Dial. Enable it only for a trusted
voice device in a trusted environment; agent tool policy still applies.
The build option defaults to off and never approves its own request. Approval
rotates the old token, so keep power and connectivity until step 3 completes.
Interrupted preparation may require re-pairing with default firmware. Flashing
the enabled build before preparation fails authentication instead of creating
a pending approval. To return to read-only voice access, flash a build with
the setting disabled; the declared connection scopes then omit write and admin access.

An operator token that was explicitly narrowed after a previous owner approval
stays narrowed when the same scopes are approved again. If completion reports
insufficient access, a Gateway administrator must restore this device's token
scopes before re-pairing with a fresh voice-node setup code on default firmware:

```sh
openclaw devices rotate --device <device-id> --role operator \
  --scope operator.read --scope operator.talk --scope operator.write \
  --scope operator.admin
```

Keep the returned credential private. Use the voice-node setup code for USB
provisioning; do not paste the raw token into the console. Wait for operator
readiness before flashing the enabled build.

## Conversation reader

The USB `conversations` command uses the existing operator read connection.
After `agents refresh` completes, run `conversations open <agentId>` for an
agent in that current roster. `conversations` reports up to eight rows and the
server's `nextOffset`; `conversations refresh <offset>` requests another page.
`conversations preview <index>` reads up to four bounded messages from the
current page. `conversations close` releases the local view. The Watch also
opens this reader from **Agents → agent → Conversations**.
Tap a row to read its preview; drag to scroll. Back returns to the list and then
to the same agent. Reading never changes the next Talk target. The Talk control
remains available below the reader. This is a bounded read-only preview, not a
full history or a reply composer.

For USB-assisted display checks, open `menu agents` and wait for its roster,
then open a conversation with the commands above. `menu conversations` and
`menu preview` show that existing, validated reader context.

Browsing never selects an agent for Talk. Missing Talk routing metadata does
not prevent read-only browsing. Refreshing the roster, leaving the view, or
replacing the operator connection invalidates pending results. A 15-second
read timeout reports a visible state but leaves the shared Talk/Canvas
connection intact; another read waits for the outstanding callback to finish.

### Tab5 settings

On Tab5, **Settings → Display → Show transcript** switches between the live text
and a status-only call screen. The default is On. The choice applies immediately
and persists across restarts. If storage fails, tap **Retry save** to keep the
displayed choice. Speech recognition and Gateway history are unchanged.

On the Tab5, **Menu → Settings** exposes Display, Connection, USB setup,
Messaging, and Help in the native 1280 × 720 landscape layout. Controls are
at least 96 native pixels high (about 8.3 mm on the nominal display); reading
text uses 28 or 36 pixels. Long details scroll, including while a call reserves
space for **Return to call**. Brightness, reading size, and spacing last until
restart. The camera indicator keeps the display at least 40% bright even when
the saved brightness is lower.

**Connection** shows measured Wi-Fi details and separate Gateway/Talk states.
It refreshes the network sample only while visible and awake. **Messaging**
uses the existing Gateway approval flow; it does not grant access locally.
Tab5 setup still requires the USB console. QR/Bluetooth phone pairing,
on-screen text entry, recorded voice drafts, reconnect/reset controls, and
remote-radio provisioning from the display are not implemented. Blank Home
taps do not toggle Canvas; use its explicit Menu entry.

### Device inventory

The USB commands `devices refresh`, `devices`, and `devices close` read the
Gateway's authorized `node.list` inventory through the existing operator read
connection. Discovery does not select an agent, start Talk, invoke a command,
or request additional scopes. Missing pairing and connection facts remain
unknown rather than implying approval or availability.

The snapshot holds at most 16 devices from a 32 KiB response. An oversized list
is rejected rather than truncated; names and model labels are bounded to 64
bytes without splitting UTF-8 characters. Closing the view or replacing the
operator connection invalidates pending results. A timeout retains its callback
until completion without disconnecting the shared Talk socket.

Each refresh has its own 15-second deadline, including when it waits behind
an invalidated request. Expiry reports a timeout and requires an explicit
retry; the old callback cannot keep a reopened view loading indefinitely.

On the Tab5, **Menu → Devices** uses the same inventory and refresh lifecycle,
with 96-pixel minimum controls and scrollable device details. **This Tab5**
remains available offline and opens local Display, Connection, USB setup,
Messaging, and Help. Returning to an active call preserves its owner and does
not start or stop Talk. Device discovery is read-only; these pages do not invoke
remote devices.

On the Watch, **Menu → Devices** keeps **This Watch** available offline and
shows three Gateway devices per page. Tap a remote device for its model,
connection, and pairing facts; missing facts say **Unknown**. The top Refresh
action reloads the inventory. Back returns to the same page. A reconnect or
replacement result cancels a held tap, and leaving Devices releases its
inventory. Browsing never changes the Talk recipient or sends a device
command. Remote controls are not part of this read-only view.
Remote device details wrap names and models at the selected reading size.
Scroll to reach longer details while Back and Return to call remain available.

On the Watch, **Settings → Connection** (also reachable through **This Watch**)
shows Gateway and Talk state above a scrollable Wi-Fi readout. The readout uses
the same bounded formatter as the Dial: saved network, current IP, measured
signal/channel, unknown observations, disconnect code, and USB setup guidance.
Phone pairing is explicitly marked unavailable. These are read-only details.
The network sample refreshes once per second while this page is visible and the
display is awake. Refreshing preserves the reading position; reopening starts
at the top. Hidden pages and accepted display sleep stop network polling.

### New conversations on the Watch

In an agent's **Conversations** list, **New chat** opens a review of the selected
agent. **Create empty conversation** creates a fresh, empty Gateway conversation;
it sends no initial message, resets no existing conversation, and leaves the
current and next Talk target unchanged. **Open conversation** reads the exact key
returned by the Gateway. Sending a message remains a separate action.

Creation uses the existing `CONFIG_OPENCLAW_ROOM_VOICE_ACTIONS` opt-in and its
USB approval procedure above. The default read/talk build explains that setup
requirement and cannot submit a creation request. No additional access is
requested by opening the review.

Back dismisses an unsubmitted review. After submission it only hides the status:
a created empty conversation remains on the Gateway. A timeout, disconnect, or
unrecognized result displays **Outcome unknown** and is never retried
automatically. Check Chats before creating another conversation. A late valid
receipt can resolve that status, but a replaced connection must reload Chats
before opening it. Pending creation never disconnects the shared Talk/Canvas
connection to recover from a timeout.

### Handwritten replies on Watch and Tab5

The text composer's **Handwrite** button opens an on-device character pad. Write
one English letter or digit, tap **Recognize**, select one of three candidates,
then tap **Accept** to insert that character into the same editable draft.
**abc / ABC** explicitly chooses case. Use **Keyboard** for spaces, punctuation,
cursor movement and deletion; then **Review → Send** to submit the message.
Recognition and acceptance never send a message or change the recipient.

Blank input, taps and dense ink floods show a retry instruction. **Clear** removes
the current ink; a full 512-point pad asks you to clear it instead of silently
cutting off a stroke. **Keyboard** clears the pad's ink/candidates and preserves
the message draft. **Cancel** discards an unsent draft through its existing owner.
Recipient invalidation clears candidates and blocks acceptance;
the existing draft owner still checks the destination and Messaging authority
at Send. Physical finger accuracy, latency and device memory need Studio testing.

This is case-insensitive character recognition with an explicit case choice,
not cursive or word recognition. The compact model's source attribution,
per-class benchmark results, C parity and reproduction recipe are in
[`assets/handwriting_english36`](assets/handwriting_english36/README.md).

### Live Talk text

Watch and Tab5 call views show the current turn from admitted Gateway Talk
events: recognized user text and agent output grow while partial, then the final
event replaces each excerpt. Text is bounded to 1023 UTF-8 bytes per speaker;
missing events or truncation are identified as incomplete. Navigation preserves
the active call, and ending it clears the on-screen turn. Before Talk events
arrive, the existing call view remains available.

Listening, thinking, and speaking reflect Gateway event activity; they do not
prove local audio playback. End call uses the existing call lifecycle. The
current WebRTC media contract does not expose a microphone mute control or a
portable output-interruption command, so neither is presented as working. Dial
has no microphone or speech speaker and retains its hardware-specific controls.
