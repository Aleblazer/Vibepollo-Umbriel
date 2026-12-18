// Parse the `umbriel outputs --json` shape (Umbriel 1.1.0) into virtual output fields.
#include "src/platform/linux/umbriel_outputs_json.h"

#include <cassert>
#include <cstdio>

using namespace platf::linux_umbriel;

// Recorded from Umbriel 1.1.0 with a hot-plugged Virtual-1; serials replaced.
static const char *const recorded = R"json([
 {"active_workspace": "ws-1", "adaptive_sync": null, "config_name": "Example Display Panel EX123",
  "description": "Example Display Panel EX123 (DP-2)",
  "direct_scanout": {"active": false, "commit_seq": 388, "commits": 388, "reason": "composited", "scanout_commits": 0, "window": null},
  "enabled": true, "focused": false, "hdr_active": false, "logical_size": {"height": 2880, "width": 2560},
  "make": "Example", "model": "Display Panel",
  "modes": [{"current": true, "height": 2880, "preferred": true, "refresh_mhz": 59982, "width": 2560},
            {"current": false, "height": 1080, "preferred": false, "refresh_mhz": 60000, "width": 1920}],
  "name": "DP-2", "physical_size": {"height_mm": 520, "width_mm": 470}, "position": {"x": 3840, "y": 0},
  "powered": true, "scale": 1.0, "serial": "EX123", "transform": "normal",
  "usable_area": {"height": 2846, "width": 2560, "x": 3840, "y": 34}},
 {"active_workspace": "ws-12", "adaptive_sync": null, "config_name": "VBS Vibeshine HDR 0x00000001",
  "description": "VBS Vibeshine HDR 0x00000001 (Virtual-1)",
  "direct_scanout": {"active": false, "commit_seq": 13, "commits": 13, "reason": "composited", "scanout_commits": 0, "window": null},
  "enabled": false, "focused": false, "hdr_active": true, "logical_size": {"height": 1968, "width": 2184},
  "make": "VBS", "model": "Vibeshine HDR",
  "modes": [{"current": false, "height": 1080, "preferred": false, "refresh_mhz": 119880, "width": 1920},
            {"current": true, "height": 1968, "preferred": true, "refresh_mhz": 120000, "width": 2184}],
  "name": "Virtual-1", "physical_size": {"height_mm": 0, "width_mm": 0}, "position": {"x": 6400, "y": 0},
  "powered": true, "scale": 1.0, "serial": "0x00000001", "transform": "normal",
  "usable_area": {"height": 1968, "width": 2184, "x": 6400, "y": 0}}
])json";

int main() {
  const auto outputs = parse_outputs(recorded);
  assert(outputs && outputs->size() == 2);
  const auto &physical = (*outputs)[0];
  assert(physical.name == "DP-2" && physical.config_name == "Example Display Panel EX123");
  assert(physical.enabled && physical.x == 3840 && physical.y == 0 && physical.logical_width == 2560);
  assert(physical.width == 2560 && physical.height == 2880 && physical.refresh_millihz == 59982);
  const auto &virtual_output = (*outputs)[1];
  assert(virtual_output.name == "Virtual-1" && virtual_output.config_name == "VBS Vibeshine HDR 0x00000001");
  assert(!virtual_output.enabled && virtual_output.x == 6400);
  assert(!physical.hdr_active && virtual_output.hdr_active);
  // The current mode is taken even when it is not the first entry.
  assert(virtual_output.width == 2184 && virtual_output.height == 1968 && virtual_output.refresh_millihz == 120000);
  // Every advertised mode is kept, so a requested mode can be found in the list.
  assert(virtual_output.modes.size() == 2 && virtual_output.modes[0].refresh_millihz == 119880);
  assert(advertises(virtual_output, {1920, 1080, 119880, false}) && !advertises(virtual_output, {1920, 1080, 120000, false}));

  assert(parse_outputs("[]") && parse_outputs("[]")->empty());
  assert(!parse_outputs("{\"outputs\": []}"));  // not a list
  assert(!parse_outputs("not json"));
  assert(!parse_outputs(R"([{"name": "DP-2"}])"));  // no position
  assert(!parse_outputs(R"([{"name": "", "position": {"x": 0, "y": 0}, "logical_size": {"width": 1}}])"));
  assert(!parse_outputs(R"([{"name": "DP-2", "position": {"x": "0", "y": 0}, "logical_size": {"width": 1}}])"));
  // The restore journal round-trips, quotes included, and refuses partial records.
  const active_t active {"Virtual-1", "VBS \"Vibeshine\" 0x00000001", {{"VBS \"Vibeshine\" 0x00000001", "position"}, {"Example Display Panel EX123", "enabled"}}};
  const auto restored = parse_journal(journal_text(active));
  assert(restored && restored->connector == active.connector && restored->config_name == active.config_name);
  assert(restored->overrides == active.overrides);
  assert(!parse_journal(R"({"connector": "", "config_name": "", "overrides": []})"));
  assert(!parse_journal(R"({"connector": "Virtual-1", "config_name": "VBS"})"));
  assert(!parse_journal(""));
  std::puts("PASS: umbriel outputs --json parses names, EDID config names, placement and the current mode; malformed lists are refused; the restore journal round-trips");
  return 0;
}
