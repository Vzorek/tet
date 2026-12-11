#pragma once

#include "bricks/tet/codec.hpp"
#include "bricks/tet/partial/transactions.hpp"
#include "bricks/tet/shared/values.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/// A timeline event of the root: its number in the session, type and data at their widths.
struct TimelineEvent {
    std::uint32_t number = 0;
    std::uint8_t type = 0;
    std::vector<std::uint8_t> data{};
    bool operator==(const TimelineEvent&) const = default;
};

/// An LVar value a root rule read: the package's LVar slot and the value.
struct LvarRead {
    std::uint8_t slot = 0;
    std::uint32_t value = 0;
    bool operator==(const LvarRead&) const = default;
};

/**
 * @brief A root's `Q` (a device request it consumed) or `E` (a root event) record in the device journal.
 *
 * Each holds the LVar values its rule read, whether it applied, the timeline event count after it and the timeline
 * event it emitted, if any, so the timeline event list is part of the journal. A timeline event the session's timeline
 * could not take is kept, marked `refused`: it has no number and does not count, and replay refuses it again from the
 * mark. Values are at their widths with no counts, sized by the root class: a request's data by its rule (a
 * transaction report's `Report::bytes`), a root event's by its captures, the emitted timeline event's by its layout;
 * the sequence and the timeline count are u16s (docs/storage.md), an LVar value a u32, and
 * the reads keep their one-byte count. See docs/architecture.md and
 * docs/sessions.md.
 */
struct RootRecord {
    static constexpr std::uint8_t request_kind = 'Q';
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::size_t max_bytes = 4000;

    std::uint8_t kind = request_kind;
    DeviceId owner = 0;         ///< `Q` only: the device's 6-byte id.
    std::uint32_t sequence = 0; ///< `Q` only.
    std::uint32_t made = 0;     ///< `E` only: the session clock.
    std::uint8_t code = 0;      ///< The request type or the root event's code.
    std::vector<std::uint8_t> values{}; ///< The request's data, or the root event's recorded values.
    std::vector<LvarRead> reads{};
    bool applied = false;            ///< Whether its rule applied; a root event's always did.
    std::uint32_t timeline_events = 0;      ///< Timeline events pushed so far, this record's included.
    std::optional<TimelineEvent> emitted{}; ///< Its number is `timeline_events`, unless refused.
    bool refused = false;            ///< `emitted` did not fit the timeline: never pushed, number 0.

    /// Whether it emitted a timeline event that went into the timeline, numbered `timeline_events`.
    bool pushed() const {
        return emitted && !refused;
    }

    static bool is(std::span<const std::uint8_t> bytes) {
        return !bytes.empty() && (bytes[0] == request_kind || bytes[0] == event_kind);
    }

    /// The bytes, or nothing if they exceed `max_bytes` or a count exceeds 255.
    std::optional<std::vector<std::uint8_t>> encode() const {
        std::vector<std::uint8_t> bytes(max_bytes);
        const auto written = encode(bytes);
        return written ? std::optional(std::vector<std::uint8_t>(written->begin(), written->end())) : std::nullopt;
    }

    /// The bytes, into `out_bytes`; nothing if they do not fit it, a value its width or a count exceeds 255.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out_bytes) const {
        bayou::detail::PacketWriter out(out_bytes);
        out.byte(kind);

        if (kind == request_kind) {
            out.value(owner, device_id_bytes);
            out.value(sequence, request_sequence_width);
        } else {
            out.value(made, 4);
        }

        out.byte(code);
        out.bytes(values);
        out.value(reads.size(), 1);

        for (const auto& read : reads) {
            out.byte(read.slot);
            out.value(read.value, 4);
        }

        out.value(timeline_events, 2);
        out.byte((applied ? applied_flag : 0) | (emitted ? emitted_flag : 0) | (emitted && refused ? refused_flag : 0));

        if (emitted) {
            out.byte(emitted->type);
            out.bytes(emitted->data);
        }

        return out.written();
    }

    /// @throws std::runtime_error If the bytes are not a well-formed `Q` or `E` record of `game`.
    template <class Game> static RootRecord decode(std::span<const std::uint8_t> bytes, const Game& game) {
        bayou::detail::PacketReader in(bytes);
        RootRecord out;
        std::uint8_t count = 0;
        std::uint8_t flags = 0;
        in.byte(out.kind);

        if (out.kind != request_kind && out.kind != event_kind)
            throw std::runtime_error("unknown root journal record");

        if (out.kind == request_kind) {
            in.value(out.owner, device_id_bytes);
            in.value(out.sequence, request_sequence_width);
        } else {
            in.value(out.made, 4);
        }

        in.byte(out.code);
        out.values.resize(values_bytes(game, out.kind, out.code).value_or(0));
        in.bytes(out.values);
        in.byte(count);
        out.reads.resize(count);

        for (auto& read : out.reads) {
            in.byte(read.slot);
            in.value(read.value, 4);
        }

        in.value(out.timeline_events, 2);
        in.byte(flags);
        out.applied = flags & applied_flag;
        out.refused = flags & refused_flag;

        const auto known = applied_flag | emitted_flag | refused_flag;

        if (!values_bytes(game, out.kind, out.code) || (flags & ~known) ||
            ((flags & refused_flag) && !(flags & emitted_flag)))
            throw std::runtime_error("malformed root journal record");

        if (flags & emitted_flag) {
            out.emitted = TimelineEvent{.number = out.refused ? 0 : out.timeline_events};
            in.byte(out.emitted->type);
            out.emitted->data.resize(game.data_bytes(Game::Entry::Reaction, out.emitted->type).value_or(0));
            in.bytes(out.emitted->data);
        }

        if (!in.done())
            throw std::runtime_error("malformed root journal record");

        return out;
    }

  private:
    static constexpr std::uint8_t applied_flag = 1;
    static constexpr std::uint8_t emitted_flag = 2;
    static constexpr std::uint8_t refused_flag = 4;

    /// The bytes of a `kind` record's values for `code`: a request's or a report's data, or a root event's.
    template <class Game>
    static std::optional<std::size_t> values_bytes(const Game& game, std::uint8_t kind, std::uint8_t code) {
        if (kind == request_kind && code == Report::type)
            return Report::bytes;

        return kind == request_kind ? game.data_bytes(Game::Entry::Request, code)
                                    : game.record_bytes(Game::Entry::Event, code);
    }
};

/**
 * @brief A root's `P` snapshot: the root's own play at one record, a boot-time shortcut only.
 *
 * It grows with the owners heard, eight bytes each (a 6-byte id and a u16 sequence) after a u16 count; one that
 * outgrows a journal record stops the root (`RootPlay::oversized`). Its other counters are u32, but the timeline count
 * and the count of LVar slots read (at most 256), u16s.
 */
struct RootSnapshot {
    static constexpr std::uint8_t kind = 'P';
    static constexpr std::size_t owner_bytes = device_id_bytes + request_sequence_width;

    std::vector<std::uint8_t> state{}; ///< The root class's state bytes, last in the record.
    std::vector<std::pair<DeviceId, std::uint32_t>> owners{}; ///< Per device id, the last request sequence applied.
    std::vector<LvarRead> floors{};                                ///< Per LVar slot, the largest value read.
    std::uint32_t timeline_events = 0;
    std::uint32_t events = 0;  ///< Root events applied; seeds their random captures.
    std::uint32_t refused = 0; ///< Timeline events the timeline refused, for the organizer.

    /// The bytes, or nothing if they exceed `RootRecord::max_bytes`.
    std::optional<std::vector<std::uint8_t>> encode() const {
        std::vector<std::uint8_t> bytes(RootRecord::max_bytes);
        const auto written = encode(bytes);
        return written ? std::optional(std::vector<std::uint8_t>(written->begin(), written->end())) : std::nullopt;
    }

    /// The bytes, into `out_bytes`; nothing if they do not fit it.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out_bytes) const {
        bayou::detail::PacketWriter out(out_bytes);
        out.byte(kind);
        out.value(owners.size(), 2);

        for (const auto& [owner, sequence] : owners) {
            out.value(owner, device_id_bytes);
            out.value(sequence, request_sequence_width);
        }

        out.value(floors.size(), 2);

        for (const auto& floor : floors) {
            out.byte(floor.slot);
            out.value(floor.value, 4);
        }

        out.value(timeline_events, 2);
        out.value(events, 4);
        out.value(refused, 4);
        out.bytes(state);
        return out.written();
    }

    /// @throws std::runtime_error If the bytes are not a well-formed snapshot.
    static RootSnapshot decode(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != kind)
            throw std::runtime_error("not a root snapshot");

        bayou::detail::PacketReader in(bytes.subspan(1));
        RootSnapshot out;
        std::uint32_t owners = 0;
        std::uint32_t floors = 0;
        in.value(owners, 2);

        // Each device takes eight bytes: a corrupt count is refused before anything is allocated for it.
        if (owners > bytes.size() / owner_bytes)
            throw std::runtime_error("malformed root snapshot");

        out.owners.resize(owners);

        for (auto& [owner, sequence] : out.owners) {
            in.value(owner, device_id_bytes);
            in.value(sequence, request_sequence_width);
        }

        in.value(floors, 2);
        out.floors.resize(std::min<std::uint32_t>(floors, 256));

        for (auto& floor : out.floors) {
            in.byte(floor.slot);
            in.value(floor.value, 4);
        }

        in.value(out.timeline_events, 2);
        in.value(out.events, 4);
        in.value(out.refused, 4);
        const auto state = in.rest();
        out.state.assign(state.begin(), state.end());

        if (!in.done() || floors > 256 || out.state.size() > bayou::device_limits::state_bytes)
            throw std::runtime_error("malformed root snapshot");

        return out;
    }
};

/**
 * @brief A full root's `D` record: a device's record as it was admitted. Kind, the device's 6-byte id, then the record
 * as sent. See docs/full-root.md.
 */
struct DeviceRecord {
    static constexpr std::uint8_t kind = 'D';
    static constexpr std::size_t header_bytes = 1 + device_id_bytes;

    DeviceId device = 0;
    std::span<const std::uint8_t> record{};

    static bool is(std::span<const std::uint8_t> bytes) {
        return bytes.size() > header_bytes && bytes[0] == kind;
    }

    /// The bytes, into `out_bytes`; nothing if they do not fit it.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out_bytes) const {
        bayou::detail::PacketWriter out(out_bytes);
        out.byte(kind);
        out.value(device, device_id_bytes);
        out.bytes(record);
        return out.written();
    }

    /// Its record views `bytes`. @throws std::runtime_error If they are not a `D` record.
    static DeviceRecord decode(std::span<const std::uint8_t> bytes) {
        if (!is(bytes))
            throw std::runtime_error("not a device's record");

        DeviceRecord out;
        bayou::detail::PacketReader in(bytes.subspan(1));
        in.value(out.device, device_id_bytes);
        out.record = bytes.subspan(header_bytes);
        return out;
    }
};

/// A full root's `O` record: from here on `device` plays a new class, admitted again, and the root's view of it starts
/// over; its `D` records before this one were of its old class.
struct Restart {
    static constexpr std::uint8_t kind = 'O';
    static constexpr std::size_t bytes = 1 + device_id_bytes;

    DeviceId device = 0;

    static bool is(std::span<const std::uint8_t> in) {
        return in.size() == bytes && in[0] == kind;
    }

    /// The bytes, into `out_bytes`; nothing if they do not fit it.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out_bytes) const {
        bayou::detail::PacketWriter out(out_bytes);
        out.byte(kind);
        out.value(device, device_id_bytes);
        return out.written();
    }

    /// @throws std::runtime_error If `in` is not an `O` record.
    static Restart decode(std::span<const std::uint8_t> in) {
        if (!is(in))
            throw std::runtime_error("not a restart record");

        Restart out;
        bayou::detail::PacketReader reader(in.subspan(1));
        reader.value(out.device, device_id_bytes);
        return out;
    }
};

/// A full root's `J` record: what becomes of the conflicts of the event `device` made at session clock `when`
/// (`shared::Decision`; `Settle` is of no device).
struct Ruling {
    static constexpr std::uint8_t kind = 'J';

    shared::Decision decision = shared::Decision::Dismiss;
    DeviceId device = 0;
    std::uint32_t when = 0;

    /// The bytes, into `out_bytes`; nothing if they do not fit it.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out_bytes) const {
        bayou::detail::PacketWriter out(out_bytes);
        out.byte(kind);
        out.byte(static_cast<std::uint8_t>(decision));
        out.value(device, device_id_bytes);
        out.value(when, 4);
        return out.written();
    }

    /// @throws std::runtime_error If `bytes` are not a `J` record.
    static Ruling decode(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader in(bytes.subspan(1));
        Ruling out;
        in.value(out.decision, 1);
        in.value(out.device, device_id_bytes);
        in.value(out.when, 4);

        if (!in.done() || out.decision > shared::Decision::Settle)
            throw std::runtime_error("a malformed ruling in a root's journal");

        return out;
    }
};

} // namespace bricks::tet::partial
