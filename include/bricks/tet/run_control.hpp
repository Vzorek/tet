#pragma once

#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet {

/**
 * @brief When a run was running, as alternating start and pause times.
 *
 * A run loads paused, so even indices are starts and odd indices are pauses.
 */
struct Timeline {
    static constexpr std::size_t max_boundaries = 32; ///< Keeps the register in one frame.
    /// Operator starts and pauses stop here, keeping two boundaries for a root restart's pause and the start after it.
    static constexpr std::size_t operator_boundaries = max_boundaries - 2;

    std::vector<std::uint64_t> _boundaries; ///< Strictly ascending game clock times, nonzero.

    bool valid() const {
        return _boundaries.size() <= max_boundaries && (_boundaries.empty() || _boundaries.front() != 0) &&
               std::adjacent_find(_boundaries.begin(), _boundaries.end(), std::greater_equal<>{}) == _boundaries.end();
    }

    bool running() const {
        return _boundaries.size() % 2 == 1;
    }

    /**
     * @brief Whether the run was running at a time. An unknown time (0) counts as running.
     */
    bool running_at(std::uint64_t time) const {
        if (time == 0)
            return true;

        const auto passed = std::upper_bound(_boundaries.begin(), _boundaries.end(), time) - _boundaries.begin();
        return passed % 2 == 1;
    }

    /**
     * @brief Game time at a time: for how long the run had been running.
     */
    std::uint64_t elapsed(std::uint64_t time) const {
        std::uint64_t out = 0;

        for (std::size_t i = 0; i < _boundaries.size() && _boundaries[i] < time; i += 2) {
            const bool ended = i + 1 < _boundaries.size() && _boundaries[i + 1] < time;
            out += (ended ? _boundaries[i + 1] : time) - _boundaries[i];
        }

        return out;
    }

    /**
     * @brief Start or pause, depending on the current phase.
     * @throws std::runtime_error If the run has been paused too often.
     */
    void toggle(std::uint64_t time) {
        if (_boundaries.size() == max_boundaries)
            throw std::runtime_error("too many pauses in one run");

        const auto earliest = _boundaries.empty() ? 1 : _boundaries.back() + 1;

        if (!_boundaries.empty() && time > earliest + std::numeric_limits<std::uint32_t>::max() - 1)
            throw std::runtime_error("run lasted too long");

        _boundaries.push_back(std::max(time, earliest));
    }

    bool operator==(const Timeline&) const = default;
};

/**
 * @brief What the network plays. Written only by the root; the highest `seq` wins.
 *
 * Wire format, little endian: 'R', u8 version, u64 seq, u64 session, u64 run, u64 root,
 * u8 boundaries, the first as u64 and the others as u32 differences.
 */
struct Register {
    std::uint64_t seq = 0; ///< Zero before the first command.
    std::uint64_t session = 0;
    std::uint64_t run = 0;  ///< One loading of the session.
    std::uint64_t root = 0; ///< The root the session is bound to, the only one that may command it.
    Timeline timeline;

    bool operator==(const Register&) const = default;
};

/**
 * @brief A register as sent to other devices, with the sender's clock and, in mini games, its notification head.
 *
 * Wire format: the register, then u64 time, little endian, 0 if unknown; then the head as a varint, the highest
 * notification number the sender knows of in this run (tet/docs/mini-root-games.md#notification-catch-up). A packet
 * that ends after the time has head 0.
 */
struct RegisterPacket {
    /// Bytes at `Timeline::max_boundaries` (180): header, seq, session, run and root, the count, the first boundary
    /// and the others as u32 differences, the time, then the head at its widest.
    static constexpr std::size_t max_bytes = 2 + 4 * 8 + 1 + 8 + (Timeline::max_boundaries - 1) * 4 + 8 + 5;
    static_assert(max_bytes == 180);

    Register state;
    std::uint64_t time = 0;
    std::uint32_t head = 0;
};

/**
 * @brief The root's clock and the register it held then: sent by the root, passed on unchanged by other boards.
 *
 * It tells a board with the same register the root's timeline up to `time`; see tet/docs/runtime.md#paused-events.
 * Wire format, little endian: 'T', u8 version, u64 root, u64 run, u64 seq, u64 time; 34 bytes.
 */
struct ClockAnnouncement {
    std::uint64_t root = 0;
    std::uint64_t run = 0;
    std::uint64_t seq = 0;
    std::uint64_t time = 0; ///< The root's session clock, never 0.

    bool operator==(const ClockAnnouncement&) const = default;
};

namespace detail {

constexpr std::uint8_t register_magic = 'R';
constexpr std::uint8_t register_version = 2;
constexpr std::uint8_t clock_magic = 'T';
constexpr std::uint8_t clock_version = 1;

} // namespace detail

inline std::vector<std::uint8_t> encode(const ClockAnnouncement& announcement) {
    std::vector<std::uint8_t> out{detail::clock_magic, detail::clock_version};
    detail::put(out, announcement.root, 8);
    detail::put(out, announcement.run, 8);
    detail::put(out, announcement.seq, 8);
    detail::put(out, announcement.time, 8);
    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline ClockAnnouncement decode_clock_announcement(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != detail::clock_magic || in.get(1) != detail::clock_version)
        throw std::runtime_error("unknown clock announcement format");

    ClockAnnouncement out{.root = in.get(8), .run = in.get(8), .seq = in.get(8), .time = in.get(8)};

    if (in.remaining() != 0 || out.root == 0 || out.run == 0 || out.run > UINT32_MAX || out.seq == 0 || out.time == 0 ||
        out.time > std::uint64_t{1} << 60)
        throw std::runtime_error("invalid clock announcement");

    return out;
}

inline std::vector<std::uint8_t> encode(const Register& state) {
    std::vector<std::uint8_t> out{detail::register_magic, detail::register_version};
    detail::put(out, state.seq, 8);
    detail::put(out, state.session, 8);
    detail::put(out, state.run, 8);
    detail::put(out, state.root, 8);

    const auto& boundaries = state.timeline._boundaries;
    detail::put(out, boundaries.size(), 1);

    for (std::size_t i = 0; i < boundaries.size(); ++i) {
        if (i == 0)
            detail::put(out, boundaries[0], 8);
        else
            detail::put(out, boundaries[i] - boundaries[i - 1], 4);
    }

    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Register decode_register(detail::Reader& in) {

    if (in.get(1) != detail::register_magic || in.get(1) != detail::register_version)
        throw std::runtime_error("unknown register format");

    Register out;
    out.seq = in.get(8);
    out.session = in.get(8);
    out.run = in.get(8);
    out.root = in.get(8);

    const auto count = in.get(1);

    for (std::uint64_t i = 0; i < count; ++i) {
        auto& boundaries = out.timeline._boundaries;
        boundaries.push_back(i == 0 ? in.get(8) : boundaries.back() + in.get(4));
    }

    if (out.seq == 0 || out.root == 0 || !out.timeline.valid())
        throw std::runtime_error("invalid register");

    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Register decode_register(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};
    auto out = decode_register(in);

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in a register");

    return out;
}

inline std::vector<std::uint8_t> encode(const RegisterPacket& packet) {
    auto out = encode(packet.state);
    detail::put(out, packet.time, 8);

    for (auto head = packet.head; ; head >>= 7) {
        out.push_back(static_cast<std::uint8_t>((head & 127u) | (head >= 128 ? 128u : 0u)));

        if (head < 128)
            break;
    }

    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline RegisterPacket decode_register_packet(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};
    RegisterPacket out{.state = decode_register(in)};
    out.time = in.get(8);

    // The head, a canonical varint of at most five bytes, when the sender has one.
    for (unsigned shift = 0; in.remaining() != 0; shift += 7) {
        const auto byte = static_cast<std::uint32_t>(in.get(1));

        if (shift > 28 || (shift == 28 && byte > 15) || (shift > 0 && byte == 0))
            throw std::runtime_error("invalid register packet head");

        out.head |= (byte & 127u) << shift;

        if (byte < 128) {
            if (in.remaining() != 0)
                throw std::runtime_error("invalid register packet");

            break;
        }

        if (in.remaining() == 0)
            throw std::runtime_error("invalid register packet head");
    }

    if (out.time > std::uint64_t{1} << 60)
        throw std::runtime_error("invalid register packet");

    return out;
}

} // namespace bricks::tet
