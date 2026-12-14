#pragma once

#include "bricks/tet/game/js_game.hpp"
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
 * it at boot, and a full root's `DeviceView` the records a device sent.
 *
 * Every record runs as it ran, guard and action, with no reservations,
 * every read from the record (an LVar threshold that held stays true). These
 * take the next number: `E`, each firing of a `C`, `L`, a part's ending (an `R` of type 0), an `X`, which sets the
 * values a correction names or runs the merge it names, and a `U`; other `R` records, an `H`, a `V` and a `P` change
 * nothing. A `U` changes nothing here: who replays rebuilds the state it names (`LateEntries`). It holds no play of its
 * own: `apply` advances the `Played` it is given.
 */
class Replay {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;
    using Side = bayou::TransactionSide;

    /// A `U` record's kind (`LateRecord`): a device rebuilt its state with timeline entries it heard late.
    static constexpr std::uint8_t undo_kind = 'U';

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

    /// Replays the records of device `owner` in `session`; what its rules emit goes to `effects`, their values through
    /// `values`.
    Replay(Game& game, std::uint32_t session, DeviceId owner, bayou::Effects& effects, Game::RecordBytes values)
        : m_game(game), m_session(session), m_owner(owner), m_effects(effects), m_values(values) {}

    Replay(const Replay&) = delete;
    Replay& operator=(const Replay&) = delete;

    /// What becomes of an event or a firing in a rebuild (docs/sessions.md#late-entries): it runs, and must apply; it
    /// is skipped, keeping its number; or it is tried, and one that no longer applies keeps its number and changes nothing.
    enum class Turn : std::uint8_t { Run, Skip, Try };

    /// In a rebuild: the turn of the record's `firing`-th event or firing (0 for an `E`), made at session clock `made`.
    std::function<Turn(std::size_t firing, std::uint32_t made)> turn{};

    /// Strict: a part's ending that would give more than its field holds no longer applies, as when what came before it
    /// changed in a rebuild. Live, nothing is clamped there, as the device reserved it.
    bool strict = false;

    /**
     * Applies `record` to `played`.
     * @throws std::runtime_error If it is malformed or no longer applies.
     */
    void apply(Played& played, std::span<const std::uint8_t> record) const {
        const auto kind = record.empty() ? 0 : record[0];

        if (kind == LocalRecords::event_kind) {
            const auto event = LocalRecords::event(record, m_game);

            m_effects.made(event.made, event.code);
            take(played, {.entry = Game::Entry::Event, .code = event.code, .values = event.values}, 0, event.made);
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

            if (correction->event)
                run_merge(m_game, m_session, m_owner, played, after, *correction);

            played.corrected = correction->number;
            number(played, after);
        } else if (kind == undo_kind) {
            ++played.sequence;
        } else if (kind != LocalRecords::snapshot_kind && kind != LocalRecords::held_kind &&
                   kind != LocalRecords::visit_kind) {
            throw std::runtime_error("an unknown record of a device");
        }
    }

    /**
     * Runs the merge of the event that `record` would apply to `played`, which stays as it is.
     * @throws std::runtime_error If it has none, or that fails.
     */
    void merge(const Played& played, std::span<const std::uint8_t> record) const {
        const auto event = LocalRecords::event(record, m_game);
        auto state = played.state;
        run(played, state, {.entry = Game::Entry::Event, .code = event.code, .values = event.values}, Game::Phases::Merge);
    }

    /**
     * Of the `changes` that `side` of a transaction held back, those that its part makes when it ends with `ending`.
     * An initiator: all when it settled; when it gave up or was abandoned in loss mode, or the
     * responder answered abandoned, what leaves it; else none. A responder that accepted: all when it settled; when
     * it did not (given up or abandoned: it cannot tell a lost confirm from a lost decline), in loss mode only what
     * leaves it, so that loss never doubles, and in doubling mode only what comes to it. A declined part, on either
     * side: none.
     */
    static Changes made(const Side& side, const Changes& changes, Ending ending) {
        if (ending == Ending::Settled)
            return changes;

        if (ending == Ending::Refused || ending == Ending::Declined)
            return {};

        const auto doubling = side.mode == bayou::TransactionMode::Doubling;

        if (side.role == bayou::TransactionRole::Responder)
            return changes.only(!doubling);

        return doubling && ending == Ending::GivenUp ? Changes{} : changes.only(true);
    }

    /// Of what `side` held back, what its part makes when it ends with `ending`: its changes by `made`, and its other
    /// writes if they land (`lands`).
    static Part made(const Side& side, const Part& part, Ending ending) {
        return {.changes = made(side, part.changes, ending), .writes = lands(side, ending) ? part.writes : Writes{}};
    }

    /**
     * Whether the writes of values that are not amounts that `side` held back land when its part ends with `ending`:
     * when it settled; never when it was refused or declined; in doubt (given up or abandoned) as `in_doubt` says.
     */
    static bool lands(const Side& side, Ending ending) {
        if (ending == Ending::Settled)
            return true;

        if (ending == Ending::Refused || ending == Ending::Declined)
            return false;

        return in_doubt(side);
    }

    /**
     * Whether a part given up or abandoned, which cannot tell whether the other side settled, makes its held writes of
     * values that are not amounts. PENDING a decision: until then, in doubling mode
     * they land and in loss mode they are dropped. Numbers keep the rule by direction (`made`), which this does not
     * touch.
     */
    static bool in_doubt(const Side& side) {
        return side.mode == bayou::TransactionMode::Doubling;
    }

    /// Whether `side` holds its part back until it ends: an initiator, and a responder whose response writes or whose
    /// initiator may decline (`TransactionSide::responder_holds`).
    static bool holds(const Side& side) {
        return side.role == bayou::TransactionRole::Initiator || side.responder_holds();
    }

    /// Whether going from `before` to `after` changed a global field.
    static bool global_changed(const Game& game, const State& before, const State& after) {
        for (std::size_t i = 0; i < game.field_count(); ++i) {
            if (game.field(i).scope == bayou::FieldScope::Global && game.value(before, i) != game.value(after, i))
                return true;
        }

        return false;
    }

    /**
     * Runs on `state` the merge that `correction` names, of device `owner`'s own event, as record `played.sequence`: its
     * changes of the device's own state (docs/full-root.md), on the event's recorded values. What it changes of shared
     * values is the root's, which counted it already. One that the class does not have, or that fails, changes nothing,
     * on the device as on the root.
     */
    static void run_merge(Game& game, std::uint32_t session, DeviceId owner, const Played& played, State& state,
                          const Correction& correction) {
        const bayou::ExecutionContext context{
            .id = {.origin = static_cast<bayou::Origin>(owner), .sequence = played.sequence},
            .epoch = session,
            .origin_identity = owner,
            .owner_identity = owner};
        Unshared ignored;
        const Game::Call call{.entry = Game::Entry::Event, .code = correction.event, .values = correction.values};
        auto merged = state;

        try {
            if (game.execute(merged, call, context, Recorded{}, ignored, Game::Phases::Merge) == Game::Outcome::Applied)
                state = merged;
        } catch (const std::runtime_error&) {
        }
    }

  private:
    /// What a merge run by a correction emits: nothing anyone takes.
    struct Unshared final : bayou::Effects {
        void request(std::uint32_t, std::span<const std::uint8_t>) override {}

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    };

    Game& m_game;
    std::uint32_t m_session = 0;
    DeviceId m_owner = 0;
    bayou::Effects& m_effects;
    Game::RecordBytes m_values;
    Recorded m_recorded{};

    /// Runs `call` on `state` in place as record `played.sequence`.
    void run(const Played& played, State& state, const Game::Call& call, Game::Phases phases = Game::Phases::Both,
             DeviceId counterpart = 0) const {
        const bayou::ExecutionContext context{
            .id = {.origin = static_cast<bayou::Origin>(m_owner), .sequence = played.sequence},
            .epoch = m_session,
            .origin_identity = m_owner,
            .owner_identity = m_owner,
            .counterpart = counterpart};

        if (m_game.execute(state, call, context, m_recorded, m_effects, phases) != Game::Outcome::Applied)
            throw std::runtime_error("a device's record no longer applies");
    }

    /// Runs `call` on `played`'s state as record `played.sequence`, and takes the next number.
    void step(Played& played, const Game::Call& call) const {
        auto state = played.state;
        run(played, state, call);
        number(played, state);
    }

    /// An event or a firing, by its turn (`turn`).
    void take(Played& played, const Game::Call& call, std::size_t firing, std::uint32_t made) const {
        const auto how = turn ? turn(firing, made) : Turn::Run;

        if (how == Turn::Skip) {
            ++played.sequence;
            return;
        }

        if (how == Turn::Run)
            return step(played, call);

        try {
            step(played, call);
        } catch (const HardError&) {
            throw;
        } catch (const std::runtime_error&) {
            ++played.sequence;
        }
    }

    /// The record that turned `played`'s state into `after` takes the next number.
    void number(Played& played, const State& after) const {
        if (global_changed(m_game, played.state, after))
            played.covered = played.sequence;

        played.state = after;
        ++played.sequence;
    }

    /// A `C` record: its periods' firings in order, those of period i made at `made + i·period`.
    void run(Played& played, std::span<const std::uint8_t> record) const {
        const auto ticks = m_game.ticks();
        std::vector<LocalRecords::Firing> firings(std::max<std::size_t>(ticks.size(), 1));
        const auto merged = LocalRecords::run(record, m_game, firings);

        const auto tick = std::ranges::find(ticks, merged.firings.front().code, &Game::Tick::code);
        const auto period = tick == ticks.end() ? 0 : tick->period;

        std::size_t at = 0;

        for (std::uint32_t i = 0; i < merged.count; ++i) {
            for (const auto& firing : merged.firings) {
                m_effects.made(merged.made + i * period, firing.code);
                take(played, {.entry = Game::Entry::Event, .code = firing.code, .values = firing.values}, at++,
                     merged.made + i * period);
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
     * An `R` record of type 0, a part's ending: what it made of its held part (`Part`), its changes and writes; or, of a responder that held nothing back and
     * accepted, its rule's action, if it applied live, on the data and then the physical values
     * the record holds. A held responder's declined ending, which only ends its held mark, changes nothing.
     */
    void ending(Played& played, const Outbox::Request& request) const {
        if (request.type != Report::type)
            return;

        const auto data = std::span(request.data);
        const auto report = Report::decode(data.first(std::min(data.size(), Report::bytes)));

        if (!report)
            throw std::runtime_error("a malformed transaction ending");

        const auto* side = m_game.transaction(report->transaction, report->role);

        if (!side)
            throw std::runtime_error("a transaction this class does not take");

        auto moved = played.state;
        const auto rest = data.subspan(Report::bytes);

        if (holds(*side)) {
            const auto part = Part::decode(m_game, rest);

            if (strict && part.changes.clamps(m_game, moved))
                throw std::runtime_error("a device's transaction gives more than it holds");

            part.apply(m_game, moved);
        } else if (report->ending == Ending::Settled) {
            if (report->acted) {
                std::vector<std::uint8_t> values(report->data.begin(), report->data.begin() + side->sent_bytes());
                values.insert(values.end(), rest.begin(), rest.end());
                const auto call = m_game.respond(report->transaction, values, m_values);

                if (!call)
                    throw std::runtime_error("a device's answer no longer applies");

                run(played, moved, *call, Game::Phases::Action, report->counterpart);
            }
        }

        number(played, moved);
    }
};

} // namespace bricks::tet::partial
