#pragma once

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/partial/late_entries.hpp"
#include "bricks/tet/partial/replay.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A full root's view of one device (docs/full-root.md): the state it shows,
 * which the root publishes.
 *
 * `admit` takes the device's records in its order, as `LocalPlay` journals them, and replays each as `LocalPlay::open`
 * does at boot (`Replay`). A full root's `RootViews` keeps one per device, and one per guest, which its hosts' `V`
 * records set (`set`).
 */
class DeviceView {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /// A test of a shared value that an event's condition made, and which event that was.
    struct Test {
        std::uint32_t made = 0;
        std::uint8_t event = 0;
        shared::Part part;
    };

    /// The view of device `owner` playing `game` in `session`, at the class's initial state.
    DeviceView(Game& game, std::uint32_t session, DeviceId owner, const bayou::SetupContext& setup = {},
               std::span<const bayou::SetupEntry> external = {})
        : DeviceView(game, session, owner, game.initial(setup, external)) {}

    /// The view of a device that starts at `start`: a guest, whose card the root first sees in a visit, after its
    /// setup row (which the root does not resolve for cards) gave its first values.
    DeviceView(Game& game, std::uint32_t session, DeviceId owner, const State& start)
        : m_game(game), m_session(session), m_owner(owner), m_replay(game, session, owner, m_ignored, m_values),
          m_played{.state = start}, m_checkpoint(m_played) {
        if (game.abi() != format_version)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    DeviceView(const DeviceView&) = delete;
    DeviceView& operator=(const DeviceView&) = delete;

    /**
     * Applies the device's next record.
     * @throws std::runtime_error If the record is malformed or no longer applies; the view is unchanged.
     */
    void admit(std::span<const std::uint8_t> record) {
        auto played = m_played;
        m_ignored.tests.clear();
        m_replay.apply(played, record);
        m_played = played;
    }

    /**
     * Rebuilds the view as its device did with timeline entries it heard late (docs/sessions.md#late-entries): from the
     * play after its last `U`, or its start, through `since`, the device's records after that, with what `record`, its
     * new `U`, names (`LateEntries::rebuild`). Then the `U` takes its number.
     * @throws std::runtime_error If they do not rebuild; the view is unchanged.
     */
    void rebuild(std::span<const std::span<const std::uint8_t>> since, std::span<const std::uint8_t> record) {
        const auto late = LateRecord::decode(record);

        if (!late)
            throw std::runtime_error("a malformed late record");

        const auto ran = LateEntries::classify(m_game, m_session, m_owner, m_values, m_checkpoint, since);
        auto played = LateEntries::rebuild(m_game, m_session, m_owner, m_values, m_checkpoint, since, ran, late->entries);

        if (played.sequence != m_played.sequence)
            throw std::runtime_error("a late record's rebuild lost records");

        // Its global values changed: news to publish.
        if (Replay::global_changed(m_game, m_played.state, played.state))
            played.covered = played.sequence;
        else
            played.covered = m_played.covered;

        ++played.sequence;
        m_ignored.tests.clear();
        m_played = played;
        m_checkpoint = played;
    }

    /// The device's records since its last `U`, or its start, that a rebuild needs: how many it admitted then.
    std::uint32_t checkpoint() const {
        return m_checkpointed;
    }

    /// Notes how many records of the device were admitted when its last `U` was.
    void checkpointed(std::uint32_t admitted) {
        m_checkpointed = admitted;
    }

    /// What the merge of the event in `record` would change of shared values, which does not depend on the device's state;
    /// nothing if it has none or that fails.
    std::optional<std::vector<shared::Part>> merge(std::span<const std::uint8_t> record) {
        m_ignored.shares.clear();

        try {
            m_replay.merge(m_played, record);
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }

        return std::move(m_ignored.shares);
    }

    /// Sets the view to `state`, as a guest's visit leaves its card.
    void set(const State& state) {
        m_played.state = state;
    }

    /// The device's state as it shows it.
    const State& actual() const {
        return m_played.state;
    }

    /// The tests of shared values that the record last admitted made.
    std::span<const Test> tests() const {
        return m_ignored.tests;
    }

    /// The number of the device's next record.
    std::uint32_t sequence() const {
        return m_played.sequence;
    }

    /// The number of the device's newest record that changed a global field.
    std::uint32_t covered() const {
        return m_played.covered;
    }

  private:
    /// A replayed rule's effects: its requests and the transaction it starts were made when it was live.
    struct Ignored final : bayou::Effects {
        std::uint32_t at = 0;
        std::uint8_t event = 0;
        std::vector<Test> tests;
        std::vector<shared::Part> shares;

        void made(std::uint32_t made, std::uint8_t code) override {
            at = made;
            event = code;
        }

        void test(const shared::Part& part) override {
            tests.push_back({at, event, part});
        }

        void share(const shared::Part& part) override {
            shares.push_back(part);
        }

        void request(std::uint32_t, std::span<const std::uint8_t>) override {}

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    };

    Game& m_game;
    std::uint32_t m_session;
    DeviceId m_owner;
    Ignored m_ignored{};
    std::array<std::uint8_t, Game::max_record_bytes> m_values{};
    Replay m_replay;
    Replay::Played m_played;
    Replay::Played m_checkpoint;     ///< The play after the device's last `U`, or its start.
    std::uint32_t m_checkpointed = 0; ///< Records of the device admitted by then.
};

} // namespace bricks::tet::partial
