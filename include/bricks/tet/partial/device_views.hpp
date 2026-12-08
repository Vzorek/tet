#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/partial/replay.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A full root's two views of one device in the default mode: what the device actually shows, and what it should
 * show by the root's commit (tet/docs/neighborhood-interactions.md#the-root-ordering-commit-and-the-two-views).
 *
 * `admit` takes the device's records in its order, as `LocalPlay` journals them. The **actual** view replays each as
 * `LocalPlay::open` replays it at boot (`Replay`). The **should** view keeps the device's global fields as committed
 * and judges each rule a record ran (an event, each firing of a `C`, a reaction, a responder's rule, an initiator's
 * `onSettled` or `onFailed`) under the record's number: `JsGame::execute` with `Writes::Split` on the actual view
 * before it with the should view's global values, `observe.global` answered by the committed singleton (`committed`).
 * Its verdict is applied (the should view takes its global writes), dropped (its guard fails or a write breaks a bound
 * there; an event's merge action then runs, global writes only) or skipped (an event of a pausable game made during a
 * pause the device did not hear, by the session clock its record holds; a `C`'s firings each at `first + i·period`).
 * A transaction's legs and a `G` change only the actual view. A pause correction's `X` sets its values in both views,
 * and has no verdict. A full root's `RootViews` keeps one per device, and one per guest, which its hosts' `V` records
 * set (`set`).
 */
class DeviceViews {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    enum class Verdict : std::uint8_t { Applied, Dropped, Skipped };

    /// One judged rule: its record's number (each firing of a `C` its own) and its verdict.
    struct Judged {
        std::uint32_t number = 0;
        Verdict verdict = Verdict::Applied;

        bool operator==(const Judged&) const = default;
    };

    /// A pause the device did not hear, on the session clock: an event made at `from` or later and before `to` is
    /// skipped.
    struct Pause {
        std::uint32_t from = 0;
        std::uint32_t to = 0;
    };

    /// The views of device `owner` playing `game` in `run`, both at the class's initial state.
    DeviceViews(Game& game, std::uint32_t run, DeviceId owner, const bayou::SetupContext& setup = {},
                std::span<const bayou::SetupEntry> external = {})
        : m_game(game), m_replay(game, run, owner, m_ignored, m_values),
          m_actual{.state = game.initial(setup, external)}, m_should(m_actual.state) {
        if (game.abi() != 2)
            throw std::invalid_argument("not a partial-root runtime class");
    }

    DeviceViews(const DeviceViews&) = delete;
    DeviceViews& operator=(const DeviceViews&) = delete;

    /**
     * Applies the device's next record to both views. `committed` answers `observe.global` with the singleton's
     * committed values; `unheard` lists the pauses the device did not hear, which only a pausable game's records can
     * fall in. Returns the verdicts of the rules it ran.
     * @throws std::runtime_error If the record is malformed or no longer applies; the views are unchanged.
     */
    std::vector<Judged> admit(std::span<const std::uint8_t> record, const bayou::Reads& committed,
                              std::span<const Pause> unheard = {}) {
        std::vector<Judged> out;
        auto actual = m_actual;
        auto should = m_should;

        m_replay.apply(actual, record, [&](const Replay::Step& step) {
            out.push_back({.number = step.context.id.sequence, .verdict = judge(step, committed, unheard, should)});
        });

        if (const auto correction = Correction::decode(record))
            correction->apply(m_game, should);

        m_actual = actual;
        m_should = should;
        return out;
    }

    /// Sets both views to `state`, as a guest's visit leaves its card: final, with no verdict.
    void set(const State& state) {
        m_actual.state = m_should = state;
    }

    /// The device's state as it shows it.
    const State& actual() const {
        return m_actual.state;
    }

    /// The state the device's global fields should have: the committed values; its other fields mean nothing.
    const State& should() const {
        return m_should;
    }

    /// The number of the device's next record.
    std::uint32_t sequence() const {
        return m_actual.sequence;
    }

    /// The newest publication revision the device adopted.
    std::uint32_t adopted() const {
        return m_actual.adopted;
    }

    /// The number of the device's newest record that changed a global field on the device.
    std::uint32_t covered() const {
        return m_actual.covered;
    }

  private:
    /// The should view's reads: the committed singleton's global values, the rest as replay reads them.
    struct Judging final : Replay::Recorded {
        const bayou::Reads& committed;

        explicit Judging(const bayou::Reads& committed) : committed(committed) {}

        std::optional<std::uint64_t> global(std::uint32_t code) const override {
            return committed.global(code);
        }
    };

    /// A judged rule's effects: its requests and the transaction it starts were made when it was live.
    struct Ignored final : bayou::Effects {
        void request(std::uint32_t, std::span<const std::uint8_t>) override {}

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    };

    Game& m_game;
    Ignored m_ignored{};
    std::array<std::uint8_t, Game::max_record_bytes> m_values{};
    Replay m_replay;
    Replay::Played m_actual;
    State m_should{};

    /// Judges `step` in the should view `should`.
    Verdict judge(const Replay::Step& step, const bayou::Reads& committed, std::span<const Pause> unheard,
                  State& should) {
        const auto paused = step.made && std::ranges::any_of(unheard, [&](const Pause& pause) {
                                return *step.made >= pause.from && *step.made < pause.to;
                            });

        if (paused)
            return Verdict::Skipped;

        const Judging reads(committed);
        auto judged = step.before;
        globals(should, judged);

        if (m_game.execute(judged, step.call, step.context, reads, m_ignored, step.phases, Game::Writes::Split) ==
                Game::Outcome::Applied &&
            !m_game.global_failed()) {
            globals(judged, should);
            return Verdict::Applied;
        }

        // An event's merge action belongs to it: it reads the same state before it, and writes global fields only.
        auto merged = step.before;
        globals(should, merged);

        if (step.call.entry == Game::Entry::Event &&
            m_game.execute(merged, step.call, step.context, reads, m_ignored, Game::Phases::Merge,
                           Game::Writes::Global) == Game::Outcome::Applied)
            globals(merged, should);

        return Verdict::Dropped;
    }

    /// Copies `from`'s global fields into `to`.
    void globals(const State& from, State& to) const {
        for (std::size_t i = 0; i < m_game.field_count(); ++i) {
            if (m_game.field(i).scope == bayou::FieldScope::Global)
                m_game.assign(to, i, m_game.value(from, i));
        }
    }
};

} // namespace bricks::tet::partial
