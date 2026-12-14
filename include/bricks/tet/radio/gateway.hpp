#pragma once

#include "bricks/disnet/mesh.hpp"
#include "bricks/tet/radio/flood_ttl.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * A board's radio lent to a full root on a computer (docs/full-root.md#on-a-computer): the board keeps the mesh, and the root's
 * messages cross its serial console as lines among the console's own (docs/console.md#the-gateway).
 *
 * - `TET RX <base64>`, board to computer, for each message the mesh delivers (`encode_heard`).
 * - `tx <base64>`, computer to board, a message to send (`encode_send`); answered `TET OK tx <free>`.
 * - `hb`, computer to board, every `heartbeat_ms`; answered
 *   `TET OK hb <mac> <type> <ms> <free> <frames> <bytes> <dropped> <mode>`, the mode 1 for a gateway, 2 for one that also
 *   plays.
 *
 * Numbers in answers are hexadecimal, as in every `TET OK`.
 *
 * The root on the computer is a station of its own on the air, the board's MAC with the locally administered bit flipped
 * (`root_identity`): the board's mesh sends the root's messages from that alias. A board that also plays (`Board::play`)
 * is an ordinary device under its own MAC beside it; its messages and the root's pass between the two over the serial
 * line, not the air.
 */
namespace bricks::tet::gateway {

namespace mesh = disnet::mesh;

/// Messages of the computer that the board holds until its mesh takes them.
inline constexpr std::size_t queue_frames = 8;
/// How often the computer asks the board how it is (`hb`).
inline constexpr std::uint64_t heartbeat_ms = 500;
/// Without a line from the computer for this long, the board stops printing what it hears; without an answer from the
/// board for this long, the computer counts its radio lost.
inline constexpr std::uint64_t silent_ms = 2000;
/// A record's fixed part, without its targets: what the mesh said of a message heard, and how to send one.
inline constexpr std::size_t heard_header_bytes = 18;
inline constexpr std::size_t send_header_bytes = 4;
/// The most a message's targets and payload take together, as in the mesh's largest datagram.
inline constexpr std::size_t addressed_bytes = mesh::datagram_bytes - mesh::header_bytes;
/// The longest line either side writes: a full message's record in base64, and its prefix.
inline constexpr std::size_t line_bytes = 16 + 4 * ((heard_header_bytes + addressed_bytes + 2) / 3);

/// The bit of a MAC's first byte that marks it locally administered: no maker gives a board such a MAC.
inline constexpr std::uint64_t locally_administered = std::uint64_t{0x02} << 40;

/// The identity of a root on a computer whose radio is the board `board`: its MAC with the locally administered bit
/// flipped, set for every MAC a maker gave. A gateway that plays keeps its own MAC for the device it plays.
inline constexpr std::uint64_t root_identity(std::uint64_t board) {
    return board ^ locally_administered;
}

/// The signal strength the board's player and the root on the computer hear each other at: they are in one box. The
/// line between them is cut while the board is isolated, and knows nothing of `hear` and `loss`.
inline constexpr std::int8_t local_rssi = -20;

/// A device ID as the mesh's station ID, its first byte most significant.
inline mesh::StationId station(std::uint64_t id) {
    mesh::StationId out;

    for (std::size_t i = 0; i < 6; ++i)
        out.data()[i] = static_cast<std::uint8_t>(id >> 8 * (5 - i));

    return out;
}

inline constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

inline std::string base64(std::span<const std::uint8_t> bytes) {
    std::string out;
    out.reserve(4 * ((bytes.size() + 2) / 3));

    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t group = std::uint32_t{bytes[i]} << 16 |
                                    (i + 1 < bytes.size() ? std::uint32_t{bytes[i + 1]} << 8 : 0) |
                                    (i + 2 < bytes.size() ? std::uint32_t{bytes[i + 2]} : 0);
        out += alphabet[group >> 18 & 63];
        out += alphabet[group >> 12 & 63];
        out += i + 1 < bytes.size() ? alphabet[group >> 6 & 63] : '=';
        out += i + 2 < bytes.size() ? alphabet[group & 63] : '=';
    }

    return out;
}

/// Nothing for text that is not base64 with its padding.
inline std::optional<std::vector<std::uint8_t>> unbase64(std::string_view text) {
    if (text.size() % 4)
        return std::nullopt;

    std::vector<std::uint8_t> out;
    out.reserve(text.size() / 4 * 3);

    for (std::size_t i = 0; i < text.size(); i += 4) {
        std::uint32_t group = 0;
        std::size_t padding = 0;

        for (std::size_t j = 0; j < 4; ++j) {
            const auto c = text[i + j];
            std::uint32_t value = 0;

            if (c == '=' && i + 4 == text.size() && j >= 2) {
                ++padding;
            } else {
                const auto at = alphabet.find(c);

                if (at == std::string_view::npos || padding)
                    return std::nullopt;

                value = static_cast<std::uint32_t>(at);
            }

            group = group << 6 | value;
        }

        out.push_back(static_cast<std::uint8_t>(group >> 16));

        if (padding < 2)
            out.push_back(static_cast<std::uint8_t>(group >> 8));

        if (padding < 1)
            out.push_back(static_cast<std::uint8_t>(group));
    }

    return out;
}

/// A message the board's mesh delivered, as the computer hands it to its root.
struct Heard {
    mesh::MessageId id;
    std::vector<std::uint8_t> targets; ///< Six bytes each, as on the air; none if it is for everyone.
    mesh::Kind kind = mesh::Kind::Neighborhood;
    std::uint8_t ttl = 0;
    std::uint8_t priority = 0;
    std::optional<std::int8_t> rssi;
    std::vector<std::uint8_t> payload;

    /// As the network would have delivered it on the computer, at `local_ms` of its clock.
    mesh::Received received(std::uint64_t local_ms) const {
        return {.id = id, .targets = {targets}, .kind = kind, .ttl = ttl, .priority = priority,
                .received_at_ms = local_ms, .rssi = rssi, .payload = payload};
    }
};

/// A message of the root, as the board hands it to its mesh; it owns its targets and payload.
struct Send {
    mesh::Kind kind = mesh::Kind::Neighborhood;
    std::uint8_t ttl = 1;
    std::uint8_t priority = 0;
    std::vector<mesh::StationId> targets;
    std::vector<std::uint8_t> payload;

    mesh::SendOptions options() const {
        return {.kind = kind, .ttl = ttl, .targets = targets, .priority = priority};
    }
};

/// Whether a message for `targets` (none: everyone) is for `station`.
inline bool addressed(mesh::Targets targets, const mesh::StationId& station) {
    if (targets.empty())
        return true;

    for (std::size_t i = 0; i < targets.size(); ++i)
        if (targets[i] == station)
            return true;

    return false;
}

namespace detail {

inline void put(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> 8 * i));
}

inline std::uint64_t get(std::span<const std::uint8_t> in, std::size_t at, unsigned bytes) {
    std::uint64_t value = 0;

    for (unsigned i = 0; i < bytes; ++i)
        value |= std::uint64_t{in[at + i]} << 8 * i;

    return value;
}

inline void put(std::vector<std::uint8_t>& out, const mesh::StationId& station) {
    out.insert(out.end(), station.data(), station.data() + 6);
}

inline mesh::StationId station(std::span<const std::uint8_t> in, std::size_t at) {
    mesh::StationId out;
    std::copy_n(in.begin() + static_cast<std::ptrdiff_t>(at), 6, out.data());
    return out;
}

} // namespace detail

/// `TET RX <base64>`: origin, boot, sequence, the count of targets and each target, kind, TTL, priority, whether there
/// is a strength and the strength, then the payload; little endian.
inline std::string encode_heard(const mesh::Received& message) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(heard_header_bytes + message.targets.bytes.size() + message.payload.size());
    detail::put(bytes, message.id.origin);
    detail::put(bytes, message.id.boot, 2);
    detail::put(bytes, message.id.sequence, 4);
    bytes.push_back(static_cast<std::uint8_t>(message.targets.size()));
    bytes.insert(bytes.end(), message.targets.bytes.begin(), message.targets.bytes.end());
    bytes.push_back(static_cast<std::uint8_t>(message.kind));
    bytes.push_back(message.ttl);
    bytes.push_back(message.priority);
    bytes.push_back(message.rssi ? 1 : 0);
    bytes.push_back(static_cast<std::uint8_t>(message.rssi.value_or(0)));
    bytes.insert(bytes.end(), message.payload.begin(), message.payload.end());
    return "TET RX " + base64(bytes);
}

inline std::optional<Heard> decode_heard(std::string_view text) {
    const auto bytes = unbase64(text);

    if (!bytes || bytes->size() < heard_header_bytes || bytes->size() > heard_header_bytes + addressed_bytes)
        return std::nullopt;

    const std::span<const std::uint8_t> in(*bytes);
    const std::size_t count = in[12];
    const auto targets = count * mesh::target_bytes;

    if (count > mesh::max_targets || bytes->size() < heard_header_bytes + targets)
        return std::nullopt;

    Heard out;
    out.id = {.origin = detail::station(in, 0),
              .boot = static_cast<std::uint16_t>(detail::get(in, 6, 2)),
              .sequence = static_cast<std::uint32_t>(detail::get(in, 8, 4))};
    out.targets.assign(in.begin() + 13, in.begin() + 13 + static_cast<std::ptrdiff_t>(targets));
    const auto at = 13 + targets;
    out.kind = static_cast<mesh::Kind>(in[at]);
    out.ttl = in[at + 1];
    out.priority = in[at + 2];

    if (in[at + 3])
        out.rssi = static_cast<std::int8_t>(in[at + 4]);

    out.payload.assign(in.begin() + static_cast<std::ptrdiff_t>(at + 5), in.end());
    return out;
}

/// `tx <base64>`: kind, TTL, the count of targets and each target, priority, then the payload.
inline std::string encode_send(const mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(send_header_bytes + options.targets.size() * mesh::target_bytes + payload.size());
    bytes.push_back(static_cast<std::uint8_t>(options.kind));
    bytes.push_back(options.ttl);
    bytes.push_back(static_cast<std::uint8_t>(options.targets.size()));

    for (const auto& target : options.targets)
        detail::put(bytes, target);

    bytes.push_back(options.priority);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return "tx " + base64(bytes);
}

inline std::optional<Send> decode_send(std::string_view text) {
    const auto bytes = unbase64(text);

    if (!bytes || bytes->size() <= send_header_bytes || bytes->size() > send_header_bytes + addressed_bytes ||
        (*bytes)[0] >= mesh::known_kinds)
        return std::nullopt;

    const std::span<const std::uint8_t> in(*bytes);
    const std::size_t count = in[2];
    const auto at = 3 + count * mesh::target_bytes;

    if (count > mesh::max_targets || bytes->size() <= at + 1 ||
        bytes->size() - (at + 1) + count * mesh::target_bytes > addressed_bytes)
        return std::nullopt;

    Send out{.kind = static_cast<mesh::Kind>(in[0]),
             .ttl = in[1],
             .priority = std::min<std::uint8_t>(in[at], mesh::max_priority),
             .targets = {},
             .payload = std::vector<std::uint8_t>(in.begin() + static_cast<std::ptrdiff_t>(at + 1), in.end())};

    for (std::size_t i = 0; i < count; ++i)
        out.targets.push_back(detail::station(in, 3 + i * mesh::target_bytes));

    return out;
}

/**
 * @brief The board's side: hands the computer's messages to its mesh, in order of priority as the mesh takes them, and prints
 * what the mesh delivers while the computer is there.
 *
 * `Network` is the board's mesh (`writable(priority)`, `send`). Lines go out through `print`, without their newline.
 */
template <class Network> class Board {
  public:
    using Print = std::function<void(std::string_view line)>;

    /// Hands a message to the device the board plays.
    using Player = std::function<void(const mesh::Received&)>;

    /// What `hb` reports beside the queue.
    struct Report {
        std::uint64_t mac = 0;
        std::string_view type;
        AirHeard air;
    };

    Board(Network& network, Print print) : m_network(network), m_print(std::move(print)) {}

    /**
     * @brief A console line; false if it is none of the gateway's (`tx`, `hb`), for the console to run.
     */
    bool command(std::string_view line, std::uint64_t now, const Report& report) {
        const auto verb = line.substr(0, line.find(' '));

        if (verb != "tx" && verb != "hb")
            return false;

        m_heard_computer = now;
        m_computer = true;
        char answer[128];

        if (verb == "hb") {
            std::snprintf(answer, sizeof answer, "TET OK hb %012llx %.*s %llx %x %llx %llx %llx %x",
                          static_cast<unsigned long long>(report.mac), static_cast<int>(report.type.size()),
                          report.type.data(), static_cast<unsigned long long>(now), static_cast<unsigned>(free()),
                          static_cast<unsigned long long>(report.air.frames),
                          static_cast<unsigned long long>(report.air.bytes),
                          static_cast<unsigned long long>(m_dropped), m_player ? 2u : 1u);
            m_print(answer);
            return true;
        }

        const auto send = decode_send(line.size() > 3 ? line.substr(3) : std::string_view());

        if (!send) {
            m_print("TET ERROR tx: not a message");
            return true;
        }

        if (m_queue.size() == queue_frames) {
            // The computer sent past what it was told was free: the least urgent, oldest first, goes.
            const auto last = std::max_element(m_queue.begin(), m_queue.end(), [](const Send& a, const Send& b) {
                return a.priority < b.priority;
            });
            m_queue.erase(last);
            ++m_dropped;
        }

        m_queue.push_back(*send);

        // The device the board plays hears the root at once, over the line, at the next pass, if it is for it.
        if (m_player && (send->targets.empty() || std::ranges::find(send->targets, m_player->self) != send->targets.end()))
            m_played.push_back(*send);

        drain();
        std::snprintf(answer, sizeof answer, "TET OK tx %x", static_cast<unsigned>(free()));
        m_print(answer);
        return true;
    }

    /// Each pass: what waits goes to the mesh as it takes it, and the root's messages to the device the board plays.
    void poll(std::uint64_t now) {
        if (m_computer && now >= m_heard_computer + silent_ms)
            m_computer = false;

        drain();

        for (const auto& send : std::exchange(m_played, {})) {
            std::array<std::uint8_t, mesh::max_targets * mesh::target_bytes> targets{};
            const auto options = send.options();
            const auto encoded = mesh::encode_targets(options.targets, targets);

            if (!cut() && encoded)
                m_player->receive(local(m_player->root, options, send.payload, now, *encoded));
        }
    }

    /**
     * @brief The board also plays, as the device `self`, beside the root `root` on the computer: the root's messages reach
     * `player` over the line, at the next `poll`, and `own` hands the player's messages to the root. While `isolated` says
     * so, as `isolate 1` on the board, neither reaches the other: the line is cut as the radio is.
     */
    void play(std::uint64_t self, std::uint64_t root, Player player, std::function<bool()> isolated = {}) {
        m_player = Played{.self = station(self), .root = station(root), .receive = std::move(player),
                          .isolated = std::move(isolated)};
    }

    bool plays() const {
        return m_player.has_value();
    }

    /// A message of the device the board plays, which it also sends on the air: printed for the root while the computer
    /// is there, as heard at `local_rssi`, if it is for the root.
    void own(const mesh::SendOptions& options, std::span<const std::uint8_t> payload, std::uint64_t now) {
        if (!m_player || !m_computer || cut())
            return;

        std::array<std::uint8_t, mesh::max_targets * mesh::target_bytes> targets{};
        const auto encoded = mesh::encode_targets(options.targets, targets);

        if (encoded && addressed(*encoded, m_player->root))
            m_print(encode_heard(local(m_player->self, options, payload, now, *encoded)));
    }

    /// A message the mesh delivered: printed while the computer is there, unless it names targets and the root on the
    /// computer is none of them. `root` is the root's identity, the mesh's alias.
    void heard(const mesh::Received& message, const mesh::StationId& root) {
        if (m_computer && addressed(message.targets, root))
            m_print(encode_heard(message));
    }

    /// Whether the computer spoke within `silent_ms`.
    bool computer() const {
        return m_computer;
    }

    std::size_t free() const {
        return queue_frames - m_queue.size();
    }

    /// Messages of the computer that did not fit the queue.
    std::uint64_t dropped() const {
        return m_dropped;
    }

  private:
    struct Played {
        mesh::StationId self, root;
        Player receive;
        std::function<bool()> isolated;
    };

    Network& m_network;
    Print m_print;
    std::optional<Played> m_player;
    std::vector<Send> m_queue;
    std::vector<Send> m_played; ///< The root's messages, for the player.
    std::uint32_t m_local_sequence = 0;
    std::uint64_t m_heard_computer = 0;
    std::uint64_t m_dropped = 0;
    bool m_computer = false;

    /// Whether the line between the player and the root is cut, as the board is isolated.
    bool cut() const {
        return m_player && m_player->isolated && m_player->isolated();
    }

    /// A message passed over the line between the player and the root: no hop taken, as if heard next to its sender.
    mesh::Received local(const mesh::StationId& origin, const mesh::SendOptions& options,
                         std::span<const std::uint8_t> payload, std::uint64_t now, mesh::Targets targets) {
        return {.id = {.origin = origin, .boot = 0, .sequence = ++m_local_sequence},
                .targets = targets,
                .kind = options.kind,
                .ttl = options.ttl,
                .priority = options.priority,
                .received_at_ms = now,
                .rssi = local_rssi,
                .payload = payload};
    }

    void drain() {
        while (!m_queue.empty()) {
            // The most urgent first, and of those the oldest.
            const auto next = std::min_element(m_queue.begin(), m_queue.end(), [](const Send& a, const Send& b) {
                return a.priority < b.priority;
            });

            if (!m_network.writable(next->priority))
                return;

            m_network.send(next->options(), next->payload);
            m_queue.erase(next);
        }
    }
};

/**
 * @brief The computer's side: the root's network, through the board.
 *
 * It sends the root's messages as `tx` lines while the board has room for them (`writable`), asks the board how it is
 * every `heartbeat_ms`, and hands what the board heard to `deliver`. The radio is *up* while the board answered within
 * `silent_ms`, and only then is the root writable. Lines that are none of the gateway's go to `other`.
 */
class Computer {
  public:
    /// Writes one line to the board, adding its newline; false if the port failed.
    using Write = std::function<bool(std::string_view line)>;

    /// The board as its last `hb` answered.
    struct Heartbeat {
        std::uint64_t mac = 0;
        std::string type;
        std::uint64_t ms = 0; ///< Its clock.
        AirHeard air;
        std::uint64_t dropped = 0;
        bool plays = false; ///< It also plays, under its own MAC.
    };

    std::function<void(const Heard&, std::uint64_t now)> deliver;
    std::function<void(std::string_view line, std::uint64_t now)> other;
    /// Told each `hb` answer; false keeps the radio down, for a board that is not this root's.
    std::function<bool(const Heartbeat&)> accept;

    explicit Computer(Write write) : m_write(std::move(write)) {}

    /// Bytes read from the board's port, split anywhere.
    void feed(std::string_view bytes, std::uint64_t now) {
        for (const auto c : bytes) {
            if (c != '\n') {
                if (m_pending.size() < 2 * line_bytes)
                    m_pending += c;

                continue;
            }

            if (!m_pending.empty() && m_pending.back() == '\r')
                m_pending.pop_back();

            line(m_pending, now);
            m_pending.clear();
        }
    }

    /// Each pass: the heartbeat, and the radio's loss when the board stopped answering.
    void poll(std::uint64_t now) {
        if (m_asked && now >= *m_asked + silent_ms) {
            down();
            m_asked.reset();
        }

        if (!m_asked && now >= m_last_ask + heartbeat_ms) {
            m_last_ask = now;
            m_asked = now;

            if (!m_write("hb"))
                lost();
        }
    }

    /// The port is gone; what was said is forgotten.
    void lost() {
        down();
        m_asked.reset();
        m_pending.clear();
    }

    bool up() const {
        return m_up;
    }

    const std::optional<Heartbeat>& board() const {
        return m_board;
    }

    /// Messages sent to the board since the radio came up.
    std::uint64_t sent() const {
        return m_sent;
    }

    std::uint64_t received() const {
        return m_received;
    }

    // The root's network (`Node::send`, `Node::writable`, `Node::air`).

    mesh::SendResult send(const mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
        if (payload.size() > mesh::payload_bytes)
            return mesh::SendResult::TooLarge;

        if (!writable(options.priority))
            return mesh::SendResult::Busy;

        ++m_unanswered;
        ++m_sent;

        if (!m_write(encode_send(options, payload)))
            lost();

        return mesh::SendResult::Queued;
    }

    bool writable(std::uint8_t) const {
        return m_up && m_free > m_unanswered;
    }

    AirHeard air() const {
        return m_board ? m_board->air : AirHeard{};
    }

  private:
    Write m_write;
    std::string m_pending;
    std::optional<Heartbeat> m_board;
    std::optional<std::uint64_t> m_asked; ///< When the unanswered `hb` was sent.
    std::uint64_t m_last_ask = 0;
    std::size_t m_free = 0;       ///< Room in the board's queue, as it last said.
    std::size_t m_unanswered = 0; ///< `tx` sent since.
    std::uint64_t m_sent = 0;
    std::uint64_t m_received = 0;
    bool m_up = false;

    void down() {
        m_up = false;
        m_free = m_unanswered = 0;
    }

    static std::optional<std::uint64_t> hex(std::string_view word) {
        std::uint64_t value = 0;

        if (word.empty() || word.size() > 16)
            return std::nullopt;

        for (const auto c : word) {
            const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;

            if (digit < 0)
                return std::nullopt;

            value = value << 4 | static_cast<unsigned>(digit);
        }

        return value;
    }

    static std::vector<std::string_view> words(std::string_view text) {
        std::vector<std::string_view> out;

        while (!text.empty()) {
            const auto start = text.find_first_not_of(' ');

            if (start == std::string_view::npos)
                break;

            text.remove_prefix(start);
            const auto end = text.find(' ');
            out.push_back(text.substr(0, end));
            text.remove_prefix(end == std::string_view::npos ? text.size() : end);
        }

        return out;
    }

    void line(std::string_view text, std::uint64_t now) {
        if (text.starts_with("TET RX ")) {
            if (!m_up)
                return;

            if (const auto heard = decode_heard(text.substr(7))) {
                ++m_received;

                if (deliver)
                    deliver(*heard, now);
            }

            return;
        }

        if (text.starts_with("TET OK tx ") || text.starts_with("TET ERROR tx:")) {
            if (m_unanswered)
                --m_unanswered;

            if (const auto free = text.starts_with("TET OK") ? hex(text.substr(10)) : std::nullopt)
                m_free = static_cast<std::size_t>(*free);

            return;
        }

        if (text.starts_with("TET OK hb ")) {
            const auto w = words(text.substr(10));

            if (w.size() != 8)
                return;

            const auto mac = hex(w[0]), ms = hex(w[2]), free = hex(w[3]), frames = hex(w[4]), bytes = hex(w[5]),
                       dropped = hex(w[6]), mode = hex(w[7]);

            if (!mac || !ms || !free || !frames || !bytes || !dropped || !mode || (*mode != 1 && *mode != 2))
                return;

            m_asked.reset();
            m_board = Heartbeat{.mac = *mac, .type = std::string(w[1]), .ms = *ms,
                            .air = {.frames = *frames, .bytes = *bytes}, .dropped = *dropped, .plays = *mode == 2};

            if (accept && !accept(*m_board)) {
                down();
                return;
            }

            m_up = true;
            // Every `tx` sent before this `hb` is answered by now; those still unanswered came after it.
            m_free = static_cast<std::size_t>(*free);
            return;
        }

        if (other)
            other(text, now);
    }
};

} // namespace bricks::tet::gateway
