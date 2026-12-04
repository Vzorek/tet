#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/lvar_table.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/trickle.hpp"

#include <functional>
#include <optional>
#include <span>

namespace bricks::tet::partial {

/**
 * @brief Carries the neighborhood values and LVars of a game with a partial root between neighbours on one frame type,
 * `0xc0`.
 *
 * Every frame holds this resident's beacon (its own neighborhood values) and the LVar digest, then LVar entries: news
 * first, each passed on once, then, while a neighbour's digest differs, the table in rotation. A frame goes out when
 * the beacon changed or 5 s passed, when there is news, or on the Trickle timer (1 s to 32 s, redundancy 2) that equal
 * digests keep quiet. It is an `Airtime` source and sends nearby only. See
 * tet/docs/partial-root-games.md#the-state-carrier-neighborhood-and-lvars-on-one-frame.
 */
class StateCarrier final : public Airtime::Source {
  public:
    static constexpr std::uint64_t beacon_ms = 5000;

    static constexpr Trickle::Config timing{
        .min_interval_ms = 1000,
        .max_interval_ms = 32'000,
        .lonely_interval_ms = 32'000, // The beacon already says hello every 5 s.
        .lonely_after_ms = 60'000,
        .redundancy = 2,
    };

    /**
     * @brief What the setup says about other residents.
     */
    class Directory {
      public:
        virtual ~Directory() = default;

        /// The owner whose resident has this MAC, if it plays in the run.
        virtual std::optional<std::uint32_t> owner(std::uint64_t mac) const = 0;

        /// The field code of state word `index` of `owner`'s class, if it is a neighborhood field.
        virtual std::optional<std::uint32_t> neighborhood_code(std::uint32_t owner, std::uint8_t index) const = 0;

        /// The declared minimum of neighborhood field `code`: what its max reads with nobody in reach.
        virtual std::uint32_t neighborhood_min(std::uint32_t) const {
            return 0;
        }
    };

    StateCarrier(std::function<std::uint64_t()> random, const Directory& directory,
                 std::span<const LvarTable::Slot> slots)
        : m_trickle(std::move(random), timing), m_directory(directory), m_lvars(slots) {}

    /// Starts carrying for this resident as `owner` in `run`, with nothing known.
    void open(std::uint32_t run, std::uint32_t owner) {
        close();
        m_run = run;
        m_owner = owner;
        m_open = true;
    }

    void close() {
        m_open = false;
        m_lvars.clear();
        m_neighborhood.clear();
        m_beacon = {};
        m_beacon_count = 0;
        m_sequence = 0;
        m_changed = true;
        m_last_beacon_ms.reset();
        m_rotating = false;
        m_next = 0;
    }

    /// This resident's own neighborhood values, as of its local sequence `sequence`.
    void beacon(std::uint32_t sequence, std::span<const StateFrame::Value> values) {
        const auto count = std::min(values.size(), StateFrame::max_values);
        const auto same =
            count == m_beacon_count && std::equal(values.begin(), values.begin() + count, m_beacon.begin());

        if (!same) {
            std::copy(values.begin(), values.begin() + count, m_beacon.begin());
            m_beacon_count = count;
            m_changed = true;
        }

        m_sequence = sequence;
    }

    /// Joins this resident's own LVar component, as its state holds it.
    LvarTable::Join contribute(StateFrame::Component component) {
        return m_lvars.join(component);
    }

    /// Takes a frame heard from `mac`; false if it is not a `0xc0` frame.
    bool receive(std::uint64_t mac, std::span<const std::uint8_t> bytes, std::uint64_t now) {
        if (bytes.empty() || bytes[0] != StateFrame::tag)
            return false;

        const auto frame = StateFrame::read(bytes);

        if (!m_open || !frame || frame->run != m_run || frame->owner == m_owner)
            return true;

        // Only the owner's own resident speaks for its neighborhood values; LVar entries may come from anyone.
        if (m_directory.owner(mac) == frame->owner)
            hear(*frame, now);

        for (const auto& entry : frame->entries())
            m_lvars.join(entry);

        if (frame->digest == m_lvars.digest()) {
            m_trickle.consistent(now);
            m_rotating = false;
        } else {
            m_trickle.inconsistent(now);
            m_rotating = true;
        }

        return true;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (!m_open)
            return std::nullopt;

        const auto periodic = !m_last_beacon_ms || now >= *m_last_beacon_ms + beacon_ms;
        const auto trickle = m_trickle.due(now);

        if (!m_changed && !periodic && !m_lvars.has_news() && !trickle)
            return std::nullopt;

        StateFrame frame{.run = m_run, .owner = m_owner, .sequence = m_sequence, .digest = m_lvars.digest()};

        for (std::size_t i = 0; i < m_beacon_count; ++i)
            frame.add(m_beacon[i]);

        auto size = frame.bytes();
        const auto room = [&](const LvarTable::Entry& entry) {
            return frame.component_count < StateFrame::max_components &&
                   size + StateFrame::bytes(entry) <= std::min(output.size(), frame_bytes);
        };

        // News that does not fit stays news for the next frame.
        while (const auto entry = m_lvars.news()) {
            if (!room(*entry))
                break;

            frame.add(*entry);
            size += StateFrame::bytes(*entry);
            m_lvars.passed_on(*entry);
        }

        for (std::size_t i = 0; m_rotating && i < m_lvars.size(); ++i) {
            const auto entry = m_lvars.entry(m_next % m_lvars.size());

            if (!room(entry))
                break;

            frame.add(entry);
            size += StateFrame::bytes(entry);
            m_next = (m_next + 1) % m_lvars.size();
        }

        const auto written = frame.write(output);

        if (!written)
            return std::nullopt;

        m_changed = false;
        m_last_beacon_ms = now;
        return Airtime::Frame{.bytes = *written, .nearby = true};
    }

    const LvarTable& lvars() const {
        return m_lvars;
    }

    const Neighborhood& neighborhood() const {
        return m_neighborhood;
    }

    /// The max or sum of neighborhood field `code` over the owners in reach at `now`; see `Neighborhood::aggregate`.
    std::uint32_t aggregate(bayou::Observation kind, std::uint32_t code, std::uint64_t now) const {
        return m_neighborhood.aggregate(kind, code, now, m_directory.neighborhood_min(code));
    }

    /// Whether a neighbour's digest differed and this resident is sending its table in rotation.
    bool rotating() const {
        return m_rotating;
    }

  private:
    Trickle m_trickle;
    const Directory& m_directory;
    LvarTable m_lvars;
    Neighborhood m_neighborhood;
    bool m_open = false;
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    std::array<StateFrame::Value, StateFrame::max_values> m_beacon{};
    std::size_t m_beacon_count = 0;
    std::uint32_t m_sequence = 0;
    bool m_changed = true;
    std::optional<std::uint64_t> m_last_beacon_ms;
    bool m_rotating = false;
    std::size_t m_next = 0; ///< Entry the next rotation starts with.

    void hear(const StateFrame& frame, std::uint64_t now) {
        std::array<Neighborhood::Value, StateFrame::max_values> values{};
        std::size_t count = 0;

        for (const auto& value : frame.beacon()) {
            const auto code = m_directory.neighborhood_code(frame.owner, value.index);

            if (!code)
                return;

            values[count++] = {.code = *code, .value = value.value};
        }

        m_neighborhood.hear(frame.owner, frame.sequence, std::span(values).first(count), now);
    }
};

} // namespace bricks::tet::partial
