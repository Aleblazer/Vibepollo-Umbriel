/**
 * @file src/platform/linux/umbriel_outputs_json.h
 * @brief Parse `umbriel outputs --json` into the fields virtual outputs need.
 */
#pragma once

#include "umbriel_virtual_output.h"

#include <nlohmann/json.hpp>

namespace platf::linux_umbriel {
  /** nullopt when the text is not a list of outputs with names and positions. */
  inline std::optional<std::vector<output_t>> parse_outputs(const std::string &text) {
    try {
      const auto document = nlohmann::json::parse(text);
      if (!document.is_array()) return std::nullopt;
      std::vector<output_t> outputs;
      for (const auto &entry : document) {
        output_t output;
        output.name = entry.at("name").get<std::string>();
        output.config_name = entry.value("config_name", std::string {});
        output.enabled = entry.value("enabled", false);
        output.hdr_active = entry.value("hdr_active", false);
        output.x = entry.at("position").at("x").get<int>();
        output.y = entry.at("position").at("y").get<int>();
        output.logical_width = entry.at("logical_size").at("width").get<int>();
        for (const auto &mode : entry.value("modes", nlohmann::json::array())) {
          const output_t::mode_t value {
            mode.at("width").get<std::uint32_t>(),
            mode.at("height").get<std::uint32_t>(),
            mode.at("refresh_mhz").get<std::uint32_t>(),
          };
          output.modes.push_back(value);
          if (!mode.value("current", false)) continue;
          output.width = value.width;
          output.height = value.height;
          output.refresh_millihz = value.refresh_millihz;
        }
        if (output.name.empty()) return std::nullopt;
        outputs.push_back(std::move(output));
      }
      return outputs;
    } catch (const nlohmann::json::exception &) {
      return std::nullopt;
    }
  }

  /** The restore journal: what a host must undo if it stops without releasing. */
  inline std::string journal_text(const active_t &active) {
    auto overrides = nlohmann::json::array();
    for (const auto &item : active.overrides) overrides.push_back({{"config_name", item.config_name}, {"key", item.key}});
    return nlohmann::json {{"connector", active.connector}, {"config_name", active.config_name}, {"overrides", overrides}}.dump();
  }

  inline std::optional<active_t> parse_journal(const std::string &text) {
    try {
      const auto document = nlohmann::json::parse(text);
      active_t active;
      active.connector = document.at("connector").get<std::string>();
      active.config_name = document.at("config_name").get<std::string>();
      for (const auto &item : document.at("overrides")) {
        active.overrides.push_back({item.at("config_name").get<std::string>(), item.at("key").get<std::string>()});
      }
      if (active.connector.empty()) return std::nullopt;
      return active;
    } catch (const nlohmann::json::exception &) {
      return std::nullopt;
    }
  }
}  // namespace platf::linux_umbriel
