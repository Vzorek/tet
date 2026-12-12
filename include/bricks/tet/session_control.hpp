#pragma once

#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/codec.hpp"
#include "bricks/tet/device_id.hpp"
#include "bricks/tet/root_type.hpp"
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

/// Bytes of a register packet before its entry count: the magic, seq, session, root, game, setup and root type.
inline constexpr std::size_t register_header_bytes = 1 + 8 + 4 + device_id_bytes + 8 + 2 + 1;

/**
 * @brief One entry of a session's timeline: a start, a pause, or an event the game's root pushed, with its arguments.
 *
 * `time` is the game clock time the root pushed it at. Starts and pauses carry no arguments. See
 * docs/sessions.md.
 */
struct TimelineEntry {
    static constexpr std::uint8_t start = 0xfe; ///< The session runs from here: its first start, or a resume.
    static constexpr std::uint8_t pause = 0xff;
    /// Game types are 1 to this; the build numbers them by name from 1.
    static constexpr std::uint8_t last_game_type = 0xfd;
    /// Argument bytes of one game event: one byte counts them, a transport length.
    static constexpr std::size_t max_args = 255;

    std::uint8_t type = 0;
    std::uint64_t time = 0;
    /// A game event's data at the widths its package declares, which a device decodes with the package and a relay
    /// passes on without it: docs/storage.md.
    std::vector<std::uint8_t> args{};

    /// Whether a start or a pause, which decide when the session was running.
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
 * @brief The ordered list of what the root pushed in one session: its starts and pauses, and the game's own events.
 *
 * A session loads paused; starts and pauses alternate, the first a start. Times never decrease, a start or pause comes
 * strictly after the start or pause before it, and no entry comes more than a u32 of milliseconds after the one before.
 * The list lives in the session-control register, so one datagram bounds it in bytes (`capacity`). Order is position:
 * a device applies the entries in order, so whether a game event came before or after a pause is the same everywhere.
 */
struct Timeline {
    /// Bytes the register packet leaves in one datagram for its entries: 1,447 less its header, the entry count and
    /// the packet's clock (40).
    static constexpr std::size_t capacity = bayou::max_datagram_bytes - (register_header_bytes + 2 + 8);
    /// Bytes of a start or pause after another entry, at its widest: the type and a difference of up to a u32.
    static constexpr std::size_t boundary_bytes = 1 + 5;
    /// Room an organizer's start or pause leaves: a root restart's pause, the start after it and one more restart's
    /// pause, which only the root's own session control pushes.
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
     * @brief Whether the session was running at a time. An unknown time (0) counts as running.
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
     * @brief Game time at a time: for how long the session had been running.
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
     * @throws std::runtime_error If it does not fit with `reserve` bytes left, or the session lasted too long.
     */
    void toggle(std::uint64_t time, std::size_t reserve = 0) {
        const auto last = last_boundary();
        const auto earliest = std::max(last + 1, last_time());
        TimelineEntry next{.type = running() ? TimelineEntry::pause : TimelineEntry::start,
                           .time = std::max(time, earliest)};

        if (!_entries.empty() && next.time - last_time() > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("the session lasted too long");

        if (!fits(next, reserve))
            throw std::runtime_error("the timeline is full: too many pauses in one session");

        _entries.push_back(std::move(next));
    }

    bool operator==(const Timeline&) const = default;
};

/**
 * @brief A device the root admitted to the session, with its class and the setup row that matched it, as its join said
 * (docs/sessions.md). Only the root keeps them. Under a full root its owner number is its position among them plus two;
 * a device whose class the organizer changed is admitted again, and its latest admission counts.
 */
struct Admission {
    static constexpr std::size_t bytes = device_id_bytes + 2;
    static constexpr std::uint8_t no_row = 0xff; ///< No setup row matched the device.

    DeviceId id = 0;
    std::uint8_t class_index = 0;
    std::uint8_t row = no_row;
    std::uint32_t owner = 0; ///< Under a full root, the device's owner number: its place among the root's admissions plus 2.

    /// Whether `other` admits the same device with the same class and row, whatever its owner number.
    bool same(const Admission& other) const {
        return id == other.id && class_index == other.class_index && row == other.row;
    }

    bool operator==(const Admission&) const = default;
};

/**
 * @brief What the network plays: one session of a setup. Written only by the root: the highest `seq` wins.
 *
 * Journal format, little endian: 'R', u64 seq, u32 session, the root's 6-byte id, u64 game, u16 setup, u8 root type, a
 * varint count of admissions, each a 6-byte id, a u8 class index, a u8 setup row and the owner number as a varint, then a varint count of timeline
 * entries, each: u8 type, the time as a varint (the first absolute, the others the difference from the one before), and
 * for a game event a u8 argument count and the arguments. On the air the admissions are left out (`RegisterPacket`).
 */
struct Register {
    std::uint64_t seq = 0;     ///< Zero before the first command.
    std::uint32_t session = 0; ///< The root's number for the session; a new one is higher.
    std::uint64_t root = 0;    ///< The root the session is bound to, the only one that may command it.
    std::uint64_t game = 0;    ///< The game's id in the library.
    std::uint16_t setup = 0;   ///< The setup's number.
    RootType root_type = RootType::Partial;
    /// On the root, the devices in the order it admitted them; on another device, its own admissions, from the root's
    /// answers.
    std::vector<Admission> admitted{};
    Timeline timeline{};

    /// The latest admission of device `id`, or null.
    const Admission* admission(DeviceId id) const {
        const auto found = std::ranges::find(admitted.rbegin(), admitted.rend(), id, &Admission::id);
        return found == admitted.rend() ? nullptr : &*found;
    }

    /// Under a full root: the owner number of device `id`'s latest admission, or 0.
    std::uint32_t owner(DeviceId id) const {
        const auto* found = admission(id);
        return found ? found->owner : 0;
    }

    /// The seed of the session's random start values, the same on every device.
    std::uint64_t seed() const {
        return root << 16 ^ session;
    }

    bool operator==(const Register&) const = default;
};

/**
 * @brief A register as sent to other devices, with the sender's clock, without the admissions.
 *
 * Wire format: the register's journal format without the admissions and their count, then u32 time, 0 if unknown, and
 * u32 latest, little endian.
 */
struct RegisterPacket {
    /// Bytes of a packet whose timeline is full: one datagram.
    static constexpr std::size_t max_bytes = register_header_bytes + 2 + Timeline::capacity + 8;
    static_assert(max_bytes == bayou::max_datagram_bytes);

    Register state{}; ///< Without admissions when decoded.
    std::uint64_t time = 0;   ///< The sender's clock; 0 if it does not have the time.
    std::uint64_t latest = 0; ///< The latest clock it knows of, in a game that keeps time across a root's reboot, or 0.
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

inline void put_admissions(std::vector<std::uint8_t>& out, std::span<const Admission> admitted) {
    for (const auto& admission : admitted) {
        put(out, admission.id, device_id_bytes);
        out.push_back(admission.class_index);
        out.push_back(admission.row);
        put_varint(out, admission.owner);
    }
}

inline void get_admissions(Reader& in, std::uint64_t count, std::vector<Admission>& admitted) {
    for (std::uint64_t i = 0; i < count; ++i) {
        Admission admission{.id = in.get(device_id_bytes), .class_index = static_cast<std::uint8_t>(in.get(1))};
        admission.row = static_cast<std::uint8_t>(in.get(1));
        admission.owner = static_cast<std::uint32_t>(get_varint(in, 32));
        admitted.push_back(admission);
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

/// The register, with its admissions or without them.
inline std::vector<std::uint8_t> put_register(const Register& state, bool admitted) {
    std::vector<std::uint8_t> out{register_magic};
    put(out, state.seq, 8);
    put(out, state.session, 4);
    put(out, state.root, device_id_bytes);
    put(out, state.game, 8);
    put(out, state.setup, 2);
    out.push_back(static_cast<std::uint8_t>(state.root_type));

    if (admitted) {
        put_varint(out, state.admitted.size());
        put_admissions(out, state.admitted);
    }

    put_varint(out, state.timeline._entries.size());
    put_entries(out, state.timeline._entries, std::nullopt);
    return out;
}

/**
 * The register, with its admissions or without them.
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Register get_register(Reader& in, bool admitted) {
    if (in.get(1) != register_magic)
        throw std::runtime_error("unknown register format");

    Register out;
    out.seq = in.get(8);
    out.session = static_cast<std::uint32_t>(in.get(4));
    out.root = in.get(device_id_bytes);
    out.game = in.get(8);
    out.setup = static_cast<std::uint16_t>(in.get(2));
    const auto root_type = in.get(1);

    if (admitted)
        get_admissions(in, get_varint(in, 32), out.admitted);

    get_entries(in, get_varint(in, 14), out.timeline._entries);

    if (out.seq == 0 || out.session == 0 || out.root == 0 || root_type > 1 ||
        !out.timeline.valid())
        throw std::runtime_error("invalid register");

    out.root_type = static_cast<RootType>(root_type);
    return out;
}

} // namespace detail

/// The register as the device journal stores it, with its admissions.
inline std::vector<std::uint8_t> encode(const Register& state) {
    return detail::put_register(state, true);
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Register decode_register(detail::Reader& in) {
    return detail::get_register(in, true);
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
    out.state = detail::get_register(in, false);
    out.time = in.get(4);
    out.latest = in.get(4);

    if (in.remaining() != 0)
        throw std::runtime_error("invalid register packet");

    return out;
}

/**
 * @brief A register in short, as neighbours compare theirs at each Trickle turn, with the sender's clock and how far
 * that clock is from the root's.
 *
 * Wire format, little endian: `'r'`, u64 counter, u32 session, the root's 6-byte id, u32 time (0 if unknown), u32
 * latest, u8 depth: 0 from the root, one more per device that its clock came through, `unknown_depth` if it does not
 * follow the root's.
 */
struct RegisterSummary {
    static constexpr std::uint8_t tag = 'r';
    static constexpr std::uint8_t unknown_depth = 0xff;
    static constexpr std::size_t bytes = 1 + 8 + 4 + device_id_bytes + 4 + 4 + 1;

    std::uint64_t seq = 0;
    std::uint32_t session = 0;
    DeviceId root = 0;
    std::uint64_t time = 0;
    std::uint64_t latest = 0;
    std::uint8_t depth = unknown_depth;

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, seq, 8);
        detail::put(out, session, 4);
        detail::put(out, root, device_id_bytes);

        for (const auto value : {time, latest})
            detail::put(out, std::min<std::uint64_t>(value, UINT32_MAX), 4);

        out.push_back(depth);
        return out;
    }

    static std::optional<RegisterSummary> read(std::span<const std::uint8_t> frame) {
        if (frame.size() != bytes || frame[0] != tag)
            return std::nullopt;

        detail::Reader in{.bytes = frame, .offset = 1};
        RegisterSummary out{.seq = in.get(8), .session = static_cast<std::uint32_t>(in.get(4))};
        out.root = in.get(device_id_bytes);
        out.time = in.get(4);
        out.latest = in.get(4);
        out.depth = static_cast<std::uint8_t>(in.get(1));
        return out;
    }
};

/**
 * @brief `0xc3`: a device tells the root the class it plays and the setup row that matched it, until the root
 * answers, more rarely after the first minute (docs/sessions.md); or it has no class, and waits until the organizer
 * stores one on it.
 *
 * Wire format, little endian: the tag, u32 session, the 6-byte id, u8 class index, u8 setup row, str8 device type, str8
 * persistent name.
 */
struct JoinFrame {
    static constexpr std::uint8_t tag = 0xc3;
    static constexpr std::uint8_t no_class = 0xff; ///< It waits for one.

    std::uint32_t session = 0;
    DeviceId id = 0;
    std::uint8_t class_index = 0;
    std::uint8_t row = Admission::no_row;
    std::string type{};
    std::string name{};

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, session, 4);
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

            JoinFrame out{.session = static_cast<std::uint32_t>(in.get(4)), .id = in.get(device_id_bytes)};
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
