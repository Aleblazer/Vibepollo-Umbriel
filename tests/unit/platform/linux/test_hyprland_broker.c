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

static int open_test_lock(const char *path) {
  const int fd = open(path, O_RDWR | O_CLOEXEC);
  assert(fd >= 0);
  return fd;
}

static bool lock_is_free(const char *path) {
  const int fd = open_test_lock(path);
  const bool free_now = !flock(fd, LOCK_EX | LOCK_NB);
  close(fd);
  return free_now;
}

// Holds the lock in another process, as another broker instance does, until
// @p release_after_ms has passed (or until killed when it is negative).
static pid_t hold_lock(const char *path, int release_after_ms) {
  int ready[2];
  assert(!pipe(ready));
  const pid_t holder = fork();
  assert(holder >= 0);
  if (!holder) {
    const int fd = open_test_lock(path);
    if (flock(fd, LOCK_EX | LOCK_NB) || write(ready[1], "R", 1) != 1) _exit(1);
    if (release_after_ms < 0) for (;;) pause();
    usleep((useconds_t) release_after_ms * 1000);
    _exit(0);
  }
  char byte;
  close(ready[1]);
  assert(read(ready[0], &byte, 1) == 1);
  close(ready[0]);
  return holder;
}

static void stop_holder(pid_t holder) {
  (void) kill(holder, SIGKILL);
  assert(waitpid(holder, NULL, 0) == holder);
}

static void test_umbriel_requests_respect_the_display_lock(void) {
  const char *set = "umbriel-output-set", *unset = "umbriel-output-unset";
  char *set_request[] = {"broker", (char *) set, "Maker Model 1", "enabled", "false", NULL};
  char *unset_request[] = {"broker", (char *) unset, "Maker Model 1", "enabled", NULL};
  char *list_request[] = {"broker", "umbriel-outputs", NULL};
  assert(umbriel_mutation_request(5, set_request) && umbriel_mutation_request(4, unset_request));
  assert(!umbriel_mutation_request(2, list_request));  // reading outputs never waits
  // A hung CLI is cancelled within the display deadline, so it cannot keep the lock.
  assert(display_request_uses_bounded_reply(5, set_request) && display_request_uses_bounded_reply(4, unset_request));
  assert(!display_request_uses_bounded_reply(2, list_request));
  assert(display_request_is_mutating(set) && display_request_is_mutating(unset));

  char path[] = "/tmp/vibepollo-umbriel-lock-XXXXXX";
  const int created = mkstemp(path);
  assert(created >= 0);
  close(created);
  int client[2];
  assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, client));
  const char *operations[] = {set, unset};

  for (size_t i = 0; i < 2; ++i) {
    // Uncontended: the request holds the lock, excludes a display-apply, and
    // leaves no marker that could fence a later restore.
    int lock = open_test_lock(path);
    assert(umbriel_mutation_admit(client[0], lock, operations[i]));
    int apply = open_test_lock(path);
    assert(!display_borrow_acquire_lock(apply, false, true));
    assert(display_borrow_marker_clean(lock));
    close(apply);
    close(lock);

    // Contended: the request waits for the owner, then holds the lock itself.
    pid_t holder = hold_lock(path, 200);
    lock = open_test_lock(path);
    const uint64_t started = monotonic_milliseconds();
    assert(umbriel_mutation_admit(client[0], lock, operations[i]));
    const uint64_t waited = monotonic_milliseconds() - started;
    assert(waited >= 150 && waited < UMBRIEL_LOCK_WAIT_MS);
    assert(!lock_is_free(path));
    close(lock);
    stop_holder(holder);
  }

  // An owner that never lets go: both waits end, a set is refused, and an
  // unset still restores the monitors.
  pid_t holder = hold_lock(path, -1);
  int lock = open_test_lock(path);
  uint64_t started = monotonic_milliseconds();
  assert(!umbriel_mutation_admit(client[0], lock, set));
  assert(monotonic_milliseconds() - started >= UMBRIEL_LOCK_WAIT_MS);
  started = monotonic_milliseconds();
  assert(umbriel_mutation_admit(client[0], lock, unset));
  assert(monotonic_milliseconds() - started >= UMBRIEL_LOCK_WAIT_MS);
  assert(monotonic_milliseconds() - started < 3 * UMBRIEL_LOCK_WAIT_MS);

  // A host that leaves while its request waits never gets the override applied.
  int gone[2];
  assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, gone));
  close(gone[1]);
  started = monotonic_milliseconds();
  assert(!umbriel_mutation_admit(gone[0], lock, set));
  assert(monotonic_milliseconds() - started < UMBRIEL_LOCK_WAIT_MS);
  close(gone[0]);
  close(lock);
  stop_holder(holder);

  // An unconfirmed earlier mutation fences a set, not the restore, and neither
  // clears the marker: that stays an administrator's decision.
  lock = open_test_lock(path);
  assert(display_borrow_mark_uncertain(lock));
  assert(!umbriel_mutation_admit(client[0], lock, set));
  assert(umbriel_mutation_admit(client[0], lock, unset));
  assert(!display_borrow_marker_clean(lock));
  assert(display_borrow_clear_uncertainty(lock));
  close(lock);

  // Without a usable lock file only the restore proceeds.
  assert(!umbriel_mutation_admit(client[0], -1, set));
  assert(umbriel_mutation_admit(client[0], -1, unset));

  // The lock is free by the time the caller reads the reply, even though this
  // process still has it open; a back-to-back request must not be refused.
  // Both outcomes: a failed set leaves no fence either.
  for (int status = 0; status < 2; ++status) {
    lock = open_test_lock(path);
    assert(umbriel_mutation_admit(client[0], lock, set));
    int output[2], error_output[2];
    assert(make_output_pipe(output) && make_output_pipe(error_output));
    const pid_t worker = fork();
    assert(worker >= 0);
    if (!worker) _exit(status);
    close(output[1]);
    close(error_output[1]);
    int output_fd[2] = {output[0], error_output[0]};
    struct session_identity identity = {.generation = 7};
    assert(relay_worker(client[0], worker, output_fd, &identity, getgid(), true, true, lock, false) == status);
    struct vibepollo_session_message reply;
    assert(recv(client[1], &reply, sizeof(reply), 0) == (ssize_t) sizeof(reply));
    assert(reply.type == VIBEPOLLO_SESSION_EXIT && reply.status == status);
    assert(lock_is_free(path) && display_borrow_marker_clean(lock));
    close(lock);
  }

  close(client[0]);
  close(client[1]);
  unlink(path);
}

int main(void) {
  test_umbriel_requests_respect_the_display_lock();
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
  puts("PASS: explicit Hyprland and Umbriel identity and broker operation boundary; Umbriel output configuration is allow-listed and respects the display lock; X11 launches need the bound Xwayland display; KWin still requires Xauthority");
  return 0;
}
