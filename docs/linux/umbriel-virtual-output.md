# Umbriel virtual stream outputs (design draft)

Status: design and scaffolding; the hot-plug path is confirmed by hand (below). Nothing here is user-facing yet; the
`umbriel-kms` backend still captures existing physical SDR outputs only (see
[umbriel.md](umbriel.md)).

## Goal

Give an Umbriel desktop session the same stream display the KWin path has: a
dedicated output sized to the client, optionally the only enabled output while
streaming, restored when the stream ends, and later HDR.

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
| Hot-plug `Virtual-N` | root vkms-control broker (`LinuxControlClient::set_connector`) | exists; `broker_set_connected` refuses KMS desktops today |
| Read Umbriel outputs | session broker `umbriel-outputs` → `umbriel outputs --json` | **done** (8180b1d87) |
| Configure outputs | session broker `umbriel-output-set/-unset` → `umbriel config set/unset output."<config_name>".<key>` | **done**, literals verified live |
| Session backend | `kms_desktop_backend_t` (display_backend.cpp) gains a virtual-output path for Umbriel only | not started |
| Restore after host crash | journal of overrides applied, replayed as `unset` on next start | not started |
| HDR | `output."<name>".hdr = "on"` on the virtual output plus the existing vkms HDR EDID and colorop support | later |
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

### Session flow (proposed)

1. `prepare_session` (client asked for a virtual display): choose a free
   `Virtual-N`, write its `requested_mode` (already done by the vkms broker),
   connect it.
2. Wait for `umbriel-outputs` to list the connector; read its `config_name`.
3. `umbriel-output-set <name> mode WxH@R`, `position` to the right of the
   physical outputs, `enabled true`. For "only this display", also
   `enabled false` on each physical output, recording every key set.
4. Capture `Virtual-N` through KMS (`capture_target` pins it, as it pins the
   physical output now).
5. Revert: `umbriel-output-unset` every recorded key, then disconnect.

`virtual_display_mode` stays `disabled` in the machine host override until
this path is tested; the controller and broker identity need no change.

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

## Open questions

1. **Scan-out cost.** wlroots scans out primary-GPU buffers on card2 (no mgpu
   blit renderer). Measure frame pacing at 120 Hz while a stream captures it.
2. **KMS capture of the virtual connector** under the KMS desktop backend:
   `capture_target` must accept the session's `Virtual-N` while still refusing
   physical outputs the session did not select.
3. **Mode changes mid-stream** and how Umbriel reacts to the connector's
   `requested_mode`/EDID changing while connected.
4. **Broker mutation locking.** `display-apply` takes the display-borrow
   mutation path; the Umbriel `set/unset` operations should too before the host
   relies on them.
5. **Lease ownership.** The experiment wrote configfs directly. The real path
   must go through the vkms-control broker so its connector leases stay
   authoritative; `broker_set_connected` currently refuses KMS desktops.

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
