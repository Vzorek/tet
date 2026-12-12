#pragma once

#include "bricks/disnet/mesh_protocol.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bricks::tet {

/// The least TTL of a flooded frame or one toward the root: 1 would reach the neighbours only.
inline constexpr std::uint8_t min_flood_ttl = 2;

/// The TTL of every flooded frame while no session adapts it: the hops it travels. 3 keeps the reach it had when the TTL
/// counted repeats and this was 2: in a crowd, the third rebroadcast makes up for frames lost to collisions
/// (linking_schwi_tests' relinked params arrive within 3 s only so).
inline constexpr std::uint8_t fixed_flood_ttl = 3;

/// Frames heard on the air so far and their bytes, every copy counted (`disnet::mesh::RadioLink::heard`).
struct AirHeard {
    std::uint64_t frames = 0;
    std::uint64_t bytes = 0;
};

/// How `FloodTtl` adapts. It starts at 10, rises on failed deliveries in a quiet channel and drops now and then.
struct FloodTtlConfig {
    std::uint8_t start = 10;
    std::uint8_t min = 2;
    std::uint8_t max = 16; ///< At most `disnet::mesh::max_ttl`, 63.
    std::uint8_t step_up = 2;
    std::uint32_t misses = 3;        ///< Failed deliveries since the TTL last changed that raise it.
    std::uint64_t probe_ms = 60'000; ///< Time the TTL holds before it drops by one, to see whether less will do.
    /// The channel is busy while the messages heard in the last `load_window_ms` took this share of the air or more;
    /// failed deliveries then do not count.
    std::uint32_t busy_percent = 15;
    std::uint64_t load_window_ms = 4000;
};

/**
 * @brief The TTL a resident gives flooded frames and those toward the root: raised while deliveries keep failing in a
 * quiet channel, lowered now and then to try less.
 *
 * Adapts only while a session says so (`adapt`), as sessions report failed deliveries: a resident each uplink frame it
 * sends again because the last went unacknowledged, the root each uplink frame repeating an event it held, as its ack
 * was lost. Counting misses since the last change rather than in a row keeps a far resident's failures from being
 * hidden by near residents' successes at the root.
 *
 * A miss counts only while the channel is quiet (`heard`): in a busy one, frames are lost to collisions, and a longer
 * reach would only add to them. The load is the airtime of the frames this device's radio heard, every copy counted
 * (`Node::air`), at ESP-NOW's 1 Mb/s. See docs/radio.md.
 */
class FloodTtl {
  public:
    using Config = FloodTtlConfig;

    std::size_t _raised = 0;  ///< Times the TTL went up, for diagnostics and tests.
    std::size_t _lowered = 0; ///< Times it went down.
    std::size_t _held = 0;    ///< Misses not counted, as the channel was busy.

    explicit FloodTtl(Config config = {}) : m_config(bounded(config)), m_ttl(m_config.start) {}

    /// The TTL for the next flooded frame or one toward the root.
    std::uint8_t ttl() const {
        return m_adapting ? m_ttl : fixed_flood_ttl;
    }

    bool adapting() const {
        return m_adapting;
    }

    /// Takes effect at the next `adapt`.
    void configure(Config config) {
        m_config = bounded(config);
    }

    /// Starts adapting from `Config::start`, or stops and goes back to `fixed_flood_ttl`.
    void adapt(bool on) {
        m_adapting = on;
        m_ttl = m_config.start;
        m_misses = 0;
        m_changed_ms.reset();
    }

    /// A frame was not delivered: raises the TTL once enough have failed in a quiet channel since it last changed.
    void missed(std::uint64_t now) {
        if (!m_adapting)
            return;

        if (!quiet(now)) {
            ++_held;
            return;
        }

        if (++m_misses < m_config.misses)
            return;

        // At the top it holds, and the drop waits until the failures stop.
        change(static_cast<std::uint8_t>(std::min<unsigned>(m_ttl + m_config.step_up, m_config.max)), now);
        ++_raised;
    }

    /// Lowers the TTL by one once it has held for `Config::probe_ms`.
    void poll(std::uint64_t now) {
        if (!m_adapting)
            return;

        if (!m_changed_ms)
            m_changed_ms = now;

        if (now < *m_changed_ms + m_config.probe_ms)
            return;

        if (m_ttl > m_config.min)
            ++_lowered;

        change(static_cast<std::uint8_t>(std::max<unsigned>(m_ttl - 1u, m_config.min)), now);
    }

    /// A message of `bytes` was heard: it took the air for a while.
    void heard(std::uint64_t now, std::size_t bytes) {
        heard(now, 1, bytes);
    }

    /// `frames` messages of `bytes` together were heard.
    void heard(std::uint64_t now, std::uint64_t frames, std::uint64_t bytes) {
        roll(now);
        m_load_us[1] += frames * air_us(0) + bytes * 8;
    }

    /// Whether the messages heard lately took less than `Config::busy_percent` of the air.
    bool quiet(std::uint64_t now) {
        roll(now);
        const auto span_ms = m_config.load_window_ms / 2 + (now - m_bucket_ms);
        return (m_load_us[0] + m_load_us[1]) * 100 < std::uint64_t{m_config.busy_percent} * span_ms * 1000;
    }

    /// Microseconds a message of `bytes` takes on the air, about: ESP-NOW's preamble, then the Wi-Fi and mesh headers
    /// with the message at 1 Mb/s.
    static std::uint64_t air_us(std::size_t bytes) {
        return 192 + (bytes + 60) * 8;
    }

  private:
    /// Never below `min_flood_ttl` nor above what the mesh carries, whatever the configuration says.
    static Config bounded(Config config) {
        config.min = std::clamp(config.min, min_flood_ttl, disnet::mesh::max_ttl);
        config.max = std::clamp(config.max, config.min, disnet::mesh::max_ttl);
        config.start = std::clamp(config.start, config.min, config.max);
        config.load_window_ms = std::max<std::uint64_t>(config.load_window_ms, 2);
        return config;
    }

    Config m_config;
    bool m_adapting = false;
    std::uint8_t m_ttl;
    std::uint32_t m_misses = 0;
    std::optional<std::uint64_t> m_changed_ms; ///< Empty until the first poll after `adapt`.
    std::array<std::uint64_t, 2> m_load_us{};  ///< Airtime heard in the last half window and in this one.
    std::uint64_t m_bucket_ms = 0;             ///< When this half window began.

    /// Starts a new half window when this one is over.
    void roll(std::uint64_t now) {
        const auto half = m_config.load_window_ms / 2;

        if (now < m_bucket_ms + half)
            return;

        m_load_us = {now < m_bucket_ms + 2 * half ? m_load_us[1] : 0, 0};
        m_bucket_ms = now - (now - m_bucket_ms) % half;
    }

    void change(std::uint8_t ttl, std::uint64_t now) {
        m_ttl = ttl;
        m_misses = 0;
        m_changed_ms = now;
    }
};

} // namespace bricks::tet
