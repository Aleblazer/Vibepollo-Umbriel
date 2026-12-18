"""Drive the Umbriel virtual output sequencing against a recorded fake compositor."""
import pathlib
import subprocess
import sys
import tempfile

root = pathlib.Path(sys.argv[1]).resolve()
compiler = sys.argv[2] if len(sys.argv) > 2 else 'g++'
program = r'''
#include "src/platform/linux/umbriel_virtual_output.h"
#include <cassert>
#include <iostream>
#include <set>

using namespace platf::linux_umbriel;
using output_mode = output_t::mode_t;

// Models the vkms broker (modes only on a connected connector the caller owns;
// the requested mode survives a reconnect) and Umbriel (an output per connected
// connector, reading the mode list when it appears and, if live_catalog, on change).
struct fake_t {
  std::vector<std::string> log, notes;
  std::set<std::string> busy;
  std::vector<output_t> physical {
    {"HDMI-A-2", "LG Electronics LG TV SSCR2 0x01010101", true, 0, 360, 3840, 3840, 2160, 120000, {}},
    {"DP-2", "LG Electronics LG SDQHD SN0000000001", true, 3840, 0, 2560, 2560, 2880, 59982, {}},
  };
  const std::vector<output_mode> catalog {{2184, 1968, 120000}, {1920, 1080, 60000}};
  std::string connected;
  std::optional<output_mode> requested;  // persists in configfs across reconnects
  std::vector<output_mode> published_modes;
  int publish_after = 0, polls = 0;
  bool live_catalog = true, ignore_mode = false, refuse_connect = false, never_publish = false, refuse_reconnect = false;
  int connects = 0;
  std::string fail_set_key;
  bool hdr_on = false, refuse_hdr = false;  // Umbriel's HDR state; refused when its test commit fails

  void publish() {
    published_modes = catalog;
    if (requested && !ignore_mode) published_modes.push_back(*requested);
  }

  operations_t operations() {
    operations_t ops;
    ops.connector_free = [this](const std::string &c) { return !busy.contains(c) && connected != c; };
    ops.request_mode = [this](const std::string &c, std::uint32_t w, std::uint32_t h, std::uint32_t r) {
      log.push_back("mode " + c + " " + mode_value(w, h, r));
      if (connected != c) return false;  // "connector not owned by caller"
      requested = output_mode {w, h, r};
      if (live_catalog) publish();
      return true;
    };
    ops.set_connected = [this](const std::string &c, bool on) {
      log.push_back(std::string(on ? "connect " : "disconnect ") + c);
      if (on && (refuse_connect || (refuse_reconnect && connects > 0))) return false;
      if (on) { ++connects; connected = c; publish(); } else connected.clear();
      return true;
    };
    ops.list_outputs = [this]() -> std::optional<std::vector<output_t>> {
      auto outputs = physical;
      if (!connected.empty() && !never_publish && polls++ >= publish_after) {
        output_t output {connected, "VBS Vibeshine HDR 0x00000001", true, 6400, 0, 2184, 2184, 1968, 120000, published_modes, hdr_on};
        outputs.push_back(output);
      }
      return outputs;
    };
    ops.set = [this](const std::string &n, const std::string &k, const std::string &v) {
      log.push_back("set " + n + " " + k + " " + v);
      if (k == "hdr") hdr_on = v == "on" && !refuse_hdr;
      return k != fail_set_key;
    };
    ops.unset = [this](const std::string &n, const std::string &k) {
      log.push_back("unset " + n + " " + k);
      if (k == "hdr") hdr_on = false;
      return true;
    };
    ops.sleep = [this](std::chrono::milliseconds) { log.push_back("sleep"); };
    ops.note = [this](const std::string &text) { notes.push_back(text); };
    return ops;
  }
};

const std::vector<std::string> pool {"Virtual-1", "Virtual-2"};
const std::string vbs = "VBS Vibeshine HDR 0x00000001";

int main() {
  assert(mode_value(1920, 1080, 60000) == "1920x1080@60");
  assert(mode_value(3840, 2160, 119880) == "3840x2160@119.88");
  assert(mode_value(2560, 1440, 59940) == "2560x1440@59.94");
  assert(mode_value(1280, 720, 59001) == "1280x720@59.001");

  {  // Connected first, then the mode; published after two polls; placed right of DP-2.
    fake_t fake; fake.publish_after = 2; std::string error;
    const auto active = activate(fake.operations(), pool, {2184, 1968, 120000, false}, error);
    assert(active && error.empty());
    assert(active->connector == "Virtual-1" && active->config_name == vbs);
    const std::vector<std::string> expected {"connect Virtual-1", "mode Virtual-1 2184x1968@120", "sleep", "sleep",
      "set " + vbs + " position 6400,0"};
    assert(fake.log == expected && fake.notes.empty());
    assert((active->overrides == std::vector<override_t> {{vbs, "position"}}));
    fake.log.clear();
    assert(deactivate(fake.operations(), *active));
    assert((fake.log == std::vector<std::string> {"unset " + vbs + " position", "disconnect Virtual-1"}));
  }
  {  // A mode outside the default catalog: Umbriel picks it up live, the mode is set explicitly.
    fake_t fake; std::string error;
    const auto active = activate(fake.operations(), pool, {1704, 1072, 90000, false}, error);
    assert(active && fake.notes.empty());
    assert(fake.log.back() == "set " + vbs + " mode 1704x1072@90");
  }
  {  // Umbriel keeps the old mode list: one reconnect, then the mode is offered.
    fake_t fake; fake.live_catalog = false; std::string error;
    const auto active = activate(fake.operations(), pool, {1704, 1072, 90000, false}, error);
    assert(active && fake.notes.size() == 1 && fake.notes[0].find("reconnecting") != std::string::npos);
    assert(std::count(fake.log.begin(), fake.log.end(), "connect Virtual-1") == 2);
    assert(std::count(fake.log.begin(), fake.log.end(), "disconnect Virtual-1") == 1);
    // Only the short grace is spent waiting for a mode Umbriel will not read live.
    assert(std::count(fake.log.begin(), fake.log.end(), "sleep") == mode_grace_polls);
    assert(fake.log.back() == "set " + vbs + " mode 1704x1072@90");
    assert(active->width == 1704 && active->height == 1072 && active->refresh_millihz == 90000);
  }
  {  // Re-mode an active output: admit, reconnect for Umbriel, select; nothing recorded twice.
    fake_t fake; fake.live_catalog = false; std::string error;
    auto active = activate(fake.operations(), pool, {1920, 1080, 60000, true}, error);
    assert(active);
    const auto overrides = active->overrides;
    fake.log.clear(); fake.notes.clear();
    assert(remode(fake.operations(), *active, {1704, 1072, 90000, true}, error) == remode_e::changed);
    assert(fake.log.front() == "mode Virtual-1 1704x1072@90" && fake.notes.size() == 1);
    assert(std::count(fake.log.begin(), fake.log.end(), "disconnect Virtual-1") == 1);
    assert(fake.log.back() == "set " + vbs + " mode 1704x1072@90");
    assert(active->overrides == overrides && active->width == 1704 && active->refresh_millihz == 90000);
    // Undo still restores everything the first activation set.
    fake.log.clear();
    assert(deactivate(fake.operations(), *active) && fake.log.size() == overrides.size() + 1);
  }
  {  // A refused mode keeps the output untouched; a failed reconnect asks for release.
    fake_t fake; std::string error;
    auto active = activate(fake.operations(), pool, {1920, 1080, 60000, false}, error);
    auto ops = fake.operations();
    ops.request_mode = [&](const std::string &, std::uint32_t, std::uint32_t, std::uint32_t) { fake.log.push_back("refused"); return false; };
    fake.log.clear();
    assert(remode(ops, *active, {1704, 1072, 90000, false}, error) == remode_e::kept);
    assert((fake.log == std::vector<std::string> {"refused"}) && active->width == 1920);
    assert(error == "the connector mode 1704x1072@90 was refused; keeping 1920x1080@60");

    fake_t broken; broken.live_catalog = false; broken.refuse_reconnect = true;
    auto first = activate(broken.operations(), pool, {1920, 1080, 60000, false}, error);
    assert(first);
    assert(remode(broken.operations(), *first, {1704, 1072, 90000, false}, error) == remode_e::failed);
    assert(error == "reconnecting Virtual-1 failed");
  }
  {  // A busy first connector is skipped; exclusive disables every physical output, undone newest first.
    fake_t fake; fake.busy = {"Virtual-1"}; std::string error;
    const auto active = activate(fake.operations(), pool, {1920, 1080, 60000, true}, error);
    assert(active && active->connector == "Virtual-2");
    assert(fake.log.back() == "set LG Electronics LG SDQHD SN0000000001 enabled false");
    assert(active->overrides.size() == 4);  // position, mode, two outputs
    fake.log.clear();
    assert(deactivate(fake.operations(), *active));
    assert(fake.log.front() == "unset LG Electronics LG SDQHD SN0000000001 enabled");
    assert(fake.log[3] == "unset " + vbs + " position" && fake.log.back() == "disconnect Virtual-2");
  }
  {  // The manager keeps the output on a refused mode and releases it when a re-mode fails.
    fake_t fake; fake.live_catalog = false; bool refuse = false; int journal_clears = 0;
    auto ops = fake.operations();
    auto request_mode = ops.request_mode;
    ops.request_mode = [&](const std::string &c, std::uint32_t w, std::uint32_t h, std::uint32_t r) { return !refuse && request_mode(c, w, h, r); };
    stream_outputs_t outputs {ops, {[] { return std::optional<active_t> {}; }, [&] { ++journal_clears; }}, [] { return pool; }};
    std::string error;
    assert(outputs.acquire({1920, 1080, 60000, false}, true, error) == "Virtual-1");
    refuse = true; fake.notes.clear();
    assert(outputs.acquire({1704, 1072, 90000, false}, true, error) == "Virtual-1" && error.empty());
    assert(fake.notes.size() == 1 && fake.notes[0].starts_with("the connector mode 1704x1072@90 was refused"));
    refuse = false; fake.refuse_reconnect = true;
    assert(!outputs.acquire({1704, 1072, 90000, false}, true, error) && error == "reconnecting Virtual-1 failed");
    assert(!outputs.connector() && fake.connected.empty() && journal_clears == 1);
  }
  {  // HDR is the last override, confirmed through hdr_active and undone first.
    fake_t fake; std::string error;
    auto active = activate(fake.operations(), pool, {1920, 1080, 60000, false, true}, error);
    assert(active && active->hdr && fake.hdr_on);
    assert(fake.log.back() == "set " + vbs + " hdr on" && active->overrides.back() == (override_t {vbs, "hdr"}));
    // HDR alone changes without admitting a mode or reconnecting.
    fake.log.clear();
    assert(remode(fake.operations(), *active, {1920, 1080, 60000, false, false}, error) == remode_e::changed);
    assert((fake.log == std::vector<std::string> {"set " + vbs + " hdr off"}) && !active->hdr && !fake.hdr_on);
    const auto overrides = active->overrides;
    // A new resolution reconnects, then switches HDR back on; nothing is recorded twice.
    fake.log.clear();
    assert(remode(fake.operations(), *active, {2184, 1968, 120000, false, true}, error) == remode_e::changed);
    assert(fake.log.front() == "mode Virtual-1 2184x1968@120" && fake.log.back() == "set " + vbs + " hdr on");
    assert(active->hdr && active->width == 2184 && active->overrides == overrides);
    fake.log.clear();
    assert(deactivate(fake.operations(), *active) && fake.log.front() == "unset " + vbs + " hdr");

    // An output already in HDR is switched off for an SDR stream.
    fake_t on; on.hdr_on = true;
    active = activate(on.operations(), pool, {1920, 1080, 60000, false, false}, error);
    assert(active && !active->hdr && !on.hdr_on && on.log.back() == "set " + vbs + " hdr off");
    // An SDR output for an SDR stream gets no HDR override at all.
    fake_t off;
    active = activate(off.operations(), pool, {1920, 1080, 60000, false, false}, error);
    assert(active && std::ranges::none_of(active->overrides, [](const auto &item) { return item.key == "hdr"; }));

    // Umbriel refusing HDR fails the activation and undoes it, HDR included.
    fake_t refused; refused.refuse_hdr = true;
    assert(!activate(refused.operations(), pool, {1920, 1080, 60000, false, true}, error));
    assert(error == "Umbriel did not switch HDR on on Virtual-1");
    assert(std::count(refused.log.begin(), refused.log.end(), "unset " + vbs + " hdr") == 1 && refused.log.back() == "disconnect Virtual-1");
    // On an active output the same refusal asks for release.
    fake_t later; active = activate(later.operations(), pool, {1920, 1080, 60000, false, false}, error);
    later.refuse_hdr = true;
    assert(remode(later.operations(), *active, {1920, 1080, 60000, false, true}, error) == remode_e::failed && !active->hdr);
  }
  {  // The manager shares an output only at the same HDR state, and names the HDR connector.
    fake_t fake; std::string error;
    stream_outputs_t outputs {fake.operations(), {[] { return std::optional<active_t> {}; }, [] {}}, [] { return pool; }};
    assert(outputs.acquire({1920, 1080, 60000, false, true}, true, error) == "Virtual-1" && outputs.hdr_connector() == "Virtual-1");
    assert(outputs.acquire({1704, 1072, 90000, false, true}, false, error) == "Virtual-1");  // other size, same HDR: shared
    assert(!outputs.acquire({1920, 1080, 60000, false, false}, false, error));
    assert(error == "Virtual-1 is streaming in HDR and cannot change for this session" && outputs.connector() == "Virtual-1");
    assert(outputs.acquire({1920, 1080, 60000, false, false}, true, error) == "Virtual-1" && !outputs.hdr_connector());
    assert(outputs.release() && !outputs.hdr_connector());

    // A refused size keeps the output's resolution but still follows HDR.
    fake_t sized; bool refuse = false;
    auto ops = sized.operations();
    auto request_mode = ops.request_mode;
    ops.request_mode = [&](const std::string &c, std::uint32_t w, std::uint32_t h, std::uint32_t r) { return !refuse && request_mode(c, w, h, r); };
    stream_outputs_t kept {ops, {[] { return std::optional<active_t> {}; }, [] {}}, [] { return pool; }};
    assert(kept.acquire({1920, 1080, 60000, false, false}, true, error) == "Virtual-1");
    refuse = true; sized.log.clear();
    assert(kept.acquire({1704, 1072, 90000, false, true}, true, error) == "Virtual-1" && error.empty());
    assert(kept.hdr_connector() == "Virtual-1" && sized.log.back() == "set " + vbs + " hdr on");
    assert(std::count(sized.log.begin(), sized.log.end(), "disconnect Virtual-1") == 0);
    // If Umbriel then refuses HDR, the output is released rather than streamed in SDR.
    sized.refuse_hdr = true;
    assert(kept.acquire({1704, 1072, 90000, false, false}, true, error) == "Virtual-1" && !kept.hdr_connector());
    assert(kept.acquire({1704, 1072, 90000, false, true}, true, error) == std::nullopt && !kept.connector());
    assert(error == "Umbriel did not switch HDR on on Virtual-1");
  }
  {  // Failures: nothing is left connected or overridden, and the reason is reported.
    fake_t none; none.busy = {"Virtual-1", "Virtual-2"}; std::string error;
    assert(!activate(none.operations(), pool, {1920, 1080, 60000, false}, error) && error == "no free virtual connector");
    assert(none.log.empty());

    fake_t connect; connect.refuse_connect = true;
    assert(!activate(connect.operations(), pool, {1920, 1080, 60000, false}, error));
    assert((connect.log == std::vector<std::string> {"connect Virtual-1"}));

    fake_t mode; auto ops = mode.operations();
    ops.request_mode = [&](const std::string &, std::uint32_t, std::uint32_t, std::uint32_t) { mode.log.push_back("mode"); return false; };
    assert(!activate(ops, pool, {1920, 1080, 60000, false}, error));
    assert(error.find("1920x1080@60") != std::string::npos && mode.log.back() == "disconnect Virtual-1");

    fake_t silent; silent.never_publish = true;
    assert(!activate(silent.operations(), pool, {1920, 1080, 60000, false}, error));
    assert(error == "Umbriel did not publish Virtual-1" && silent.log.back() == "disconnect Virtual-1");
    assert(std::count(silent.log.begin(), silent.log.end(), "sleep") == publication_polls - 1);
    assert(std::count(silent.log.begin(), silent.log.end(), "connect Virtual-1") == 1);  // nothing to reconnect

    fake_t ignored; ignored.live_catalog = false; ignored.ignore_mode = true;
    assert(!activate(ignored.operations(), pool, {1704, 1072, 90000, false}, error));
    assert(error == "Umbriel does not offer 1704x1072@90 on Virtual-1" && ignored.log.back() == "disconnect Virtual-1");

    fake_t reconnect; reconnect.live_catalog = false; reconnect.refuse_reconnect = true;
    assert(!activate(reconnect.operations(), pool, {1704, 1072, 90000, false}, error));
    assert(error == "reconnecting Virtual-1 failed" && reconnect.log.back() == "disconnect Virtual-1");

    fake_t set; set.fail_set_key = "enabled";
    assert(!activate(set.operations(), pool, {1920, 1080, 60000, true}, error));
    // The refused set is still unset, then the earlier ones, then disconnect.
    const std::vector<std::string> tail {"unset LG Electronics LG TV SSCR2 0x01010101 enabled",
      "unset " + vbs + " mode", "unset " + vbs + " position", "disconnect Virtual-1"};
    assert(std::equal(tail.begin(), tail.end(), set.log.end() - 4));
  }
  std::cout << "PASS: Umbriel virtual output connects, admits the mode on the owned connector, waits for Umbriel to offer it (reconnecting once if needed), arranges with runtime overrides, switches and confirms HDR, and undoes exactly what it set" << std::endl;
}
'''
with tempfile.TemporaryDirectory() as directory:
    source = pathlib.Path(directory) / 'test.cpp'
    binary = pathlib.Path(directory) / 'test'
    source.write_text(program)
    subprocess.run([compiler, '-std=c++20', '-Wall', '-Wextra', '-Werror', '-I', str(root), str(source), '-o', str(binary)], check=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True)
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    sys.exit(result.returncode)
