#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/transactions.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's records applied again in its order, as they ran live: `LocalPlay::open` replays its journal through
 * it at boot, and a full root's `DeviceViews` the records a device sent.
 *
 * Every record runs as it ran, guard and action, global writes split (`Writes::Split`), with no reservations,
 * every read from the record (an LVar
 * threshold that held stays true). Every record but a `G` takes the next number: `E`, each firing of a `C`, `L`, a
 * part's ending (an `R` of type 0) and an `X`, which sets the values a pause correction names; other `R` records, an
 * `H` and a `P` change nothing. A `G` sets the global fields.
 * It holds no play of its own: `apply` advances the `Played` it is given, and tells `on_step` each rule it ran.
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
        std::uint32_t adopted = 0; ///< The newest publication revision adopted.
        std::uint32_t covered = 0; ///< The number of the newest record that changed a global field.
        std::uint32_t corrected = 0; ///< The number of the newest pause correction applied.
    };

    /// One rule a record ran: on `before` with `context` (its number in `context.id.sequence`), and for an event of a
    /// pausable game the session clock at its creation.
    struct Step {
        const Game::Call& call;
        const State& before;
        const bayou::ExecutionContext& context;
        Game::Phases phases;
        std::optional<std::uint32_t> made;
    };

    /// What a replayed record reads outside its record: a threshold that held stays true.
    struct Recorded : bayou::Reads {
        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0xffffffffu;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0;
        }
    };

    /// Replays the records of device `owner` in `run`; what its rules emit goes to `effects`, their values through
    /// `values`.
    Replay(Game& game, std::uint32_t run, DeviceId owner, bayou::Effects& effects, Game::RecordBytes values)
        : m_game(game), m_run(run), m_owner(owner), m_effects(effects), m_values(values) {}

    /**
     * Applies `record` to `played`, telling `on_step` each rule it ran.
     * @throws std::runtime_error If it is malformed or no longer applies.
     */
    void apply(Played& played, std::span<const std::uint8_t> record,
               const std::function<void(const Step&)>& on_step = {}) const {
        const auto kind = record.empty() ? 0 : record[0];

        if (kind == LocalRecords::event_kind) {
            const auto event = LocalRecords::event(record, m_game);
            const Game::Call call{.entry = Game::Entry::Event, .code = event.code, .values = event.values};
            step(played, call, Game::Phases::Both, 0, event.created, on_step);
        } else if (kind == LocalRecords::run_kind) {
            run(played, record, on_step);
        } else if (kind == LocalRecords::timeline_event_kind) {
            timeline_event(played, LocalRecords::timeline_event(record, m_game), on_step);
        } else if (kind == LocalRecords::request_kind) {
            ending(played, LocalRecords::request(record), on_step);
        } else if (kind == LocalRecords::adoption_kind) {
            const auto adoption = LocalRecords::adoption(record, m_game);
            LocalRecords::adopt(m_game, adoption, played.state);
            played.adopted = adoption.revision;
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

    /// Moves `side`'s legs in `state`: takes its giving legs out of their fields (`give`), adds its receiving legs
    /// (`take`).
    static void move(const Game& game, State& state, const Side& side, bool give, bool take) {
        for (const auto& leg : side.leg_list()) {
            const auto at = game.value(state, leg.field);

            if (leg.gives && give)
                game.assign(state, leg.field, at - leg.amount);
            else if (!leg.gives && take)
                game.assign(state, leg.field, at + leg.amount);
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
        move(game, state, *legs, !keeps, initiator && report.ending == Ending::Settled);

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

    /// Runs `call` on `state` in place as record `played.sequence`, telling `on_step`.
    void run(const Played& played, State& state, const Game::Call& call, Game::Phases phases, DeviceId counterpart,
             std::optional<std::uint32_t> made, const std::function<void(const Step&)>& on_step) const {
        const bayou::ExecutionContext context{
            .id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = played.sequence},
            .epoch = m_run,
            .origin_identity = m_owner,
            .owner_identity = m_owner,
            .counterpart = counterpart};
        const Recorded reads{};
        auto after = state;

        if (m_game.execute(after, call, context, reads, m_effects, phases, Game::Writes::Split) !=
            Game::Outcome::Applied)
            throw std::runtime_error("a device's record no longer applies");

        if (on_step)
            on_step({.call = call, .before = state, .context = context, .phases = phases, .made = made});

        state = after;
    }

    /// Runs `call` on `played`'s state as record `played.sequence`, and takes the next number.
    void step(Played& played, const Game::Call& call, Game::Phases phases, DeviceId counterpart,
              std::optional<std::uint32_t> made, const std::function<void(const Step&)>& on_step) const {
        auto state = played.state;
        run(played, state, call, phases, counterpart, made, on_step);
        number(played, state);
    }

    /// The record that turned `played`'s state into `after` takes the next number.
    void number(Played& played, const State& after) const {
        if (global_changed(m_game, played.state, after))
            played.covered = played.sequence;

        played.state = after;
        ++played.sequence;
    }

    /// A `C` record: its periods' firings in order, the firings of period i made at `created + i·period`.
    void run(Played& played, std::span<const std::uint8_t> record,
             const std::function<void(const Step&)>& on_step) const {
        const auto ticks = m_game.ticks();
        std::vector<LocalRecords::Firing> firings(std::max<std::size_t>(ticks.size(), 1));
        const auto merged = LocalRecords::run(record, m_game, firings);
        std::uint32_t period = 0;

        for (const auto& tick : ticks)
            period = tick.code == merged.firings.front().code ? tick.period : period;

        for (std::uint32_t i = 0; i < merged.count; ++i) {
            const auto made = merged.created ? std::optional(*merged.created + i * period) : std::nullopt;

            for (const auto& firing : merged.firings)
                step(played, {.entry = Game::Entry::Event, .code = firing.code, .values = firing.values},
                     Game::Phases::Both, 0, made, on_step);
        }
    }

    /// An `L` record: its reaction, if it applied, as the timeline event's.
    void timeline_event(Played& played, const LocalRecords::TimelineEvent& timeline_event,
                        const std::function<void(const Step&)>& on_step) const {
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

        step(played, *call, Game::Phases::Both, 0, std::nullopt, on_step);
    }

    /**
     * An `R` record of type 0, a part's ending: a responder's part that accepted first takes the initiator's legs and
     * runs its rule's action, if it applied live, on the data and then the physical values the record holds after the
     * report; then the side's legs, then the initiator's action if it applied live.
     */
    void ending(Played& played, const Outbox::Request& request, const std::function<void(const Step&)>& on_step) const {
        if (request.type != Report::type)
            return;

        const auto data = std::span(request.data);
        const auto report = Report::decode(data.first(std::min(data.size(), Report::bytes)));

        if (!report)
            throw std::runtime_error("a malformed transaction ending");

        auto moved = played.state;
        const auto* legs = m_game.transaction(report->transaction, report->role);

        if (legs && report->role == bayou::TransactionRole::Responder && report->ending != Ending::Refused) {
            move(m_game, moved, *legs, false, true);

            if (report->acted) {
                std::vector<std::uint8_t> values(report->data.begin(), report->data.begin() + legs->data_bytes());
                values.insert(values.end(), data.begin() + Report::bytes, data.end());
                const auto call = m_game.respond(report->transaction, values, m_values);

                if (!call)
                    throw std::runtime_error("a device's answer no longer applies");

                run(played, moved, *call, Game::Phases::Action, report->counterpart, std::nullopt, on_step);
            }
        }

        const auto call = settle(m_game, moved, *report, m_values);

        if (call && report->acted)
            run(played, moved, *call, Game::Phases::Both, report->counterpart, std::nullopt, on_step);

        number(played, moved);
    }
};

} // namespace bricks::tet::partial
