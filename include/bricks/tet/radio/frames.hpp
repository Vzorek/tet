#pragma once

#include "bricks/tet/codec.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

/**
 * The frames every game type sends between its residents and the root (docs/radio.md): `0xc1` uplink, a resident's
 * unacknowledged events, and `0xc2` acks. Each fits one Disnet datagram; numbers are varints, as in the rest of tet.
 */
namespace bricks::tet {

/// One Disnet datagram.
inline constexpr std::size_t frame_bytes = bayou::link_datagram_bytes;

/// Bytes of `value` as a varint.
constexpr std::size_t varint_bytes(std::uint32_t value) {
    std::size_t bytes = 1;

    for (; value >= 128; value >>= 7)
        ++bytes;

    return bytes;
}

inline constexpr std::size_t session_bytes = 5;      ///< A session id, worst case.
inline constexpr std::size_t sequence_bytes = 5; ///< A sequence or timeline event number, worst case.

/**
 * @brief `0xc1`: a device's unacknowledged events from `first` on, by Flood to the root, named by its 6-byte id and its
 * owner number, the root's number of its admission (0 where the game type has none to give).
 *
 * Each event is its length as a varint and its bytes, which only the game type reads: a request of a game with a
 * partial root, a Bayou operation. Reading keeps views into the frame's bytes.
 */
struct UplinkFrame {
    static constexpr std::uint8_t tag = 0xc1;
    /// Tag, session, device id, owner number, first sequence and the event count, worst case.
    static constexpr std::size_t header_bytes = 1 + session_bytes + device_id_bytes + sequence_bytes + sequence_bytes + 1;
    /// The most bytes one event has: alone in a frame, after its length's two bytes.
    static constexpr std::size_t max_event_bytes = frame_bytes - header_bytes - 2;
    /// Events of one frame: a frame of more is refused, and a sender stops there. Far above the 8 requests an outbox
    /// holds, and it keeps the views of a read frame at 1 KiB (2 KiB on a 64-bit host).
    static constexpr std::size_t max_events = 128;
    static_assert(max_event_bytes < 16'384, "an event's length takes at most two varint bytes");

    std::uint32_t session = 0;
    DeviceId owner = 0;
    std::uint32_t epoch = 0; ///< The owner number of the admission its events belong to.
    std::uint32_t first = 0; ///< Sequence of the first event; the others follow it.
    std::uint8_t count = 0;
    std::array<std::span<const std::uint8_t>, max_events> events{};

    std::span<const std::span<const std::uint8_t>> entries() const {
        return std::span(events).first(count);
    }

    static std::optional<UplinkFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        UplinkFrame out;

        if (!reader.number(out.session) || !reader.value(out.owner, device_id_bytes) || out.owner == 0 || !reader.number(out.epoch) ||
            !reader.number(out.first) ||
            out.first == 0 || !reader.byte(out.count) || out.count > max_events)
            return std::nullopt;

        for (std::size_t i = 0; i < out.count; ++i) {
            std::uint32_t length = 0;

            if (!reader.number(length) || length == 0 || length > reader.remaining())
                return std::nullopt;

            const auto at = bytes.size() - reader.remaining();
            out.events[i] = bytes.subspan(at, length);
            reader = bayou::detail::PacketReader(bytes.subspan(at + length));
        }

        if (!reader.done())
            return std::nullopt;

        return out;
    }
};

/**
 * @brief `0xc2`: the root's acknowledgements, per device and owner number the highest event sequence it holds.
 */
struct AckFrame {
    static constexpr std::uint8_t tag = 0xc2;
    static constexpr std::size_t header_bytes = 1 + session_bytes + 1;
    static constexpr std::size_t entry_bytes = device_id_bytes + sequence_bytes + sequence_bytes;
    static constexpr std::size_t max_owners = (frame_bytes - header_bytes) / entry_bytes;
    static_assert(header_bytes + max_owners * entry_bytes <= frame_bytes);

    struct Acked {
        DeviceId owner = 0;
        std::uint32_t sequence = 0;
        std::uint32_t epoch = 0; ///< The owner number of the admission, as the uplink frame said.
        bool operator==(const Acked&) const = default;
    };

    std::uint32_t session = 0;
    std::uint8_t count = 0;
    std::array<Acked, max_owners> acked{};

    std::span<const Acked> entries() const {
        return std::span(acked).first(count);
    }

    bool add(Acked entry) {
        if (count == max_owners || entry.owner == 0 || entry.owner > max_device_id)
            return false;

        acked[count++] = entry;
        return true;
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        bool fits = writer.byte(tag) && writer.number(session) && writer.byte(count);

        for (const auto& entry : entries())
            fits = fits && writer.value(entry.owner, device_id_bytes) && writer.number(entry.epoch) &&
                   writer.number(entry.sequence);

        if (!fits)
            return std::nullopt;

        return writer.size();
    }

    static std::optional<AckFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        AckFrame out;
        std::uint8_t entries = 0;

        if (!reader.number(out.session) || !reader.byte(entries) || entries > max_owners)
            return std::nullopt;

        for (std::size_t i = 0; i < entries; ++i) {
            Acked entry;

            if (!reader.value(entry.owner, device_id_bytes) || !reader.number(entry.epoch) ||
                !reader.number(entry.sequence) || !out.add(entry))
                return std::nullopt;
        }

        if (!reader.done())
            return std::nullopt;

        return out;
    }
};

} // namespace bricks::tet
