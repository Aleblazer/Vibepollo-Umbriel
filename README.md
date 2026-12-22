# Vibepollo-Umbriel

Vibepollo-Umbriel streams an [Umbriel](https://github.com/noctalia-dev/umbriel) Wayland desktop on
Linux to Moonlight-compatible clients. It is a fork of
[Vibepollo](https://github.com/Nonary/Vibepollo) that adds Umbriel as a desktop backend: KMS capture
of Umbriel outputs, virtual stream outputs sized to each client, resizing when a client resumes at
another size, and HDR.

Everything outside the Umbriel backend is upstream Vibepollo and is merged from it regularly. The
package is still called `vibepollo` and replaces an installed Vibepollo.

> **Status: experimental.** Developed and tested on CachyOS with an AMD Radeon RX 9070 XT,
> Umbriel 1.1.0 and Plasma Login Manager, with KDE Plasma installed alongside
> (`desktop_backend=auto`). Other GPUs and distributions, and machines without Plasma, have not
> been tested.

## What this fork adds

### Umbriel desktop backend

- The session controller recognises Umbriel sessions started from the login screen, either always
  (`desktop_backend=umbriel-kms`) or per login (`desktop_backend=auto`, which keeps Plasma
  sessions on the KWin path). It starts the host only once `umbriel.service` is running and its
  Wayland socket answers.
- Audio, keyboard, mouse and controller input, native Wayland applications, and Steam and Lutris
  launches on Umbriel's Xwayland.
- KMS capture of an enabled physical output that you name with `output_name` (SDR only).

### Virtual stream outputs

When a client asks for a virtual display, the host adds a dedicated Umbriel output for the stream
instead of capturing a monitor:

- It connects a free `Virtual-N` connector of the bundled `vibeshine_drm` driver, gives it the
  client's exact resolution and refresh rate, waits for Umbriel to add it, and places it to the
  right of your other outputs.
- With `virtual_display_layout = exclusive` (the default), your other outputs are switched off
  for the stream.
- All changes use Umbriel's runtime overrides (`umbriel config set`). Your `config.toml` is never
  edited, and the overrides disappear if Umbriel exits.
- When the stream ends, or after the configured revert delay, the host undoes every override and
  removes the output. Reconnecting within the delay keeps it.
- If the host stops mid-stream, a journal lets the next start undo what it left behind.

### Resize on resume

With `umbriel_resize_on_resume = enabled`, the output follows a client that resumes at a different
size. This suits foldable phones and tablets that rotate. The output reconnects for about a
second. Without the option, a resume keeps the current size, as on other Vibepollo backends.

### HDR

An HDR client gets the virtual output in HDR. The connector offers HDR10; the host turns HDR on
for that output only and waits until Umbriel reports it active. Capture then reads the PQ metadata
and the stream is encoded as 10-bit Rec. 2020 PQ. HDR capture of physical outputs stays refused,
because Umbriel can switch their HDR state on its own.

### Fork housekeeping

Update checks, release notes and issue links point at this repository, so the app does not offer
upstream builds that lack Umbriel support.

### Not supported

- HDR capture of physical outputs.
- Changing the mode, layout or power state of physical outputs.
- Touchscreen mapping and application focus.

These requests fail with an explanation. Design notes and live test results are in
[docs/linux/umbriel.md](docs/linux/umbriel.md) and
[docs/linux/umbriel-virtual-output.md](docs/linux/umbriel-virtual-output.md).

## Requirements

| Requirement | Detail |
| --- | --- |
| Distribution | Arch Linux or CachyOS, x86_64. |
| Compositor | Umbriel 1.1 or newer (`pacman -S umbriel`), started from the login screen. |
| Login manager | SDDM or Plasma Login Manager. The controller only attaches to sessions they start. |
| Kernel | Linux 6.16 or newer, with headers for the kernel you boot. The virtual-display driver is built with DKMS. |
| GPU | A hardware H.264 encoder; HEVC and AV1 are used when available. AMD needs `libva-mesa-driver`, Intel `intel-media-driver`, and NVIDIA `nvidia-utils` plus `cuda` at build time for NVENC. HDR needs 10-bit HEVC or AV1 encoding. |
| Client | Any Moonlight client. Virtual outputs need a client that can request a virtual display (Apollo-compatible clients such as Artemis), or a per-application setting. HDR needs a client with HDR enabled. |
| Disk | About 4 GB for the checkout with submodules, plus the build. |
| Secure Boot | Supported. The package signs its kernel module; approve the one-time MOK enrollment at the next reboot. |

## Install

There are no prebuilt packages for this fork. You build the Arch package from this repository,
then install it with pacman.

### 1. Install Umbriel and a login manager

Install and set up Umbriel by following [its documentation](https://docs.noctalia.dev/umbriel/).
Make sure you can log in to the **Umbriel** session from SDDM or Plasma Login Manager before you
continue.

### 2. Install the build tools and kernel headers

```bash
sudo pacman -S --needed base-devel git cmake ninja nodejs npm dkms
```

```bash
sudo pacman -S --needed "$(pacman -Qqo /usr/lib/modules/$(uname -r)/vmlinuz)-headers"
```

The package is compiled with GCC 14, which Arch no longer keeps in its regular repositories. If
`pacman -Si gcc14` finds nothing, install the signed packages from the Arch Linux Archive (the same
ones CI uses):

```bash
sudo pacman -U https://archive.archlinux.org/packages/g/gcc14-libs/gcc14-libs-14.3.1+r416+g44d5743651c4-2-x86_64.pkg.tar.zst https://archive.archlinux.org/packages/g/gcc14/gcc14-14.3.1+r416+g44d5743651c4-2-x86_64.pkg.tar.zst
```

If `pacman -Si gcc14` does find it, `makepkg` installs it for you in step 3.

On NVIDIA, also install `cuda` now; the build detects it and enables NVENC:

```bash
sudo pacman -S --needed cuda
```

### 3. Build the package

```bash
git clone --recurse-submodules https://github.com/Aleblazer/Vibepollo-Umbriel.git
```

```bash
cd Vibepollo-Umbriel
```

```bash
cmake -S . -B build/pkgbuild -DSUNSHINE_CONFIGURE_ONLY=ON -DSUNSHINE_CONFIGURE_PKGBUILD=ON
```

```bash
mkdir -p build/pkg && cp build/pkgbuild/PKGBUILD build/pkgbuild/vibepollo.install build/pkg/
```

```bash
cd build/pkg && makepkg -s --nocheck
```

The configure step writes a PKGBUILD pinned to the commit you cloned. `makepkg` then fetches that
commit from GitHub, installs the missing build dependencies (including the KWin headers the
package needs to build), and compiles the web interface and the host. Expect it to take a while.
`--nocheck` skips the test suite. Drop it to run the full suite, which takes much longer; its
Playnite test also needs a working .NET SDK that can reach NuGet.

### 4. Install the package

```bash
sudo pacman -U ./vibepollo-*.pkg.tar.zst
```

This builds the `vibeshine_drm` driver for your running kernel and sets up the system services. If
the machine has exactly one desktop account, it becomes the streaming user automatically. If it
has several, choose one and enable the controller:

```bash
sudo vibepollo configure YOUR_USER
```

```bash
sudo systemctl enable --now vibepollo-session-controller.service
```

### 5. Select the Umbriel backend

Installing the package writes `desktop_backend=kwin` to `/etc/vibepollo/machine.conf`. Change it to
`auto`, which uses Umbriel for Umbriel sessions and KWin for Plasma sessions:

```bash
sudo sed -i 's/^desktop_backend=.*/desktop_backend=auto/' /etc/vibepollo/machine.conf
```

To treat every session as Umbriel, use `umbriel-kms` instead of `auto`. The file must keep a single
`desktop_backend` line. Package updates keep your choice, and the controller reads the file again on
its own; nothing needs restarting.

### 6. Reboot and log in to Umbriel

Reboot after the first installation, so the login screen, the driver and the session integration
are loaded fresh. With Secure Boot, the firmware shows MOK Manager on that reboot: choose
**Enroll MOK** and enter the password you set during installation. Then pick the **Umbriel**
session at the login screen.

### 7. Open the firewall

If a firewall is active, allow Vibepollo's ports:

```bash
sudo firewall-cmd --permanent --add-service=vibepollo && sudo firewall-cmd --reload
```

```bash
sudo ufw allow Vibepollo
```

Use the first command for firewalld and the second for ufw. The host listens on TCP 47984, 47989,
47990 and 48010, and UDP 47998 to 48000 and 48010.

### 8. Pair a client

Open <https://localhost:47990>, create the Web UI username and password, and enter the PIN your
Moonlight client shows.

## Using it

**Stream a virtual output.** Turn on the virtual display (Virtual Screen) option in your client.
Alternatively, set an application's **App display preference** to a virtual display in the Web UI.
The host then adds `Virtual-1` at the client's resolution and refresh rate.

**Stream a physical output instead.** Set `output_name` to the connector name that
`umbriel outputs` shows (for example `DP-2`). The output must be in SDR.

**Settings** live in `/var/lib/vibepollo/vibepollo.conf` and the Web UI:

| Setting | Effect |
| --- | --- |
| `virtual_display_layout` | `exclusive` (default) switches your other outputs off while streaming; `extended` keeps them on. |
| `umbriel_resize_on_resume` | `enabled` lets the virtual output follow a client that resumes at another size. Default `disabled`. |
| `dd_config_revert_delay` | How long, in milliseconds, the virtual output stays after a stream ends, so a quick reconnect keeps it. Default `3000`. |
| `output_name` | The physical output to capture when no virtual output is requested. |

For HDR, enable HDR in the client and make sure it uses HEVC or AV1. An HDR request gets a
virtual output even when the client's virtual display option is off, because physical outputs
stream in SDR only. With the default `exclusive` layout the monitors are off for that stream.

**Check that it works.** While a virtual output is streaming:

```bash
umbriel outputs
```

```bash
journalctl -b -t vibepollo-machine-host | grep -E 'Umbriel virtual output|capture dimensions|Color coding'
```

`umbriel outputs` should list `Virtual-1` at the client's size. The log should show
`Umbriel virtual output: streaming Virtual-1`, with `in HDR` for HDR clients, and capture
dimensions that match the client.

## Troubleshooting

| Symptom | What to do |
| --- | --- |
| Controller logs `unsupported-session` | Check `desktop_backend` in `/etc/vibepollo/machine.conf` and that you logged in to the Umbriel session from SDDM or Plasma Login Manager. |
| `Umbriel could not add a stream output: no free virtual connector` | Every `Virtual-N` connector is in use or the driver is not loaded. Run `sudo vibepollo driver status`; reboot if the kernel still holds an older driver. |
| `Umbriel did not switch HDR on on Virtual-1` | Umbriel's HDR test commit failed. Stream in SDR and report it with the host log. |
| `KMS supports SDR capture only` | HDR was requested while the client, its settings or the application chose a physical output, no virtual connector exists, or another session is streaming a physical output. Use a virtual output for HDR, or turn HDR off in the client. |
| The virtual output keeps its old size on resume | Expected without `umbriel_resize_on_resume = enabled`. |
| Moonlight sees the host but the stream fails | Open the UDP ports (see step 7). |
| Audio crackles | Log out and back in once so the PipeWire drop-in applies. |

Useful commands:

```bash
sudo journalctl -u vibepollo-session-controller.service -u vibepollo.service -b
```

```bash
sudo vibepollo driver status
```

## Updating

```bash
cd Vibepollo-Umbriel && git pull --recurse-submodules
```

Remove the packages from the previous build. Otherwise `makepkg` stops because the package already
exists, or `pacman` is given two versions at once:

```bash
rm -f build/pkg/*.pkg.tar.zst
```

Then repeat step 3 from `cmake` onwards and step 4. Finish any stream first: installing stops the
host. Builds from this fork share the upstream version number, so pacman reports a reinstall;
that is expected.

## Uninstalling

```bash
sudo pacman -R vibepollo
```

This removes the services and the driver but keeps your settings in `/var/lib/vibepollo` and
`/etc/vibepollo`. Run `sudo vibepollo reset` before removing the package to delete them too.

## Maintaining the fork

Upstream Vibepollo is merged in rather than rebased, so the Umbriel commits keep their history:

```bash
git remote add vibepollo https://github.com/Nonary/Vibepollo.git
```

```bash
git fetch vibepollo --tags && git merge vibepollo/master
```

After a merge, run the Linux tests (`ctest --test-dir build -R 'linux|kms|hyprland|umbriel|session|display'`),
and push the newest upstream version tag along with `master`. The package version comes from
that tag.

## Credits and license

Vibepollo-Umbriel builds on [Vibepollo](https://github.com/Nonary/Vibepollo) by Nonary,
[Apollo](https://github.com/ClassicOldSong/Apollo) by ClassicOldSong and
[Sunshine](https://github.com/LizardByte/Sunshine) by LizardByte. Umbriel is developed by
[noctalia-dev](https://github.com/noctalia-dev/umbriel).

Licensed under the [GNU General Public License v3.0](LICENSE). See [NOTICE](NOTICE) for
third-party notices.
