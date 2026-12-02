#pragma once

#include "bricks/tet/package.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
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
    Game = 'G', ///< A Package.
    Setup = 'S',
    Session = 'N',
};

/**
 * @brief A reusable lineup: a game and which device plays which class.
 *
 * Wire format, little endian: 'S', u8 version, str16 name, u32 revision, str16 game,
 * u16 entries x {u64 mac, str16 class, u16 choices x {str16 name, str16 value},
 * u16 setup values x {u32 key, u32 value}, u16 environment values x {u32 key, u32 value}}.
 * Version 1 omits the two numeric rows.
 */
struct Setup {
    /**
     * @brief One device's part.
     */
    struct Value {
        std::uint32_t key;
        std::uint32_t value;
        bool operator==(const Value&) const = default;
    };

    struct Entry {
        std::uint64_t mac;
        std::string class_name;
        std::vector<std::pair<std::string, std::string>> choices;
        std::vector<Value> values{};
        std::vector<Value> environment{};

        bool operator==(const Entry&) const = default;
    };

    std::string name;           ///< Stable across revisions.
    std::uint32_t revision = 0; ///< Increases per revision of the same name.
    std::string game;           ///< Game name, not a version.
    std::vector<Entry> entries;

    const Entry* find(std::uint64_t mac) const {
        const auto it = std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.mac == mac; });
        return it == entries.end() ? nullptr : &*it;
    }

    bool operator==(const Setup&) const = default;
};

/**
 * @brief One playthrough of a setup, pinning exact versions and bound to one root.
 *
 * Version 2, little endian: 'N', u8 version, u64 nonce, u64 game, u64 setup, u64 root, u8 root type.
 * Version 1 defaults to a control-only mini-root.
 */
struct Session {
    std::uint64_t nonce = 0;             ///< Random, so that every session is a distinct object.
    std::uint64_t game = 0;              ///< Game version id.
    std::uint64_t setup = 0;             ///< Setup version id.
    std::uint64_t root = 0;              ///< MAC of the root that created it.
    RootType root_type = RootType::Mini; ///< Whether this session has archival owner histories.

    bool operator==(const Session&) const = default;
};

namespace detail {

constexpr std::uint8_t setup_version = 2;
constexpr std::uint8_t session_version = 2;

inline void append_json_string(std::string& out, const std::string& text) {
    constexpr char digits[] = "0123456789abcdef";
    out += '"';

    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);

        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 0x20) {
            out += "\\u00";
            out += digits[byte >> 4];
            out += digits[byte & 15];
        } else {
            out += c;
        }
    }

    out += '"';
}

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
 * @throws std::runtime_error If a field is too long.
 */
inline std::vector<std::uint8_t> encode(const Setup& setup) {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Setup), detail::setup_version};
    detail::put_string(out, setup.name, 2);
    detail::put(out, setup.revision, 4);
    detail::put_string(out, setup.game, 2);
    detail::put_count(out, setup.entries.size());

    for (const auto& entry : setup.entries) {
        detail::put(out, entry.mac, 8);
        detail::put_string(out, entry.class_name, 2);
        detail::put_count(out, entry.choices.size());

        for (const auto& [name, value] : entry.choices) {
            detail::put_string(out, name, 2);
            detail::put_string(out, value, 2);
        }

        for (const auto* values : {&entry.values, &entry.environment}) {
            detail::put_count(out, values->size());
            for (const auto& value : *values) {
                detail::put(out, value.key, 4);
                detail::put(out, value.value, 4);
            }
        }
    }

    return out;
}

inline std::vector<std::uint8_t> encode(const Session& session) {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(ObjectKind::Session), detail::session_version};
    detail::put(out, session.nonce, 8);
    detail::put(out, session.game, 8);
    detail::put(out, session.setup, 8);
    detail::put(out, session.root, 8);
    detail::put(out, static_cast<std::uint8_t>(session.root_type), 1);
    return out;
}

/**
 * @throws std::runtime_error If the bytes are malformed or a device is listed twice.
 */
inline Setup decode_setup(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != static_cast<std::uint8_t>(ObjectKind::Setup))
        throw std::runtime_error("unknown setup format");

    const auto version = in.get(1);
    if (version != 1 && version != detail::setup_version)
        throw std::runtime_error("unknown setup format");

    Setup out;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));
    out.game = in.get_string(2);

    const auto entry_count = in.get(2);

    for (std::uint64_t i = 0; i < entry_count; ++i) {
        Setup::Entry entry{.mac = in.get(8), .class_name = in.get_string(2), .choices = {}};
        const auto choice_count = in.get(2);

        for (std::uint64_t j = 0; j < choice_count; ++j) {
            auto name = in.get_string(2);
            entry.choices.emplace_back(std::move(name), in.get_string(2));
        }

        if (version >= 2) {
            for (auto* values : {&entry.values, &entry.environment}) {
                const auto count = in.get(2);
                if (count > 64)
                    throw std::runtime_error("setup value capacity exceeded");

                for (std::size_t j = 0; j < count; ++j) {
                    const auto key = static_cast<std::uint32_t>(in.get(4));
                    const auto value = static_cast<std::uint32_t>(in.get(4));
                    if (std::any_of(values->begin(), values->end(), [&](const auto& old) { return old.key == key; }))
                        throw std::runtime_error("duplicate numeric setup key");

                    values->push_back({.key = key, .value = value});
                }
            }
        }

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
    if (version != 1 && version != detail::session_version)
        throw std::runtime_error("unknown session format");

    Session out{.nonce = in.get(8), .game = in.get(8), .setup = in.get(8), .root = in.get(8)};
    if (version >= 2) {
        const auto root_type = in.get(1);
        if (root_type > static_cast<std::uint8_t>(RootType::Full))
            throw std::runtime_error("invalid session root type");

        out.root_type = static_cast<RootType>(root_type);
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
        decode_package(bytes);
        break;

    case ObjectKind::Setup:
        decode_setup(bytes);
        break;

    case ObjectKind::Session:
        decode_session(bytes);
        break;
    }
}

/**
 * @brief Why an entry cannot be played, or nothing if it can.
 */
inline std::optional<std::string> entry_problem(const Package& game, const Setup::Entry& entry,
                                                const std::string& hardware) {
    const auto type = std::find_if(game.classes.begin(), game.classes.end(),
                                   [&](const Package::Class& c) { return c.name == entry.class_name; });

    if (type == game.classes.end())
        return "unknown class " + entry.class_name;

    const auto adapted = std::any_of(game.bundles.begin(), game.bundles.end(), [&](const Package::Bundle& b) {
        return b.class_name == entry.class_name && b.hardware == hardware;
    });

    if (!adapted)
        return "class " + entry.class_name + " has no adapter for " + hardware;

    if (entry.choices.size() != type->choices.size())
        return "wrong number of choices";

    for (const auto& choice : type->choices) {
        const auto chosen = std::find_if(entry.choices.begin(), entry.choices.end(),
                                         [&](const auto& c) { return c.first == choice.name; });

        if (chosen == entry.choices.end())
            return "missing choice " + choice.name;

        if (std::find(choice.allowed.begin(), choice.allowed.end(), chosen->second) == choice.allowed.end())
            return "invalid choice " + choice.name;
    }

    return std::nullopt;
}

/**
 * @brief Choices as the JSON object the engine takes.
 */
inline std::string choices_json(const Setup::Entry& entry) {
    std::string out = "{";

    for (const auto& [name, value] : entry.choices) {
        if (out.size() > 1)
            out += ',';

        detail::append_json_string(out, name);
        out += ':';
        detail::append_json_string(out, value);
    }

    return out + "}";
}

} // namespace bricks::tet
