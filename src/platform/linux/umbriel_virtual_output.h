/**
 * @file src/platform/linux/umbriel_virtual_output.h
 * @brief Stream outputs for Umbriel desktops from hot-plugged vibeshine_drm connectors.
 *
 * Umbriel runs a wlroots DRM backend on the vibeshine_drm device, so connecting
 * one of the managed Virtual-N connectors makes it create a real output that the
 * root host captures through KMS. The output is then arranged with Umbriel's
 * runtime config overrides, which last until the compositor exits and never
 * touch the user's config file; deactivation unsets exactly what was set.
 * HDR is one more override: the connector's EDID offers HDR10, so Umbriel
 * drives the output in BT.2020 PQ when asked and reports it as hdr_active.
 *
 * Everything here works through operations_t so the sequencing can be tested
 * without a compositor, a broker or the kernel module.
 */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace platf::linux_umbriel {
  struct output_t {
    std::string name;  ///< Connector name, e.g. DP-2 or Virtual-1.
    std::string config_name;  ///< EDID "make model serial" that keys [output.<name>].
    bool enabled {false};
    int x {0};
    int y {0};
    int logical_width {0};
    std::uint32_t width {0};  ///< Current mode.
    std::uint32_t height {0};
    std::uint32_t refresh_millihz {0};

    struct mode_t {
      std::uint32_t width {0};
      std::uint32_t height {0};
      std::uint32_t refresh_millihz {0};
    };

    std::vector<mode_t> modes;  ///< Every mode the connector advertises.
    bool hdr_active {false};  ///< Umbriel drives the output in HDR (PQ).
  };

  struct request_t {
    std::uint32_t width {0};
    std::uint32_t height {0};
    std::uint32_t refresh_millihz {0};
    bool exclusive {false};  ///< Disable every other output while streaming.
    bool hdr {false};  ///< Drive the output in HDR.
  };

  struct override_t {
    std::string config_name;
    std::string key;

    bool operator==(const override_t &) const = default;
  };

  struct active_t {
    std::string connector;
    std::string config_name;
    std::vector<override_t> overrides;  ///< In the order they were set.
    std::uint32_t width {0};  ///< The mode the output streams at; not journaled.
    std::uint32_t height {0};
    std::uint32_t refresh_millihz {0};
    bool hdr {false};  ///< Umbriel confirmed the output in HDR; not journaled.
  };

  struct operations_t {
    std::function<bool(const std::string &connector)> connector_free;
    std::function<bool(const std::string &connector, std::uint32_t width, std::uint32_t height, std::uint32_t refresh_millihz)> request_mode;
    std::function<bool(const std::string &connector, bool connected)> set_connected;
    std::function<std::optional<std::vector<output_t>>()> list_outputs;
    std::function<bool(const std::string &config_name, const std::string &key, const std::string &value)> set;
    std::function<bool(const std::string &config_name, const std::string &key)> unset;
    std::function<void(std::chrono::milliseconds)> sleep;
    /// Persist what must be undone, before each step that adds to it. Optional.
    std::function<void(const active_t &)> record;
    /// Report a step worth knowing about in a live log. Optional.
    std::function<void(const std::string &)> note;
  };

  /** Umbriel's mode syntax, WIDTHxHEIGHT@RATE with at most three decimals. */
  inline std::string mode_value(std::uint32_t width, std::uint32_t height, std::uint32_t refresh_millihz) {
    auto value = std::to_string(width) + "x" + std::to_string(height) + "@" + std::to_string(refresh_millihz / 1000);
    if (const auto fraction = refresh_millihz % 1000) {
      auto digits = std::to_string(fraction + 1000).substr(1);
      while (digits.back() == '0') digits.pop_back();
      value += "." + digits;
    }
    return value;
  }

  /** Right of every other enabled output, top-aligned, so nothing overlaps. */
  inline std::string placement(const std::vector<output_t> &outputs, const std::string &connector) {
    int right = 0;
    for (const auto &output : outputs) {
      if (output.name == connector || !output.enabled) continue;
      right = std::max(right, output.x + output.logical_width);
    }
    return std::to_string(right) + ",0";
  }

  inline bool advertises(const output_t &output, const request_t &request) {
    return std::ranges::any_of(output.modes, [&](const auto &mode) {
      return mode.width == request.width && mode.height == request.height && mode.refresh_millihz == request.refresh_millihz;
    });
  }

  inline const output_t *find_output(const std::vector<output_t> &outputs, const std::string &connector) {
    for (const auto &output : outputs) {
      if (output.name == connector) return &output;
    }
    return nullptr;
  }

  /**
   * Unset every recorded override, newest first, then disconnect.
   * Every step is attempted even after a failure; returns false if any failed.
   */
  inline bool deactivate(const operations_t &operations, const active_t &active) {
    bool ok = true;
    for (auto it = active.overrides.rbegin(); it != active.overrides.rend(); ++it) {
      ok = operations.unset(it->config_name, it->key) && ok;
    }
    if (!active.connector.empty()) ok = operations.set_connected(active.connector, false) && ok;
    return ok;
  }

  inline constexpr int publication_polls = 40;
  inline constexpr int mode_grace_polls = 4;
  inline constexpr std::chrono::milliseconds publication_interval {50};

  namespace detail {
    inline bool same_resolution(const active_t &active, const request_t &request) {
      return active.width == request.width && active.height == request.height && active.refresh_millihz == request.refresh_millihz;
    }

    inline bool same_mode(const active_t &active, const request_t &request) {
      return same_resolution(active, request) && active.hdr == request.hdr;
    }

    /**
     * Wait until Umbriel lists @p active's connector offering @p request's mode.
     * Umbriel 1.1.0 reads a connector's mode list only when the output appears,
     * so if it is listed without the mode after a short grace, reconnect once;
     * the requested mode survives the reconnect.
     */
    inline bool publish(
      const operations_t &operations,
      const active_t &active,
      const request_t &request,
      std::optional<std::vector<output_t>> &outputs,
      const output_t *&published,
      std::string &error
    ) {
      const auto mode = mode_value(request.width, request.height, request.refresh_millihz);
      const auto listed = [&](int polls) {
        for (int poll = 0; poll < polls; ++poll) {
          if (poll) operations.sleep(publication_interval);
          outputs = operations.list_outputs();
          published = outputs ? find_output(*outputs, active.connector) : nullptr;
          if (published && !published->config_name.empty()) return true;
        }
        published = nullptr;
        return false;
      };
      const auto settle = [&] {
        if (!listed(publication_polls)) return false;
        for (int poll = 0; poll < mode_grace_polls && !advertises(*published, request); ++poll) {
          operations.sleep(publication_interval);
          if (!listed(1)) return false;
        }
        return true;
      };
      if (settle() && !advertises(*published, request)) {
        if (operations.note) operations.note(active.connector + " was published without " + mode + "; reconnecting it so Umbriel reads the new mode list");
        if (!operations.set_connected(active.connector, false) || !operations.set_connected(active.connector, true)) {
          error = "reconnecting " + active.connector + " failed";
          return false;
        }
        (void) settle();
      }
      if (!published) {
        error = "Umbriel did not publish " + active.connector;
        return false;
      }
      if (!advertises(*published, request)) {
        error = "Umbriel does not offer " + mode + " on " + active.connector;
        return false;
      }
      return true;
    }

    /** Record, then set; a set whose completion is unknown is still undone. */
    inline bool apply(const operations_t &operations, active_t &active, const std::string &config_name, const std::string &key, const std::string &value) {
      const override_t item {config_name, key};
      if (std::ranges::find(active.overrides, item) == active.overrides.end()) {
        active.overrides.push_back(item);
        if (operations.record) operations.record(active);
      }
      return operations.set(config_name, key, value);
    }

    inline bool use_mode(const operations_t &operations, active_t &active, const output_t &published, const request_t &request) {
      if (published.width == request.width && published.height == request.height && published.refresh_millihz == request.refresh_millihz) return true;
      return apply(operations, active, active.config_name, "mode", mode_value(request.width, request.height, request.refresh_millihz));
    }

    /**
     * Switch HDR to @p request's and wait until Umbriel reports it. Umbriel
     * enables HDR only after a successful test commit, so the request alone
     * proves nothing; the override stays recorded either way.
     */
    inline bool use_hdr(const operations_t &operations, active_t &active, const output_t &published, const request_t &request, std::string &error) {
      if (published.hdr_active != request.hdr) {
        if (!apply(operations, active, active.config_name, "hdr", request.hdr ? "on" : "off")) {
          error = "switching HDR " + std::string {request.hdr ? "on" : "off"} + " on " + active.connector + " failed";
          return false;
        }
        bool confirmed = false;
        for (int poll = 0; poll < publication_polls && !confirmed; ++poll) {
          if (poll) operations.sleep(publication_interval);
          const auto outputs = operations.list_outputs();
          const auto *output = outputs ? find_output(*outputs, active.connector) : nullptr;
          confirmed = output && output->hdr_active == request.hdr;
        }
        if (!confirmed) {
          error = "Umbriel did not switch HDR " + std::string {request.hdr ? "on" : "off"} + " on " + active.connector;
          return false;
        }
      }
      active.hdr = request.hdr;
      return true;
    }
  }  // namespace detail

  /**
   * Connect the first free connector of @p pool, admit the requested mode on
   * it, wait for Umbriel to publish it with that mode and arrange it. On
   * failure everything already done is undone and @p error says why.
   *
   * The vkms broker admits a mode only on a connector the caller has
   * connected, and changes the live connector's mode list.
   */
  inline std::optional<active_t> activate(
    const operations_t &operations,
    const std::vector<std::string> &pool,
    const request_t &request,
    std::string &error
  ) {
    active_t active;
    for (const auto &connector : pool) {
      if (operations.connector_free(connector)) {
        active.connector = connector;
        break;
      }
    }
    if (active.connector.empty()) {
      error = "no free virtual connector";
      return std::nullopt;
    }
    if (operations.record) operations.record(active);
    if (!operations.set_connected(active.connector, true)) {
      error = "connecting " + active.connector + " failed";
      return std::nullopt;
    }
    if (!operations.request_mode(active.connector, request.width, request.height, request.refresh_millihz)) {
      error = "the connector mode " + mode_value(request.width, request.height, request.refresh_millihz) + " was refused";
      (void) deactivate(operations, active);
      return std::nullopt;
    }

    std::optional<std::vector<output_t>> outputs;
    const output_t *published = nullptr;
    if (!detail::publish(operations, active, request, outputs, published, error)) {
      (void) deactivate(operations, active);
      return std::nullopt;
    }
    active.config_name = published->config_name;

    bool ok = detail::apply(operations, active, active.config_name, "position", placement(*outputs, active.connector));
    ok = ok && detail::use_mode(operations, active, *published, request);
    if (ok && !published->enabled) ok = detail::apply(operations, active, active.config_name, "enabled", "true");
    if (ok && request.exclusive) {
      for (const auto &output : *outputs) {
        if (output.name == active.connector || !output.enabled) continue;
        if (!(ok = detail::apply(operations, active, output.config_name, "enabled", "false"))) break;
      }
    }
    if (!ok) {
      error = "configuring " + active.connector + " in Umbriel failed";
      (void) deactivate(operations, active);
      return std::nullopt;
    }
    if (!detail::use_hdr(operations, active, *published, request, error)) {
      (void) deactivate(operations, active);
      return std::nullopt;
    }
    active.width = request.width;
    active.height = request.height;
    active.refresh_millihz = request.refresh_millihz;
    return active;
  }

  enum class remode_e {
    changed,  ///< The output now streams at the requested mode.
    kept,  ///< The mode was refused; the output is untouched at its old mode.
    failed,  ///< The output is in an unknown state and must be released.
  };

  /**
   * Move an active output to another mode for a resumed or new client: admit
   * the mode, make Umbriel read it (reconnecting) and select it, then switch
   * HDR. A change of HDR alone needs no reconnect. Placement and the exclusive
   * layout stay as they are; the overrides survive the reconnect.
   */
  inline remode_e remode(const operations_t &operations, active_t &active, const request_t &request, std::string &error) {
    if (detail::same_resolution(active, request)) {
      std::optional<std::vector<output_t>> outputs = operations.list_outputs();
      const auto *published = outputs ? find_output(*outputs, active.connector) : nullptr;
      if (!published) {
        error = "Umbriel did not list " + active.connector;
        return remode_e::failed;
      }
      return detail::use_hdr(operations, active, *published, request, error) ? remode_e::changed : remode_e::failed;
    }
    const auto mode = mode_value(request.width, request.height, request.refresh_millihz);
    if (!operations.request_mode(active.connector, request.width, request.height, request.refresh_millihz)) {
      error = "the connector mode " + mode + " was refused; keeping " + mode_value(active.width, active.height, active.refresh_millihz);
      return remode_e::kept;
    }
    std::optional<std::vector<output_t>> outputs;
    const output_t *published = nullptr;
    if (!detail::publish(operations, active, request, outputs, published, error)) return remode_e::failed;
    if (!detail::use_mode(operations, active, *published, request) ||
        (!published->enabled && !detail::apply(operations, active, active.config_name, "enabled", "true"))) {
      error = "configuring " + active.connector + " in Umbriel failed";
      return remode_e::failed;
    }
    if (!detail::use_hdr(operations, active, *published, request, error)) return remode_e::failed;
    active.width = request.width;
    active.height = request.height;
    active.refresh_millihz = request.refresh_millihz;
    return remode_e::changed;
  }

  struct journal_t {
    std::function<std::optional<active_t>()> load;
    std::function<void()> clear;
  };

  /**
   * The one stream output a host owns. Sessions that arrive while it is active
   * share it; release() and recover() undo it. Thread safe.
   */
  class stream_outputs_t {
  public:
    stream_outputs_t(operations_t operations, journal_t journal, std::function<std::vector<std::string>()> pool):
        operations_ {std::move(operations)},
        journal_ {std::move(journal)},
        pool_ {std::move(pool)} {}

    /** Undo what a host that stopped without releasing left behind. */
    void recover() {
      std::lock_guard lock {mutex_};
      if (active_) return;
      if (const auto stale = journal_.load()) {
        (void) deactivate(operations_, *stale);
      }
      journal_.clear();
    }

    /**
     * The stream output for a session, created at @p request's mode. An active
     * output is shared; it moves to the new mode only when @p allow_mode_change
     * (no other session streams it and display changes are allowed). Sharing
     * never mixes HDR and SDR: a session whose HDR differs is refused.
     */
    std::optional<std::string> acquire(const request_t &request, bool allow_mode_change, std::string &error) {
      std::lock_guard lock {mutex_};
      ++generation_;
      if (active_) {
        if (detail::same_mode(*active_, request)) return active_->connector;
        if (!allow_mode_change) {
          if (active_->hdr == request.hdr) return active_->connector;
          error = active_->connector + " is streaming in " + (active_->hdr ? "HDR" : "SDR") + " and cannot change for this session";
          return std::nullopt;
        }
        switch (remode(operations_, *active_, request, error)) {
          case remode_e::changed:
            return active_->connector;
          case remode_e::kept:
            if (operations_.note) operations_.note(error);
            error.clear();
            if (active_->hdr == request.hdr) return active_->connector;
            {
              // Keep the resolution but still follow the session's HDR.
              auto current = request;
              current.width = active_->width;
              current.height = active_->height;
              current.refresh_millihz = active_->refresh_millihz;
              if (remode(operations_, *active_, current, error) == remode_e::changed) return active_->connector;
            }
            (void) release_locked();
            return std::nullopt;
          case remode_e::failed:
            (void) release_locked();
            return std::nullopt;
        }
      }
      active_ = activate(operations_, pool_(), request, error);
      if (!active_) {
        journal_.clear();
        return std::nullopt;
      }
      return active_->connector;
    }

    std::optional<std::string> connector() const {
      std::lock_guard lock {mutex_};
      return active_ ? std::optional {active_->connector} : std::nullopt;
    }

    /** The active output's connector while Umbriel drives it in HDR. */
    std::optional<std::string> hdr_connector() const {
      std::lock_guard lock {mutex_};
      return active_ && active_->hdr ? std::optional {active_->connector} : std::nullopt;
    }

    std::uint64_t generation() const {
      std::lock_guard lock {mutex_};
      return generation_;
    }

    /** Make every pending release_if() a no-op. */
    void cancel_pending() {
      std::lock_guard lock {mutex_};
      ++generation_;
    }

    /** Release unless a session acquired or released since @p generation. */
    bool release_if(std::uint64_t generation) {
      std::lock_guard lock {mutex_};
      if (generation != generation_) return true;
      return release_locked();
    }

    bool release() {
      std::lock_guard lock {mutex_};
      return release_locked();
    }

  private:
    bool release_locked() {
      ++generation_;
      if (!active_) return true;
      const bool ok = deactivate(operations_, *active_);
      active_.reset();
      // A failed step is not retried: the overrides end with the compositor and
      // the connector is reclaimed by the next recover().
      if (ok) journal_.clear();
      return ok;
    }

    mutable std::mutex mutex_;
    operations_t operations_;
    journal_t journal_;
    std::function<std::vector<std::string>()> pool_;
    std::optional<active_t> active_;
    std::uint64_t generation_ {0};
  };

  /** The broker, connector pool and mode admission used by a real host. */
  operations_t system_operations();

  /** This host's stream output, journaled under the host's state directory. */
  stream_outputs_t &stream_outputs();
}  // namespace platf::linux_umbriel
