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
        output.x = entry.at("position").at("x").get<int>();
        output.y = entry.at("position").at("y").get<int>();
        output.logical_width = entry.at("logical_size").at("width").get<int>();
        for (const auto &mode : entry.value("modes", nlohmann::json::array())) {
          if (!mode.value("current", false)) continue;
          output.width = mode.at("width").get<std::uint32_t>();
          output.height = mode.at("height").get<std::uint32_t>();
          output.refresh_millihz = mode.at("refresh_mhz").get<std::uint32_t>();
        }
        if (output.name.empty()) return std::nullopt;
        outputs.push_back(std::move(output));
      }
      return outputs;
    } catch (const nlohmann::json::exception &) {
      return std::nullopt;
    }
  }
}  // namespace platf::linux_umbriel
