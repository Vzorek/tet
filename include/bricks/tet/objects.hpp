#pragma once

#include "bricks/tet/package.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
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
 * @brief A reusable lineup: a game and which device plays which class with which setup values.
 *
 * Version 3 wire format, little endian: 'S', u8 3, str16 name, u32 revision, str16 game,
 * u16 entries x {u64 mac, str16 class, u8 values x {u32 key, u32 value}}.
 * Versions 1 and 2 still decode, keeping only their numeric values, and are invalid for version 4 packages.
 */
struct Setup {
    static constexpr std::uint8_t current_version = 3;
    static constexpr std::size_t max_values = 64; ///< Per entry, as `bayou::max_setup_entries`.

    struct Value {
        std::uint32_t key;
        std::uint32_t value;

        bool operator==(const Value&) const = default;
    };

    /**
     * @brief One device's part.
     */
    struct Entry {
        std::uint64_t mac;
        std::string class_name;
        std::vector<Value> values{};

        bool operator==(const Entry&) const = default;
    };

    std::string name;           ///< Stable across revisions.
    std::uint32_t revision = 0; ///< Increases per revision of the same name.
    std::string game;           ///< Game name, not a version.
    std::vector<Entry> entries;
    std::uint8_t version = current_version; ///< Older versions must be saved again for current games.

    const Entry* find(std::uint64_t mac) const {
        const auto it = std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.mac == mac; });
        return it == entries.end() ? nullptr : &*it;
    }

    bool operator==(const Setup&) const = default;
};

/**
 * @brief One playthrough of a setup, pinning exact versions and bound to one root.
 *
 * Version 3, little endian: 'N', u8 3, u64 nonce, u64 game, u64 setup, u64 root, u8 root type,
 * u8 environment x {u32 code, u32 value}. The environment start values are resolved once by the root that
 * created the session, so that every device starts from the same ones. Version 2 lacks them; version 1 also
 * lacks the root type and defaults to a control-only partial root.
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

namespace detail {

constexpr std::uint8_t session_version = 3;

} // namespace detail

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

/**
 * @brief Encode in the current version, whatever version it was decoded from.
 * @throws std::runtime_error If a field is too long.
 */
inline std::vector<std::uint8_t> encode(const Setup& setup) {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Setup), Setup::current_version};
    detail::put_string(out, setup.name, 2);
    detail::put(out, setup.revision, 4);
    detail::put_string(out, setup.game, 2);
    detail::put_count(out, setup.entries.size());

    for (const auto& entry : setup.entries) {
        detail::put(out, entry.mac, 8);
        detail::put_string(out, entry.class_name, 2);

        if (entry.values.size() > Setup::max_values)
            throw std::runtime_error("setup value capacity exceeded");

        detail::put(out, entry.values.size(), 1);

        for (const auto& value : entry.values) {
            detail::put(out, value.key, 4);
            detail::put(out, value.value, 4);
        }
    }

    return out;
}

/**
 * @throws std::runtime_error If there are too many environment values.
 */
inline std::vector<std::uint8_t> encode(const Session& session) {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Session), detail::session_version};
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
inline std::vector<Setup::Value> read_setup_values(Reader& in, unsigned count_width) {
    const auto count = in.get(count_width);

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

/// The parts of a version 1 or 2 entry that are no longer used: string choices and environment values.
inline void skip_legacy_entry_parts(Reader& in, std::uint8_t version, Setup::Entry& entry) {
    const auto choices = in.get(2);

    for (std::uint64_t j = 0; j < choices; ++j) {
        in.get_string(2);
        in.get_string(2);
    }

    if (version < 2)
        return;

    entry.values = read_setup_values(in, 2);
    read_setup_values(in, 2);
}

} // namespace detail

/**
 * @throws std::runtime_error If the bytes are malformed or a device is listed twice.
 */
inline Setup decode_setup(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != static_cast<std::uint8_t>(ObjectKind::Setup))
        throw std::runtime_error("unknown setup format");

    const auto version = static_cast<std::uint8_t>(in.get(1));

    if (version < 1 || version > Setup::current_version)
        throw std::runtime_error("unknown setup format");

    Setup out;
    out.version = version;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));
    out.game = in.get_string(2);

    const auto entry_count = in.get(2);

    for (std::uint64_t i = 0; i < entry_count; ++i) {
        Setup::Entry entry{.mac = in.get(8), .class_name = in.get_string(2)};

        if (version < Setup::current_version)
            detail::skip_legacy_entry_parts(in, version, entry);
        else
            entry.values = detail::read_setup_values(in, 1);

        if (out.find(entry.mac))
            throw std::runtime_error("device listed twice in a setup");

        out.entries.push_back(std::move(entry));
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

    const auto version = in.get(1);

    if (version < 1 || version > detail::session_version)
        throw std::runtime_error("unknown session format");

    Session out{.nonce = in.get(8), .game = in.get(8), .setup = in.get(8), .root = in.get(8)};

    if (version >= 2) {
        const auto root_type = in.get(1);

        if (root_type > static_cast<std::uint8_t>(RootType::Full))
            throw std::runtime_error("invalid session root type");

        out.root_type = static_cast<RootType>(root_type);
    }

    if (version >= 3) {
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
        validate_package(bytes);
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
