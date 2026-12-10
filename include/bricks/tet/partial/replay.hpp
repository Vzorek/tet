#pragma once

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/transactions.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's records applied again in its order, as they ran live: `LocalPlay::open` replays its journal through
 * it at boot, and a full root's `DeviceView` the records a device sent. A replay that judges (`committed`) builds the
 * root's should view instead: each rule reads `observe.global` and environment counters from the committed values,
 * and one they refuse, or that throws, is left out rather than breaking the replay; so is an event made while the run
 * was paused, by the session clock its `E` or `C` holds.
 *
 * Every record runs as it ran, guard and action, with no reservations,
 * every read from the record (an LVar threshold that held stays true). These
 * take the next number: `E`, each firing of a `C`, `L`, a part's ending (an `R` of type 0) and an `X`, which sets the
 * values a pause correction names; other `R` records, an `H`, a `V` and a `P` change nothing. It holds no play of its
 * own: `apply` advances the `Played` it is given.
 */
class Replay {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;
    using Side = bayou::TransactionSide;

    /// What records build: the device's state, the next record's number and the counters that come back with it.
    struct Played {
        State state{};
        std::uint32_t sequence = 1;
        std::uint32_t timeline_events = 0;
        std::uint32_t covered = 0;   ///< The number of the newest record that changed a global field.
        std::uint32_t corrected = 0; ///< The number of the newest pause correction applied.
    };

    /// What a replayed record reads outside its record: a threshold that held stays true.
    struct Recorded : bayou::Reads {
        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0xffffffffu;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t, const bayou::NeighborQuery&) const override {
            return 0;
        }
    };

    /**
     * What a judging replay reads from the root: `observe.global` and environment values as committed when the record
     * is admitted, and whether the run was running at a session clock time. By default nothing is committed and the run
     * always ran, so it judges as the device did.
     */
    struct Committed : Recorded {
        virtual bool running(std::uint32_t) const {
            return true;
        }
    };

    /// What a judged rule reads: `observe.global` and LVars from the committed values, the rest as replay reads it.
    struct Judging final : Recorded {
        const Committed& committed;

        explicit Judging(const Committed& committed) : committed(committed) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            return committed.lvar(code, slot);
        }

        std::optional<std::uint64_t> global(std::uint32_t code) const override {
            return committed.global(code);
        }
    };

    /// Replays the records of device `owner` in `run`; what its rules emit goes to `effects`, their values through
    /// `values`. With `committed`, it judges each rule again (see above).
    Replay(Game& game, std::uint32_t run, DeviceId owner, bayou::Effects& effects, Game::RecordBytes values,
           const Committed* committed = nullptr)
        : m_game(game), m_run(run), m_owner(owner), m_effects(effects), m_values(values) {
        if (committed)
            m_judging.emplace(*committed);
    }

    Replay(const Replay&) = delete;
    Replay& operator=(const Replay&) = delete;

    /**
     * Applies `record` to `played`.
     * @throws std::runtime_error If it is malformed or no longer applies.
     */
    void apply(Played& played, std::span<const std::uint8_t> record) const {
        const auto kind = record.empty() ? 0 : record[0];

        if (kind == LocalRecords::event_kind) {
            const auto event = LocalRecords::event(record, m_game);

            if (ran(event.made))
                step(played, {.entry = Game::Entry::Event, .code = event.code, .values = event.values});
            else
                number(played, played.state);
        } else if (kind == LocalRecords::run_kind) {
            run(played, record);
        } else if (kind == LocalRecords::timeline_event_kind) {
            timeline_event(played, LocalRecords::timeline_event(record, m_game));
        } else if (kind == LocalRecords::request_kind) {
            ending(played, LocalRecords::request(record));
        } else if (kind == Correction::kind) {
            const auto correction = Correction::decode(record);

            if (!correction)
                throw std::runtime_error("a malformed correction");

            auto after = played.state;
            correction->apply(m_game, after);
            played.corrected = correction->number;
            number(played, after);
        } else if (kind != LocalRecords::snapshot_kind && kind != LocalRecords::held_kind &&
                   kind != LocalRecords::visit_kind) {
            throw std::runtime_error("an unknown record of a device");
        }
    }

    /// Moves `side`'s legs in `state`, with `data` the transaction's: takes its giving legs out of their fields
    /// (`give`), adds its receiving legs (`take`).
    static void move(const Game& game, State& state, const Side& side, std::span<const std::uint8_t> data, bool give,
                     bool take) {
        // Clamped, saturating: a no-op on the device and in the actual view, where escrow kept the units; the should
        // view's state may have diverged.
        for (const auto& leg : side.leg_list()) {
            const auto at = game.value(state, leg.field);
            const auto& field = game.field(leg.field);
            const auto units = side.units(leg, data);

            if (leg.gives && give)
                game.assign(state, leg.field, at >= std::uint64_t{field.min} + units ? at - units : field.min);
            else if (!leg.gives && take)
                game.assign(state, leg.field, std::min<std::uint64_t>(at + units, field.max));
        }
    }

    /**
     * What a part's ending does to `state` from its report alone, live and in replay: the side's
     * giving legs leave its fields when it settled, in loss mode when it gave up or was abandoned, and on an initiator
     * also when the responder answered abandoned; a refused part keeps them, and so does a doubling part given up, or a
     * doubling responder's abandoned. An initiator that settled adds the responder's legs. Returns the initiator's
     * `onSettled` or `onFailed` action, if the class has one.
     * @throws std::runtime_error If the class takes no such side.
     */
    static std::optional<Game::Call> settle(const Game& game, State& state, const Report& report,
                                            Game::RecordBytes values) {
        const auto* legs = game.transaction(report.transaction, report.role);

        if (!legs)
            throw std::runtime_error("a transaction this class does not take");

        const auto initiator = report.role == bayou::TransactionRole::Initiator;
        const auto doubling = legs->mode == bayou::TransactionMode::Doubling;
        const auto keeps = report.ending == Ending::Refused || (report.ending != Ending::Settled && doubling &&
                                                                (report.ending == Ending::GivenUp || !initiator));
        move(game, state, *legs, report.data, !keeps, initiator && report.ending == Ending::Settled);

        const auto entry = report.ending == Ending::Settled ? Game::Entry::Settled : Game::Entry::Failed;
        const auto data = std::span(report.data).first(legs->data_bytes());
        return initiator ? game.outcome(entry, report.transaction, data, values) : std::nullopt;
    }

    /// Whether going from `before` to `after` changed a global field.
    static bool global_changed(const Game& game, const State& before, const State& after) {
        for (std::size_t i = 0; i < game.field_count(); ++i) {
            if (game.field(i).scope == bayou::FieldScope::Global && game.value(before, i) != game.value(after, i))
                return true;
        }

        return false;
    }

  private:
    Game& m_game;
    std::uint32_t m_run = 0;
    DeviceId m_owner = 0;
    bayou::Effects& m_effects;
    Game::RecordBytes m_values;
    std::optional<Judging> m_judging;
    Recorded m_recorded{};

    /// Runs `call` on `state` in place as record `played.sequence`.
    void run(const Played& played, State& state, const Game::Call& call, Game::Phases phases = Game::Phases::Both,
             DeviceId counterpart = 0) const {
        const bayou::ExecutionContext context{
            .id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = played.sequence},
            .epoch = m_run,
            .origin_identity = m_owner,
            .owner_identity = m_owner,
            .counterpart = counterpart};

        // Judging, a rule that throws is left out like one refused: it never stops the actual view.
        if (!m_judging) {
            if (m_game.execute(state, call, context, m_recorded, m_effects, phases) != Game::Outcome::Applied)
                throw std::runtime_error("a device's record no longer applies");

            return;
        }

        try {
            m_game.execute(state, call, context, *m_judging, m_effects, phases);
        } catch (const std::runtime_error&) {
        }
    }

    /// Runs `call` on `played`'s state as record `played.sequence`, and takes the next number.
    void step(Played& played, const Game::Call& call) const {
        auto state = played.state;
        run(played, state, call);
        number(played, state);
    }

    /// The record that turned `played`'s state into `after` takes the next number.
    void number(Played& played, const State& after) const {
        if (global_changed(m_game, played.state, after))
            played.covered = played.sequence;

        played.state = after;
        ++played.sequence;
    }

    /// Whether an event made at session clock `made` runs: always, but in a judging replay not if the run was paused
    /// then, which the device had not heard.
    bool ran(std::uint32_t made) const {
        return !m_judging || m_judging->committed.running(made);
    }

    /// A `C` record: its periods' firings in order, those of period i made at `made + i·period`.
    void run(Played& played, std::span<const std::uint8_t> record) const {
        const auto ticks = m_game.ticks();
        std::vector<LocalRecords::Firing> firings(std::max<std::size_t>(ticks.size(), 1));
        const auto merged = LocalRecords::run(record, m_game, firings);
        const auto tick = std::ranges::find(ticks, merged.firings.front().code, &Game::Tick::code);
        const auto period = tick == ticks.end() ? 0 : tick->period;

        for (std::uint32_t i = 0; i < merged.count; ++i) {
            const auto runs = ran(merged.made + i * period);

            for (const auto& firing : merged.firings) {
                if (runs)
                    step(played, {.entry = Game::Entry::Event, .code = firing.code, .values = firing.values});
                else
                    number(played, played.state);
            }
        }
    }

    /// An `L` record: its reaction, if it applied, as the timeline event's.
    void timeline_event(Played& played, const LocalRecords::TimelineEvent& timeline_event) const {
        if (timeline_event.number != played.timeline_events + 1)
            throw std::runtime_error("a device's timeline event is out of order");

        played.timeline_events = timeline_event.number;

        if (!timeline_event.reacted) {
            number(played, played.state);
            return;
        }

        const auto call = m_game.reaction(timeline_event.type, timeline_event.data, timeline_event.game_time, m_values);

        if (!call)
            throw std::runtime_error("a device's reaction no longer applies");

        step(played, *call);
    }

    /**
     * An `R` record of type 0, a part's ending: a responder's part that accepted first takes the initiator's legs and
     * runs its rule's action, if it applied live, on the data and then the physical values the record holds after the
     * report; then the side's legs, then the initiator's action if it applied live.
     */
    void ending(Played& played, const Outbox::Request& request) const {
        if (request.type != Report::type)
            return;

        const auto data = std::span(request.data);
        const auto report = Report::decode(data.first(std::min(data.size(), Report::bytes)));

        if (!report)
            throw std::runtime_error("a malformed transaction ending");

        auto moved = played.state;
        const auto* legs = m_game.transaction(report->transaction, report->role);

        if (legs && report->role == bayou::TransactionRole::Responder && report->ending != Ending::Refused) {
            move(m_game, moved, *legs, report->data, false, true);

            if (report->acted) {
                std::vector<std::uint8_t> values(report->data.begin(), report->data.begin() + legs->data_bytes());
                values.insert(values.end(), data.begin() + Report::bytes, data.end());
                const auto call = m_game.respond(report->transaction, values, m_values);

                if (!call)
                    throw std::runtime_error("a device's answer no longer applies");

                run(played, moved, *call, Game::Phases::Action, report->counterpart);
            }
        }

        const auto call = settle(m_game, moved, *report, m_values);

        if (call && report->acted)
            run(played, moved, *call, Game::Phases::Both, report->counterpart);

        number(played, moved);
    }
};

} // namespace bricks::tet::partial
