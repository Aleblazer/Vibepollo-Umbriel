# Umbriel virtual stream outputs

Status: implemented and streaming. A client "virtual screen" launch was
verified live on Dec 17 2026 (results below). The
`umbriel-kms` backend advertises SDR stream outputs and creates one when a
client or application asks for a virtual display (see [umbriel.md](umbriel.md)).

## Goal

Give an Umbriel desktop session the same stream display the KWin path has: a
dedicated output sized to the client, optionally the only enabled output while
streaming, restored when the stream ends, and HDR when the client asks.

## Approach: a hot-plugged `vibeshine_drm` connector

Umbriel (wlroots 0.20) already opens the `vibeshine_drm` device (card2 on the
development machine) as a DRM backend:

```
Initializing DRM backend for /dev/dri/card2 (vibeshine_drm)
Failed to initialize mgpu blit renderer, falling back to scanning out from primary GPU
Scanning DRM connectors on /dev/dri/card2
```

So connecting one of the managed `Virtual-N` connectors should make Umbriel
create a real output, rendered on the primary GPU and scanned out on card2. The
root host then captures that connector through KMS exactly as it captures a
physical output today. This keeps the existing trust model: no capture runs in
the user's session, and no new listener is added.

Rejected alternative: `umbriel output-create` makes a headless wlroots output.
It is not a DRM connector, so it can only be captured in-session through
screencopy or ext-image-copy-capture (the `wlgrab` path). That needs a capture
process inside the session and runs into the implicit-modifier failures
reported for Umbriel in upstream issue #882. Keep it as a fallback for machines
without the kernel module.

## Pieces

| Piece | Where | State |
|---|---|---|
| Hot-plug `Virtual-N` | root vkms-control broker (`LinuxControlClient::set_connector`) via `set_kms_desktop_connector` | **done**, Umbriel only |
| Read Umbriel outputs | session broker `umbriel-outputs` → `umbriel outputs --json` | **done** (8180b1d87) |
| Configure outputs | session broker `umbriel-output-set/-unset` → `umbriel config set/unset output."<config_name>".<key>` | **done**, literals verified live |
| Sequencing | `umbriel_virtual_output.h` (`activate`, `deactivate`, `stream_outputs_t`) | **done** |
| Session backend | `kms_desktop_backend_t` (display_backend.cpp): virtual path, capture of the active output, revert and delayed revert, Umbriel only | **done** |
| Restore after host crash | journal `<appdata>/umbriel_virtual_output.json`, written before each step and undone on the next start | **done** |
| HDR | `output."<name>".hdr = "on"` on the virtual output, confirmed through `hdr_active`; capture accepts PQ on that output only | **done** |
| Noctalia plugin | optional companion, see below | not started |

### Why runtime overrides

`umbriel config set` lasts until the compositor exits and `config unset`
restores the file's value, so the user's `config.toml` is never edited. If
Umbriel crashes or the user logs out, every override disappears with it. The
only stale case is a host crash during a stream with Umbriel still running;
the host records what it set and unsets it on the next start.

Umbriel keys output blocks by the EDID config name (`make model serial`), not
the connector, so the backend resolves `Virtual-N` to its `config_name` from
`umbriel outputs --json` before configuring it.

### Session flow

1. `prepare_session` (client or application asked for a virtual display):
   choose the first disconnected managed `Virtual-N`, connect it, then admit
   the client mode through the vkms broker. The broker admits a mode only on
   a connector the caller has connected, and changes its live mode list.
2. Poll `umbriel-outputs` (up to 2 s) until the connector is listed; read its
   `config_name`. Umbriel 1.1.0 reads a connector's mode list only when the
   output appears, so if the requested mode is still missing after a 200 ms
   grace, reconnect once (the requested mode survives) and poll again.
3. `umbriel-output-set` `position` to the right of the other enabled outputs,
   `mode WxH@R` if Umbriel picked another mode, `enabled true` if it is off.
   With `virtual_display_layout = exclusive`, also `enabled false` on every
   other enabled output. Each key is journaled before it is set.
4. Pin the session to `Virtual-N`; `capture_target` accepts it only while it
   is the active stream output and the selected output.
5. A later session while it is active shares it. A resume or launch at
   another size moves it to the new mode (admit, reconnect, select) when no
   other session is streaming, display changes are allowed
   (`dd_config_revert_on_disconnect` on resume, or `umbriel_resize_on_resume`)
   and the mode is not `shared`; otherwise it keeps its mode, as on KWin. If the broker refuses the new
   mode the output stays as it was; any later failure releases it and fails
   the launch. Revert (stream end, or the configured revert delay) unsets
   every recorded key, newest first, then disconnects. A reconnect within the
   delay cancels the removal.

Any failure in steps 1–3 undoes what was already done, and the session fails
with the reason. The primary/isolated layouts are treated as `extended`.

Most clients send `virtualDisplay=1` when their virtual display option is on and
nothing when it is off, so an HDR request that names no display selects a stream
output by itself. It does not when the client sent `virtualDisplay=0`, its host
settings or the application chose a physical display or an output, no managed
connector exists, or another session is streaming a physical output; those are
refused as before. A later SDR request follows the active output only while the
exclusive layout has the configured physical output switched off.

HDR: when the client asks for HDR (and the app does not force SDR), the last
override is `hdr "on"`; the host waits until `umbriel outputs` reports
`hdr_active` (Umbriel enables HDR only after a test commit succeeds) and fails
the launch if it never does. A stream output already in HDR is switched off
for an SDR client. A resume that changes only HDR switches it without a
reconnect, and a session that would share the output at the other HDR state
is refused rather than mixed. KMS capture on a KMS desktop still accepts only
verified SDR, except on this one output while the host holds it in HDR, where
validated PQ metadata is accepted and metadata changes reinitialize capture as
they do on KWin. HDR on physical outputs stays refused: Umbriel can switch
them on its own (`hdr = "auto"`).

### Display lock

The session broker runs `umbriel-output-set` and `umbriel-output-unset` under
`/run/vibepollo/display-mutation.lock`, the lock `display-apply` and connector
changes take. `umbriel-outputs` only reads and takes no lock. The rules differ
from `display-apply` in three ways, all so that a stream's end can always
restore the monitors:

- **It waits, up to 1 s.** `display-apply` gives up at once if the lock is
  taken. Activation and release send several requests back to back between
  connector changes, and the previous owner may still be closing the lock after
  its reply. For the same reason the broker now unlocks before it reports a
  worker's exit. The wait ends early if the host disconnects.
- **It writes no uncertainty marker.** `display-apply` leaves a sticky marker
  when it fails or its completion is unknown, and an administrator must clear
  it. An Umbriel override is idempotent, journaled before it is set and undone
  either way, so a marker would only block that undo.
- **An unset proceeds without the lock** if the wait runs out, the marker is
  set or the lock file is unusable, and logs that it did. A host whose
  connector change was not confirmed keeps the lock until it exits, so refusing
  would leave the disabled monitors off. A set is refused in those cases, which
  fails the launch and undoes it.

No deadlock follows from this: the host never holds the lock across an Umbriel
request (connector changes release it before returning), every wait is bounded,
and a CLI that hangs is killed after the 5 s display deadline or as soon as the
host disconnects.

`virtual_display_mode` stays `disabled` in the machine host override, so the
host never creates an output on its own; the controller and broker identity
need no change.

## Hot-plug experiment results (Umbriel 1.1.0, RX 9070 XT, Dec 17 2026)

Connecting `Virtual-1` through configfs, with no stream running:

- Umbriel created an output within a millisecond: `'Virtual-1' connected`,
  modeset at the connector's requested 2184x1968 @ 120 Hz, placed to the right
  of the physical outputs (6400,0), with its own workspace group.
- `config_name` is `VBS Vibeshine HDR 0x00000001`: the driver's EDID make,
  model and a serial derived from the connector number, so the host can
  predict it as well as read it.
- It draws: `umbriel settle` returned at once and the output showed composited
  commits. It offers the usual stream modes (1920x1080 at 60/120 Hz,
  2560x1440 at 120 Hz, 3840x2160 at 60 Hz, 49 in total).
- `config set` takes TOML values. The broker's literals all worked: mode
  `"1920x1080@60"` switched the output, position `[8000,0]` moved it,
  `enabled false` disabled it, and `hdr "on"` made `hdr_active` true on the
  virtual output. An unquoted mode is rejected (`invalid TOML value`).
- `config unset` on each key restored 2184x1968 @ 120 Hz at 6400,0 with HDR
  off; the physical outputs were never touched.
- Disconnecting removed the output with `0 windows relocated`.

## Live stream results (Umbriel 1.1.0, RX 9070 XT, Dec 17 2026)

A Moonlight-family client launched Desktop with its virtual screen option at
2184x1968@120:

- The host connected `Virtual-1` and admitted the mode. Umbriel listed the
  output with its previous mode list, so the one-reconnect fallback ran;
  after it Umbriel offered and used 2184x1968@120 at position 6400,0.
- kmsgrab captured connector 92 on the `vibeshine_drm` card with event-driven
  capture; Vulkan AV1 encoded 2184x1968 at 120 fps. The picture looked right
  and smooth on the client.
- The default `virtual_display_layout` is `exclusive`, so both physical
  outputs were switched off for the stream (`enabled = false` overrides).
- Two launch fixes came out of this: the mode is admitted only after
  connecting (the broker refuses a mode on a connector the caller has not
  connected), and KMS desktops skip the KScreen per-client identity
  reservation, which otherwise refused the launch as a full client limit.
- kmsgrab warns that the virtual CRTC has no cursor plane.
- Ending the app scheduled removal after the 3 s app-end delay; it unset
  every override, both physical outputs came back, and `Virtual-1` was
  disconnected.
- With `umbriel_resize_on_resume = enabled`, resuming from a foldable at
  1968x2184 moved the active `Virtual-1` from 2184x1968: the mode was
  admitted, the output reconnected (about 0.3 s) and capture matched the
  client size. Without the option a resume kept the old size, as designed.
- An HDR client got `Virtual-1` in HDR: Umbriel reported `hdr_active`, KMS
  capture read the PQ metadata ("Display is HDR: true") and Vulkan encoded
  10-bit Rec. 2020 PQ at 1968x2184 @ 120 Hz, on launch and on relaunch. The
  rendering GPU and the virtual device differ, so Umbriel copies the 10-bit
  frame across devices; that worked without changes. The Vulkan encoder
  sometimes logs "Encoder did not produce IDR frame when requested!", in SDR
  streams too, so it is unrelated to the output.

## Open questions

1. **Scan-out cost.** wlroots scans out primary-GPU buffers on card2 (no mgpu
   blit renderer). Measure frame pacing at 120 Hz while a stream captures it.
2. **KMS capture of the virtual connector**: resolved, it works (above).
3. **Mode changes**: Umbriel does not re-read a connected connector's mode
   list when `requested_mode` changes, so a resume at another size reconnects
   the output (handled; capture restarts with the new size). A mode change
   inside one running stream has no protocol path today.
4. **Broker mutation locking.** Resolved: `umbriel-output-set/-unset` take the
   same lock as `display-apply` (see "Display lock" above).
5. **Lease ownership.** Resolved: connects and disconnects go through the
   vkms-control broker with the same leases as the KWin path.

## Noctalia plugin (optional companion)

Noctalia v5 plugins are Luau scripts with a `plugin.toml` manifest; they can
add bar widgets, panels and control-center tiles, run commands
(`noctalia.runAsync`), make HTTP requests and handle IPC. Plugins are not
sandboxed, so the host must never depend on one. Useful roles:

- Stream status in the bar: client, resolution, which output is streamed.
- Pairing: show the PIN prompt and submit it to the local Web UI API.
- Quick choice between streaming a physical output and a virtual one.

It would talk to the host's existing local API, not to the session broker, so
it adds no privilege path. It belongs in its own repository (or Noctalia's
community plugins), not in this tree.
