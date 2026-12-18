/**
 * @file src/platform/linux/umbriel_virtual_output.cpp
 * @brief Production operations for Umbriel virtual stream outputs.
 */
#include "umbriel_virtual_output.h"
#include "umbriel_outputs_json.h"

#include "display_helper_process.h"
#include "private_display.h"
#include "private_display_mode_client.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include "session_backend.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

namespace platf::linux_umbriel {
  namespace {
    constexpr auto session_exec = "/usr/libexec/vibeshine/vibepollo-session-exec";
    constexpr std::chrono::seconds broker_reply_timeout {5};

    linux_private_display::helper_process::result_t run_broker(const std::vector<std::string> &arguments) {
      linux_private_display::helper_process::result_t result;
      std::vector<const gchar *> argv {session_exec};
      for (const auto &argument : arguments) argv.push_back(argument.c_str());
      argv.push_back(nullptr);
      GError *error = nullptr;
      GSubprocess *process = g_subprocess_newv(
        argv.data(),
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE),
        &error
      );
      if (!process) {
        if (error) {
          result.stderr_text = error->message;
          g_error_free(error);
        }
        return result;
      }
      result = linux_private_display::helper_process::communicate_until(
        process, std::chrono::steady_clock::now() + broker_reply_timeout, true
      );
      g_object_unref(process);
      if (!result.success) {
        BOOST_LOG(warning) << "Umbriel virtual output: broker request " << arguments.front() << " failed: " << result.stderr_text;
      }
      return result;
    }

    // A managed connector is free when the vibeshine_drm device reports it
    // disconnected; anything else (connected, unreadable, absent) is not free.
    bool connector_free(const std::string &connector) {
      std::error_code error;
      for (std::filesystem::directory_iterator it {"/sys/class/drm", error}, end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().string();
        if (!name.ends_with("-" + connector)) continue;
        const auto resolved = std::filesystem::canonical(it->path(), error);
        if (error || resolved.string().find("/devices/faux/vibeshine/") == std::string::npos) {
          error.clear();
          continue;
        }
        std::ifstream status {it->path() / "status"};
        std::string value;
        return std::getline(status, value) && value == "disconnected";
      }
      return false;
    }
  }  // namespace

  operations_t system_operations() {
    operations_t operations;
    operations.connector_free = connector_free;
    operations.request_mode = [](const std::string &connector, std::uint32_t width, std::uint32_t height, std::uint32_t refresh) {
      const auto admitted = linux_private_display::request_managed_mode(connector, {width, height, refresh});
      if (!admitted.success) BOOST_LOG(warning) << "Umbriel virtual output: " << admitted.detail;
      return admitted.success;
    };
    operations.set_connected = linux_private_display::set_kms_desktop_connector;
    operations.list_outputs = []() -> std::optional<std::vector<output_t>> {
      const auto result = run_broker({"umbriel-outputs"});
      if (!result.success) return std::nullopt;
      auto outputs = parse_outputs(result.stdout_text);
      if (!outputs) BOOST_LOG(warning) << "Umbriel virtual output: unreadable outputs list";
      return outputs;
    };
    operations.set = [](const std::string &config_name, const std::string &key, const std::string &value) {
      return run_broker({"umbriel-output-set", config_name, key, value}).success;
    };
    operations.unset = [](const std::string &config_name, const std::string &key) {
      return run_broker({"umbriel-output-unset", config_name, key}).success;
    };
    operations.sleep = [](std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); };
    operations.note = [](const std::string &text) { BOOST_LOG(info) << "Umbriel virtual output: " << text; };
    return operations;
  }

  stream_outputs_t &stream_outputs() {
    static stream_outputs_t outputs = [] {
      const auto path = platf::appdata() / "umbriel_virtual_output.json";
      auto operations = system_operations();
      operations.record = [path](const active_t &active) {
        auto temporary = path;
        temporary += ".tmp";
        {
          std::ofstream file {temporary, std::ios::trunc};
          file << journal_text(active);
          if (!file.flush()) {
            BOOST_LOG(warning) << "Umbriel virtual output: cannot write " << temporary.string();
            return;
          }
        }
        std::error_code error;
        std::filesystem::rename(temporary, path, error);
        if (error) BOOST_LOG(warning) << "Umbriel virtual output: cannot write " << path.string() << ": " << error.message();
      };
      journal_t journal {
        .load = [path]() -> std::optional<active_t> {
          std::ifstream file {path};
          if (!file) return std::nullopt;
          const std::string text {std::istreambuf_iterator<char> {file}, {}};
          auto active = parse_journal(text);
          if (!active) BOOST_LOG(warning) << "Umbriel virtual output: ignoring unreadable " << path.string();
          else BOOST_LOG(info) << "Umbriel virtual output: undoing " << active->connector << " left by a previous host";
          return active;
        },
        .clear = [path]() {
          std::error_code error;
          std::filesystem::remove(path, error);
        },
      };
      return stream_outputs_t {std::move(operations), std::move(journal), linux_private_display::kms_desktop_connector_pool};
    }();
    return outputs;
  }
}  // namespace platf::linux_umbriel

namespace platf::linux_display {
  bool kms_desktop_hdr_output(const std::string &connector) {
    const auto *label = kms_desktop_label();
    return label && std::string_view {label} == "Umbriel" && linux_umbriel::stream_outputs().hdr_connector() == connector;
  }
}  // namespace platf::linux_display
