#pragma once

#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/sha256.hpp"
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
    Game = 'G', ///< A package, named by the hash of its bytes.
    Setup = 'S', ///< Named by its number.
    Notes = 'D', ///< The root's notes of the devices of one setup, named by the setup's number; never sent.
};

/**
 * @brief A preset of a game with a number the organizer chose: the game, its game-wide values (`info`) and its rows. A
 * new setup under a number replaces the one stored there; a device that holds a setup under that number keeps it and
 * does not learn of the new one (docs/sessions.md).
 *
 * A row matches devices or cards by an inherent identifier and gives them a class and values (docs/storage.md): a device
 * by its MAC, its persistent name or its colour and/or marking, a card by its UID or by its persistent page's colour
 * and/or marking. A device plays
 * the class the organizer stored on it, else its row's, else the one it declares; a card no row matches gets its host's
 * default. A manual row matches nothing: its class expects devices the organizer links by hand, which take its values
 * (docs/setups.md).
 *
 * Wire format, little endian: 'S', u16 format version (`format_version`), u16 number, str16 name, str16 game, values
 * info,
 * u8 lists x {u32 key, u8 names x str8 name}, u16 rows x {u8 match, [6 B MAC or UID], [str8 name], [u8 colour], [u16 marking], str8 class, values};
 * values are u8 x {u32 key, u32 value}. A row's match bits say which of MAC (b0), name (b1), UID (b2), colour (b3) and
 * marking (b4) follow, in that order: one of MAC, name or UID alone, or colour and/or marking, with b5 for a device's;
 * b6 alone is a manual row.
 */
struct Setup {
    static constexpr std::size_t max_values = 64; ///< Per row and for `info`, as `bayou::max_setup_entries`.
    static constexpr std::size_t max_text = 32;   ///< Bytes of a name in a list of names.
    static constexpr std::size_t max_rows = 255;  ///< So that an admission names its row in one byte.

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
                                      marking_match = 16, device_marker = 32, manual_match = 64;
        static constexpr std::uint8_t device_matches = mac_match | name_match | device_marker | manual_match;

        std::uint8_t match = 0;
        std::uint64_t id = 0; ///< A device's MAC, or a card's id: its UID's six serial bytes.
        std::string name{};   ///< A device's persistent name (docs/sessions.md).
        std::uint8_t colour = 0;
        std::uint16_t marking = 0;
        std::string class_name{}; ///< Empty in a device row: the device plays the class it declares.
        std::vector<Value> values{};

        /// A row of devices, not cards: one that matches devices, or a manual one.
        bool device() const {
            return (match & device_matches) != 0;
        }

        bool operator==(const Row&) const = default;
    };

    std::uint16_t number = 0;  ///< From 1; the setup's id.
    std::string name;
    std::string game;           ///< Game name, not a version.
    std::vector<Value> info{};  ///< Game-wide values, which every class reads (`game.params`).

    /// A list of names the game's `setup.names` takes, by its setup key.
    struct Names {
        std::uint32_t key = 0;
        std::vector<std::string> names{};

        bool operator==(const Names&) const = default;
    };

    std::vector<Names> names{}; ///< The lists of names, each at most 32 names of 1 to 32 bytes.
    std::vector<Row> rows{};    ///< In the order a host tries them for a card, after a row naming the card's UID.

    /**
     * The row of the device with MAC `mac`, persistent name `device_name` (empty: none) and colour and marking `marker`:
     * one naming its MAC, else one naming its name, else the first of its colour and/or marking.
     */
    std::optional<std::uint8_t> device_row(std::uint64_t mac, std::string_view device_name,
                                           const Marker& marker = {}) const {
        const auto find = [&](auto matches) -> std::optional<std::uint8_t> {
            const auto it = std::find_if(rows.begin(), rows.end(), matches);
            return it == rows.end() ? std::nullopt : std::optional(static_cast<std::uint8_t>(it - rows.begin()));
        };

        if (const auto found = find([&](const Row& row) { return row.match == Row::mac_match && row.id == mac; }))
            return found;

        if (!device_name.empty()) {
            if (const auto found =
                    find([&](const Row& row) { return row.match == Row::name_match && row.name == device_name; }))
                return found;
        }

        // A row names no colour 0 nor marking 0 (`validate_setup`): a device that keeps the defaults matches none by them.
        return find([&](const Row& row) {
            return (row.match & Row::device_marker) && (!(row.match & Row::colour_match) || row.colour == marker.colour) &&
                   (!(row.match & Row::marking_match) || row.marking == marker.marking);
        });
    }

    /// The manual row of class `name`, whose values the devices linked to it by hand take (docs/setups.md).
    std::optional<std::uint8_t> manual_row(std::string_view name) const {
        const auto it = std::ranges::find_if(
            rows, [&](const Row& row) { return row.match == Row::manual_match && row.class_name == name; });
        return it == rows.end() ? std::nullopt : std::optional(static_cast<std::uint8_t>(it - rows.begin()));
    }

    /**
     * The row of a device that the organizer linked to class `linked` (empty: none): its own (`device_row`), unless it
     * has none or that names another class, and `linked` has a manual row; then that.
     */
    std::optional<std::uint8_t> linked_row(std::uint64_t mac, std::string_view device_name,
                                           const Marker& marker, std::string_view linked) const {
        const auto own = device_row(mac, device_name, marker);

        if (linked.empty() || (own && (rows[*own].class_name.empty() || rows[*own].class_name == linked)))
            return own;

        const auto manual = manual_row(linked);
        return manual ? manual : own;
    }

    /// Row `index`, or none for `Admission::no_row` or an index past the rows.
    const Row* row(std::uint8_t index) const {
        return index < rows.size() ? &rows[index] : nullptr;
    }

    bool operator==(const Setup&) const = default;
};

/// The library id of setup `number`.
constexpr std::uint64_t setup_id(std::uint16_t number) {
    return 0x5345'5455'0000'0000u | number;
}

/// The library id of the root's notes of setup `number`.
constexpr std::uint64_t notes_id(std::uint16_t number) {
    return 0x4e4f'5445'0000'0000u | number;
}

/**
 * @brief What the root keeps of the devices of one setup: the class the organizer stored on each, and where it stands
 * and its nickname, which only people read (docs/sessions.md). A library object only the root has.
 *
 * Wire format, little endian: 'D', u16 format version (`format_version`), u16 setup number, u16 devices x {6 B MAC,
 * u8 has, [str8 class], [str8 map, u16 x, u16 y], [str8 nickname]} by ascending MAC, whose has bits say which of class (b0), place (b1) and nickname (b2)
 * follow, in that order.
 */
struct Notes {
    static constexpr std::size_t max_devices = 0xffff; ///< As many as its u16 count holds.
    static constexpr std::size_t max_text = 32; ///< Bytes of a map's name or a nickname.

    /// Where a device stands: on the map of that name, in ten-thousandths of its width and height.
    struct Place {
        static constexpr std::uint16_t max = 10'000;

        std::string map{};
        std::uint16_t x = 0;
        std::uint16_t y = 0;

        bool operator==(const Place&) const = default;
    };

    /// What the organizer says of one device.
    struct Device {
        std::uint64_t id = 0;              ///< Its MAC.
        std::optional<std::string> link{}; ///< The class stored on it; empty: none.
        std::optional<Place> place{};
        std::string nickname{};

        bool operator==(const Device&) const = default;
    };

    std::uint16_t setup = 0;
    std::vector<Device> devices{}; ///< By ascending MAC.

    /// What is said of the device with MAC `mac`, if anything.
    const Device* device(std::uint64_t mac) const {
        const auto it = std::ranges::find(devices, mac, &Device::id);
        return it == devices.end() ? nullptr : &*it;
    }

    /// The entry of `mac`, added if there is none.
    Device& at(std::uint64_t mac) {
        auto it = std::ranges::lower_bound(devices, mac, {}, &Device::id);

        if (it == devices.end() || it->id != mac)
            it = devices.insert(it, Device{.id = mac});

        return *it;
    }

    /// Drops entries that say nothing.
    void tidy() {
        std::erase_if(devices, [](const Device& device) {
            return (!device.link || device.link->empty()) && !device.place && device.nickname.empty();
        });
    }

    bool operator==(const Notes&) const = default;
};

/**
 * @brief Kind of an encoded object.
 * @throws std::runtime_error If it is none.
 */
inline ObjectKind object_kind(std::span<const std::uint8_t> bytes) {
    if (!bytes.empty()) {
        const auto kind = static_cast<ObjectKind>(bytes[0]);

        if (kind == ObjectKind::Game || kind == ObjectKind::Setup || kind == ObjectKind::Notes)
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
    if (setup.number == 0)
        throw std::runtime_error("a setup's number is from 1");

    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Setup)};
    detail::put(out, format_version, 2);
    detail::put(out, setup.number, 2);
    detail::put_string(out, setup.name, 2);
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

    return out;
}

/**
 * @throws std::runtime_error If a field is too long or there are too many devices.
 */
inline std::vector<std::uint8_t> encode(const Notes& notes) {
    if (notes.devices.size() > Notes::max_devices)
        throw std::runtime_error("too many devices in the notes");

    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Notes)};
    detail::put(out, format_version, 2);
    detail::put(out, notes.setup, 2);
    detail::put(out, notes.devices.size(), 2);

    for (const auto& device : notes.devices) {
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

    require_format("this setup", in.get(2), "save it again on the admin page");
    Setup out;
    out.number = static_cast<std::uint16_t>(in.get(2));
    out.name = in.get_string(2);
    out.game = in.get_string(2);

    if (out.number == 0)
        throw std::runtime_error("a setup's number is from 1");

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

        if (row.match > 63 && row.match != Row::manual_match)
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
        const auto twice = std::ranges::any_of(out.rows, [&](const Row& other) {
            return other.match == row.match &&
                   (alone ? other.id == row.id && other.name == row.name
                          : row.match == Row::manual_match && other.class_name == row.class_name);
        });

        if (twice)
            throw std::runtime_error(alone ? "identifier listed twice in a setup" : "manual class listed twice in a setup");

        out.rows.push_back(std::move(row));
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in a setup");

    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed or a device is out of order.
 */
inline Notes decode_notes(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != static_cast<std::uint8_t>(ObjectKind::Notes))
        throw std::runtime_error("unknown notes format");

    require_format("these notes", in.get(2), "erase them with wipe");
    Notes out{.setup = static_cast<std::uint16_t>(in.get(2))};
    const auto devices = in.get(2);

    if (devices > Notes::max_devices)
        throw std::runtime_error("too many devices in the notes");

    for (std::uint64_t i = 0; i < devices; ++i) {
        Notes::Device device{.id = in.get(6)};
        const auto has = in.get(1);

        if (has > 7 || (!out.devices.empty() && device.id <= out.devices.back().id))
            throw std::runtime_error("invalid notes device");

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

        if ((has & 4 && device.nickname.empty()) || device.nickname.size() > Notes::max_text ||
            (place && (place->map.size() > Notes::max_text || place->x > Notes::Place::max || place->y > Notes::Place::max)))
            throw std::runtime_error("invalid notes device");

        out.devices.push_back(std::move(device));
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in notes");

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

    case ObjectKind::Notes:
        decode_notes(bytes);
        break;
    }
}

/**
 * @brief The library id of an encoded object: a game's hash, or the number of a setup or of the setup that notes are of.
 * @throws std::runtime_error If it is too short.
 */
inline std::uint64_t stored_id(std::span<const std::uint8_t> bytes) {
    const auto kind = object_kind(bytes);

    if (kind == ObjectKind::Game)
        return object_id(bytes);

    // After the kind and the format version.
    const auto number = static_cast<std::uint16_t>(detail::Reader{.bytes = bytes, .offset = 3}.get(2));
    return kind == ObjectKind::Setup ? setup_id(number) : notes_id(number);
}

} // namespace bricks::tet
