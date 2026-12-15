#pragma once

#include "bricks/tet/partial/replay.hpp"
#include "bricks/tet/root_type.hpp"
#include "bricks/tet/session_control.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A `U` record: a device rebuilt its own state as if it had heard timeline entries at their time
 * (docs/sessions.md#late-entries).
 *
 * 'U', the u32 session clock it was written at, then u8 entries × {u8 kind, u32 at, u32 second, u32 game}: a pause (0)
 * that took effect at `at` until the session started again at `second` (all ones while it has not), or a timeline event
 * (1) pushed at `at`, `second` its timeline number and `game` the game time then. It takes a number, and changes nothing
 * when replayed in order: whoever replays rebuilds what it names from the records before it (`LateEntries::rebuild`).
 * It goes to a full root as every record but a `P` does.
 */
struct LateRecord {
    static constexpr std::uint8_t kind = Replay::undo_kind;
    static constexpr std::size_t entry_bytes = 1 + 3 * 4;
    /// The most entries one record holds: it travels in one uplink frame.
    static constexpr std::size_t max_entries = (UplinkFrame::max_event_bytes - 1 - 4 - 1) / entry_bytes;
    static constexpr std::uint32_t open = 0xffffffffu; ///< A pause the session has not left.

    struct Entry {
        /// `End`: the end of lasting timeline event `number`, at its time (docs/sessions.md#lasting-events).
        enum class Kind : std::uint8_t { Pause = 0, Event = 1, End = 2 };

        Kind kind = Kind::Pause;
        std::uint32_t at = 0;     ///< When it took effect, by the session clock.
        std::uint32_t until = 0;  ///< A pause: when the session started again; `open` while it has not.
        std::uint32_t number = 0; ///< A timeline event, or the lasting one that ended: its number.
        std::uint32_t game = 0;   ///< A timeline event or an end: the game time at `at`.

        bool operator==(const Entry&) const = default;
    };

    std::uint32_t made = 0; ///< The session clock when the device wrote it.
    std::vector<Entry> entries{};

    bool operator==(const LateRecord&) const = default;

    static bool is(std::span<const std::uint8_t> bytes) {
        return !bytes.empty() && bytes[0] == kind;
    }

    /// Its bytes into `out`, or nothing if it has more than `max_entries`.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out) const {
        if (entries.empty() || entries.size() > max_entries)
            return std::nullopt;

        bayou::detail::PacketWriter writer(out);
        writer.byte(kind);
        writer.value(made, 4);
        writer.byte(static_cast<std::uint8_t>(entries.size()));

        for (const auto& entry : entries) {
            const auto pause = entry.kind == Entry::Kind::Pause;
            writer.byte(static_cast<std::uint8_t>(entry.kind));
            writer.value(entry.at, 4);
            writer.value(pause ? entry.until : entry.number, 4);
            writer.value(pause ? 0 : entry.game, 4);
        }

        return writer.written();
    }

    /// The record in `bytes`, or nothing if it is malformed.
    static std::optional<LateRecord> decode(std::span<const std::uint8_t> bytes) {
        if (!is(bytes))
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        LateRecord out;
        std::uint8_t count = 0;

        if (!reader.value(out.made, 4) || !reader.byte(count) || count == 0)
            return std::nullopt;

        for (std::uint8_t i = 0; i < count; ++i) {
            std::uint8_t kind = 0;
            Entry entry;
            std::uint32_t second = 0;

            if (!reader.byte(kind) || kind > 2 || !reader.value(entry.at, 4) || !reader.value(second, 4) ||
                !reader.value(entry.game, 4))
                return std::nullopt;

            entry.kind = static_cast<Entry::Kind>(kind);
            (entry.kind == Entry::Kind::Pause ? entry.until : entry.number) = second;

            if (entry.kind == Entry::Kind::Pause && entry.until <= entry.at)
                return std::nullopt;

            out.entries.push_back(entry);
        }

        if (!reader.ok() || reader.remaining() != 0)
            return std::nullopt;

        return out;
    }
};

/**
 * @brief Timeline entries a device heard late, placed at their time (docs/sessions.md#late-entries): one pure function
 * of the records, which the device and a full root's view of it both run.
 *
 * `rebuild` replays a device's records from a play before the entries, in journal order, with each timeline event's
 * reaction (`L`) moved to its time, before the first event or firing made at or after it, and with game time as it was
 * then. Of the device's *own* events and firings, those that involved nobody else, one made in a pause the record names
 * is skipped, and one made after an entry's time is tried: if it no longer applies, it changes nothing. Everything else
 * must apply as it did, or the rebuild fails. Every record keeps its number.
 *
 * Involving another is: starting a transaction or ending a part of one, a request, a write to shared values or of the
 * device's own values that `all` reads, changing a neighborhood field or its part of an LVar, an `onEnter` or
 * `onLeave`, and a visit of a card (`V`, `H`). `classify` tells them apart by replaying the records as they ran.
 *
 * `judge` is the device's: of the entries it heard late, those its game places at their time (`Late`), but under
 * `AtItsTimeIfAlone` one with a record involving another after its time; then, while the rebuild fails, without the
 * latest of them. The device journals what is left as a `U`.
 */
class LateEntries {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;
    using Entry = LateRecord::Entry;
    using Records = std::span<const std::span<const std::uint8_t>>;

    /// What a rebuild emits: nothing anyone takes, as it all ran live.
    struct Ignored final : bayou::Effects {
        void request(std::uint32_t, std::span<const std::uint8_t>) override {}

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    };

    /// A record is in a pause only if it still is this long after it was made: a device whose clock is a little behind
    /// the root's plays from the moment it hears a start.
    static constexpr std::uint32_t margin_ms = 1000;

    /// What one record did as it ran: per event or firing, the session clock it was made at and whether it was the
    /// device's own; and whether it marks a meeting with another (`V`, `H`, `W`, a request's `R`, a part's ending). A
    /// declined trade did not happen: a held responder's `H` that its declined ending ends, and that ending, mark none.
    struct Ran {
        std::vector<std::uint32_t> made{};
        std::vector<bool> own{};
        bool involves = false;
    };

    /// The part's ending that `bytes` journals, if it is one.
    static std::optional<Report> ending(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != LocalRecords::request_kind)
            return std::nullopt;

        const auto request = LocalRecords::request(bytes);

        if (request.type != Report::type)
            return std::nullopt;

        const auto data = std::span(request.data);
        return Report::decode(data.first(std::min(data.size(), Report::bytes)));
    }

    /// Replays `records` from `base` as they ran, and tells what each did. @throws std::runtime_error If one fails.
    static std::vector<Ran> classify(Game& game, std::uint32_t session, DeviceId owner, Game::RecordBytes values,
                                     const Replay::Played& base, Records records) {
        Probe probe;
        Replay replay(game, session, owner, probe, values);
        auto played = base;
        std::vector<Ran> out(records.size());
        std::vector<std::pair<DeviceId, std::uint32_t>> declined; // Held parts that ended declined, by initiator.

        for (const auto bytes : records) {
            if (const auto report = ending(bytes); report && report->ending == Ending::Declined)
                declined.emplace_back(report->counterpart, report->sequence);
        }

        for (std::size_t at = 0; at < records.size(); ++at) {
            const auto bytes = records[at];
            const auto kind = bytes.empty() ? 0 : bytes[0];
            auto& ran = out[at];

            if (kind == LocalRecords::held_kind) {
                const auto mark = Report::decode(bytes.subspan(1).first(std::min(bytes.size() - 1, Report::bytes)));
                ran.involves = !mark || std::ranges::find(declined, std::pair(mark->counterpart, mark->sequence)) ==
                                            declined.end();
                continue;
            }

            if (kind == LocalRecords::visit_kind || kind == LocalRecords::write_kind) {
                ran.involves = true;
                continue;
            }

            if (kind == LocalRecords::request_kind) {
                const auto report = ending(bytes);
                ran.involves = !report || report->ending != Ending::Declined; // A request, or a part's ending.

                if (!report)
                    continue;
            }

            if (!replays(kind))
                continue;

            probe.steps.clear();
            probe.before = played.state;
            replay.apply(played, bytes);
            probe.end(game, played.state);

            // Also one that wrote only the device's own values, which `all` reads.
            if (kind == LocalRecords::event_kind && LocalRecords::event(bytes, game).write.value_or(0))
                probe.involve();

            for (const auto& step : probe.steps) {
                ran.made.push_back(step.made);
                ran.own.push_back(!step.involves && !encounter(game, step.code));
                ran.involves = ran.involves || !ran.own.back();
            }
        }

        return out;
    }

    /**
     * The play `records` build from `base` with `entries` placed at their time, as `ran` (from `classify`) tells.
     * @throws std::runtime_error If a record that is not the device's own no longer applies, or an entry's `L` is
     * missing.
     */
    static Replay::Played rebuild(Game& game, std::uint32_t session, DeviceId owner, Game::RecordBytes values,
                                  const Replay::Played& base, Records records, std::span<const Ran> ran,
                                  std::span<const Entry> entries) {
        std::vector<Entry> events;
        std::vector<Entry> ends;
        std::uint32_t first = std::numeric_limits<std::uint32_t>::max(); // The earliest entry's time.

        for (const auto& entry : entries) {
            first = std::min(first, entry.at);

            if (entry.kind == Entry::Kind::Event)
                events.push_back(entry);

            if (entry.kind == Entry::Kind::End)
                ends.push_back(entry);
        }

        std::ranges::sort(events, {}, &Entry::number);
        std::ranges::sort(ends, [](const Entry& a, const Entry& b) {
            return a.at != b.at ? a.at < b.at : a.number < b.number;
        });

        // The order: each moved `L` before the first event or firing made at or after its time, or where it is.
        struct Item {
            std::size_t at;
            std::span<const std::uint8_t> bytes;
            std::size_t firing = 0; ///< A `C`'s firing it holds as an `E`.
        };

        std::vector<std::vector<std::uint8_t>> moved;
        std::vector<std::vector<std::uint8_t>> ended; // The moved ends' `L`s, in the order of `ends`.
        std::vector<std::vector<std::uint8_t>> split; // Each firing of a `C`, as an `E`, so that an entry may come between.
        moved.reserve(events.size());
        ended.reserve(ends.size());
        std::vector<Item> order;
        std::size_t next = 0;
        std::size_t next_end = 0;
        // The events due before a record made at `before`, or up to number `through` where their own `L` is; then the
        // ends due before it, or up to the `through_end`-th where its own `L` is. An event comes before an end of the same
        // time, as it begins before it ends.
        const auto place = [&](std::uint32_t before, std::uint32_t through, std::size_t through_end = 0) {
            while (true) {
                const auto event = next < events.size() && (events[next].at <= before || events[next].number <= through);
                const auto end = next_end < ends.size() && (ends[next_end].at <= before || next_end < through_end);

                if (event && (!end || events[next].at <= ends[next_end].at || events[next].number <= through)) {
                    order.push_back({.at = records.size(), .bytes = moved.at(next++)});
                } else if (end) {
                    order.push_back({.at = records.size(), .bytes = ended.at(next_end++)});
                } else {
                    return;
                }
            }
        };
        // Whether `bytes` is the `L` of a timeline event, or of an end, that moves.
        using Kind = LocalRecords::TimelineEvent::Kind;
        const auto is = [&](std::span<const std::uint8_t> bytes, const Entry& entry) {
            if (bytes.empty() || bytes[0] != LocalRecords::timeline_event_kind)
                return false;

            const auto record = LocalRecords::timeline_event(bytes, game);
            return record.number == entry.number &&
                   (entry.kind == Entry::Kind::End ? record.kind == Kind::End : record.numbered());
        };
        const auto at_its_time = [&](const Entry& entry, std::vector<std::vector<std::uint8_t>>& into) {
            const auto found = std::ranges::find_if(records, [&](std::span<const std::uint8_t> bytes) {
                return is(bytes, entry);
            });

            if (found == records.end())
                throw std::runtime_error("a late timeline event its device did not apply");

            into.emplace_back(found->begin(), found->end());
            // At its time: kind, u16 number, u8 type, then the u32 game time.
            for (std::size_t byte = 0; byte < 4; ++byte)
                into.back()[4 + byte] = static_cast<std::uint8_t>(entry.game >> (8 * byte));
        };

        for (const auto& event : events)
            at_its_time(event, moved);

        for (const auto& end : ends)
            at_its_time(end, ended);

        for (std::size_t at = 0; at < records.size(); ++at) {
            const auto bytes = records[at];

            if (!ran[at].made.empty())
                place(ran[at].made.front(), 0);

            if (!bytes.empty() && bytes[0] == LocalRecords::timeline_event_kind) {
                const auto record = LocalRecords::timeline_event(bytes, game);

                if (record.numbered() && std::ranges::find(events, record.number, &Entry::number) != events.end()) {
                    place(0, record.number); // Where it is, at the latest.
                    continue;
                }

                const auto end = std::ranges::find_if(ends, [&](const Entry& entry) { return is(bytes, entry); });

                if (end != ends.end()) {
                    place(0, 0, static_cast<std::size_t>(end - ends.begin()) + 1);
                    continue;
                }
            }

            if (!bytes.empty() && bytes[0] == LocalRecords::run_kind) {
                const auto ticks = game.ticks();
                std::vector<LocalRecords::Firing> firings(std::max<std::size_t>(ticks.size(), 1));
                const auto run = LocalRecords::run(bytes, game, firings);
                const auto tick = std::ranges::find(ticks, run.firings.front().code, &Game::Tick::code);
                const auto period = tick == ticks.end() ? 0 : tick->period;
                std::size_t firing = 0;

                for (std::uint32_t i = 0; i < run.count; ++i) {
                    for (const auto& one : run.firings) {
                        LocalRecords::Bytes out;
                        const LocalRecords::Event event{
                            .code = one.code,
                            .values = one.values,
                            .made = run.made + i * period,
                            .write = game.shares() ? std::optional<shared::WriteNumber>(0) : std::nullopt};
                        const auto encoded = LocalRecords::encode(event, out);
                        place(event.made, 0);
                        split.emplace_back(encoded.begin(), encoded.end());
                        order.push_back({.at = at, .bytes = {}, .firing = firing++});
                    }
                }

                continue;
            }

            order.push_back({.at = at, .bytes = bytes});
        }

        // The split firings, now that their storage moves no more.
        for (std::size_t i = 0, held = 0; i < order.size(); ++i) {
            if (order[i].at < records.size() && order[i].bytes.empty() && !records[order[i].at].empty() &&
                records[order[i].at][0] == LocalRecords::run_kind)
                order[i].bytes = split.at(held++);
        }

        Ignored ignored;
        Replay replay(game, session, owner, ignored, values);
        replay.strict = true;
        std::size_t current = 0;
        std::size_t offset = 0;
        replay.turn = [&](std::size_t one, std::uint32_t made) {
            const auto firing = offset + one;

            if (current >= records.size() || firing >= ran[current].own.size() || !ran[current].own[firing])
                return Replay::Turn::Run;

            if (paused(entries, made))
                return Replay::Turn::Skip;

            return made >= first ? Replay::Turn::Try : Replay::Turn::Run;
        };
        auto played = base;

        for (const auto& item : order) {
            current = item.at;
            offset = item.firing;

            if (!item.bytes.empty() && replays(item.bytes[0]))
                replay.apply(played, item.bytes);
        }

        return played;
    }

    /// What a device that heard timeline entries late places at their time.
    struct Judged {
        LateRecord record;     ///< To journal, if it has entries.
        Replay::Played played; ///< The play the records build with them, before the `U`.
    };

    /**
     * Of the entries the device heard late, what it places at their time: the pauses in which its own records after
     * `fresh` (an index in `records`) were made, by `pause`, and the timeline events numbered `events`, by `event`,
     * each pushed after `floor`, the newest `U`'s time. Nothing if none is placed.
     */
    static std::optional<Judged> judge(Game& game, std::uint32_t session, DeviceId owner, Game::RecordBytes values,
                                       const Timeline& timeline, Late pause, const std::function<Late(std::uint8_t)>& event,
                                       const Replay::Played& base, Records records, std::size_t fresh,
                                       std::span<const std::uint32_t> events, std::uint32_t floor, std::uint32_t now) {
        const auto ran = classify(game, session, owner, values, base, records);
        std::vector<std::pair<Entry, Late>> candidates;

        if (pause != Late::Now) {
            for (std::size_t at = fresh; at < records.size(); ++at) {
                for (std::size_t i = 0; i < ran[at].made.size(); ++i) {
                    const auto made = ran[at].made[i];

                    if (!ran[at].own[i] || !stopped(timeline, made))
                        continue;

                    const auto entry = interval(timeline, made);

                    if (std::ranges::find(candidates, entry, &std::pair<Entry, Late>::first) == candidates.end())
                        candidates.emplace_back(entry, pause);
                }
            }
        }

        for (const auto number : events) {
            const auto* pushed = game_entry(timeline, number);
            const auto how = pushed ? event(pushed->type) : Late::Now;

            if (how != Late::Now)
                candidates.emplace_back(Entry{.kind = Entry::Kind::Event,
                                              .at = static_cast<std::uint32_t>(pushed->effective()),
                                              .number = number,
                                              .game = static_cast<std::uint32_t>(timeline.elapsed(pushed->effective()))},
                                        how);
        }

        // The ends of lasting events since then that came after records made at or after their time: an end, or a
        // change of one, heard late (docs/sessions.md#lasting-events).
        std::vector<std::size_t> late_ends; // By candidate: the index of its `L` in `records`.

        for (std::size_t at = fresh; at < records.size(); ++at) {
            const auto bytes = records[at];

            if (bytes.empty() || bytes[0] != LocalRecords::timeline_event_kind)
                continue;

            const auto record = LocalRecords::timeline_event(bytes, game);
            const auto how = record.kind == LocalRecords::TimelineEvent::Kind::End ? event(record.type) : Late::Now;
            const auto reached = how != Late::Now ? timeline.reach(record.game_time) : std::nullopt;

            if (!reached || *reached > LateRecord::open || !made_before(ran, at, static_cast<std::uint32_t>(*reached)))
                continue;

            candidates.emplace_back(Entry{.kind = Entry::Kind::End,
                                          .at = static_cast<std::uint32_t>(*reached),
                                          .number = record.number,
                                          .game = record.game_time},
                                    how);
        }

        std::vector<Entry> placed;

        for (const auto& [entry, how] : candidates) {
            if (entry.at < floor || now < entry.at || !after(ran, entry.at))
                continue;

            if (how == Late::AtItsTimeIfAlone && involved(game, records, ran, entry))
                continue;

            placed.push_back(entry);
        }

        std::ranges::sort(placed, {}, &Entry::at);

        while (!placed.empty()) {
            if (placed.size() <= LateRecord::max_entries) {
                try {
                    const auto played = rebuild(game, session, owner, values, base, records, ran, placed);
                    return Judged{.record = {.made = now, .entries = placed}, .played = played};
                } catch (const HardError&) {
                    throw;
                } catch (const std::runtime_error&) {
                }
            }

            placed.pop_back();
        }

        return std::nullopt;
    }

    /**
     * @brief Records replayed in journal order from a play after which no `U` names anything before it: each `U`
     * rebuilds the play from the records since the last one, or since the start (`rebuild`). Boot uses it when a `U`
     * came after the newest `P`.
     */
    class Sequence {
      public:
        Sequence(Game& game, std::uint32_t session, DeviceId owner, Game::RecordBytes values, const Replay::Played& start)
            : m_game(game), m_session(session), m_owner(owner), m_values(values),
              m_replay(game, session, owner, m_ignored, values), m_played(start), m_checkpoint(start) {}

        /// Applies the next record. @throws std::runtime_error If it no longer applies.
        void apply(std::span<const std::uint8_t> bytes) {
            if (bytes.empty())
                return;

            if (!LateRecord::is(bytes)) {
                if (replays(bytes[0]))
                    m_replay.apply(m_played, bytes);

                m_since.emplace_back(bytes.begin(), bytes.end());
                return;
            }

            const auto record = LateRecord::decode(bytes);

            if (!record)
                throw std::runtime_error("a malformed late record");

            std::vector<std::span<const std::uint8_t>> records(m_since.begin(), m_since.end());
            const auto ran = classify(m_game, m_session, m_owner, m_values, m_checkpoint, records);
            m_played = rebuild(m_game, m_session, m_owner, m_values, m_checkpoint, records, ran, record->entries);
            ++m_played.sequence;
            m_checkpoint = m_played;
            m_since.clear();
        }

        const Replay::Played& played() const {
            return m_played;
        }

      private:
        Game& m_game;
        std::uint32_t m_session;
        DeviceId m_owner;
        Game::RecordBytes m_values;
        Ignored m_ignored;
        Replay m_replay;
        Replay::Played m_played;
        Replay::Played m_checkpoint;
        std::vector<std::vector<std::uint8_t>> m_since;
    };

    /// Whether the session was paused at session clock `made`, by `timeline`, and still `margin_ms` later.
    static bool stopped(const Timeline& timeline, std::uint32_t made) {
        return made != 0 && !timeline.running_at(made) && !timeline.running_at(std::uint64_t{made} + margin_ms);
    }

    /// Whether a record of `kind` goes through `Replay::apply`.
    static bool replays(std::uint8_t kind) {
        return kind == LocalRecords::event_kind || kind == LocalRecords::run_kind ||
               kind == LocalRecords::timeline_event_kind || kind == LocalRecords::request_kind ||
               kind == Correction::kind || kind == LateRecord::kind || kind == LocalRecords::snapshot_kind ||
               kind == LocalRecords::held_kind || kind == LocalRecords::visit_kind;
    }

  private:
    struct Step {
        std::uint32_t made = 0;
        std::uint8_t code = 0;
        bool involves = false;
    };

    /// Sees what each event or firing of a record does beyond the device's own state.
    struct Probe final : bayou::Effects {
        std::vector<Step> steps;
        State before{};

        /// The record changed a neighborhood field or an LVar's own part, which neighbors read.
        void end(const Game& game, const State& after) {
            if (!steps.empty() && reaches(game, before, after))
                steps.back().involves = true;
        }

        void made(std::uint32_t made, std::uint8_t code) override {
            steps.push_back({.made = made, .code = code});
        }

        void request(std::uint32_t, std::span<const std::uint8_t>) override {
            involve();
        }

        void start(std::uint32_t, DeviceId, std::span<const std::uint8_t>, std::uint32_t) override {
            involve();
        }

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}

        void involve() {
            if (!steps.empty())
                steps.back().involves = true;
        }
    };

    /// Whether going from `before` to `after` changed a neighborhood field or an LVar's own part.
    static bool reaches(const Game& game, const State& before, const State& after) {
        for (std::size_t i = 0; i < game.field_count() + game.component_count(); ++i) {
            const auto neighborhood = i >= game.field_count() || game.field(i).scope == bayou::FieldScope::Neighborhood;

            if (neighborhood && game.value(before, i) != game.value(after, i))
                return true;
        }

        return false;
    }

    /// Whether event `code` is an `onEnter` or `onLeave`: a meeting with another.
    static bool encounter(const Game& game, std::uint8_t code) {
        return std::ranges::any_of(game.triggers(), [&](const Game::Trigger& trigger) { return trigger.code == code; });
    }

    /// Whether session clock `made` is in a pause among `entries`, and still `margin_ms` later.
    static bool paused(std::span<const Entry> entries, std::uint32_t made) {
        return std::ranges::any_of(entries, [&](const Entry& entry) {
            return entry.kind == Entry::Kind::Pause && entry.at <= made &&
                   std::uint64_t{made} + margin_ms < std::uint64_t{entry.until};
        });
    }

    /// The pause in effect at `made`: from its last start or pause to the next start, by `timeline`.
    static Entry interval(const Timeline& timeline, std::uint32_t made) {
        Entry out{.kind = Entry::Kind::Pause, .at = 0, .until = LateRecord::open};

        for (const auto i : timeline.in_effect()) {
            const auto& entry = timeline._entries[i];
            const auto effective = static_cast<std::uint32_t>(std::min<std::uint64_t>(entry.effective(), LateRecord::open));

            if (effective <= made)
                out.at = effective;
            else if (entry.starts()) {
                out.until = effective;
                break;
            }
        }

        return out;
    }

    /// The `number`-th game event of `timeline`, from 1.
    static const TimelineEntry* game_entry(const Timeline& timeline, std::uint32_t number) {
        std::uint32_t seen = 0;

        for (const auto& entry : timeline._entries) {
            if (entry.game() && ++seen == number)
                return &entry;
        }

        return nullptr;
    }

    /// Whether an event or a firing before record `index` was made at or after `at`: an `L` there came late.
    static bool made_before(std::span<const Ran> ran, std::size_t index, std::uint32_t at) {
        return std::ranges::any_of(ran.first(index), [&](const Ran& record) {
            return std::ranges::any_of(record.made, [&](std::uint32_t made) { return made >= at; });
        });
    }

    /// Whether an event or a firing was made at or after `at`: something to play again.
    static bool after(std::span<const Ran> ran, std::uint32_t at) {
        return std::ranges::any_of(ran, [&](const Ran& record) {
            return std::ranges::any_of(record.made, [&](std::uint32_t made) { return made >= at; });
        });
    }

    /// Whether a record from the first made at or after `entry`'s time, or from its `L`, involved another.
    static bool involved(const Game& game, Records records, std::span<const Ran> ran, const Entry& entry) {
        bool since = false;

        for (std::size_t at = 0; at < records.size(); ++at) {
            const auto bytes = records[at];

            const auto own = [&] {
                if (entry.kind == Entry::Kind::Pause || bytes.empty() || bytes[0] != LocalRecords::timeline_event_kind)
                    return false;

                const auto record = LocalRecords::timeline_event(bytes, game);
                return record.number == entry.number &&
                       (entry.kind == Entry::Kind::End ? record.kind == LocalRecords::TimelineEvent::Kind::End
                                                       : record.numbered());
            };
            since = since || std::ranges::any_of(ran[at].made, [&](std::uint32_t made) { return made >= entry.at; }) ||
                    own();

            if (since && ran[at].involves)
                return true;
        }

        return false;
    }
};

} // namespace bricks::tet::partial
