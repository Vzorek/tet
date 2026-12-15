#pragma once

#include "bricks/tet/game/types.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/shared/gossip.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's records in the device journal: `E` events, `C` runs of identical tick firings, `L` timeline events
 * applied, `X` pause corrections applied (`Correction`), `R` requests, `H` held marks, `V` visits, `W` writes to shared
 * values, `A` the root's answer to them and `P` snapshots.
 *
 * Every game value is written at its declared width, little endian, with no length and no word count: the class
 * gives the size from the record's kind and its event code or type (`Game::record_bytes`), as
 * docs/storage.md describes. Protocol integers have fixed widths too, each the narrowest its range
 * allows (docs/storage.md): event sequences, times and counters
 * u32, timeline numbers, a `C`'s period count and request sequences u16. An `E` holds the u32 session clock when it was
 * made, then an event's code, in a game with shared values the u32 number of the write it made (0 for none), and its
 * recorded values (a `C` the session clock at its first period), an `L` a
 * timeline event's number, type, the device's game time when it applied it, a byte of flags (b0 whether the class's
 * reaction applied, b1–b3 the record's `TimelineEvent::Kind`: applied, pending, begun, ended or dropped), and its data, then the
 * physical values its reaction read, if it read them; the values of both run to the record's end. A
 * `C` holds the periods it encodes and one period's firings to the record's end, each a code and its recorded values.
 * An `R` holds one request (sequence, type, data bytes as they travel) and is the only record pushed with
 * `should_sync`; one of type 0 is a transaction part's ending
 * (`Report`), which for a responder whose rule's action applied is followed by the physical values the rule read. An
 * `H`, a held mark, holds the 28-byte report of a part a giving responder accepted and has not ended: it applies
 * nothing, is never synced or sent, and a boot ends the part given up if no ending follows it.
 * A `V`, journaled by a host under a full root, holds a guest's event that a visit committed on its card: the
 * card's 6-byte id, the guest class's index, the card's event number and the card's state after it (the guest class's
 * state bytes) to the record's end; it changes nothing on the host (docs/storage.md). A `W`,
 * right after the `E` that made it, holds the device's `shared::Write` without the device's id, which is the journal's
 * own (`Write::encode_own`); it is never synced, and gossip sends it, not the uplink (docs/full-root.md). An `A` holds a
 * page of the last answer, as its frame does (`shared::AnswerFrame`, of session 0), its pages in consecutive records; only the newest whole answer is kept. A `P` holds
 * the device's own play (counters, the number of the newest correction applied and the time of its newest
 * write, then state bytes: the apparent state,
 * with no transaction tables, which are RAM only, and no LVar table). See
 * docs/storage.md and
 * docs/architecture.md.
 */
struct LocalRecords {
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::uint8_t timeline_event_kind = 'L';
    static constexpr std::uint8_t request_kind = 'R';
    static constexpr std::uint8_t snapshot_kind = 'P';
    static constexpr std::uint8_t held_kind = 'H';
    static constexpr std::uint8_t run_kind = 'C';
    static constexpr std::uint8_t visit_kind = 'V';
    static constexpr std::uint8_t write_kind = 'W';
    static constexpr std::uint8_t answer_kind = 'A';
    static constexpr std::size_t state_bytes = bayou::device_limits::state_bytes;
    /// Widths of the protocol integers: event sequences, game times and counters of records.
    static constexpr std::uint8_t number_width = 4;
    /// A timeline number: the register holds fewer than 500 timeline events.
    static constexpr std::uint8_t timeline_width = 2;
    /// A `C`'s period count; a run closes at `max_periods`, and its ticks' merge bound keeps it
    /// at 10 or fewer today.
    static constexpr std::uint8_t period_width = 2;
    static constexpr std::uint32_t max_periods = 0xffff;
    /// A record holds what one datagram carries; Chronicler's records may be larger (about 4 KiB on 4 KiB sectors).
    static constexpr std::size_t max_record_bytes = frame_bytes;
    /// Kind, sequence, type, then the data as they travel.
    static constexpr std::size_t max_request_bytes = 1 + request_sequence_width + 1 + Outbox::max_data_bytes;
    /// The timeline events underway in a snapshot at most: a u8 count, then each a u16 number, a u8 type, a u8 flag
    /// (started) and its data.
    static constexpr std::size_t ongoing_bytes = 1 + bayou::Ongoing::max * (timeline_width + 2 + bayou::Ongoing::max_data);
    /// Kind, the u32 sequence, the u16 timeline number, the u32 request count, uploads and correction, the u32 time
    /// of the newest write, the timeline events underway, then the state bytes.
    static constexpr std::size_t max_snapshot_bytes =
        1 + number_width + timeline_width + request_sequence_width + 3 * number_width + ongoing_bytes + state_bytes;
    /// One record's bytes: the largest of a frame's and a snapshot's.
    static constexpr std::size_t buffer_bytes = std::max(max_record_bytes, max_snapshot_bytes);
    static_assert(1 + device_id_bytes + 1 + number_width + state_bytes <= max_record_bytes,
                  "a V record holds the largest state");

    struct Event {
        std::uint8_t code = 0;
        std::span<const std::uint8_t> values{};
        std::uint32_t made = 0; ///< The session clock when it was made.
        /// In a game with shared values, the number of the write it made, 0 for none: its `W`.
        std::optional<shared::WriteNumber> write{};
    };

    struct TimelineEvent {
        /// `Apply`: the timeline's next game event, applied now. `Pending`: the next one, prepared for a later time,
        /// held until then, with no reaction (docs/rules.md#schedule). `Begin`: a pending one whose time came. `End`: a
        /// lasting one that ended; its `type` is the type of its end (docs/sessions.md#lasting-events). `Dropped`: a
        /// pending one whose entry was cancelled before its time. Only `Apply` and `Pending` take the next timeline
        /// number; the others name the number of the event they concern.
        enum class Kind : std::uint8_t { Apply = 0, Pending = 1, Begin = 2, End = 3, Dropped = 4 };

        std::uint32_t number = 0;
        std::uint8_t type = 0;
        std::uint32_t game_time = 0;
        bool reacted = false; ///< Whether the class's reaction applied: replay runs it only then.
        std::span<const std::uint8_t> data{};
        Kind kind = Kind::Apply;

        /// Whether it takes the next timeline number.
        bool numbered() const {
            return kind == Kind::Apply || kind == Kind::Pending;
        }
    };

    /// One firing of a merged run: its tick's code and recorded values.
    struct Firing {
        std::uint8_t code = 0;
        std::span<const std::uint8_t> values{};
    };

    /// A run: `count` periods, each the same `firings` in order.
    struct Run {
        std::uint32_t count = 0;
        std::span<const Firing> firings{};
        std::uint32_t made = 0; ///< The session clock at its first period.
    };

    struct Snapshot {
        std::uint32_t next_sequence = 1; ///< The next local event's sequence.
        std::uint32_t timeline_events = 0; ///< Timeline events applied.
        std::uint32_t made = 0;          ///< Requests made.
        std::uint32_t uploads = 0; ///< Records journaled to be sent to a full root before this one (`RecordUplink`).
        std::uint32_t corrected = 0;           ///< The number of the newest pause correction applied.
        std::uint32_t written_at = 0;          ///< When the newest write to shared values happened.
        /// The timeline events underway (`bayou::Ongoing`), each data its type's bytes.
        std::span<const bayou::Ongoing> ongoing{};
        std::span<const std::uint8_t> state{}; ///< The class's state bytes, the rest of the record.
    };

    /// A guest's event a visit committed on its card.
    struct Visit {
        DeviceId card = 0;
        std::uint8_t class_index = 0;
        std::uint32_t number = 0;              ///< The card's event number.
        std::span<const std::uint8_t> state{}; ///< The card's state after the event.
    };

    using Bytes = std::array<std::uint8_t, buffer_bytes>;

    /// An event's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const Event& event, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        writer.byte(event_kind);
        writer.value(event.made, number_width);
        writer.byte(event.code);

        if (event.write)
            writer.value(*event.write, shared::write_number_bytes);

        writer.bytes(event.values);
        return done(writer.ok(), out, writer.size());
    }

    /// The bytes of a write of the journal's device, into `out`.
    static std::span<const std::uint8_t> encode(const shared::Write& write, Bytes& out) {
        bayou::detail::PacketWriter writer{out};
        writer.byte(write_kind);
        const auto encoded = write.encode_own(writer);
        return done(encoded && writer.ok(), out, writer.size());
    }

    static_assert(shared::AnswerFrame::page_header_bytes + 8 * bayou::device_limits::game_values <= max_record_bytes - 1,
                  "the values of the game fit the first `A` record of an answer");

    /// Where the pages of the root's `answer` begin, each page one `A` record (`shared::AnswerFrame::split`).
    static std::vector<std::size_t> pages(const shared::Confirmation& answer) {
        return shared::AnswerFrame::split(answer, max_record_bytes - 1);
    }

    /// The bytes of page `page` of the root's `answer`, whose pages begin at `starts` (`pages`), into `out`.
    static std::span<const std::uint8_t> encode(const shared::Confirmation& answer, std::span<const std::size_t> starts,
                                                std::size_t page, Bytes& out) {
        const auto record = std::span(out).first(max_record_bytes);
        record[0] = answer_kind;
        const auto bytes = shared::AnswerFrame::write(record.subspan(1), 0, answer, starts, page);

        if (!bytes)
            throw std::logic_error("an answer's page does not fit its record");

        return record.first(1 + *bytes);
    }

    /// A run's bytes, into `out`; nothing if it exceeds one frame.
    static std::optional<std::span<const std::uint8_t>> encode(const Run& run, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        writer.byte(run_kind);
        writer.value(run.made, number_width);
        writer.value(run.count, period_width);

        for (const auto& firing : run.firings) {
            writer.byte(firing.code);
            writer.bytes(firing.values);
        }

        return run.firings.empty() ? std::nullopt : writer.written();
    }

    /// A timeline event's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const TimelineEvent& timeline_event, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        writer.byte(timeline_event_kind);
        writer.value(timeline_event.number, timeline_width);
        writer.byte(timeline_event.type);
        writer.value(timeline_event.game_time, number_width);
        writer.byte(static_cast<std::uint8_t>((timeline_event.reacted ? 1 : 0) | static_cast<std::uint8_t>(timeline_event.kind) << 1));
        writer.bytes(timeline_event.data);
        return done(writer.ok(), out, writer.size());
    }

    /// A visit's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const Visit& visit, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        writer.byte(visit_kind);
        writer.value(visit.card, device_id_bytes);
        writer.byte(visit.class_index);
        writer.value(visit.number, number_width);
        writer.bytes(visit.state);
        return done(writer.ok(), out, writer.size());
    }

    /// A request's bytes, into `out`.
    template <class Request> static std::span<const std::uint8_t> encode(const Request& request, Bytes& out) {
        bayou::detail::PacketWriter writer(out);
        writer.byte(request_kind);
        writer.value(request.sequence, request_sequence_width);
        writer.byte(request.type);
        writer.bytes(request.data);
        return done(writer.ok(), out, writer.size());
    }

    /// A snapshot's bytes, into `out`; nothing if they exceed it.
    static std::optional<std::span<const std::uint8_t>> encode(const Snapshot& snapshot, std::span<std::uint8_t> out) {
        bayou::detail::PacketWriter writer(out);
        writer.byte(snapshot_kind);
        writer.value(snapshot.next_sequence, number_width);
        writer.value(snapshot.timeline_events, timeline_width);
        writer.value(snapshot.made, request_sequence_width);
        writer.value(snapshot.uploads, number_width);
        writer.value(snapshot.corrected, number_width);
        writer.value(snapshot.written_at, number_width);
        writer.byte(static_cast<std::uint8_t>(snapshot.ongoing.size()));

        for (const auto& event : snapshot.ongoing) {
            writer.value(event.number, timeline_width);
            writer.byte(event.type);
            writer.byte(event.started ? 1 : 0);
            writer.bytes(event.data);
        }

        writer.bytes(snapshot.state);
        return snapshot.state.size() <= state_bytes && snapshot.ongoing.size() <= bayou::Ongoing::max
                   ? writer.written()
                   : std::nullopt;
    }

    /// An `E` record's event; its values view `bytes`. @throws std::runtime_error If malformed.
    template <class Game> static Event event(std::span<const std::uint8_t> bytes, const Game& game) {
        bayou::detail::PacketReader reader(body(bytes, event_kind));
        Event out;

        if (!reader.value(out.made, number_width) || !reader.byte(out.code))
            throw std::runtime_error("malformed event record");

        if (game.shares() && !reader.value(out.write.emplace(), shared::write_number_bytes))
            throw std::runtime_error("malformed event record");

        out.values = rest(reader, game.record_bytes(Game::Entry::Event, out.code));
        return out;
    }

    /**
     * A `C` record's run: its firings go into `firings`, their values view `bytes`.
     * @throws std::runtime_error If malformed or larger than `firings`.
     */
    template <class Game>
    static Run run(std::span<const std::uint8_t> bytes, const Game& game, std::span<Firing> firings) {
        bayou::detail::PacketReader reader(body(bytes, run_kind));
        Run out;
        bool ok = reader.value(out.made, number_width) && reader.value(out.count, period_width) && out.count != 0;
        std::size_t count = 0;

        for (; ok && reader.remaining() != 0; ++count) {
            ok = count < firings.size() && reader.byte(firings[count].code);
            const auto size = ok ? game.record_bytes(Game::Entry::Event, firings[count].code) : std::nullopt;
            ok = size && *size <= reader.remaining();

            if (ok)
                firings[count].values = reader.take(*size);
        }

        if (!ok || count == 0)
            throw std::runtime_error("malformed run record");

        out.firings = firings.first(count);
        return out;
    }

    /// An `L` record's timeline event; its data view `bytes`. @throws std::runtime_error If malformed.
    template <class Game> static TimelineEvent timeline_event(std::span<const std::uint8_t> bytes, const Game& game) {
        bayou::detail::PacketReader reader(body(bytes, timeline_event_kind));
        TimelineEvent out;
        std::uint8_t reacted = 0;

        if (!reader.value(out.number, timeline_width) || !reader.byte(out.type) ||
            !reader.value(out.game_time, number_width) || !reader.byte(reacted) || (reacted >> 1) > 4 ||
            (((reacted >> 1) == 1 || (reacted >> 1) == 4) && (reacted & 1) != 0))
            throw std::runtime_error("malformed timeline event record");

        // A reaction's inputs, its game time in the record's; the data alone when it did not react, as a pending one.
        out.reacted = (reacted & 1) != 0;
        out.kind = static_cast<TimelineEvent::Kind>(reacted >> 1);
        out.data = rest(reader, out.reacted ? game.input_bytes(Game::Entry::Reaction, out.type)
                                            : game.data_bytes(Game::Entry::Reaction, out.type));
        return out;
    }

    /// An `R` record's request (an outbox's, on any journal), without its handle. @throws std::runtime_error If
    /// malformed.
    template <class Request = Outbox::Request> static Request request(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, request_kind));
        Request out;

        if (!reader.value(out.sequence, request_sequence_width) || !reader.byte(out.type) ||
            reader.remaining() > Outbox::max_data_bytes)
            throw std::runtime_error("malformed request record");

        out.data.assign(bytes.end() - static_cast<std::ptrdiff_t>(reader.remaining()), bytes.end());
        return out;
    }

    /// A `V` record's visit, its state viewing `bytes`. @throws std::runtime_error If malformed.
    static Visit visit(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, visit_kind));
        Visit out;

        if (!reader.value(out.card, device_id_bytes) || out.card == 0 || !reader.byte(out.class_index) ||
            !reader.value(out.number, number_width) || reader.remaining() > state_bytes)
            throw std::runtime_error("malformed visit record");

        out.state = reader.rest();
        return out;
    }

    /// A `W` record's write, of `device`, whose journal holds it. @throws std::runtime_error If malformed.
    static shared::Write write(std::span<const std::uint8_t> bytes, DeviceId device) {
        auto out = shared::Write::decode_own(device, body(bytes, write_kind));

        if (!out)
            throw std::runtime_error("malformed write record");

        return std::move(*out);
    }

    /// An `A` record's page of an answer. @throws std::runtime_error If malformed.
    static shared::Page answer(std::span<const std::uint8_t> bytes) {
        auto out = shared::AnswerFrame::read(bytes.subspan(1), 0);

        if (!out)
            throw std::runtime_error("malformed answer record");

        return std::move(*out);
    }

    /// A `P` record's count of records journaled before it to be sent to a full root. @throws std::runtime_error If
    /// malformed.
    static std::uint32_t snapshot_uploads(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, snapshot_kind));
        std::uint32_t skipped = 0, out = 0;

        if (!reader.value(skipped, number_width) || !reader.value(skipped, timeline_width) ||
            !reader.value(skipped, request_sequence_width) || !reader.value(out, number_width))
            throw std::runtime_error("malformed device snapshot");

        return out;
    }

    /**
     * A `P` record's snapshot; its state views `bytes`, its timeline events underway go into `ongoing`, each data as
     * many bytes as its type's (`Game::data_bytes`). @throws std::runtime_error If malformed.
     */
    template <class Game>
    static Snapshot snapshot(std::span<const std::uint8_t> bytes, const Game& game, bayou::OngoingEvents& ongoing) {
        const auto content = body(bytes, snapshot_kind);
        bayou::detail::PacketReader reader(content);
        Snapshot out;
        std::uint8_t count = 0;
        bool ok = reader.value(out.next_sequence, number_width) &&
                  reader.value(out.timeline_events, timeline_width) &&
                  reader.value(out.made, request_sequence_width) && reader.value(out.uploads, number_width) &&
                  reader.value(out.corrected, number_width) && reader.value(out.written_at, number_width) &&
                  reader.byte(count) && count <= bayou::Ongoing::max;
        ongoing.clear();

        for (std::uint8_t i = 0; ok && i < count; ++i) {
            bayou::Ongoing event;
            std::uint8_t started = 0;
            ok = reader.value(event.number, timeline_width) && reader.byte(event.type) && reader.byte(started) &&
                 started <= 1;
            const auto size = ok ? game.data_bytes(Game::Entry::Reaction, event.type) : std::nullopt;
            ok = size && *size <= reader.remaining();

            if (ok) {
                const auto data = reader.take(*size);
                event.started = started == 1;
                event.data.assign(data.begin(), data.end());
                ongoing.push_back(std::move(event));
            }
        }

        if (!ok || reader.remaining() > state_bytes)
            throw std::runtime_error("malformed device snapshot");

        out.ongoing = ongoing;
        out.state = content.last(reader.remaining());
        return out;
    }

  private:
    static std::span<const std::uint8_t> done(bool fits, const Bytes& out, std::size_t size) {
        if (!fits)
            throw std::runtime_error("partial-root record exceeds its bound");

        return std::span(out).first(size);
    }

    static std::span<const std::uint8_t> body(std::span<const std::uint8_t> bytes, std::uint8_t kind) {
        if (bytes.empty() || bytes[0] != kind)
            throw std::runtime_error("unexpected partial-root journal record");

        return bytes.subspan(1);
    }

    /// The values to the record's end: `size` bytes.
    static std::span<const std::uint8_t> rest(bayou::detail::PacketReader& reader, std::optional<std::size_t> size) {
        if (!size || reader.remaining() != *size)
            throw std::runtime_error("malformed partial-root journal record");

        return reader.rest();
    }
};

} // namespace bricks::tet::partial
