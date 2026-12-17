# Umbriel virtual stream outputs (design draft)

Status: design and scaffolding. Nothing here is user-facing yet; the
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
| Configure outputs | session broker `umbriel-output-set/-unset` → `umbriel config set/unset output."<config_name>".<key>` | **done**, literal syntax unverified |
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

## Open questions, in the order to check them

1. **Does a hot-plugged connector light up?** Manual test below.
2. **What `config_name` does `Virtual-N` get?** Depends on the EDID the driver
   generates from `requested_mode`.
3. **`config set` value syntax.** The broker writes strings quoted (`"1920x1080@60"`),
   booleans and numbers bare and positions as `[x,y]`, matching `config get`.
   One live `set`/`get`/`unset` round trip confirms or corrects
   `umbriel_output_value_literal`.
4. **Scan-out cost.** wlroots falls back to scanning out primary-GPU buffers on
   card2 (no mgpu blit renderer). Measure frame pacing at 120 Hz.
5. **Mode changes mid-stream** and how Umbriel reacts to the connector's EDID
   changing.
6. **Broker mutation locking.** `display-apply` takes the display-borrow
   mutation path; the Umbriel `set/unset` operations should too before the host
   relies on them.

## Manual experiment (needs sudo; changes the live session)

Run in the Umbriel session with no stream active. It adds a monitor that
Umbriel will place next to the others; step 4 removes it.

```bash
# 1. Connect Virtual-1 (the driver reports it at its last requested mode).
echo 1 | sudo tee /sys/kernel/config/vibeshine-drm/vibeshine/connectors/Virtual-1/status
# 2. Did Umbriel create an output? Note its name and config_name.
umbriel outputs --json | python3 -m json.tool | less
# 3. Optional: check the config literal syntax on that output only.
umbriel config set 'output."<config_name>".mode' '"1920x1080@60"'
umbriel config get 'output."<config_name>".mode'
umbriel config unset 'output."<config_name>".mode'
# 4. Disconnect it again.
echo 2 | sudo tee /sys/kernel/config/vibeshine-drm/vibeshine/connectors/Virtual-1/status
```

This writes configfs directly instead of going through the vkms-control
broker's leases, which is acceptable only for a one-off check while no stream
or KWin session uses the pool.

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
