/** @file Display capability boundary selected by the trusted machine session. */
#pragma once

#include <cstdlib>
#include <cstring>
#include <string>

namespace platf::linux_display {
  /**
   * @brief The trusted machine session's physical-KMS desktop backend label.
   *
   * KMS desktop backends capture an existing physical SDR output and expose no
   * KScreen, private-display or topology operations. Returns nullptr for the
   * KWin desktop, the greeter and standalone (non-machine) hosts.
   */
  inline const char *kms_desktop_label() {
    const auto *machine = std::getenv("VIBEPOLLO_MACHINE_HOST");
    const auto *backend = std::getenv("VIBEPOLLO_SESSION_BACKEND");
    if (!machine || std::strcmp(machine, "1") || !backend) return nullptr;
    if (!std::strcmp(backend, "hyprland-kms")) return "Hyprland";
    if (!std::strcmp(backend, "umbriel-kms")) return "Umbriel";
    return nullptr;
  }

  inline bool kms_desktop_session() {
    return kms_desktop_label() != nullptr;
  }

  /**
   * @brief Whether @p connector is the Umbriel stream output the host switched
   * to HDR. KMS desktop capture otherwise accepts only verified SDR state.
   */
  bool kms_desktop_hdr_output(const std::string &connector);
}  // namespace platf::linux_display
