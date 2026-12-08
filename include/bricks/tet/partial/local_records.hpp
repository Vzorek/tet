#pragma once

#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/outbox.hpp"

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
 * applied, `G` committed global values adopted, `X` pause corrections applied (`Correction`), `R` requests, `H` held
 * marks, `V` visits and `P` snapshots.
 *
 * Every game value is written at its declared width, little endian, with no length and no word count: the class
 * gives the size from the record's kind and its event code or type (`Game::record_bytes`), as
 * tet/docs/state-layout.md#records describes. Protocol integers have fixed widths too, each the narrowest its range
 * allows (tet/docs/state-layout.md#protocol-integers): event sequences, times and counters
 * u32, timeline numbers, a `C`'s period count and request sequences u16. An `E` holds an event's code and its recorded
 * values, in a pausable game after the u32 session clock at its creation (a `C` too, at its first period), an `L` a
 * timeline event's number, type, the device's game time when it applied it, whether the class's reaction applied, and
 * its data, then the physical values its reaction read, if it read them; the values of both run to the record's end. A
 * `C` holds the periods it encodes and one period's firings to the record's end, each a code and its recorded values.
 * A `G` holds the publication revision
 * adopted and the class's global field values after it, in field order. An `R` holds one request (sequence, type, data
 * bytes as they travel) and is the only record pushed with `should_sync`; one of type 0 is a transaction part's ending
 * (`Report`), which for a responder whose rule's action applied is followed by the physical values the rule read. An
 * `H`, a held mark, holds the 28-byte report of a part a giving responder accepted and has not ended: it applies
 * nothing, is never synced or sent, and a boot ends the part given up if no ending follows it.
 * A `V`, journaled by a host under a full root, holds a guest's event that a visit committed on its card: the
 * card's 6-byte id, the guest class's index, the card's event number and the card's state after it (the guest class's
 * state bytes) to the record's end; it changes nothing on the host (tet/docs/guests.md#the-hosts-record). A `P` holds
 * the device's own play (counters, the revision adopted, the number of the newest record that wrote a global field and
 * of the newest correction applied, then state bytes: the apparent state, with no transaction tables, which are RAM
 * only, and no LVar table). See tet/docs/partial-root-games.md#local-state-and-journal,
 * tet/docs/neighborhood-interactions.md#tick-merging and #the-transaction-protocol.
 */
struct LocalRecords {
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::uint8_t timeline_event_kind = 'L';
    static constexpr std::uint8_t request_kind = 'R';
    static constexpr std::uint8_t snapshot_kind = 'P';
    static constexpr std::uint8_t held_kind = 'H';
    static constexpr std::uint8_t run_kind = 'C';
    static constexpr std::uint8_t adoption_kind = 'G';
    static constexpr std::uint8_t visit_kind = 'V';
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
    /// Kind, the u32 sequence, the u16 timeline number and request count, the u32 revision, coverage, uploads and
    /// correction, then the state bytes.
    static constexpr std::size_t max_snapshot_bytes =
        1 + number_width + timeline_width + request_sequence_width + 4 * number_width + state_bytes;
    /// One record's bytes: the largest of a frame's and a snapshot's.
    static constexpr std::size_t buffer_bytes = std::max(max_record_bytes, max_snapshot_bytes);
    static_assert(1 + device_id_bytes + 1 + number_width + state_bytes <= max_record_bytes,
                  "a V record holds the largest state");

    struct Event {
        std::uint8_t code = 0;
        std::span<const std::uint8_t> values{};
        std::optional<std::uint32_t> created{}; ///< In a pausable game, the session clock when it was made.
    };

    struct TimelineEvent {
        std::uint32_t number = 0;
        std::uint8_t type = 0;
        std::uint32_t game_time = 0;
        bool reacted = false; ///< Whether the class's reaction applied: replay runs it only then.
        std::span<const std::uint8_t> data{};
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
        std::optional<std::uint32_t> created{}; ///< In a pausable game, the session clock at its first period.
    };

    /// Committed global values adopted: the publication's revision and the global fields' values, in field order.
    struct Adoption {
        std::uint32_t revision = 0;
        std::span<const std::uint8_t> values{};
    };

    struct Snapshot {
        std::uint32_t next_sequence = 1; ///< The next local event's sequence.
        std::uint32_t timeline_events = 0; ///< Timeline events applied.
        std::uint32_t made = 0;          ///< Requests made.
        std::uint32_t adopted = 0;       ///< The newest publication revision adopted.
        std::uint32_t covered = 0;       ///< The number of the newest own record that changed a global field.
        std::uint32_t uploads = 0; ///< Records journaled to be sent to a full root before this one (`RecordUplink`).
        std::uint32_t corrected = 0;           ///< The number of the newest pause correction applied.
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
        stamp(writer, event.created);
        writer.byte(event.code);
        writer.bytes(event.values);
        return done(writer.ok(), out, writer.size());
    }

    /// A run's bytes, into `out`; nothing if it exceeds one frame.
    static std::optional<std::span<const std::uint8_t>> encode(const Run& run, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        writer.byte(run_kind);
        stamp(writer, run.created);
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
        writer.byte(timeline_event.reacted ? 1 : 0);
        writer.bytes(timeline_event.data);
        return done(writer.ok(), out, writer.size());
    }

    /// An adoption's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const Adoption& adoption, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        writer.byte(adoption_kind);
        writer.value(adoption.revision, number_width);
        writer.bytes(adoption.values);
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
        writer.value(snapshot.adopted, number_width);
        writer.value(snapshot.covered, number_width);
        writer.value(snapshot.uploads, number_width);
        writer.value(snapshot.corrected, number_width);
        writer.bytes(snapshot.state);
        return snapshot.state.size() <= state_bytes ? writer.written() : std::nullopt;
    }

    /// An `E` record's event; its values view `bytes`. @throws std::runtime_error If malformed.
    template <class Game> static Event event(std::span<const std::uint8_t> bytes, const Game& game) {
        bayou::detail::PacketReader reader(body(bytes, event_kind));
        Event out;

        if (!created(reader, game, out.created) || !reader.byte(out.code))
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
        bool ok = created(reader, game, out.created) && reader.value(out.count, period_width) && out.count != 0;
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
            !reader.value(out.game_time, number_width) || !reader.byte(reacted) || reacted > 1)
            throw std::runtime_error("malformed timeline event record");

        // A reaction's inputs, its game time in the record's; the data alone when it did not react.
        out.reacted = reacted == 1;
        out.data = rest(reader, out.reacted ? game.input_bytes(Game::Entry::Reaction, out.type)
                                            : game.data_bytes(Game::Entry::Reaction, out.type));
        return out;
    }

    /// A `G` record's adoption; its values view `bytes`. @throws std::runtime_error If malformed.
    template <class Game> static Adoption adoption(std::span<const std::uint8_t> bytes, const Game& game) {
        bayou::detail::PacketReader reader(body(bytes, adoption_kind));
        Adoption out;
        std::size_t size = 0;

        for (std::size_t i = 0; i < game.field_count(); ++i)
            size += game.field(i).scope == bayou::FieldScope::Global ? game.placement(i).width : 0;

        if (!reader.value(out.revision, number_width))
            throw std::runtime_error("malformed adoption record");

        out.values = rest(reader, size);
        return out;
    }

    /// `state`'s global field values at their widths, in field order, into `out`.
    template <class Game>
    static std::span<const std::uint8_t> globals(const Game& game, const typename Game::State& state,
                                                 typename Game::State& out) {
        std::uint16_t size = 0;

        for (std::size_t i = 0; i < game.field_count(); ++i) {
            if (game.field(i).scope != bayou::FieldScope::Global)
                continue;

            const auto width = game.placement(i).width;
            bayou::store_value(out, {.offset = size, .width = width}, game.value(state, i));
            size = static_cast<std::uint16_t>(size + width);
        }

        return std::span(out).first(size);
    }

    /// Sets `state`'s global fields to an adoption's values.
    template <class Game> static void adopt(const Game& game, const Adoption& adoption, typename Game::State& state) {
        std::uint16_t at = 0;

        for (std::size_t i = 0; i < game.field_count(); ++i) {
            if (game.field(i).scope != bayou::FieldScope::Global)
                continue;

            const auto width = game.placement(i).width;
            game.assign(state, i, bayou::load_value(adoption.values, {.offset = at, .width = width}));
            at = static_cast<std::uint16_t>(at + width);
        }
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

    /// A `P` record's snapshot; its state views `bytes`. @throws std::runtime_error If malformed.
    static Snapshot snapshot(std::span<const std::uint8_t> bytes) {
        const auto content = body(bytes, snapshot_kind);
        bayou::detail::PacketReader reader(content);
        Snapshot out;
        const bool ok = reader.value(out.next_sequence, number_width) &&
                        reader.value(out.timeline_events, timeline_width) &&
                        reader.value(out.made, request_sequence_width) && reader.value(out.adopted, number_width) &&
                        reader.value(out.covered, number_width) && reader.value(out.uploads, number_width) &&
                        reader.value(out.corrected, number_width);

        if (!ok || reader.remaining() > state_bytes)
            throw std::runtime_error("malformed device snapshot");

        out.state = content.last(reader.remaining());
        return out;
    }

  private:
    /// A pausable game's `E` and `C` records begin with the session clock at their creation.
    static void stamp(bayou::detail::PacketWriter& writer, std::optional<std::uint32_t> created) {
        if (created)
            writer.value(*created, number_width);
    }

    template <class Game>
    static bool created(bayou::detail::PacketReader& reader, const Game& game, std::optional<std::uint32_t>& out) {
        if (!game.records_creation())
            return true;

        out = 0;
        return reader.value(*out, number_width);
    }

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
