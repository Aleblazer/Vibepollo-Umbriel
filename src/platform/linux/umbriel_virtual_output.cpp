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

#include <filesystem>
#include <fstream>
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
    return operations;
  }
}  // namespace platf::linux_umbriel
