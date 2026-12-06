#pragma once

#include "bricks/tet/bayou/codec.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/// A timeline event of the root: its number in the run, type and data.
struct TimelineEvent {
    std::uint32_t number = 0;
    std::uint8_t type = 0;
    std::vector<std::uint32_t> data{};
    bool operator==(const TimelineEvent&) const = default;
};

/// An LVar value a root rule read: the package's LVar slot and the value.
struct LvarRead {
    std::uint8_t slot = 0;
    std::uint32_t value = 0;
    bool operator==(const LvarRead&) const = default;
};

namespace detail {

/// Varints into a caller's buffer; a value that does not fit, or a count over 255, fails it.
class RootWriter {
  public:
    explicit RootWriter(std::span<std::uint8_t> out) : m_bytes(out), m_writer(out) {}

    void byte(std::uint8_t value) {
        m_ok = m_ok && m_writer.byte(value);
    }

    void number(std::uint32_t value) {
        m_ok = m_ok && m_writer.number(value);
    }

    void id(DeviceId value) {
        m_ok = m_ok && m_writer.id(value);
    }

    void count(std::size_t value) {
        byte(static_cast<std::uint8_t>(value));

        if (value > 255)
            m_ok = false;
    }

    void words(std::span<const std::uint32_t> values) {
        count(values.size());

        for (const auto value : values)
            number(value);
    }

    /// The bytes written, a prefix of the buffer.
    std::optional<std::span<const std::uint8_t>> done() const {
        if (!m_ok)
            return std::nullopt;

        return m_bytes.first(m_writer.size());
    }

  private:
    std::span<std::uint8_t> m_bytes;
    bayou::detail::PacketWriter m_writer;
    bool m_ok = true;
};

class RootReader {
  public:
    explicit RootReader(std::span<const std::uint8_t> bytes) : m_reader(bytes) {}

    std::uint8_t byte() {
        std::uint8_t out = 0;
        m_ok = m_ok && m_reader.byte(out);
        return out;
    }

    std::uint32_t number() {
        std::uint32_t out = 0;
        m_ok = m_ok && m_reader.number(out);
        return out;
    }

    DeviceId id() {
        DeviceId out = 0;
        m_ok = m_ok && m_reader.id(out);
        return out;
    }

    std::vector<std::uint32_t> words() {
        std::vector<std::uint32_t> out(byte());

        for (auto& value : out)
            value = number();

        return out;
    }

    /// The bytes left, which a record's last part takes whole.
    std::vector<std::uint8_t> rest() {
        std::vector<std::uint8_t> out(m_reader.remaining());

        for (auto& value : out)
            value = byte();

        return out;
    }

    void finish() const {
        if (!m_ok || !m_reader.done())
            throw std::runtime_error("malformed root journal record");
    }

  private:
    bayou::detail::PacketReader m_reader;
    bool m_ok = true;
};

} // namespace detail

/**
 * @brief A root's `Q` (a device request it consumed) or `E` (a root event) record in the device journal.
 *
 * Each holds the LVar values its rule read, whether it applied, the timeline event count after it and the timeline
 * event it emitted, if any, so the timeline event list is part of the journal. A timeline event the run's timeline
 * could not take is kept, marked `refused`: it has no number and does not count, and replay refuses it again from the
 * mark. See tet/docs/partial-root-games.md#4-root-runtime and tet/docs/distribution.md#the-timeline.
 */
struct RootRecord {
    static constexpr std::uint8_t request_kind = 'Q';
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::size_t max_bytes = 4000;

    std::uint8_t kind = request_kind;
    DeviceId owner = 0;         ///< `Q` only: the device's 6-byte id.
    std::uint32_t sequence = 0; ///< `Q` only.
    std::uint8_t code = 0;      ///< The request type or the root event's code.
    std::vector<std::uint32_t> words{};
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

    /// The bytes, into `out_bytes`; nothing if they do not fit it or a count exceeds 255.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out_bytes) const {
        detail::RootWriter out(out_bytes);
        out.byte(kind);

        if (kind == request_kind) {
            out.id(owner);
            out.number(sequence);
        }

        out.byte(code);
        out.words(words);
        out.count(reads.size());

        for (const auto& read : reads) {
            out.byte(read.slot);
            out.number(read.value);
        }

        out.number(timeline_events);
        out.byte((applied ? applied_flag : 0) | (emitted ? emitted_flag : 0) | (emitted && refused ? refused_flag : 0));

        if (emitted) {
            out.byte(emitted->type);
            out.words(emitted->data);
        }

        return out.done();
    }

    /// @throws std::runtime_error If the bytes are not a well-formed `Q` or `E` record.
    static RootRecord decode(std::span<const std::uint8_t> bytes) {
        detail::RootReader in(bytes);
        RootRecord out{.kind = in.byte()};

        if (out.kind != request_kind && out.kind != event_kind)
            throw std::runtime_error("unknown root journal record");

        if (out.kind == request_kind) {
            out.owner = in.id();
            out.sequence = in.number();
        }

        out.code = in.byte();
        out.words = in.words();
        out.reads.resize(in.byte());

        for (auto& read : out.reads) {
            read.slot = in.byte();
            read.value = in.number();
        }

        out.timeline_events = in.number();
        const auto flags = in.byte();
        out.applied = flags & applied_flag;

        const auto known = applied_flag | emitted_flag | refused_flag;

        if ((flags & ~known) || ((flags & refused_flag) && !(flags & emitted_flag)))
            throw std::runtime_error("malformed root journal record");

        out.refused = flags & refused_flag;

        if (flags & emitted_flag) {
            out.emitted = TimelineEvent{.number = out.refused ? 0 : out.timeline_events, .type = in.byte()};
            out.emitted->data = in.words();
        }

        in.finish();
        return out;
    }

  private:
    static constexpr std::uint8_t applied_flag = 1;
    static constexpr std::uint8_t emitted_flag = 2;
    static constexpr std::uint8_t refused_flag = 4;
};

/**
 * @brief A root's `P` snapshot: the root's own play at one record, a boot-time shortcut only.
 *
 * It grows with the owners heard; one that outgrows a journal record stops the root (`RootPlay::oversized`).
 */
struct RootSnapshot {
    static constexpr std::uint8_t kind = 'P';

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
        detail::RootWriter out(out_bytes);
        out.byte(kind);
        out.number(static_cast<std::uint32_t>(owners.size()));

        for (const auto& [owner, sequence] : owners) {
            out.id(owner);
            out.number(sequence);
        }

        out.number(static_cast<std::uint32_t>(floors.size()));

        for (const auto& floor : floors) {
            out.byte(floor.slot);
            out.number(floor.value);
        }

        out.number(timeline_events);
        out.number(events);
        out.number(refused);

        for (const auto byte : state)
            out.byte(byte);

        return out.done();
    }

    /// @throws std::runtime_error If the bytes are not a well-formed snapshot.
    static RootSnapshot decode(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != kind)
            throw std::runtime_error("not a root snapshot");

        detail::RootReader in(bytes.subspan(1));
        RootSnapshot out;
        const auto owners = in.number();

        // Each device takes at least seven bytes: a corrupt count is refused before anything is allocated for it.
        if (owners > bytes.size() / 7)
            throw std::runtime_error("malformed root snapshot");

        for (std::uint32_t i = 0; i < owners; ++i) {
            const auto owner = in.id();
            out.owners.emplace_back(owner, in.number());
        }

        const auto floors = in.number();

        for (std::uint32_t i = 0; i < floors && i < 256; ++i) {
            const auto slot = in.byte();
            out.floors.push_back({slot, in.number()});
        }

        out.timeline_events = in.number();
        out.events = in.number();
        out.refused = in.number();
        out.state = in.rest();
        in.finish();

        if (out.state.size() > bayou::device_limits::state_bytes)
            throw std::runtime_error("malformed root snapshot");

        return out;
    }
};

} // namespace bricks::tet::partial
