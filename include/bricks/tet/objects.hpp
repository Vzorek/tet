#pragma once

#include "bricks/tet/package.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief Kind of an immutable object, given by its first byte.
 */
enum class ObjectKind : std::uint8_t {
    Game = 'G', ///< A package.
    Setup = 'S',
    Session = 'N',
};

/**
 * @brief A reusable lineup: a game, its game-wide values (`info`) and its rows. A row matches devices or cards by an
 * inherent identifier and gives them a class and values (docs/storage.md): a device by its MAC or its
 * persistent name, a card by its UID or by its persistent page's colour and/or marking. A device that no row matches,
 * or whose row names no class, plays the class it declares; a card no row matches gets its host's default.
 *
 * Wire format, little endian: 'S', str16 name, u32 revision, str16 game, values info,
 * u8 lists x {u32 key, u8 names x str8 name}, u16 rows x {u8 match, [6 B MAC or UID], [str8 name], [u8 colour], [u16 marking], str8 class, values};
 * values are u8 x {u32 key, u32 value}. A row's match bits say which of MAC (b0), name (b1), UID (b2), colour (b3) and
 * marking (b4) follow, in that order: one of MAC, name or UID alone, or colour and/or marking. After the rows,
 * u8 devices x {6 B MAC, u8 has, [str8 class], [str8 map, u16 x, u16 y], [str8 nickname]} by ascending MAC, whose has
 * bits say which of link (b0), place (b1) and nickname (b2) follow, in that order.
 */
struct Setup {
    static constexpr std::size_t max_values = 64; ///< Per row and for `info`, as `bayou::max_setup_entries`.
    static constexpr std::size_t max_rows = 255;  ///< So that a member names its row in one byte.
    static constexpr std::size_t max_devices = 255;
    static constexpr std::size_t max_text = 32; ///< Bytes of a map's name or a nickname.

    struct Value {
        std::uint32_t key;
        std::uint32_t value;

        bool operator==(const Value&) const = default;
    };

    /**
     * @brief A row: the class and values of the devices or cards it matches.
     */
    struct Row {
        static constexpr std::uint8_t mac_match = 1, name_match = 2, uid_match = 4, colour_match = 8,
                                      marking_match = 16;
        static constexpr std::uint8_t device_matches = mac_match | name_match;

        std::uint8_t match = 0;
        std::uint64_t id = 0; ///< A device's MAC, or a card's id: its UID's six serial bytes.
        std::string name{};   ///< A device's persistent name (docs/runs.md).
        std::uint8_t colour = 0;
        std::uint16_t marking = 0;
        std::string class_name{}; ///< Empty in a device row: the device plays the class it declares.
        std::vector<Value> values{};

        /// A row that matches devices, not cards.
        bool device() const {
            return (match & device_matches) != 0;
        }

        bool operator==(const Row&) const = default;
    };

    /// Where a device stands: on the map of that name, in ten-thousandths of its width and height.
    struct Place {
        static constexpr std::uint16_t max = 10'000;

        std::string map{};
        std::uint16_t x = 0;
        std::uint16_t y = 0;

        bool operator==(const Place&) const = default;
    };

    /**
     * @brief What the organizer says of one device: the class linked to it by hand, which the device reads, and its
     * place and nickname, which only people do (docs/runs.md).
     */
    struct Device {
        std::uint64_t id = 0;              ///< Its MAC.
        std::optional<std::string> link{}; ///< The class, or empty: unlinked, whatever class it has of its own.
        std::optional<Place> place{};
        std::string nickname{};

        bool operator==(const Device&) const = default;
    };

    std::string name;           ///< Stable across revisions.
    std::uint32_t revision = 0; ///< Increases per revision of the same name.
    std::string game;           ///< Game name, not a version.
    std::vector<Value> info{};  ///< Game-wide values, which every class reads (`game.params`).

    /// A list of names the game's `setup.names` takes, by its setup key.
    struct Names {
        std::uint32_t key = 0;
        std::vector<std::string> names{};

        bool operator==(const Names&) const = default;
    };

    std::vector<Names> names{}; ///< The lists of names, each at most 16 names of 1 to 32 bytes.
    std::vector<Row> rows{};    ///< In the order a host tries them for a card, after a row naming the card's UID.

    /// The row of the device with MAC `mac` and persistent name `device_name` (empty: none): one naming its MAC, else
    /// one naming its name.
    std::optional<std::uint8_t> device_row(std::uint64_t mac, std::string_view device_name) const {
        const auto find = [&](auto matches) -> std::optional<std::uint8_t> {
            const auto it = std::find_if(rows.begin(), rows.end(), matches);
            return it == rows.end() ? std::nullopt : std::optional(static_cast<std::uint8_t>(it - rows.begin()));
        };

        if (const auto found = find([&](const Row& row) { return row.match == Row::mac_match && row.id == mac; }))
            return found;

        if (device_name.empty())
            return std::nullopt;

        return find([&](const Row& row) { return row.match == Row::name_match && row.name == device_name; });
    }

    std::vector<Device> devices{}; ///< By ascending MAC.

    /// What is said of the device with MAC `mac`, if anything.
    const Device* device(std::uint64_t mac) const {
        const auto it = std::ranges::find(devices, mac, &Device::id);
        return it == devices.end() ? nullptr : &*it;
    }

    /// Row `index`, or none for `Member::no_row` or an index past the rows.
    const Row* row(std::uint8_t index) const {
        return index < rows.size() ? &rows[index] : nullptr;
    }

    bool operator==(const Setup&) const = default;
};

/**
 * @brief One playthrough of a setup, pinning exact versions and bound to one root.
 *
 * Little endian: 'N', u64 nonce, u64 game, u64 setup, u64 root, u8 root type, u8 environment x {u32 code,
 * u32 value}. The environment start values are resolved once by the root that created the session, so that every
 * device starts from the same ones.
 */
struct Session {
    static constexpr std::size_t max_environment = PackageIndex::max_environment;

    struct Value {
        std::uint32_t code;
        std::uint32_t value;

        bool operator==(const Value&) const = default;
    };

    std::uint64_t nonce = 0;             ///< Random, so that every session is a distinct object.
    std::uint64_t game = 0;              ///< Game version id.
    std::uint64_t setup = 0;             ///< Setup version id.
    std::uint64_t root = 0;              ///< MAC of the root that created it.
    RootType root_type = RootType::Partial; ///< Whether this session has archival owner histories.
    std::vector<Value> environment{};    ///< Resolved environment start values, by field code.

    bool operator==(const Session&) const = default;
};

/**
 * @brief Kind of an encoded object.
 * @throws std::runtime_error If it is none.
 */
inline ObjectKind object_kind(std::span<const std::uint8_t> bytes) {
    if (!bytes.empty()) {
        const auto kind = static_cast<ObjectKind>(bytes[0]);

        if (kind == ObjectKind::Game || kind == ObjectKind::Setup || kind == ObjectKind::Session)
            return kind;
    }

    throw std::runtime_error("unknown object kind");
}

namespace detail {

inline void put_setup_values(std::vector<std::uint8_t>& out, const std::vector<Setup::Value>& values) {
    if (values.size() > Setup::max_values)
        throw std::runtime_error("setup value capacity exceeded");

    put(out, values.size(), 1);

    for (const auto& value : values) {
        put(out, value.key, 4);
        put(out, value.value, 4);
    }
}

} // namespace detail

/**
 * @throws std::runtime_error If a field is too long.
 */
inline std::vector<std::uint8_t> encode(const Setup& setup) {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Setup)};
    detail::put_string(out, setup.name, 2);
    detail::put(out, setup.revision, 4);
    detail::put_string(out, setup.game, 2);
    detail::put_setup_values(out, setup.info);

    if (setup.names.size() > Setup::max_values)
        throw std::runtime_error("setup names capacity exceeded");

    detail::put(out, setup.names.size(), 1);

    for (const auto& list : setup.names) {
        if (list.names.size() > 0xff)
            throw std::runtime_error("setup names capacity exceeded");

        detail::put(out, list.key, 4);
        detail::put(out, list.names.size(), 1);

        for (const auto& name : list.names)
            detail::put_string(out, name, 1);
    }

    if (setup.rows.size() > Setup::max_rows)
        throw std::runtime_error("setup row capacity exceeded");

    detail::put_count(out, setup.rows.size());

    for (const auto& row : setup.rows) {
        detail::put(out, row.match, 1);

        if (row.match & (Setup::Row::mac_match | Setup::Row::uid_match))
            detail::put(out, row.id, 6);

        if (row.match & Setup::Row::name_match)
            detail::put_string(out, row.name, 1);

        if (row.match & Setup::Row::colour_match)
            detail::put(out, row.colour, 1);

        if (row.match & Setup::Row::marking_match)
            detail::put(out, row.marking, 2);

        detail::put_string(out, row.class_name, 1);
        detail::put_setup_values(out, row.values);
    }

    if (setup.devices.size() > Setup::max_devices)
        throw std::runtime_error("setup device capacity exceeded");

    detail::put(out, setup.devices.size(), 1);

    for (const auto& device : setup.devices) {
        const auto named = !device.nickname.empty();
        detail::put(out, device.id, 6);
        detail::put(out, (device.link ? 1u : 0u) | (device.place ? 2u : 0u) | (named ? 4u : 0u), 1);

        if (device.link)
            detail::put_string(out, *device.link, 1);

        if (device.place) {
            detail::put_string(out, device.place->map, 1);
            detail::put(out, device.place->x, 2);
            detail::put(out, device.place->y, 2);
        }

        if (named)
            detail::put_string(out, device.nickname, 1);
    }

    return out;
}

/**
 * @throws std::runtime_error If there are too many environment values.
 */
inline std::vector<std::uint8_t> encode(const Session& session) {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Session)};
    detail::put(out, session.nonce, 8);
    detail::put(out, session.game, 8);
    detail::put(out, session.setup, 8);
    detail::put(out, session.root, 8);
    detail::put(out, static_cast<std::uint8_t>(session.root_type), 1);

    if (session.environment.size() > Session::max_environment)
        throw std::runtime_error("session environment capacity exceeded");

    detail::put(out, session.environment.size(), 1);

    for (const auto& value : session.environment) {
        detail::put(out, value.code, 4);
        detail::put(out, value.value, 4);
    }

    return out;
}

namespace detail {

/// Numeric setup values, refusing a repeated key.
inline std::vector<Setup::Value> read_setup_values(Reader& in) {
    const auto count = in.get(1);

    if (count > Setup::max_values)
        throw std::runtime_error("setup value capacity exceeded");

    std::vector<Setup::Value> out;

    for (std::size_t i = 0; i < count; ++i) {
        const auto key = static_cast<std::uint32_t>(in.get(4));
        const auto value = static_cast<std::uint32_t>(in.get(4));

        if (std::any_of(out.begin(), out.end(), [&](const auto& old) { return old.key == key; }))
            throw std::runtime_error("duplicate numeric setup key");

        out.push_back({.key = key, .value = value});
    }

    return out;
}

} // namespace detail

/**
 * @throws std::runtime_error If the bytes are malformed or a MAC, name or UID is listed twice, or a device out of
 * order. Which rows make sense
 * for the game is `validate_setup`'s to check.
 */
inline Setup decode_setup(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != static_cast<std::uint8_t>(ObjectKind::Setup))
        throw std::runtime_error("unknown setup format");

    Setup out;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));
    out.game = in.get_string(2);

    out.info = detail::read_setup_values(in);
    const auto lists = in.get(1);

    for (std::uint64_t i = 0; i < lists; ++i) {
        auto& list = out.names.emplace_back(Setup::Names{.key = static_cast<std::uint32_t>(in.get(4))});

        for (auto names = in.get(1); names > 0; --names)
            list.names.push_back(in.get_string(1));
    }

    const auto count = in.get(2);

    if (count > Setup::max_rows)
        throw std::runtime_error("setup row capacity exceeded");

    for (std::uint64_t i = 0; i < count; ++i) {
        using Row = Setup::Row;
        Row row{.match = static_cast<std::uint8_t>(in.get(1))};

        if (row.match > 31)
            throw std::runtime_error("invalid setup row match");

        if (row.match & (Row::mac_match | Row::uid_match))
            row.id = in.get(6);

        if (row.match & Row::name_match)
            row.name = in.get_string(1);

        if (row.match & Row::colour_match)
            row.colour = static_cast<std::uint8_t>(in.get(1));

        if (row.match & Row::marking_match)
            row.marking = static_cast<std::uint16_t>(in.get(2));

        row.class_name = in.get_string(1);
        row.values = detail::read_setup_values(in);
        const auto alone = row.match == Row::mac_match || row.match == Row::name_match || row.match == Row::uid_match;
        const auto twice = alone && std::ranges::any_of(out.rows, [&](const Row& other) {
                               return other.match == row.match && other.id == row.id && other.name == row.name;
                           });

        if (twice)
            throw std::runtime_error("identifier listed twice in a setup");

        out.rows.push_back(std::move(row));
    }

    const auto devices = in.get(1);
    out.devices.reserve(static_cast<std::size_t>(devices));

    for (std::uint64_t i = 0; i < devices; ++i) {
        Setup::Device device{.id = in.get(6)};
        const auto has = in.get(1);

        if (has > 7 || (!out.devices.empty() && device.id <= out.devices.back().id))
            throw std::runtime_error("invalid setup device");

        if (has & 1)
            device.link = in.get_string(1);

        if (has & 2) {
            device.place.emplace().map = in.get_string(1);
            device.place->x = static_cast<std::uint16_t>(in.get(2));
            device.place->y = static_cast<std::uint16_t>(in.get(2));
        }

        if (has & 4)
            device.nickname = in.get_string(1);

        const auto& place = device.place;

        if ((has & 4 && device.nickname.empty()) || device.nickname.size() > Setup::max_text ||
            (place && (place->map.size() > Setup::max_text || place->x > Setup::Place::max || place->y > Setup::Place::max)))
            throw std::runtime_error("invalid setup device");

        out.devices.push_back(std::move(device));
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in a setup");

    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Session decode_session(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != static_cast<std::uint8_t>(ObjectKind::Session))
        throw std::runtime_error("unknown session format");

    Session out{.nonce = in.get(8), .game = in.get(8), .setup = in.get(8), .root = in.get(8)};
    const auto root_type = in.get(1);

    if (root_type > static_cast<std::uint8_t>(RootType::Full))
        throw std::runtime_error("invalid session root type");

    out.root_type = static_cast<RootType>(root_type);
    const auto count = in.get(1);

    if (count > Session::max_environment)
        throw std::runtime_error("session environment capacity exceeded");

    for (std::uint64_t i = 0; i < count; ++i) {
        const Session::Value value{.code = static_cast<std::uint32_t>(in.get(4)),
                                   .value = static_cast<std::uint32_t>(in.get(4))};
        const auto duplicate = std::any_of(out.environment.begin(), out.environment.end(),
                                           [&](const auto& other) { return other.code == value.code; });

        if (duplicate)
            throw std::runtime_error("duplicate session environment code");

        out.environment.push_back(value);
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in a session");

    return out;
}

/**
 * @brief Check an object before storing it.
 * @throws std::runtime_error If it is malformed.
 */
inline void validate_object(std::span<const std::uint8_t> bytes) {
    switch (object_kind(bytes)) {
    case ObjectKind::Game:
        decode_package_index(bytes);
        break;

    case ObjectKind::Setup:
        decode_setup(bytes);
        break;

    case ObjectKind::Session:
        decode_session(bytes);
        break;
    }
}

} // namespace bricks::tet
