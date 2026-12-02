#pragma once

#include <cstdint>
#include <functional>
#include <optional>

namespace bricks::tet {

/// Timing of a `Trickle` timer; the defaults are those of run control.
struct TrickleConfig {
    std::uint32_t min_interval_ms = 100;
    std::uint32_t max_interval_ms = 2000;
    std::uint32_t lonely_interval_ms = 250;
    std::uint32_t lonely_after_ms = 5000; ///< Longer than agreeing neighbours are silent.
    std::uint32_t redundancy = 2;
};

/**
 * @brief Trickle timer (RFC 6206) for passing state on to neighbours.
 *
 * Each interval sends once at a random time in its second half, unless `redundancy` neighbours already said the
 * same. Intervals double while neighbours agree; a difference starts over at the shortest. A device that has heard
 * nobody for a while says hello often, so whoever comes by is noticed at once. Run control uses the defaults; device
 * gossip uses longer intervals (see tet/docs/relays.md).
 */
class Trickle {
  public:
    using Config = TrickleConfig;

    explicit Trickle(std::function<std::uint64_t()> random, Config config = {})
        : m_random(std::move(random)), m_config(config), m_interval_ms(config.min_interval_ms) {}

    /// Something new to tell: the next interval is the shortest, and it is sent in it.
    void reset(std::uint64_t now) {
        if (m_interval_ms > m_config.min_interval_ms || !m_send_ms)
            restart(now, m_config.min_interval_ms);
    }

    /// A neighbour said the same.
    void consistent(std::uint64_t now) {
        heard(now);
        ++m_consistent;
    }

    /// A neighbour lacks what this device has.
    void inconsistent(std::uint64_t now) {
        heard(now);

        if (m_interval_ms > m_config.min_interval_ms)
            restart(now, m_config.min_interval_ms);
    }

    void heard(std::uint64_t now) {
        m_heard_ms = now;
    }

    /// Whether to send now. Advances the intervals. `always` sends in every interval, agreeing or not.
    bool due(std::uint64_t now, bool always = false) {
        const auto out = turn(now);
        return out && (always || *out);
    }

    /// Empty unless this interval's turn to send is now; then whether fewer than `redundancy` neighbours said the same.
    /// Advances the intervals.
    std::optional<bool> turn(std::uint64_t now) {
        if (!m_end_ms)
            restart(now, m_config.min_interval_ms);

        std::optional<bool> out;

        if (m_send_ms && now >= *m_send_ms) {
            m_send_ms.reset();
            out = m_consistent < m_config.redundancy;
        }

        if (now >= *m_end_ms) {
            const std::uint64_t longest = lonely(now) ? m_config.lonely_interval_ms : m_config.max_interval_ms;
            restart(now, std::min(2 * m_interval_ms, longest));
        }

        return out;
    }

  private:
    std::function<std::uint64_t()> m_random;
    Config m_config;
    std::uint64_t m_interval_ms;
    std::optional<std::uint64_t> m_end_ms;  ///< Empty until the first poll.
    std::optional<std::uint64_t> m_send_ms; ///< Empty once this interval's turn has passed.
    unsigned m_consistent = 0;
    std::optional<std::uint64_t> m_heard_ms;

    bool lonely(std::uint64_t now) const {
        return !m_heard_ms || now > *m_heard_ms + m_config.lonely_after_ms;
    }

    void restart(std::uint64_t now, std::uint64_t interval_ms) {
        m_interval_ms = interval_ms;
        m_end_ms = now + interval_ms;
        m_send_ms = now + interval_ms / 2 + m_random() % (interval_ms / 2);
        m_consistent = 0;
    }
};

} // namespace bricks::tet
