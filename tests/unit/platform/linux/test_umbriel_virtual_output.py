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
#include <map>
#include <set>

using namespace platf::linux_umbriel;

struct fake_t {
  std::vector<std::string> log;
  std::set<std::string> busy;
  std::vector<output_t> physical {
    {"HDMI-A-2", "LG Electronics LG TV SSCR2 0x01010101", true, 0, 360, 3840, 3840, 2160, 120000},
    {"DP-2", "LG Electronics LG SDQHD SN0000000001", true, 3840, 0, 2560, 2560, 2880, 59982},
  };
  std::optional<output_t> virtual_output;
  int publish_after = 0;  // list_outputs calls before the connector appears
  int polls = 0;
  bool refuse_mode = false, refuse_connect = false, never_publish = false;
  std::string fail_set_key;
  std::uint32_t published_width = 0, published_height = 0, published_refresh = 0;

  operations_t operations() {
    operations_t ops;
    ops.connector_free = [this](const std::string &c) { return !busy.contains(c); };
    ops.request_mode = [this](const std::string &c, std::uint32_t w, std::uint32_t h, std::uint32_t r) {
      log.push_back("mode " + c + " " + mode_value(w, h, r));
      published_width = w; published_height = h; published_refresh = r;
      return !refuse_mode;
    };
    ops.set_connected = [this](const std::string &c, bool on) {
      log.push_back(std::string(on ? "connect " : "disconnect ") + c);
      if (refuse_connect && on) return false;
      if (on && !never_publish) virtual_output = output_t {c, "VBS Vibeshine HDR 0x00000001", true, 6400, 0,
        (int) published_width, published_width, published_height, published_refresh};
      if (!on) virtual_output.reset();
      return true;
    };
    ops.list_outputs = [this]() -> std::optional<std::vector<output_t>> {
      auto outputs = physical;
      if (virtual_output && polls++ >= publish_after) outputs.push_back(*virtual_output);
      return outputs;
    };
    ops.set = [this](const std::string &n, const std::string &k, const std::string &v) {
      log.push_back("set " + n + " " + k + " " + v);
      return k != fail_set_key;
    };
    ops.unset = [this](const std::string &n, const std::string &k) {
      log.push_back("unset " + n + " " + k);
      return true;
    };
    ops.sleep = [this](std::chrono::milliseconds) { log.push_back("sleep"); };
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

  {  // Success: mode requested, connected, published after two polls, placed right of DP-2.
    fake_t fake; fake.publish_after = 2; std::string error;
    const auto active = activate(fake.operations(), pool, {2184, 1968, 120000, false}, error);
    assert(active && error.empty());
    assert(active->connector == "Virtual-1" && active->config_name == vbs);
    const std::vector<std::string> expected {"mode Virtual-1 2184x1968@120", "connect Virtual-1", "sleep", "sleep",
      "set " + vbs + " position 6400,0"};
    assert(fake.log == expected);
    assert((active->overrides == std::vector<override_t> {{vbs, "position"}}));
    fake.log.clear();
    assert(deactivate(fake.operations(), *active));
    assert((fake.log == std::vector<std::string> {"unset " + vbs + " position", "disconnect Virtual-1"}));
  }
  {  // A busy first connector is skipped; exclusive disables every physical output, undone newest first.
    fake_t fake; fake.busy = {"Virtual-1"}; std::string error;
    const auto active = activate(fake.operations(), pool, {1920, 1080, 60000, true}, error);
    assert(active && active->connector == "Virtual-2");
    assert(fake.log.back() == "set LG Electronics LG SDQHD SN0000000001 enabled false");
    assert(active->overrides.size() == 3);
    fake.log.clear();
    assert(deactivate(fake.operations(), *active));
    assert(fake.log.front() == "unset LG Electronics LG SDQHD SN0000000001 enabled");
    assert(fake.log[2] == "unset " + vbs + " position" && fake.log.back() == "disconnect Virtual-2");
  }
  {  // Umbriel kept another mode: the requested one is set explicitly.
    fake_t fake; std::string error;
    auto ops = fake.operations();
    auto list = ops.list_outputs;
    ops.list_outputs = [&]() { auto outputs = list(); if (outputs) for (auto &o : *outputs) if (o.name == "Virtual-1") o.refresh_millihz = 60000; return outputs; };
    const auto active = activate(ops, pool, {1920, 1080, 120000, false}, error);
    assert(active && fake.log.back() == "set " + vbs + " mode 1920x1080@120");
  }
  {  // Failures: nothing is left connected or overridden, and the reason is reported.
    fake_t none; none.busy = {"Virtual-1", "Virtual-2"}; std::string error;
    assert(!activate(none.operations(), pool, {1920, 1080, 60000, false}, error) && error == "no free virtual connector");
    assert(none.log.empty());

    fake_t mode; mode.refuse_mode = true;
    assert(!activate(mode.operations(), pool, {1920, 1080, 60000, false}, error));
    assert(error.find("1920x1080@60") != std::string::npos && mode.log.size() == 1);

    fake_t connect; connect.refuse_connect = true;
    assert(!activate(connect.operations(), pool, {1920, 1080, 60000, false}, error));
    assert(connect.log.back() == "connect Virtual-1");

    fake_t silent; silent.never_publish = true;
    assert(!activate(silent.operations(), pool, {1920, 1080, 60000, false}, error));
    assert(error == "Umbriel did not publish Virtual-1" && silent.log.back() == "disconnect Virtual-1");
    assert(std::count(silent.log.begin(), silent.log.end(), "sleep") == publication_polls - 1);

    fake_t set; set.fail_set_key = "enabled";
    assert(!activate(set.operations(), pool, {1920, 1080, 60000, true}, error));
    // The refused set is still unset, then the earlier position, then disconnect.
    const std::vector<std::string> tail {"unset LG Electronics LG TV SSCR2 0x01010101 enabled",
      "unset " + vbs + " position", "disconnect Virtual-1"};
    assert(std::equal(tail.begin(), tail.end(), set.log.end() - 3));
  }
  std::cout << "PASS: Umbriel virtual output connects, waits for publication, arranges with runtime overrides and undoes exactly what it set" << std::endl;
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
