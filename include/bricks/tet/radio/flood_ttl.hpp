#pragma once

#include <algorithm>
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

/// How `FloodTtl` adapts. It starts at 10, rises on failed deliveries and drops now and then.
struct FloodTtlConfig {
    std::uint8_t start = 10;
    std::uint8_t min = 2;
    std::uint8_t max = 16;
    std::uint8_t step_up = 2;
    std::uint32_t misses = 3;        ///< Failed deliveries since the TTL last changed that raise it.
    std::uint64_t probe_ms = 60'000; ///< Time the TTL holds before it drops by one, to see whether less will do.
};

/**
 * @brief The TTL a resident gives flooded frames and those toward the root: raised while deliveries keep failing,
 * lowered now and then to try less.
 *
 * Adapts only while a session says so (`adapt`), as runs report failed deliveries: a resident each uplink frame it sends
 * again because the last went unacknowledged, the root each uplink frame repeating an event it held, as its ack was
 * lost. Counting misses since the last change rather than in a row keeps a far resident's failures from being hidden by
 * near residents' successes at the root. See docs/radio.md.
 */
class FloodTtl {
  public:
    using Config = FloodTtlConfig;

    std::size_t _raised = 0;  ///< Times the TTL went up, for diagnostics and tests.
    std::size_t _lowered = 0; ///< Times it went down.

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

    /// A frame was not delivered: raises the TTL once enough have failed since it last changed.
    void missed(std::uint64_t now) {
        if (!m_adapting || ++m_misses < m_config.misses)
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

  private:
    /// Never below `min_flood_ttl`, whatever the configuration says.
    static Config bounded(Config config) {
        config.min = std::max(config.min, min_flood_ttl);
        config.max = std::max(config.max, config.min);
        config.start = std::clamp(config.start, config.min, config.max);
        return config;
    }

    Config m_config;
    bool m_adapting = false;
    std::uint8_t m_ttl;
    std::uint32_t m_misses = 0;
    std::optional<std::uint64_t> m_changed_ms; ///< Empty until the first poll after `adapt`.

    void change(std::uint8_t ttl, std::uint64_t now) {
        m_ttl = ttl;
        m_misses = 0;
        m_changed_ms = now;
    }
};

} // namespace bricks::tet
