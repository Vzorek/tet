#pragma once

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/guests/host.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/shared/held.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief What a device's own class makes and reads of its neighborhood and hardware, under either kind of root: its
 * neighbor bindings, `onEnter` and `onLeave`, ticks and physical state.
 *
 * It answers a rule's reads as the device makes an event (`Live`), from the carrier's neighbor table, the guest it holds
 * and the device adapter's poll function, finds the neighbors that entered or left a binding (`meet`) and the ticks whose period came
 * (`due`). It makes no event itself: under a partial root `LocalPlay` journals them, under a full root `FullRun`
 * submits them to the device's own history. A binding keeps the neighbor it bound last while that one is among the
 * nearest; the poll function runs only when the hardware's version changed since the last poll. Replay never uses it.
 * See docs/full-root.md.
 */
class Interactions {
  public:
    using Game = bayou::SessionGame;

    /**
     * A neighbor `owner` entered or left a binding: `codes` are the arms of the binding's `onEnter` or `onLeave`, in
     * order. The first whose guard holds runs, and no other.
     */
    struct Change {
        std::vector<std::uint32_t> codes{};
        DeviceId owner = 0;
    };

    /**
     * The game time at device clock `local_ms`, a moment already past: when a neighbor was last heard
     * (`Device::game_time_at`). Without it, that is the event's game time less how long ago it was heard, which counts
     * a pause in between as play.
     */
    std::function<std::uint32_t(std::uint64_t local_ms)> game_time;

    /// The hardware the poll function reads, and whose version says when to poll again; null without one, when an
    /// event that reads physical state is refused.
    const Sensors* sensors = nullptr;

    /// The singleton's global values this device heard published, for `observe.global` (a game with a full root); null
    /// where none are, when a read records the field's minimum.
    const bayou::Reads* published = nullptr;

    /// The shared values this device shows; null in a game without any.
    const shared::Held* shared_values = nullptr;

    /// This device as a host, whose guest is a neighbor at touch; null where it hosts none.
    const bayou::Host* guests = nullptr;

    std::size_t _polls = 0; ///< Calls of the poll function, for tests.

    /**
     * @brief What a device answers while it makes an event: what it has heard and what its hardware reports.
     *
     * Global values (`observe.global`, games with a full root) come from `others`, if given, else from `published`.
     */
    class Live final : public bayou::Reads {
      public:
        bayou::DeviceTime time;
        /// A tick binds only a neighbor whose encounter this device runs: of its own class, one with a higher id.
        bool ticking = false;

        Live(Interactions& interactions, bayou::DeviceTime device_time, const bayou::Reads* others = nullptr)
            : time(device_time), m_interactions(interactions), m_others(others ? others : interactions.published) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            const auto& table = m_interactions.m_carrier.lvars();
            const auto index = table.slot_of(code, slot);
            return index ? table.value(*index) : 0;
        }

        std::uint32_t neighborhood(bayou::Observation aggregate, std::uint32_t code,
                                   const bayou::NeighborQuery& among) const override {
            if (const auto* held = guest(among))
                return aggregate == bayou::Observation::NeighborhoodCount
                           ? 1
                           : static_cast<std::uint32_t>(held->value(code, 0));

            return m_interactions.m_carrier.neighborhood().aggregate(
                aggregate, code,
                [&](const Neighborhood::Neighbor& neighbor) { return m_interactions.matches(neighbor, among, time.now); });
        }

        DeviceId neighbor(const bayou::NeighborQuery& query) const override {
            if (const auto* held = guest(query))
                return held->card;

            const auto& table = m_interactions.m_carrier.neighborhood();
            auto& bound = m_interactions.m_bound.at(query.binding);
            const auto matches = [&](const Neighborhood::Neighbor& neighbor) {
                return passes(query, [&](std::uint32_t code) { return table.value(neighbor, code); }) && (!ticking || m_interactions.owns(neighbor));
            };
            const auto* found =
                table.nearest(query.class_index, static_cast<Distance>(query.range), matches, bound, time.now);

            bound = found ? DeviceId{found->owner} : 0;
            return bound;
        }

        std::uint64_t neighbor_value(DeviceId owner, std::uint32_t code, std::uint32_t absent) const override {
            if (const auto* held = guest(); held && held->card == owner)
                return held->value(code, absent);

            const auto& table = m_interactions.m_carrier.neighborhood();
            const auto* neighbor = table.find(owner);
            return neighbor ? table.value(*neighbor, code).value_or(absent) : absent;
        }

        std::optional<std::uint32_t> heard(DeviceId owner) const override {
            if (const auto* held = guest(); held && held->card == owner)
                return time.game;

            const auto* neighbor = m_interactions.m_carrier.neighborhood().find(owner);

            if (!neighbor)
                return std::nullopt;

            return game_time(neighbor->heard_ms);
        }

        std::optional<std::uint32_t> heard(bayou::Observation kind, std::uint32_t code,
                                           const bayou::NeighborQuery& among) const override {
            if (kind == bayou::Observation::Global)
                return m_others ? m_others->heard(kind, code, among) : std::nullopt;

            if (guest(among))
                return time.game;

            const auto oldest = m_interactions.m_carrier.neighborhood().oldest(
                [&](const Neighborhood::Neighbor& neighbor) { return m_interactions.matches(neighbor, among, time.now); });

            if (!oldest)
                return std::nullopt;

            return game_time(*oldest);
        }

        std::optional<std::uint64_t> global(std::uint32_t code) const override {
            return m_others ? m_others->global(code) : std::nullopt;
        }

        std::optional<std::int32_t> shared(std::uint32_t slot) const override {
            const auto* held = m_interactions.shared_values;
            return held ? std::optional(held->shown(static_cast<std::uint8_t>(slot))) : std::nullopt;
        }

        std::uint32_t physical(std::uint32_t index) const override {
            return m_interactions.polled(index, time.now);
        }

      private:
        Interactions& m_interactions;
        const bayou::Reads* m_others;

        /// The guest this device holds, if any.
        const bayou::Host::Neighbor* guest() const {
            return m_interactions.guests ? m_interactions.guests->neighbor() : nullptr;
        }

        /// The guest this device holds, if `query` covers it.
        const bayou::Host::Neighbor* guest(const bayou::NeighborQuery& query) const {
            const auto* held = guest();
            return held && held->class_index == query.class_index &&
                           passes(query, [&](std::uint32_t code) { return std::optional(held->value(code, 0)); })
                       ? held
                       : nullptr;
        }

        /// Device clock `local_ms`, not after now, in game time.
        std::uint32_t game_time(std::uint64_t local_ms) const {
            if (m_interactions.game_time)
                return std::min(m_interactions.game_time(local_ms), time.game);

            return time.game - static_cast<std::uint32_t>(
                                   std::min<std::uint64_t>(time.now - std::min(local_ms, time.now), time.game));
        }
    };

    Interactions(Game& game, const StateCarrier& carrier)
        : m_game(game), m_carrier(carrier), m_triggers(game.triggers()), m_members(m_triggers.size()),
          m_ticks(game.ticks()), m_next(m_ticks.size()) {}

    Interactions(const Interactions&) = delete;
    Interactions& operator=(const Interactions&) = delete;

    /// Forgets what a run knew: the neighbors in each binding, the neighbors bound last, the ticks' periods and the
    /// last poll.
    void reset() {
        m_bound.fill(0);
        m_polled.reset();
        std::fill(m_next.begin(), m_next.end(), 0);

        for (auto& members : m_members)
            members.clear();
    }

    /**
     * The neighbors that entered or left a binding of an `onEnter` or `onLeave` event since the last call, in the order
     * found: a neighbor is in a binding while it is present, at most the binding's range away and its advertised values
     * pass the binding's `where`; a neighbor of this device's own class only if its id is higher (`owns`). Each change
     * is reported once, with every rule of its binding. Call it only while the run is active: a change during a
     * pause is found at the first call after it, so a neighbor still there is entered then and nothing fires late.
     * `resumed` says the run was paused since the last call: a neighbor in a binding that left and came back meanwhile
     * is then the same visit, not a leave and an enter.
     */
    std::vector<Change> meet(std::uint64_t now, bool resumed) {
        const auto& table = m_carrier.neighborhood();
        std::vector<Change> out;

        for (std::size_t t = 0; t < m_triggers.size(); ++t) {
            const auto& trigger = m_triggers[t];
            auto& members = m_members[t];
            std::vector<DeviceId> left;

            // Leaving: no longer in the binding, or entered again since (the table dropped it, or it left unnoticed).
            std::erase_if(members, [&](Member& member) {
                const auto* neighbor = table.find(member.owner);
                const auto in = neighbor && matches(*neighbor, trigger.query, now);

                if (in && (neighbor->visit == member.visit || resumed)) {
                    member.visit = neighbor->visit;
                    return false;
                }

                left.push_back(member.owner);
                return true;
            });

            for (const auto owner : left) {
                if (trigger.kind == Game::Encounter::Leave)
                    add(out, t, owner);
            }

            for (const auto& neighbor : table.neighbors()) {
                const auto known = std::any_of(members.begin(), members.end(),
                                               [&](const Member& member) { return member.owner == neighbor.owner; });

                if (known || !matches(neighbor, trigger.query, now) || !owns(neighbor))
                    continue;

                members.push_back({.owner = neighbor.owner, .visit = neighbor.visit});

                if (trigger.kind == Game::Encounter::Enter)
                    add(out, t, neighbor.owner);
            }
        }

        return out;
    }

    /**
     * The ticks whose period has come by `game_time`, as (the period's game time, index in `ticks()`), in order of
     * those times and then of index. A tick that missed several periods (the device was busy) is due once, at the
     * latest; the first period after a boot or a new run is the first after the game time then, so periods that passed
     * while the device was off are not made up.
     */
    std::vector<std::pair<std::uint64_t, std::size_t>> due(std::uint32_t game_time) {
        std::vector<std::pair<std::uint64_t, std::size_t>> out;

        for (std::size_t i = 0; i < m_ticks.size(); ++i) {
            const auto period = std::uint64_t{m_ticks[i].period};
            const auto at = game_time / period * period;

            // At the first, and when game time went back, as after a pause learned late.
            if (m_next[i] == 0 || m_next[i] > at + period)
                m_next[i] = at + period;

            if (m_next[i] > game_time)
                continue;

            out.emplace_back(at, i);
            m_next[i] = at + period;
        }

        std::sort(out.begin(), out.end());
        return out;
    }

    /// The class's ticks, in code order.
    const std::vector<Game::Tick>& ticks() const {
        return m_ticks;
    }

    /// The game time of tick `code`'s next period, or 0 before the first `due` call or for no tick.
    std::uint64_t next_tick(std::uint32_t code) const {
        for (std::size_t i = 0; i < m_ticks.size(); ++i) {
            if (m_ticks[i].code == code)
                return m_next[i];
        }

        return 0;
    }

  private:
    /// Whether triggers `a` and `b` are rules of one binding: the same kind, class, range and `where`.
    bool same_binding(std::size_t a, std::size_t b) const {
        const auto& x = m_triggers[a];
        const auto& y = m_triggers[b];
        const auto same = [](const bayou::NeighborCondition& c, const bayou::NeighborCondition& d) {
            return c.code == d.code && c.min == d.min && c.max == d.max;
        };

        return x.kind == y.kind && x.query.class_index == y.query.class_index && x.query.range == y.query.range &&
               std::ranges::equal(x.query.where, y.query.where, same);
    }

    /// Adds trigger `t`'s rule for `owner` to `out`: to the change of an earlier rule of its binding, if any.
    void add(std::vector<Change>& out, std::size_t t, DeviceId owner) const {
        const auto code = m_triggers[t].code;

        for (auto& change : out) {
            const auto first = static_cast<std::size_t>(std::ranges::find(m_triggers, change.codes.front(),
                                                                           &Game::Trigger::code) -
                                                        m_triggers.begin());

            if (change.owner == owner && same_binding(first, t)) {
                change.codes.push_back(code);
                return;
            }
        }

        out.push_back({.codes = {code}, .owner = owner});
    }

    /// A neighbor in an `onEnter` or `onLeave` binding, and which time it entered.
    struct Member {
        DeviceId owner = 0;
        std::uint16_t visit = 0;
    };

    Game& m_game;
    const StateCarrier& m_carrier;
    std::vector<Game::Trigger> m_triggers;      ///< The class's `onEnter` and `onLeave` events.
    std::vector<std::vector<Member>> m_members; ///< By trigger: the neighbors in its binding.
    std::array<DeviceId, bayou::device_limits::captures> m_bound{}; ///< By binding: the neighbor it bound last.
    std::vector<Game::Tick> m_ticks;
    std::vector<std::uint64_t> m_next; ///< By tick: its next period's game time, 0 until known.
    std::array<std::uint32_t, bayou::device_limits::fields> m_physical{}; ///< The physical values last polled.
    std::optional<std::uint32_t> m_polled; ///< The hardware's version at the last poll, if any.

    /// Physical field `index` for an event made at `now`: polled first unless the hardware's version is the one of the
    /// last poll. @throws std::runtime_error If there is no hardware or the poll function fails.
    std::uint32_t polled(std::uint32_t index, std::uint64_t now) {
        if (!sensors)
            throw std::runtime_error("no hardware to poll");

        const auto version = sensors->version();

        if (m_polled != version) {
            m_polled.reset();
            m_game.poll(now, *sensors, m_physical);
            m_polled = version;
            ++_polls;
        }

        return m_physical.at(index);
    }

    /// Whether a neighbor with `value_of` each field code passes the `where` tests of `query`.
    template <class Value> static bool passes(const bayou::NeighborQuery& query, Value&& value_of) {
        return std::all_of(query.where.begin(), query.where.end(), [&](const bayou::NeighborCondition& test) {
            const std::optional<std::uint64_t> value = value_of(test.code);
            return value && *value >= test.min && *value <= test.max;
        });
    }

    /// Whether this device runs the encounter with `neighbor`: of two devices of one class only the one with the lower
    /// id does.
    bool owns(const Neighborhood::Neighbor& neighbor) const {
        return neighbor.class_index + 1u != m_game.class_id() || m_carrier.owner() < neighbor.owner;
    }

    /// Whether `neighbor` is in the binding `query` at `now`: of its class, present, close enough and passing `where`.
    bool matches(const Neighborhood::Neighbor& neighbor, const bayou::NeighborQuery& query, std::uint64_t now) const {
        const auto& table = m_carrier.neighborhood();

        return neighbor.class_index == query.class_index && neighbor.distance <= static_cast<Distance>(query.range) &&
               table.present(neighbor, now) &&
               passes(query, [&](std::uint32_t code) { return table.value(neighbor, code); });
    }
};

} // namespace bricks::tet::partial
