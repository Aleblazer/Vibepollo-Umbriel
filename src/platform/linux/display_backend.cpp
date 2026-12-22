/**
 * @file src/platform/linux/display_backend.cpp
 * @brief Linux display backend selection and managed desktop implementation.
 */
#include "display_backend.h"
#include "private_display.h"
#include "session_backend.h"
#include "src/config.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include "src/rtsp.h"
#include "umbriel_virtual_output.h"

#include <display_device/json.h>
#include <algorithm>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

#ifdef SUNSHINE_BUILD_GAMESCOPE
  #include "gamescopegrab.h"
#endif

namespace platf::linux_display {
  namespace {
    // An explicit capability subset: capture existing physical SDR scanout.
    // No KScreen, connector lease, topology restoration or X11 authority is
    // inferred from the presence of a running compositor process. Umbriel adds
    // SDR stream outputs on hot-plugged managed connectors, which it drives
    // itself; see umbriel_virtual_output.h.
    class kms_desktop_backend_t final : public backend_t {
      static bool physical_output(const std::string &name) {
        const auto separator = name.find_last_of(':');
        const auto connector = separator == std::string::npos ? name : name.substr(separator + 1);
        return !linux_private_display::is_kernel_output(connector) &&
          std::ranges::find(config::video.dd.virtual_display_outputs, connector) == config::video.dd.virtual_display_outputs.end();
      }

      static std::string label() { return kms_desktop_label(); }

      static bool umbriel() { return std::string_view {kms_desktop_label()} == "Umbriel"; }

      static std::string connector_of(const std::string &name) {
        const auto separator = name.find_last_of(':');
        return separator == std::string::npos ? name : name.substr(separator + 1);
      }

      /**
       * Whether a request that names no display belongs on an Umbriel stream
       * output anyway. HDR can only be captured there, and clients like Nightjar send
       * nothing when their virtual display option is off, so an HDR request
       * alone selects it. A display chosen by the client, its host settings or
       * the application is respected, and so is another session's physical
       * capture. An SDR request follows only when the active stream output has
       * switched the configured physical output off (exclusive layout).
       */
      bool needs_stream_output(const rtsp_stream::launch_session_t &session, bool no_active_sessions) const {
        if (!umbriel() || (session.output_name_override && !session.output_name_override->empty()) ||
            !session.client_virtual_display_override.value_or(true) ||
            session.virtual_display_mode_override == config::video_t::virtual_display_mode_e::disabled) {
          return false;
        }
        const bool active = linux_umbriel::stream_outputs().connector().has_value();
        if (rtsp_stream::hdr_capture_required(session, config::video)) {
          return active || (no_active_sessions && !linux_private_display::kms_desktop_connector_pool().empty());
        }
        if (!active || config::video.output_name.empty()) return false;
        const auto devices = enumerate_devices(display_device::DeviceEnumerationDetail::Full);
        return devices && std::ranges::none_of(*devices, [](const auto &device) {
          return device.m_device_id == config::video.output_name;
        });
      }

      static prepared_display_t prepare_virtual(rtsp_stream::launch_session_t &session, bool allow_mode_change) {
        const auto width = session.resolution_override ? session.resolution_override->width : session.width;
        const auto height = session.resolution_override ? session.resolution_override->height : session.height;
        const linux_umbriel::request_t request {
          static_cast<std::uint32_t>(std::max(0, width)),
          static_cast<std::uint32_t>(std::max(0, height)),
          rtsp_stream::effective_display_refresh_millihz(session),
          session.virtual_display_layout_override.value_or(config::video.virtual_display_layout) ==
            config::video_t::virtual_display_layout_e::exclusive,
          rtsp_stream::hdr_capture_required(session, config::video),
        };
        std::string reason;
        const auto connector = linux_umbriel::stream_outputs().acquire(request, allow_mode_change, reason);
        session.virtual_display_device_id.clear();
        session.virtual_display_ready_since.reset();
        session.virtual_display_hdr_enabled.reset();
        session.virtual_display_recreated_on_demand = false;
        session.virtual_display_needs_resume_apply = false;
        if (!connector) {
          session.virtual_display = false;
          session.virtual_display_failed = true;
          BOOST_LOG(error) << "Umbriel virtual output: " << reason;
          return {false, {}, "Umbriel could not add a stream output: " + reason};
        }
        BOOST_LOG(info) << "Umbriel virtual output: streaming " << *connector << (request.hdr ? " in HDR" : "") << " for client '" << session.client_name << "'";
        session.output_name_override = *connector;
        session.virtual_display = true;
        session.virtual_display_failed = false;
        session.virtual_display_device_id = *connector;
        session.virtual_display_hdr_enabled = linux_umbriel::stream_outputs().hdr_connector() == connector;
        session.virtual_display_ready_since = std::chrono::steady_clock::now();
        return {true, *connector, {}};
      }

      // Encoder probing resolves the capture target before any client session,
      // so an unset or unknown output_name otherwise leaves the host unready
      // with no reason in the log. Report each distinct refusal once, and
      // again after a successful capture so a later outage is visible.
      static void report_capture_target(const std::string &requested, const std::string &selected, bool resolved) {
        static std::mutex mutex;
        static std::optional<std::pair<std::string, std::string>> reported;
        std::lock_guard lock {mutex};
        if (resolved) {
          reported.reset();
          return;
        }
        if (reported && reported->first == requested && reported->second == selected) return;
        reported.emplace(requested, selected);
        if (selected.empty()) {
          BOOST_LOG(error) << label() << " KMS capture requires output_name set to an enabled physical SDR connector, for example DP-2";
        } else if (requested != selected) {
          BOOST_LOG(warning) << label() << " KMS capture stays on output [" << selected << "] and will not switch to [" << requested << "]; waiting for it to return";
        } else {
          BOOST_LOG(error) << label() << " KMS output [" << selected << "] is not an enabled physical connector; set output_name to one that is";
        }
      }

    public:
      prepared_display_t prepare_session(rtsp_stream::launch_session_t &session, bool no_active_sessions, bool allow_display_changes) const override {
        const bool virtual_requested = session.virtual_display ||
          session.client_virtual_display_override.value_or(session.client_requests_virtual_display) ||
          session.virtual_display_mode_override.value_or(config::video.virtual_display_mode) != config::video_t::virtual_display_mode_e::disabled;
        const bool automatic = !virtual_requested && needs_stream_output(session, no_active_sessions);
        if ((virtual_requested && umbriel()) || automatic) {
          if (automatic) {
            BOOST_LOG(info) << "Umbriel virtual output: using it although client '" << session.client_name << "' did not ask for a virtual display, because "
                            << (rtsp_stream::hdr_capture_required(session, config::video) ? "HDR needs one" : "it has switched the physical output off");
          }
          // As on KWin, a shared output, another streaming session or disabled
          // display changes keep the active output's mode. A resume passes
          // display changes only with dd_config_revert_on_disconnect, so
          // umbriel_resize_on_resume lets the output follow a resumed client.
          const bool shared = session.virtual_display_mode_override.value_or(config::video.virtual_display_mode) ==
                              config::video_t::virtual_display_mode_e::shared;
          const bool changes = allow_display_changes || config::video.umbriel_resize_on_resume;
          return prepare_virtual(session, no_active_sessions && changes && !shared);
        }
        // Only an Umbriel stream output is switched to HDR; physical outputs
        // stay SDR because the compositor can change their HDR state at will.
        if (rtsp_stream::hdr_capture_required(session, config::video)) {
          session.virtual_display_failed = true;
          return {false, {}, label() + (umbriel() ?
            " KMS supports SDR capture only on physical outputs; use a virtual display for HDR, or turn HDR off" :
            " KMS supports SDR capture only; disable native HDR capture requests")};
        }
        if (virtual_requested) {
          session.virtual_display_failed = true;
          return {false, {}, label() + " KMS supports existing physical SDR outputs only; disable private/Remote Monitor requests"};
        }
        const auto devices = enumerate_devices(display_device::DeviceEnumerationDetail::Full);
        const auto requested = session.output_name_override.value_or(config::video.output_name);
        if (requested.empty()) {
          return {false, {}, label() + " KMS requires an explicit physical SDR connector; set output_name before streaming"};
        }
        const auto selected = devices ? std::ranges::find_if(*devices, [&](const auto &device) {
          return requested == device.m_device_id;
        }) : display_device::EnumeratedDeviceList::const_iterator {};
        if (!devices || selected == devices->end()) {
          return {false, {}, label() + " KMS requires an enabled physical output selected by its exact connector name"};
        }
        session.output_name_override = selected->m_device_id;
        session.virtual_display = false;
        session.virtual_display_failed = false;
        session.virtual_display_device_id.clear();
        session.virtual_display_ready_since.reset();
        session.virtual_display_hdr_enabled.reset();
        session.virtual_display_recreated_on_demand = false;
        session.virtual_display_needs_resume_apply = false;
        return {false, *session.output_name_override, {}};
      }

      capabilities_t capabilities() const override {
        const std::string_view selected = kms_desktop_label();
        if (selected == "Hyprland") return {"hyprland-kms-physical-sdr"};
        // Umbriel stream outputs can be HDR; physical outputs stay SDR. The name
        // keeps the controller's capability check.
        if (selected == "Umbriel") {
          const bool pool = !linux_private_display::kms_desktop_connector_pool().empty();
          return {"umbriel-kms-physical-sdr", true, pool, pool};
        }
        return {"unknown"};
      }

      std::optional<display_device::EnumeratedDeviceList> enumerate_devices(display_device::DeviceEnumerationDetail) const override {
        display_device::EnumeratedDeviceList result;
        const auto stream_output = umbriel() ? linux_umbriel::stream_outputs().connector() : std::nullopt;
        for (const auto &name : platf::display_names()) {
          if (!physical_output(name) && connector_of(name) != stream_output) continue;
          display_device::EnumeratedDevice device;
          device.m_device_id = name;
          device.m_display_name = name;
          device.m_friendly_name = name;
          result.push_back(std::move(device));
        }
        return result;
      }

      std::string capture_target(const std::string &requested) const override {
        // Capture only the output this session selected (output_name, or the
        // session override prepare_session pinned). When that connector powers
        // off, display reselection offers the first remaining output instead;
        // refusing it keeps capture retrying until the selected output returns.
        const auto selected = config::get_active_output_name();
        const auto devices = enumerate_devices(display_device::DeviceEnumerationDetail::Full);
        if (devices && !requested.empty() && requested == selected) {
          for (const auto &device : *devices) {
            if (device.m_device_id == requested) {
              report_capture_target(requested, selected, true);
              return device.m_device_id;
            }
          }
        }
        // A nonempty unresolvable name makes KMS fail instead of choosing the
        // first output, which could be a preserved connector from a KDE host.
        report_capture_target(requested, selected, false);
        return "__unsupported-kms-desktop-output__";
      }
      bool reset_persistence() const override { return false; }

      bool initialize() const override {
        if (umbriel()) linux_umbriel::stream_outputs().recover();
        return true;
      }

      bool revert() const override {
        return !umbriel() || linux_umbriel::stream_outputs().release();
      }

      void schedule_revert(std::chrono::milliseconds delay, std::string reason) const override {
        if (!umbriel()) return;
        auto &outputs = linux_umbriel::stream_outputs();
        if (!outputs.connector()) return;
        BOOST_LOG(info) << "Umbriel virtual output: removing it in " << delay.count() << "ms (" << reason << ")";
        std::thread([&outputs, delay, generation = outputs.generation()] {
          std::this_thread::sleep_for(delay);
          (void) outputs.release_if(generation);
        }).detach();
      }

      void cancel_scheduled_revert() const override {
        if (umbriel()) linux_umbriel::stream_outputs().cancel_pending();
      }
    };

    class desktop_backend_t final : public backend_t {
    public:
      prepared_display_t prepare_session(rtsp_stream::launch_session_t &session, bool no_active_sessions, bool allow_display_changes) const override {
        auto prepared = linux_private_display::prepare_session(session, no_active_sessions, allow_display_changes);
        return {prepared.active, std::move(prepared.output_name), std::move(prepared.error)};
      }

      capabilities_t capabilities() const override {
        return {"kscreen-vkms", linux_private_display::capable(), linux_private_display::ready(), linux_private_display::hdr_capable()};
      }

      std::optional<display_device::EnumeratedDeviceList> enumerate_devices(display_device::DeviceEnumerationDetail detail) const override {
        return linux_private_display::enumerate_devices(detail);
      }

      std::string capture_target(const std::string &requested_output) const override {
        return requested_output;
      }

      bool initialize() const override { return linux_private_display::initialize(); }
      bool apply_session(rtsp_stream::launch_session_t &session) const override { return linux_private_display::apply_session(session); }
      bool revert() const override { return linux_private_display::revert(); }
      bool reset_persistence() const override { return linux_private_display::reset_persistence(); }
      void schedule_revert(std::chrono::milliseconds delay, std::string reason) const override {
        linux_private_display::schedule_revert(delay, std::move(reason));
      }
      void cancel_scheduled_revert() const override { linux_private_display::cancel_scheduled_revert(); }
    };
  }  // namespace

#ifdef SUNSHINE_BUILD_GAMESCOPE
  const backend_t &gamescope_backend();
#endif

  const backend_t &backend() {
    if (kms_desktop_session()) {
      static const kms_desktop_backend_t kms_desktop;
      return kms_desktop;
    }
#ifdef SUNSHINE_BUILD_GAMESCOPE
    if (gamescope_capture_selected()) {
      return gamescope_backend();
    }
#endif
    static const desktop_backend_t desktop;
    return desktop;
  }

  std::string backend_t::enumerate_devices_json(display_device::DeviceEnumerationDetail detail) const {
    const auto devices = enumerate_devices(detail);
    return devices ? display_device::toJson(*devices, std::nullopt) : "[]";
  }
}  // namespace platf::linux_display
