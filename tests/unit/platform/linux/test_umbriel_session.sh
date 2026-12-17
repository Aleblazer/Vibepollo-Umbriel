#!/usr/bin/bash
# Execute the controller and package policy for the Umbriel KMS backend with
# inert process/systemd boundaries. Fixture values mirror a packaged Umbriel
# session started by Plasma Login Manager.
set -euo pipefail
root=$1

# Readiness binds umbriel.service, its session target and the socket peer.
(
source "$root/packaging/linux/vibepollo-session-controller"
fail_test() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
fixture_invocation=e2be1e9894104e38a18fe5e20e18f3c6
fixture_state=active
fixture_cgroup=/user.slice/user-1000.slice/user@1000.service/session.slice/umbriel.service
calls=$(mktemp)
trap 'rm -f -- "$calls"' EXIT
candidate_user=fixture candidate_uid=1000 candidate_gid=1000
candidate_home=/home/fixture candidate_runtime=/run/user/1000 candidate_role=desktop
candidate_backend=umbriel-kms candidate_compositor=$fixture_invocation-6602-123
/usr/bin/setpriv() {
  case "$*" in
    *'/usr/bin/stat -c %u'*) printf '1000\n' ;;
    *) return 0 ;;
  esac
}
user_systemctl() {
  case "$*" in
    *show-environment*) printf 'WAYLAND_DISPLAY=wayland-0\nDISPLAY=:0\nXDG_CURRENT_DESKTOP=umbriel\n' ;;
    *' show umbriel.service '*)
      printf 'ActiveState=%s\nSubState=running\nMainPID=6602\nInvocationID=%s\nControlGroup=%s\n' "$fixture_state" "$fixture_invocation" "$fixture_cgroup" ;;
    *) printf 'unexpected-unit %s\n' "$*" >>"$calls"; return 1 ;;
  esac
}
user_unit_running() {
  printf '%s\n' "$1" >>"$calls"
  case "$1" in graphical-session.target|umbriel-session.target) return 0 ;; *) return 1 ;; esac
}
session_command_bounded() {
  case "$*" in
    *'/usr/bin/python3 -I -c'*'/proc/6602/root/tmp/.X11-unix/X0'*) printf 'x-peer\n' >>"$calls"; printf '6602-123\n' ;;
    *'/usr/bin/python3 -I -c'*"$fixture_cgroup"*) printf 'socket-peer\n' >>"$calls"; printf '6602-123\n' ;;
    *'/usr/bin/python3 -I -c'*) printf 'socket-peer-other-cgroup\n' >>"$calls"; return 3 ;;
    *'/usr/bin/wayland-info'*) printf 'wayland-info\n' >>"$calls" ;;
    *) printf 'unexpected\n' >>"$calls" ;;
  esac
}
kms_desktop_backend umbriel-kms || fail_test 'Umbriel is not a KMS desktop backend'
[[ $(kms_compositor_units umbriel-kms) == $'umbriel.service\numbriel-session.target' ]] ||
  fail_test 'Umbriel compositor unit or session target changed'
read_user_environment || fail_test 'published Umbriel environment rejected'
[[ "$candidate_display" == wayland-0 && -z "$candidate_xdisplay" && -z "$candidate_xauthority" ]] ||
  fail_test 'Umbriel DISPLAY trusted before compositor binding'
session_is_ready || fail_test 'ready Umbriel session rejected'
[[ $(cat "$calls") == $'graphical-session.target\numbriel-session.target\nsocket-peer\nx-peer\nwayland-info' ]] ||
  fail_test "Umbriel readiness performed unexpected checks: $(tr '\n' ' ' <"$calls")"
[[ "$candidate_xdisplay" == :0 && -z "$candidate_xauthority" ]] || fail_test 'readiness did not bind the compositor-served display'
: >"$calls"
fixture_cgroup=/user.slice/user-1000.slice/user@1000.service/session.slice/wayland-wm@hyprland.desktop.service
if session_is_ready; then fail_test 'another compositor unit cgroup admitted'; fi
fixture_cgroup=/user.slice/user-1001.slice/user@1001.service/session.slice/umbriel.service
if session_is_ready; then fail_test 'another user unit cgroup admitted'; fi
fixture_cgroup=/user.slice/user-1000.slice/user@1000.service/session.slice/umbriel.service
fixture_state=inactive
if session_is_ready; then fail_test 'stopped compositor admitted'; fi
fixture_state=active
fixture_invocation=abcdef1234567890abcdef1234567890
if session_is_ready; then fail_test 'restarted compositor accepted under old invocation'; fi
fixture_invocation=e2be1e9894104e38a18fe5e20e18f3c6
! grep -q unexpected "$calls" || fail_test "Umbriel readiness queried another unit: $(cat "$calls")"
user_unit_running() { [[ "$1" == graphical-session.target ]]; }
if session_is_ready; then fail_test 'Umbriel admitted without umbriel-session.target'; fi
printf 'PASS: Umbriel readiness binds its unit, session target, socket peer and Xwayland display\n'
)

# Session records carry the Umbriel backend through rebinding and validation.
(
source "$root/packaging/linux/vibepollo-session-controller"
fail_test() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
candidate_session=2 candidate_user=fixture candidate_uid=1000 candidate_gid=1000
candidate_home=/home/fixture candidate_runtime=/run/user/1000 candidate_role=desktop
candidate_groups=1000 candidate_display=wayland-0 candidate_xdisplay=:0 candidate_xauthority=''
candidate_backend=umbriel-kms candidate_compositor=e2be1e9894104e38a18fe5e20e18f3c6-6602-123
fixture_bound_backend=umbriel-kms
read_session_record() {
  local -n destination=$1
  destination=([session]=2 [user]=fixture [uid]=1000 [gid]=1000 [home]=/home/fixture
    [runtime]=/run/user/1000 [groups]=1000 [role]=desktop [display]=wayland-0
    [xdisplay]=:0 [xauthority]='' [backend]="$fixture_bound_backend" [compositor]="$candidate_compositor")
}
binding_matches_candidate complete || fail_test 'exact Umbriel binding rejected'
fixture_bound_backend=hyprland-kms
if binding_matches_candidate identity; then fail_test 'Hyprland record retained an Umbriel binding'; fi
fixture_bound_backend=kwin
if binding_matches_candidate identity; then fail_test 'KWin record retained an Umbriel binding'; fi
)
printf 'PASS: Umbriel binding is distinct from KWin and Hyprland records\n'

# Validate the production record parser against an isolated record path.
(
fail_test() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
fixture_directory=$(mktemp -d)
trap 'rm -rf -- "$fixture_directory"' EXIT
fixture_session=$fixture_directory/session.env
fixture_settings=$fixture_directory/machine.conf
source <(sed -e "s|^readonly session_file=.*|readonly session_file=$fixture_session|" \
  -e "s|^readonly settings_file=.*|readonly settings_file=$fixture_settings|" \
  "$root/packaging/linux/vibepollo-session-controller")
/usr/bin/stat() {
  if [[ "${@: -1}" == "$fixture_session" ]]; then printf 'root:vibepollo:640\n'; else printf 'root:root:600\n'; fi
}
/usr/bin/getent() { printf 'fixture:x:1000:1000:Fixture:/home/fixture:/bin/bash\n'; }
record='session=2\ngeneration=4\nuser=fixture\nuid=1000\ngid=1000\nhome=/home/fixture\nruntime=/run/user/1000\ndisplay=wayland-0\nxdisplay=:0\nxauthority=\ngroups=1000\nrole=desktop\n'
declare -A parsed=()
printf "${record}backend=umbriel-kms\ncompositor=e2be1e9894104e38a18fe5e20e18f3c6-6602-123\n" >"$fixture_session"
read_session_record parsed || fail_test 'published Umbriel record rejected'
[[ "${parsed[backend]}" == umbriel-kms ]] || fail_test 'Umbriel record lost its backend'
printf "${record}backend=umbriel-kms\ncompositor=\n" >"$fixture_session"
if read_session_record parsed; then fail_test 'Umbriel record without compositor identity accepted'; fi
printf "${record}backend=umbriel\ncompositor=e2be1e9894104e38a18fe5e20e18f3c6-6602-123\n" >"$fixture_session"
if read_session_record parsed; then fail_test 'unknown backend record accepted'; fi
printf "${record/role=desktop/role=greeter}backend=umbriel-kms\ncompositor=e2be1e9894104e38a18fe5e20e18f3c6-6602-123\n" >"$fixture_session"
if read_session_record parsed; then fail_test 'Umbriel greeter record accepted'; fi
for policy in umbriel-kms hyprland-kms kwin; do
  printf 'desktop_user=fixture\ndesktop_backend=%s\n' "$policy" >"$fixture_settings"
  read_settings || fail_test "policy $policy rejected"
  [[ "$desktop_backend" == "$policy" ]] || fail_test "policy $policy not selected"
done
printf 'desktop_user=fixture\ndesktop_backend=kwin\ndesktop_backend=umbriel-kms\n' >"$fixture_settings"
if read_settings; then fail_test 'duplicate backend policy accepted'; fi
printf 'desktop_user=fixture\ndesktop_backend=umbriel\n' >"$fixture_settings"
if read_settings; then fail_test 'unknown backend policy accepted'; fi
)
printf 'PASS: controller policy and record parsers accept only the exact Umbriel backend\n'

# The machine host accepts the policy and record, and applies KMS launch options.
(
fail_test() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
fixture_directory=$(mktemp -d)
trap 'rm -rf -- "$fixture_directory"' EXIT
fixture_settings=$fixture_directory/machine.conf
fixture_session=$fixture_directory/session.env
source <(sed -e "s|^readonly settings_file=.*|readonly settings_file=$fixture_settings|" \
  -e "s|^readonly session_file=.*|readonly session_file=$fixture_session|" \
  "$root/packaging/linux/vibepollo-machine-host")
/usr/bin/stat() {
  if [[ "${@: -1}" == "$fixture_session" ]]; then printf 'root:vibepollo:640\n'; else printf 'root:root:600\n'; fi
}
/usr/bin/getent() { printf 'fixture:x:1000:1000:Fixture:/home/fixture:/bin/bash\n'; }
printf 'desktop_user=fixture\ndesktop_backend=umbriel-kms\n' >"$fixture_settings"
[[ $(read_desktop_backend "$fixture_settings") == umbriel-kms ]] || fail_test 'host policy parser rejected Umbriel'
printf 'session=2\ngeneration=4\nuser=fixture\nuid=1000\ngid=1000\nhome=/home/fixture\nruntime=/run/user/1000\ndisplay=wayland-0\nxdisplay=:0\nxauthority=\ngroups=1000\nrole=desktop\nbackend=umbriel-kms\ncompositor=e2be1e9894104e38a18fe5e20e18f3c6-6602-123\n' >"$fixture_session"
load_session || fail_test 'published Umbriel record rejected by host'
[[ "$session_backend" == umbriel-kms && "$session_xdisplay" == :0 ]] || fail_test 'host did not retain Umbriel binding'
kms_desktop_backend "$session_backend" || fail_test 'host will not apply KMS launch options to Umbriel'
[[ $(kms_desktop_host_overrides) == $'capture=kms\nvirtual_display_mode=disabled' ]] || fail_test 'KMS host overrides changed'
printf 'session=2\ngeneration=4\nuser=fixture\nuid=1000\ngid=1000\nhome=/home/fixture\nruntime=/run/user/1000\ndisplay=wayland-0\nxdisplay=:0\nxauthority=/run/user/1000/xauth_fixture\ngroups=1000\nrole=desktop\nbackend=umbriel-kms\ncompositor=e2be1e9894104e38a18fe5e20e18f3c6-6602-123\n' >"$fixture_session"
if (load_session) 2>/dev/null; then fail_test 'Umbriel record with Xauthority accepted'; fi
)
printf 'PASS: machine host accepts the Umbriel policy and record with KMS launch options\n'
