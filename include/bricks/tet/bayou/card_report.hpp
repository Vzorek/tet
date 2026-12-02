#pragma once

#include "bricks/tet/bayou/limits.hpp"

#include <array>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <tuple>

namespace bricks::tet::bayou {

/**
 * @brief A reader's report of one card event, stored as an operation of the reader's own owner history.
 *
 * The report travels and is kept like the reader's own events: in its journal until the root commits it. Replay of
 * the reader's history and the root's replay treat it as a no-op: a report is never executed against any state.
 *
 * Payload: word 0 is `marker | state_only (b24) | class code (b16..23) | executing host (b0..15)`, then the card id,
 * the card event number and the card event's payload words. Event codes never set b31, so no event is a report.
 * See tet/docs/proxied-devices.md#reports.
 */
struct CardReport {
    static constexpr std::uint32_t marker = 0x8000'0000;
    static constexpr std::uint32_t state_only_flag = 0x0100'0000;
    static constexpr std::size_t header_words = 3;

    std::uint32_t class_id = 0;
    std::uint32_t host = 0; ///< Owner id of the reader that executed the event, not necessarily the reporter.
    std::uint32_t card = 0;
    std::uint32_t number = 0;
    bool recorded = true; ///< The card keeps the event in its ring until the root confirms it.
    std::array<std::uint32_t, device_limits::card_payload_words> payload{};

    static bool marks(std::uint32_t first_word) {
        return (first_word & marker) != 0;
    }

    template <class Payload> std::optional<Payload> encode() const {
        static_assert(std::tuple_size_v<Payload> >= header_words + device_limits::card_payload_words);

        if (class_id == 0 || class_id > 0xff || host > 0xffff || number == 0)
            return std::nullopt;

        Payload out{};
        out[0] = marker | (recorded ? 0 : state_only_flag) | class_id << 16 | host;
        out[1] = card;
        out[2] = number;

        for (std::size_t i = 0; i < payload.size(); ++i)
            out[header_words + i] = payload[i];

        return out;
    }

    template <class Payload> static std::optional<CardReport> decode(const Payload& in) {
        if (!marks(in[0]) || (in[0] & 0x7e00'0000) || in[2] == 0)
            return std::nullopt;

        CardReport out{.class_id = (in[0] >> 16) & 0xff,
                       .host = in[0] & 0xffff,
                       .card = in[1],
                       .number = in[2],
                       .recorded = (in[0] & state_only_flag) == 0};

        for (std::size_t i = 0; i < out.payload.size(); ++i)
            out.payload[i] = in[header_words + i];

        for (std::size_t i = header_words + out.payload.size(); i < in.size(); ++i) {
            if (in[i] != 0)
                return std::nullopt;
        }

        if (out.class_id == 0 || out.payload[0] == 0)
            return std::nullopt;

        return out;
    }

    bool operator==(const CardReport&) const = default;
};

} // namespace bricks::tet::bayou
