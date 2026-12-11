#pragma once

#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/codec.hpp"
#include "bricks/tet/device_id.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet {

namespace detail {

/// Bytes of `value` as a varint.
constexpr std::size_t varint_size(std::uint64_t value) {
    std::size_t out = 1;

    for (; value >= 128; value >>= 7)
        ++out;

    return out;
}

inline void put_varint(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (; value >= 128; value >>= 7)
        out.push_back(static_cast<std::uint8_t>((value & 127u) | 128u));

    out.push_back(static_cast<std::uint8_t>(value));
}

/// A canonical varint of at most `max_bits`.
inline std::uint64_t get_varint(Reader& in, unsigned max_bits) {
    std::uint64_t out = 0;

    for (unsigned shift = 0;; shift += 7) {
        const auto byte = in.get(1);

        if (shift >= max_bits || (shift > 0 && byte == 0) || (shift + 7 > max_bits && (byte & 127u) >> (max_bits - shift)))
            throw std::runtime_error("invalid varint");

        out |= (byte & 127u) << shift;

        if (byte < 128)
            return out;
    }
}

} // namespace detail

/**
 * @brief One entry of a run's timeline: a start, a pause, or an event the game's root pushed, with its arguments.
 *
 * `time` is the game clock time the root pushed it at. Starts and pauses carry no arguments. See
 * tet/docs/distribution.md#the-timeline.
 */
struct TimelineEntry {
    static constexpr std::uint8_t start = 0xfe; ///< The run runs from here: its first start, or a resume.
    static constexpr std::uint8_t pause = 0xff;
    /// Game types are 1 to this; the build numbers them by name from 1.
    static constexpr std::uint8_t last_game_type = 0xfd;
    /// Argument bytes of one game event: one byte counts them, a transport length.
    static constexpr std::size_t max_args = 255;

    std::uint8_t type = 0;
    std::uint64_t time = 0;
    /// A game event's data at the widths its package declares, which a device decodes with the package and a relay
    /// passes on without it: tet/docs/state-layout.md#values-in-records-payloads-and-frames.
    std::vector<std::uint8_t> args{};

    /// Whether a start or a pause, which decide when the run was running.
    bool boundary() const {
        return type == start || type == pause;
    }

    /// Encoded bytes after an entry at `previous`, or as the first entry when there is none.
    std::size_t bytes(std::optional<std::uint64_t> previous) const {
        std::size_t out = 1 + detail::varint_size(previous ? time - *previous : time);

        if (boundary())
            return out;

        return out + 1 + args.size();
    }

    bool operator==(const TimelineEntry&) const = default;
};

/**
 * @brief The ordered list of what the root pushed in one run: its starts and pauses, and the game's own events.
 *
 * A run loads paused; starts and pauses alternate, the first a start. Times never decrease, a start or pause comes
 * strictly after the start or pause before it, and no entry comes more than a u32 of milliseconds after the one before.
 * The list lives in the run-control register, so one datagram bounds it in bytes (`capacity`). Order is position:
 * a device applies the entries in order, so whether a game event came before or after a pause is the same everywhere.
 */
struct Timeline {
    /// Bytes the register packet leaves in one datagram for its entries: 1,447 less the header, four identities, the
    /// member and entry counts and the packet's clock (45). The members themselves travel in their own packet.
    static constexpr std::size_t capacity = bayou::max_datagram_bytes - (1 + 4 * 8 + 2 + 2 + 8);
    /// Bytes of a start or pause after another entry, at its widest: the type and a difference of up to a u32.
    static constexpr std::size_t boundary_bytes = 1 + 5;
    /// Room an organizer's start or pause leaves: a root restart's pause, the start after it and one more restart's
    /// pause, which only the root's own run control pushes.
    static constexpr std::size_t restart_reserve = 3 * boundary_bytes;
    /// Room a game event leaves besides: one more organizer pause and resume.
    static constexpr std::size_t organizer_reserve = 2 * boundary_bytes;
    /// Bytes of a game event's type, time difference and argument count at their widest, before its arguments.
    static constexpr std::size_t event_fixed_bytes = 1 + 5 + 1;

    std::vector<TimelineEntry> _entries{};

    /// The entries' encoded bytes, after the count.
    std::size_t bytes() const {
        std::size_t out = 0;
        std::optional<std::uint64_t> previous;

        for (const auto& event : _entries) {
            out += event.bytes(previous);
            previous = event.time;
        }

        return out;
    }

    /// Bytes `event` would add as the next entry.
    std::size_t bytes(const TimelineEntry& event) const {
        return event.bytes(_entries.empty() ? std::nullopt : std::optional(_entries.back().time));
    }

    bool valid() const {
        std::size_t boundaries = 0;
        std::optional<std::uint64_t> previous;
        std::uint64_t last_boundary = 0;

        for (const auto& event : _entries) {
            const bool game = event.type >= 1 && event.type <= TimelineEntry::last_game_type;

            if (!game && !event.boundary())
                return false;

            if ((event.boundary() && !event.args.empty()) || event.args.size() > TimelineEntry::max_args)
                return false;

            if (previous && (event.time < *previous || event.time - *previous > std::numeric_limits<std::uint32_t>::max()))
                return false;

            if (event.boundary()) {
                const auto expected = boundaries % 2 == 0 ? TimelineEntry::start : TimelineEntry::pause;

                if (event.type != expected || event.time == 0 || (boundaries && event.time <= last_boundary))
                    return false;

                last_boundary = event.time;
                ++boundaries;
            }

            previous = event.time;
        }

        return bytes() <= capacity;
    }

    /// Starts and pauses.
    std::size_t boundaries() const {
        return static_cast<std::size_t>(
            std::ranges::count_if(_entries, [](const auto& event) { return event.boundary(); }));
    }

    /// The game's own events.
    std::uint32_t game_events() const {
        return static_cast<std::uint32_t>(_entries.size() - boundaries());
    }

    bool running() const {
        return boundaries() % 2 == 1;
    }

    /// The last start's or pause's time; 0 before the first start.
    std::uint64_t last_boundary() const {
        for (auto event = _entries.rbegin(); event != _entries.rend(); ++event) {
            if (event->boundary())
                return event->time;
        }

        return 0;
    }

    /// The last entry's time; 0 while there is none.
    std::uint64_t last_time() const {
        return _entries.empty() ? 0 : _entries.back().time;
    }

    /**
     * @brief Whether the run was running at a time. An unknown time (0) counts as running.
     */
    bool running_at(std::uint64_t time) const {
        if (time == 0)
            return true;

        std::size_t passed = 0;

        for (const auto& event : _entries) {
            if (event.boundary() && event.time <= time)
                ++passed;
        }

        return passed % 2 == 1;
    }

    /**
     * @brief Game time at a time: for how long the run had been running.
     */
    std::uint64_t elapsed(std::uint64_t time) const {
        std::uint64_t out = 0;
        std::optional<std::uint64_t> started;

        for (const auto& event : _entries) {
            if (!event.boundary())
                continue;

            if (event.time >= time)
                break;

            if (event.type == TimelineEntry::start)
                started = event.time;
            else {
                out += event.time - *started;
                started.reset();
            }
        }

        return started ? out + (time - *started) : out;
    }

    /**
     * @brief Whether `event` fits as the next entry with `reserve` bytes left after it.
     */
    bool fits(const TimelineEntry& event, std::size_t reserve) const {
        return bytes() + bytes(event) + reserve <= capacity;
    }

    /**
     * @brief Appends a start or a pause, whichever comes next, at `time` or just after the last one.
     * @throws std::runtime_error If it does not fit with `reserve` bytes left, or the run lasted too long.
     */
    void toggle(std::uint64_t time, std::size_t reserve = 0) {
        const auto last = last_boundary();
        const auto earliest = std::max(last + 1, last_time());
        TimelineEntry next{.type = running() ? TimelineEntry::pause : TimelineEntry::start,
                           .time = std::max(time, earliest)};

        if (!_entries.empty() && next.time - last_time() > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("run lasted too long");

        if (!fits(next, reserve))
            throw std::runtime_error("the timeline is full: too many pauses in one run");

        _entries.push_back(std::move(next));
    }

    bool operator==(const Timeline&) const = default;
};

/**
 * @brief A device that joined the run, with its class and the setup row that matched it, by which every device finds
 * its values (tet/docs/distribution.md#joining). Under a full root its owner number is its position among the members
 * plus two.
 */
struct Member {
    static constexpr std::size_t bytes = device_id_bytes + 2;
    static constexpr std::uint8_t no_row = 0xff; ///< No setup row matched the device.

    DeviceId id = 0;
    std::uint8_t class_index = 0;
    std::uint8_t row = no_row;

    bool operator==(const Member&) const = default;
};

/**
 * @brief What the network plays. Written only by the root: the highest `seq` wins, and within a run the longer member
 * list, which only grows.
 *
 * Journal format, little endian: 'R', u64 seq, u64 session, u64 run, u64 root, a varint count of members, each a 6-byte
 * id, a u8 class index and a u8 setup row, then a varint count of timeline entries, each: u8 type, the time as a varint
 * (the first absolute, the others the difference from the one before), and for a game event a u8 argument count and the
 * arguments. On the air the members go in their own `MembersPacket`, so they take nothing from `Timeline::capacity`.
 */
struct Register {
    std::uint64_t seq = 0; ///< Zero before the first command.
    std::uint64_t session = 0;
    std::uint64_t run = 0;  ///< One loading of the session.
    std::uint64_t root = 0; ///< The root the session is bound to, the only one that may command it.
    std::vector<Member> members{}; ///< In the order they joined; none leaves within a run.
    Timeline timeline{};

    const Member* member(DeviceId id) const {
        const auto found = std::ranges::find(members, id, &Member::id);
        return found == members.end() ? nullptr : &*found;
    }

    bool operator==(const Register&) const = default;
};

/**
 * @brief A register as sent to other devices, with the sender's clock and its count of members, but not the members.
 *
 * Wire format: the register's journal format with the members left out, then u32 time, 0 if unknown, and u32 latest, little endian.
 */
struct RegisterPacket {
    /// Bytes of a packet whose timeline is full: one datagram.
    static constexpr std::size_t max_bytes = 1 + 4 * 8 + 2 + 2 + Timeline::capacity + 8;
    static_assert(max_bytes == bayou::max_datagram_bytes);

    Register state{}; ///< Without members when decoded.
    std::uint64_t time = 0;   ///< The sender's clock; 0 if it does not have the time.
    std::uint64_t latest = 0; ///< The latest clock it knows of, in a game that keeps time across a root's reboot, or 0.
    std::size_t members = 0;  ///< The sender's count of members, when decoded.
};

/**
 * @brief The run's members, all of them, as the root and every device pass them on (tet/docs/distribution.md#joining).
 *
 * Wire format, little endian: 'M', u32 run, then each member's 6-byte id, u8 class index and u8 setup row.
 */
struct MembersPacket {
    static constexpr std::uint8_t magic = 'M';
    /// Members one datagram holds.
    static constexpr std::size_t max_members = (bayou::max_datagram_bytes - 1 - 4) / Member::bytes;

    std::uint32_t run = 0;
    std::vector<Member> members{};
};

namespace detail {

constexpr std::uint8_t register_magic = 'R';

/**
 * Timeline entries as the register encodes them, without their count: each a u8 type, its time as a varint (the
 * difference from `previous`, absolute when there is none) and for a game event a u8 count of argument bytes and the
 * bytes.
 */
inline void put_entries(std::vector<std::uint8_t>& out, std::span<const TimelineEntry> events,
                        std::optional<std::uint64_t> previous) {
    for (const auto& event : events) {
        out.push_back(event.type);
        put_varint(out, previous ? event.time - *previous : event.time);
        previous = event.time;

        if (event.boundary())
            continue;

        out.push_back(static_cast<std::uint8_t>(event.args.size()));
        out.insert(out.end(), event.args.begin(), event.args.end());
    }
}

inline void put_members(std::vector<std::uint8_t>& out, std::span<const Member> members) {
    for (const auto& member : members) {
        put(out, member.id, device_id_bytes);
        out.push_back(member.class_index);
        out.push_back(member.row);
    }
}

inline void get_members(Reader& in, std::uint64_t count, std::vector<Member>& members) {
    for (std::uint64_t i = 0; i < count; ++i) {
        Member member{.id = in.get(device_id_bytes), .class_index = static_cast<std::uint8_t>(in.get(1))};
        member.row = static_cast<std::uint8_t>(in.get(1));
        members.push_back(member);
    }
}

/// Appends `count` entries to `events`, the first's time after the last one there, or absolute if there is none.
inline void get_entries(Reader& in, std::uint64_t count, std::vector<TimelineEntry>& events) {
    for (std::uint64_t i = 0; i < count; ++i) {
        TimelineEntry event{.type = static_cast<std::uint8_t>(in.get(1))};
        const auto time = get_varint(in, events.empty() ? 61 : 32);
        event.time = events.empty() ? time : events.back().time + time;

        if (!event.boundary()) {
            event.args.resize(in.get(1));

            for (auto& arg : event.args)
                arg = static_cast<std::uint8_t>(in.get(1));
        }

        events.push_back(std::move(event));
    }
}

/// The register, with its members or only their count.
inline std::vector<std::uint8_t> put_register(const Register& state, bool members) {
    std::vector<std::uint8_t> out{register_magic};
    put(out, state.seq, 8);
    put(out, state.session, 8);
    put(out, state.run, 8);
    put(out, state.root, 8);
    put_varint(out, state.members.size());

    if (members)
        put_members(out, state.members);

    put_varint(out, state.timeline._entries.size());
    put_entries(out, state.timeline._entries, std::nullopt);
    return out;
}

/**
 * The register, with its members or only their count, which `count` receives.
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Register get_register(Reader& in, bool members, std::size_t& count) {
    if (in.get(1) != register_magic)
        throw std::runtime_error("unknown register format");

    Register out;
    out.seq = in.get(8);
    out.session = in.get(8);
    out.run = in.get(8);
    out.root = in.get(8);
    count = get_varint(in, 14);

    if (members)
        get_members(in, count, out.members);

    get_entries(in, get_varint(in, 14), out.timeline._entries);

    if (out.seq == 0 || out.root == 0 || count > MembersPacket::max_members || !out.timeline.valid())
        throw std::runtime_error("invalid register");

    return out;
}

} // namespace detail

/// The register as the device journal stores it, with its members.
inline std::vector<std::uint8_t> encode(const Register& state) {
    return detail::put_register(state, true);
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Register decode_register(detail::Reader& in) {
    std::size_t count = 0;
    return detail::get_register(in, true, count);
}

inline std::vector<std::uint8_t> encode(const RegisterPacket& packet) {
    auto out = detail::put_register(packet.state, false);

    for (const auto time : {packet.time, packet.latest})
        detail::put(out, std::min<std::uint64_t>(time, UINT32_MAX), 4);

    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline RegisterPacket decode_register_packet(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};
    RegisterPacket out;
    out.state = detail::get_register(in, false, out.members);
    out.time = in.get(4);
    out.latest = in.get(4);

    if (in.remaining() != 0)
        throw std::runtime_error("invalid register packet");

    return out;
}

inline std::vector<std::uint8_t> encode(const MembersPacket& packet) {
    std::vector<std::uint8_t> out{MembersPacket::magic};
    detail::put(out, packet.run, 4);
    detail::put_members(out, packet.members);
    return out;
}

/// Nothing if the bytes are malformed.
inline std::optional<MembersPacket> decode_members_packet(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 5 || bytes[0] != MembersPacket::magic || (bytes.size() - 5) % Member::bytes != 0 ||
        bytes.size() > bayou::max_datagram_bytes)
        return std::nullopt;

    detail::Reader in{.bytes = bytes, .offset = 1};
    MembersPacket out{.run = static_cast<std::uint32_t>(in.get(4))};
    detail::get_members(in, in.remaining() / Member::bytes, out.members);
    return out;
}

/**
 * @brief `0xc3`: a device asks the root to join the run with its class and the setup row that matched it, by Flood
 * until the register lists it or the root has not listed it after `max_tries` (tet/docs/distribution.md#joining); or it
 * has no class, and waits until the organizer links one to it (tet/docs/distribution.md#linking-by-hand).
 *
 * Wire format, little endian: the tag, u32 run, the 6-byte id, u8 class index, u8 setup row, str8 device type, str8
 * persistent name.
 */
struct JoinFrame {
    static constexpr std::uint8_t tag = 0xc3;
    static constexpr std::uint8_t no_class = 0xff; ///< It waits for one.

    std::uint32_t run = 0;
    DeviceId id = 0;
    std::uint8_t class_index = 0;
    std::uint8_t row = Member::no_row;
    std::string type{};
    std::string name{};

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, run, 4);
        detail::put(out, id, device_id_bytes);
        out.push_back(class_index);
        out.push_back(row);
        detail::put_string(out, type, 1);
        detail::put_string(out, name, 1);
        return out;
    }

    static std::optional<JoinFrame> read(std::span<const std::uint8_t> frame) {
        try {
            detail::Reader in{.bytes = frame};

            if (in.get(1) != tag)
                return std::nullopt;

            JoinFrame out{.run = static_cast<std::uint32_t>(in.get(4)), .id = in.get(device_id_bytes)};
            out.class_index = static_cast<std::uint8_t>(in.get(1));
            out.row = static_cast<std::uint8_t>(in.get(1));
            out.type = in.get_string(1);
            out.name = in.get_string(1);
            const auto valid =
                out.id != 0 && in.remaining() == 0 && valid_device_type(out.type) && valid_device_identifier(out.name);
            return valid ? std::optional(std::move(out)) : std::nullopt;
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
    }
};

} // namespace bricks::tet
