# Experimental Umbriel physical-display host

The native machine package has an administrator opt-in for the
[Umbriel](https://docs.noctalia.dev/umbriel/) Wayland compositor. KDE/Plasma
remains the default. Umbriel uses the same limited physical-KMS subset as the
[Hyprland backend](hyprland.md): the host captures an output that Umbriel has
already enabled, through KMS, with audio, input and native Wayland
applications.

## Selecting the backend

Choose one of these settings in the existing root-owned mode 0600
`/etc/vibepollo/machine.conf`, next to the existing `desktop_user` line:

```ini
# Pick the backend for each login: Umbriel sessions use umbriel-kms,
# every other session (including Plasma) keeps the KWin path.
desktop_backend=auto
```

```ini
# Always treat the desktop user's session as Umbriel.
desktop_backend=umbriel-kms
```

Use `auto` when Plasma and Umbriel are both installed and either may be chosen
at the login screen. It reads logind's `Desktop` property for each desktop
login, which the display manager takes from the session entry's
`DesktopNames` (`Umbriel` for the packaged `umbriel.desktop`). Any other value,
including an empty one, selects `kwin`, exactly as before. `auto` does not
select the Hyprland backend; Hyprland still needs `desktop_backend=hyprland-kms`.

The backend only chooses which readiness and identity checks apply. A session
whose compositor does not pass those checks never starts the host. The Plasma
Login greeter always uses the KWin backend. Package upgrades preserve the
setting. A session change stops the host and its applications before the next
session binds, so active streams disconnect at login, logout and when
switching between Plasma and Umbriel.

## What the controller checks

Start Umbriel from the login manager's session list (Plasma Login Manager or
SDDM), so that `start-umbriel` imports the login environment and starts the
packaged `umbriel.service` user unit. The session is ready when:

- logind reports the configured desktop user's active local Wayland session
  on seat0;
- `umbriel.service` is active and running in that user's manager, and
  `umbriel-session.target` and `graphical-session.target` are active;
- the published `WAYLAND_DISPLAY` socket is served by a process in
  `umbriel.service`'s own control group, and a Wayland client can connect.

The unit's invocation ID and the socket owner's PID and start time are bound
to the trusted session record. A compositor restart or crash therefore
replaces the host generation even if the socket name is reused.

Umbriel publishes `DISPLAY` without an Xauthority file. The controller treats
it as a candidate only and records it when Umbriel itself is listening on that
X socket, as described for Hyprland. Steam and Lutris launches need that bound
display.

## Supported and unsupported operations

Supported: capture of an enabled **physical SDR output** through KMS, audio,
input, native Wayland applications, and Steam/Lutris launches on Umbriel's
Xwayland. Set `output_name` to the exact connector name (for example `DP-2`)
before streaming.

Capture checks the selected connector's DRM `HDR_OUTPUT_METADATA` state and
refuses HDR outputs. Turn HDR off for that output in Umbriel
(`hdr = "off"` in its `[output.<name>]` block), or stream a different SDR
output. The host does not change Umbriel's outputs.

Capture stays on that connector for the whole stream. If it powers off (idle
DPMS or `umbriel msg dpms-off`), the stream pauses and resumes when the output
comes back; it never moves to another monitor.

Virtual stream outputs: when a client or application asks for a
virtual display, the host connects a free managed `Virtual-N` connector at the
client's mode, waits for Umbriel to add it, places it right of the other
outputs and streams it. With `virtual_display_layout = exclusive` the other
outputs are switched off for the stream. All of this uses Umbriel's runtime
overrides (`umbriel config set`), so `config.toml` is never edited, and it is
undone when the stream ends or after the configured revert delay. A resume
keeps the output's size unless `dd_config_revert_on_disconnect` is enabled;
set `umbriel_resize_on_resume = enabled` to have it follow a client that
resumes at another size (for example a foldable phone). An HDR client gets
the stream output in HDR: the virtual connector offers HDR10, and the host
turns HDR on for it only and checks that Umbriel did. An HDR request that
chooses no display gets a stream output too. See
[umbriel-virtual-output.md](umbriel-virtual-output.md).

Not yet supported: HDR capture of physical outputs, display mode, layout and
power changes on physical outputs, touchscreen mapping and application focus. These requests
fail with an explanation, as with Hyprland.

Before calling a machine supported, test greeter → Umbriel → logout, Plasma ↔
Umbriel switching without reboot, compositor restart, lock/unlock, idle DPMS,
suspend/resume, and keyboard, mouse and controller input.
