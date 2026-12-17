#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <sys/capability.h>
static unsigned identity_boundary_calls;
static cap_t fixture_cap_get_proc(void) {
  ++identity_boundary_calls;
  errno = EPERM;
  return NULL;
}
#define cap_get_proc fixture_cap_get_proc
#define main vibepollo_session_broker_entrypoint
#include "../../../../packaging/linux/vibepollo-session-broker.c"
#undef main
#undef cap_get_proc

int main(void) {
  char *observe[] = {"broker", "display-observe", NULL};
  assert(display_observe_arguments_are_safe(2, observe));
  struct session_identity identity = {0};
  strcpy(identity.role, "desktop");
  strcpy(identity.backend, "hyprland-kms");
  strcpy(identity.compositor, "1234567890abcdef1234567890abcdef-42-123");
  assert(valid_backend_identity(&identity));
  assert(validate_xauthority(&identity));
  // Hyprland's Xwayland uses no Xauthority. The controller publishes :N only
  // after binding that X socket's peer to the record's compositor.
  strcpy(identity.x_display, ":0");
  assert(valid_backend_identity(&identity));
  assert(validate_xauthority(&identity));
  strcpy(identity.xauthority, "/run/user/1000/xauth_fixture");
  assert(!valid_backend_identity(&identity));
  identity.xauthority[0] = 0;
  identity.x_display[0] = 0;
  strcpy(identity.compositor, "00000000000000000000000000000000-42-123");
  assert(!valid_backend_identity(&identity));
  strcpy(identity.compositor, "1234567890abcdef1234567890abcdef-42-123");
  strcpy(identity.role, "greeter");
  assert(!valid_backend_identity(&identity));
  strcpy(identity.role, "desktop");
  for (size_t i = 0; i < 4; ++i) {
    const char *verbs[] = {"display-query", "display-apply", "display-power", "display-wake"};
    char *args[] = {"broker", (char *) verbs[i], "output.DP-1.disable", NULL};
    // Production dispatch must reject before attempting identity drop. The
    // capability syscall adapter records that boundary and fails inertly;
    // removing the Hyprland guard must fail even if a later check returns 126.
    identity_boundary_calls = 0;
    assert(execute_request(i == 1 ? 3 : 2, args, &identity, getgid()) == 126);
    assert(identity_boundary_calls == 0);
  }
  assert(!kms_desktop_request_supported(&identity, "touch-map"));
  assert(!kms_desktop_request_supported(&identity, "managed-focus"));
  assert(!kms_desktop_request_supported(&identity, "app-wayland-hdr"));
  assert(kms_desktop_request_supported(&identity, "app"));
  assert(kms_desktop_request_supported(&identity, "audio-capture"));
  assert(kms_desktop_request_supported(&identity, "display-observe"));
  assert(kms_desktop_request_supported(&identity, "provider-steam-scan"));
  // Steam and Lutris launches need the bound Xwayland display.
  char *steam[] = {"broker", "steam", "3259780", NULL};
  char *lutris[] = {"broker", "lutris", "7", NULL};
  char *big_picture[] = {"broker", "app", "setsid steam steam://open/bigpicture", NULL};
  struct { char **args; int argc; } launches[] = {{steam, 3}, {lutris, 3}, {big_picture, 3}};
  for (size_t i = 0; i < sizeof(launches) / sizeof(launches[0]); ++i) {
    identity_boundary_calls = 0;
    assert(execute_request(launches[i].argc, launches[i].args, &identity, getgid()) == 126);
    assert(identity_boundary_calls == 0);
  }
  assert(!kms_desktop_request_supported(&identity, "steam-direct"));
  // systemd applies UnsetEnvironment= after --setenv assignments, so the unit
  // may drop only what the record does not set itself.
  assert(!strcmp(kms_desktop_unset_environment(&identity), "--property=UnsetEnvironment=DISPLAY XAUTHORITY"));
  strcpy(identity.x_display, ":0");
  assert(!strcmp(kms_desktop_unset_environment(&identity), "--property=UnsetEnvironment=XAUTHORITY"));
  for (size_t i = 0; i < sizeof(launches) / sizeof(launches[0]); ++i) {
    identity_boundary_calls = 0;
    assert(execute_request(launches[i].argc, launches[i].args, &identity, getgid()) == 126);
    assert(identity_boundary_calls == 1);
  }
  assert(kms_desktop_request_supported(&identity, "steam-direct"));
  assert(!kms_desktop_request_supported(&identity, "lutris-wayland-hdr"));
  identity.x_display[0] = 0;
  // Umbriel shares the same KMS desktop identity and operation boundary.
  strcpy(identity.backend, "umbriel-kms");
  assert(valid_backend_identity(&identity) && validate_xauthority(&identity));
  assert(!strcmp(kms_desktop_label(&identity), "Umbriel"));
  for (size_t i = 0; i < 4; ++i) {
    const char *verbs[] = {"display-query", "display-apply", "display-power", "display-wake"};
    char *args[] = {"broker", (char *) verbs[i], "output.DP-1.disable", NULL};
    identity_boundary_calls = 0;
    assert(execute_request(i == 1 ? 3 : 2, args, &identity, getgid()) == 126);
    assert(identity_boundary_calls == 0);
  }
  // Umbriel output configuration: EDID config names, allow-listed keys and
  // strictly shaped values, encoded as `umbriel config set` literals.
  const char *edid_name = "LG Electronics LG SDQHD SN0000000001";
  assert(umbriel_output_name_is_safe(edid_name));
  assert(!umbriel_output_name_is_safe("") && !umbriel_output_name_is_safe(" DP-2"));
  assert(!umbriel_output_name_is_safe("a\"b") && !umbriel_output_name_is_safe("a\\b"));
  assert(!umbriel_output_name_is_safe("a\nb"));
  for (const char *const *ok = (const char *const[]) {"mode", "1920x1080", "mode", "3840x2160@119.88",
         "position", "-2560,0", "enabled", "false", "hdr", "on", "scale", "1.5", "bit_depth", "10",
         "vrr", "fullscreen_any", NULL}; *ok; ok += 2)
    assert(umbriel_output_value_is_safe(ok[0], ok[1]));
  for (const char *const *bad = (const char *const[]) {"mode", "1920x1080@", "mode", "01920x1080",
         "mode", "1920x1080@60.1234", "mode", "1920x1080;x", "position", "1,2,3", "position", "100000,0",
         "enabled", "yes", "hdr", "fullscreen", "scale", "3", "bit_depth", "12", "vrr", "on", NULL}; *bad; bad += 2)
    assert(!umbriel_output_value_is_safe(bad[0], bad[1]));
  assert(!umbriel_output_key_is_safe("color_profile") && !umbriel_output_key_is_safe("screen_effect"));
  char key[192], value[64];
  assert(umbriel_output_key_path(key, sizeof(key), edid_name, "mode") &&
         !strcmp(key, "output.\"LG Electronics LG SDQHD SN0000000001\".mode"));
  assert(umbriel_output_value_literal(value, sizeof(value), "mode", "2560x1440@120") && !strcmp(value, "\"2560x1440@120\""));
  assert(umbriel_output_value_literal(value, sizeof(value), "position", "-2560,0") && !strcmp(value, "[-2560,0]"));
  assert(umbriel_output_value_literal(value, sizeof(value), "enabled", "false") && !strcmp(value, "false"));
  assert(!umbriel_output_value_literal(value, sizeof(value), "mode", "bogus"));
  {
    char *outputs[] = {"broker", "umbriel-outputs", NULL};
    char *set[] = {"broker", "umbriel-output-set", (char *) edid_name, "enabled", "false", NULL};
    char *unset[] = {"broker", "umbriel-output-unset", (char *) edid_name, "enabled", NULL};
    char *bad_value[] = {"broker", "umbriel-output-set", (char *) edid_name, "enabled", "maybe", NULL};
    char *bad_key[] = {"broker", "umbriel-output-unset", (char *) edid_name, "color_profile", NULL};
    // Valid requests pass the Umbriel boundary and reach the session drop.
    for (size_t i = 0; i < 3; ++i) {
      char **request[] = {outputs, set, unset};
      const int argcs[] = {2, 5, 4};
      identity_boundary_calls = 0;
      assert(execute_request(argcs[i], request[i], &identity, getgid()) == 126);
      assert(identity_boundary_calls == 1);
    }
    identity_boundary_calls = 0;
    assert(execute_request(5, bad_value, &identity, getgid()) == 126);
    assert(execute_request(4, bad_key, &identity, getgid()) == 126);
    assert(identity_boundary_calls == 0);
    // Other compositors never reach Umbriel's CLI.
    strcpy(identity.backend, "hyprland-kms");
    assert(execute_request(2, outputs, &identity, getgid()) == 126);
    assert(identity_boundary_calls == 0);
    strcpy(identity.backend, "umbriel-kms");
  }
  strcpy(identity.role, "greeter");
  assert(!valid_backend_identity(&identity));
  strcpy(identity.role, "desktop");
  strcpy(identity.backend, "umbriel");
  assert(!valid_backend_identity(&identity));
  strcpy(identity.backend, "kwin");
  identity.compositor[0] = 0;
  assert(valid_backend_identity(&identity));
  assert(!validate_xauthority(&identity));
  char *control[] = {"broker", "display-query", NULL};
  identity_boundary_calls = 0;
  assert(execute_request(2, control, &identity, getgid()) == 126);
  assert(identity_boundary_calls == 1); // KWin actually reaches the inert edge.
  char *umbriel_outputs[] = {"broker", "umbriel-outputs", NULL};
  identity_boundary_calls = 0;
  assert(execute_request(2, umbriel_outputs, &identity, getgid()) == 126);
  assert(identity_boundary_calls == 0); // KWin sessions never run Umbriel's CLI.
  puts("PASS: explicit Hyprland and Umbriel identity and broker operation boundary; Umbriel output configuration is allow-listed; X11 launches need the bound Xwayland display; KWin still requires Xauthority");
  return 0;
}
