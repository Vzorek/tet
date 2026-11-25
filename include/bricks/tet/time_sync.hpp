#pragma once

#include "bricks/tet/wire.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet {

/**
 * @brief One message of the time exchange.
 *
 * Wire format, little endian: 'C', u8 version, u8 kind, u64 requester, u64 sent, u64 time, u64 error.
 */
struct TimePacket {
    enum class Kind : std::uint8_t {
        Request = 1,
        Response = 2,
    };

    static constexpr std::uint64_t unknown_error = std::numeric_limits<std::uint64_t>::max();

    Kind kind;
    std::uint64_t requester;             ///< Who asked.
    std::uint64_t sent;                  ///< Requester's local time of the request, echoed in the response.
    std::uint64_t time = 0;              ///< Sender's game clock, 0 if unknown.
    std::uint64_t error = unknown_error; ///< How wrong the sender's game clock may be.
};

namespace detail {

constexpr std::uint8_t time_magic = 'C';
constexpr std::uint8_t time_version = 1;

} // namespace detail

inline std::vector<std::uint8_t> encode(const TimePacket& packet) {
    std::vector<std::uint8_t> out{detail::time_magic, detail::time_version, static_cast<std::uint8_t>(packet.kind)};
    detail::put(out, packet.requester, 8);
    detail::put(out, packet.sent, 8);
    detail::put(out, packet.time, 8);
    detail::put(out, packet.error, 8);
    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline TimePacket decode_time(std::span<const std::uint8_t> bytes) {
    detail::Reader in{bytes};

    if (in.get(1) != detail::time_magic || in.get(1) != detail::time_version)
        throw std::runtime_error("unknown time packet format");

    TimePacket out{};
    const auto kind = in.get(1);

    if (kind != static_cast<std::uint8_t>(TimePacket::Kind::Request) &&
        kind != static_cast<std::uint8_t>(TimePacket::Kind::Response))
        throw std::runtime_error("unknown time packet kind");

    out.kind = static_cast<TimePacket::Kind>(kind);
    out.requester = in.get(8);
    out.sent = in.get(8);
    out.time = in.get(8);
    out.error = in.get(8);

    constexpr std::uint64_t limit = std::uint64_t{1} << 60;

    if (in.remaining() != 0 || out.time > limit || out.sent > limit ||
        (out.time == 0) != (out.error == TimePacket::unknown_error) || (out.time != 0 && out.error > limit))
        throw std::runtime_error("invalid time packet");

    return out;
}

/**
 * @brief Game clock in milliseconds, distributed from the root by an NTP-like exchange.
 *
 * A device asks its neighbours; the round trip bounds the error of each answer. Answers add
 * that to the neighbour's own error, so the lowest error found always leads back to the root.
 */
class TimeSync {
  public:
    explicit TimeSync(std::uint64_t id) : m_id(id) {}

    bool synchronized() const {
        return m_reference || m_error != TimePacket::unknown_error;
    }

    std::uint64_t now(std::uint64_t local_ms) const {
        const auto time = static_cast<std::int64_t>(local_ms) + m_offset;
        return time < 1 ? 1 : static_cast<std::uint64_t>(time);
    }

    /**
     * @brief Time to stamp an event with: 0 while the clock is unknown.
     */
    std::uint64_t stamp(std::uint64_t local_ms) const {
        return synchronized() ? now(local_ms) : 0;
    }

    /**
     * @brief How wrong the clock may be. Grows with time since the last exchange.
     */
    std::uint64_t error(std::uint64_t local_ms) const {
        if (m_reference)
            return 0;

        if (!synchronized())
            return TimePacket::unknown_error;

        return m_error + (local_ms - m_sampled_ms) * s_drift_ppm / 1'000'000;
    }

    /**
     * @brief Root: define the game clock, unless a neighbour already knew it.
     * @param earliest A time known to have passed.
     */
    void become_reference(std::uint64_t earliest, std::uint64_t local_ms) {
        if (!synchronized() && earliest > now(local_ms))
            m_offset = static_cast<std::int64_t>(earliest) - static_cast<std::int64_t>(local_ms);

        m_reference = true;
    }

    /**
     * @brief Stop defining the game clock: another root does now.
     */
    void resign() {
        if (!m_reference)
            return;

        m_reference = false;
        m_error = TimePacket::unknown_error;
        m_samples = 0;
    }

    /**
     * @brief The request to broadcast, if one is due.
     */
    std::optional<TimePacket> poll(std::uint64_t local_ms) {
        if (local_ms < m_next_request_ms)
            return std::nullopt;

        const bool settled = m_samples >= s_initial_samples || m_reference;
        m_next_request_ms = local_ms + (settled ? s_period_ms : s_initial_period_ms);
        m_requested_ms = local_ms;

        return TimePacket{TimePacket::Kind::Request, m_id, local_ms, stamp(local_ms), error(local_ms)};
    }

    /**
     * @brief Handle a time packet.
     * @return The response to broadcast, if any.
     */
    std::optional<TimePacket> receive(const TimePacket& packet, std::uint64_t local_ms) {
        if (packet.kind == TimePacket::Kind::Request)
            return answer(packet, local_ms);

        take_sample(packet, local_ms);
        return std::nullopt;
    }

  private:
    static constexpr std::uint64_t s_drift_ppm = 50;
    static constexpr std::uint64_t s_initial_period_ms = 250;
    static constexpr std::uint64_t s_period_ms = 10'000;
    static constexpr unsigned s_initial_samples = 4;

    std::uint64_t m_id;
    std::int64_t m_offset = 0; ///< Game clock minus local clock.
    std::uint64_t m_error = TimePacket::unknown_error;
    std::uint64_t m_sampled_ms = 0;
    std::optional<std::uint64_t> m_requested_ms;
    std::uint64_t m_next_request_ms = 0;
    unsigned m_samples = 0;
    bool m_reference = false;

    /// Only devices that can help answer, so a settled network stays quiet.
    std::optional<TimePacket> answer(const TimePacket& request, std::uint64_t local_ms) const {
        if (!synchronized() || request.requester == m_id)
            return std::nullopt;

        const auto own_error = error(local_ms);
        const bool better = own_error < request.error;
        const bool ahead = request.time != 0 && now(local_ms) > request.time + request.error + own_error;

        if (!better && !ahead)
            return std::nullopt;

        return TimePacket{TimePacket::Kind::Response, request.requester, request.sent, now(local_ms), own_error};
    }

    void take_sample(const TimePacket& response, std::uint64_t local_ms) {
        if (response.requester != m_id || response.time == 0 || response.sent != m_requested_ms)
            return;

        // The answer was made halfway through the round trip, give or take half of it.
        const auto round_trip = local_ms - response.sent;
        const auto offset = static_cast<std::int64_t>(response.time) + static_cast<std::int64_t>(round_trip / 2) -
                            static_cast<std::int64_t>(local_ms);
        const auto sample_error = response.error + round_trip / 2 + 1;

        if (!should_adopt(offset, sample_error, local_ms))
            return;

        m_offset = offset;
        m_error = sample_error;
        m_sampled_ms = local_ms;
        ++m_samples;
    }

    /// Contradicting clocks mean that one lost time in a restart, so the later one is right.
    bool should_adopt(std::int64_t offset, std::uint64_t sample_error, std::uint64_t local_ms) const {
        if (!synchronized())
            return true;

        const auto own_error = error(local_ms);
        const auto ahead = offset - m_offset;
        const auto tolerance = static_cast<std::int64_t>(own_error + sample_error);

        if (ahead > tolerance)
            return true;

        return ahead >= -tolerance && sample_error < own_error;
    }
};

} // namespace bricks::tet
