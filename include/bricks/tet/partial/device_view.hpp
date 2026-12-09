#pragma once

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/partial/replay.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>

namespace bricks::tet::partial {

/**
 * @brief A full root's two views of one device (tet/docs/commitment-engine.md#the-two-views): what it actually shows,
 * and what it should show by the root's commit order.
 *
 * `admit` takes the device's records in its order, as `LocalPlay` journals them. The **actual** view replays each as
 * `LocalPlay::open` replays it at boot (`Replay`): the device's state, which the root publishes. The **should** view
 * judges each rule a record ran again, on its own state, with `observe.global` and environment counters answered by
 * the committed values (`committed`): a rule whose guard no longer holds there is left out of it, and its writes clamp
 * (`Replay::Judging`); an event made in a pause the device had not heard is left out too. Neighborhood reads, other
 * LVar thresholds and a transaction's legs stay the record's facts. The should view only advises:
 * nothing is adopted or dropped from it. A full root's `RootViews` keeps one per device, and one per guest, which its
 * hosts' `V` records set (`set`).
 */
class DeviceView {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /// The views of device `owner` playing `game` in `run`, both at the class's initial state; `committed` answers
    /// `observe.global`, environment values and when the run ran in the should view.
    DeviceView(Game& game, std::uint32_t run, DeviceId owner, const Replay::Committed& committed,
               const bayou::SetupContext& setup = {}, std::span<const bayou::SetupEntry> external = {})
        : DeviceView(game, run, owner, committed, game.initial(setup, external)) {}

    /// The views of a device that starts at `start`: a guest, whose card the root first sees in a visit, after its
    /// setup row (which the root does not resolve for cards) gave its first values.
    DeviceView(Game& game, std::uint32_t run, DeviceId owner, const Replay::Committed& committed, const State& start)
        : m_replay(game, run, owner, m_ignored, m_values), m_judge(game, run, owner, m_ignored, m_values, &committed),
          m_actual{.state = start}, m_should(m_actual) {
        if (game.abi() != 2)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    DeviceView(const DeviceView&) = delete;
    DeviceView& operator=(const DeviceView&) = delete;

    /**
     * Applies the device's next record to both views.
     * @throws std::runtime_error If the record is malformed or no longer applies; the views are unchanged.
     */
    void admit(std::span<const std::uint8_t> record) {
        auto actual = m_actual;
        auto should = m_should;
        m_replay.apply(actual, record);
        m_judge.apply(should, record);
        m_actual = actual;
        m_should = should;
    }

    /// Sets both views to `state`, as a guest's visit leaves its card.
    void set(const State& state) {
        m_actual.state = m_should.state = state;
    }

    /// The device's state as it shows it.
    const State& actual() const {
        return m_actual.state;
    }

    /// The device's state as the root's commit order says it should be.
    const State& should() const {
        return m_should.state;
    }

    /// The number of the device's next record.
    std::uint32_t sequence() const {
        return m_actual.sequence;
    }

    /// The number of the device's newest record that changed a global field.
    std::uint32_t covered() const {
        return m_actual.covered;
    }

  private:
    /// A replayed rule's effects: its requests and the transaction it starts were made when it was live.
    struct Ignored final : bayou::Effects {
        void request(std::uint32_t, std::span<const std::uint8_t>) override {}

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    };

    Ignored m_ignored{};
    std::array<std::uint8_t, Game::max_record_bytes> m_values{};
    Replay m_replay;
    Replay m_judge;
    Replay::Played m_actual;
    Replay::Played m_should;
};

} // namespace bricks::tet::partial
