#pragma once

#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/bayou/limits.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bricks::tet::bayou {

/// A full root's payload's second byte: what the first is (an event's code, a timeline event's type, a guest class's
/// code) and what follows (tet/docs/state-layout.md#payloads).
enum class PayloadMark : std::uint8_t { Event, Run, TimelineEvent, CardReport, CardState };

/**
 * @brief A host's report of one card event, stored as an operation of the host's own owner history.
 *
 * The report travels and is kept like the host's own events: in its journal until the root commits it. Replay of
 * the host's history and the root's replay treat it as a no-op: a report is never executed against any state.
 *
 * It carries the card's ring entry as the card holds it, the event's code byte and recorded values at the guest
 * class's widths, padded with zeros: neither the host nor the root reads them. Payload: the class code, the mark
 * (`CardState` for an event the card does not keep), the u16 executing host, the u32 card id and card event number,
 * then the entry's bytes. See tet/docs/guests.md#reports.
 */
struct CardReport {
    static constexpr std::size_t header_bytes = 12;

    std::uint8_t class_id = 0;
    std::uint16_t host = 0; ///< Owner id of the host that executed the event, not necessarily the reporter.
    std::uint32_t card = 0;
    std::uint32_t number = 0;
    bool recorded = true; ///< The card keeps the event in its ring until the root confirms it.
    std::array<std::uint8_t, device_limits::card_entry_bytes> entry{}; ///< The ring entry's bytes, its code first.

    template <std::size_t Bytes> static bool marks(const std::array<std::uint8_t, Bytes>& payload) {
        return payload[1] == static_cast<std::uint8_t>(PayloadMark::CardReport) ||
               payload[1] == static_cast<std::uint8_t>(PayloadMark::CardState);
    }

    template <std::size_t Bytes> std::optional<std::array<std::uint8_t, Bytes>> encode() const {
        static_assert(Bytes >= header_bytes + device_limits::card_entry_bytes);

        if (class_id == 0 || number == 0 || entry[0] == 0)
            return std::nullopt;

        std::array<std::uint8_t, Bytes> out{};
        detail::PacketWriter writer(out);
        writer.byte(class_id);
        writer.byte(static_cast<std::uint8_t>(recorded ? PayloadMark::CardReport : PayloadMark::CardState));
        writer.value(host, 2);
        writer.value(card, 4);
        writer.value(number, 4);
        writer.bytes(entry);
        return out;
    }

    template <std::size_t Bytes> static std::optional<CardReport> decode(const std::array<std::uint8_t, Bytes>& in) {
        if (!marks(in))
            return std::nullopt;

        detail::PacketReader reader(in);
        CardReport out{.recorded = in[1] == static_cast<std::uint8_t>(PayloadMark::CardReport)};
        std::uint8_t mark = 0;
        reader.byte(out.class_id);
        reader.byte(mark);
        reader.value(out.host, 2);
        reader.value(out.card, 4);
        reader.value(out.number, 4);
        reader.bytes(out.entry);
        const auto rest = reader.rest();

        if (!reader.ok() || out.class_id == 0 || out.number == 0 || out.entry[0] == 0 ||
            std::ranges::any_of(rest, [](std::uint8_t byte) { return byte != 0; }))
            return std::nullopt;

        return out;
    }

    bool operator==(const CardReport&) const = default;
};

} // namespace bricks::tet::bayou
