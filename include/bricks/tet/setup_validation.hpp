#pragma once

#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/game/setup.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace bricks::tet {

/**
 * @brief Why a device cannot join a run with the class it declares, or a setup cannot be played with a game. See
 * tet/docs/distribution.md#joining and tet/docs/scoped-setup.md.
 */
struct SetupProblem {
    enum class Code : std::uint8_t {
        UnknownClass,       ///< The device declares a class the game does not have.
        MissingKey,         ///< A setup key the class requires is not in the device's entry.
        ExtraKey,           ///< The entry has a key its class does not use.
        OutOfRange,         ///< A value outside the key's range.
        LabelNotAllowed,    ///< A value in range, but not one of the key's labels.
        SingletonNotOnRoot, ///< The root does not declare the singleton class.
        SingletonPlacement, ///< A device other than the root declares the singleton class.
        NoAdapter,          ///< The class has no device adapter for the device's type.
        GuestClass,         ///< A resident declares a guest class, whose devices visit hosts.
        Row,                ///< A row matches by nothing valid, repeats an identifier, or names a class unfit for it.
    };

    Code code;
    std::uint64_t mac; ///< The device, or 0 for the whole setup.
    std::string text;

    /// The text, naming the device.
    std::string describe() const {
        if (!mac)
            return text;

        // Twelve digits for a 48-bit MAC; room for all sixteen of a wider value, which is printed whole.
        char device[17];
        std::snprintf(device, sizeof(device), "%012llx", static_cast<unsigned long long>(mac));
        return std::string("device ") + device + ": " + text;
    }

    bool operator==(const SetupProblem&) const = default;
};

namespace detail {

inline std::string key_name(const PackageIndex& index, std::uint32_t key) {
    const auto* known = index.find_key(key);
    return known ? known->name : std::to_string(key);
}

/**
 * The value of identifier key `key` for what `row` matched: for a device row matched by name, the value of the label
 * of that name; for a card row matched by colour, the colour, if a label has it. Nothing for any other row.
 */
inline std::optional<std::uint32_t> identifier_value(const PackageIndex::Key& key, const Setup::Row* row) {
    using Row = Setup::Row;

    if (row && row->match == Row::name_match) {
        const auto found = std::ranges::find(key.labels, row->name, &PackageIndex::Label::name);
        return found == key.labels.end() ? std::nullopt : std::optional(found->value);
    }

    if (row && (row->match & Row::colour_match)) {
        const auto found = std::ranges::find(key.labels, std::uint32_t{row->colour}, &PackageIndex::Label::value);
        return found == key.labels.end() ? std::nullopt : std::optional(found->value);
    }

    return std::nullopt;
}

/// A value against its key: in range and, if the key has labels, one of them.
template <class Add> void range_problems(const PackageIndex::Key& key, std::uint32_t value, const Add& add) {
    using Code = SetupProblem::Code;
    const auto labelled = std::ranges::any_of(key.labels, [&](const auto& label) { return label.value == value; });
    const auto text = "setup key " + key.name + " value " + std::to_string(value);

    if (value < key.min || value > key.max)
        add(Code::OutOfRange, text + " is outside " + std::to_string(key.min) + ".." + std::to_string(key.max));
    else if (!key.labels.empty() && !labelled)
        add(Code::LabelNotAllowed, text + " is not one of its labels");
}

/**
 * The values of a row (none: no row) against the keys `type` requires from it: each row key present once and in
 * range, and the identifier the row matched by among the labels of each identifier key. Game-wide keys are the whole
 * setup's, which `validate_setup` checks.
 */
template <class Add>
void value_problems(const PackageIndex& index, const PackageIndex::Class& type, const Setup::Row* row, const Add& add) {
    using Code = SetupProblem::Code;
    using Source = PackageIndex::KeySource;
    static const std::vector<Setup::Value> none;
    const auto& values = row ? row->values : none;

    for (const auto required : type.required) {
        const auto& key = index.keys[required];
        if (key.source == Source::Identifier && !identifier_value(key, row))
            add(Code::MissingKey, "class " + type.name + " reads setup key " + key.name +
                                      " from the name or colour its row matched, which must be one of its labels");

        if (key.source == Source::Row && std::ranges::none_of(values, [&](const auto& v) { return v.key == key.key; }))
            add(Code::MissingKey, "class " + type.name + " requires setup key " + key.name);
    }

    for (const auto& value : values) {
        const auto used = std::ranges::find_if(type.required, [&](auto required) {
            return index.keys[required].key == value.key && index.keys[required].source == Source::Row;
        });

        if (used == type.required.end()) {
            add(Code::ExtraKey, "class " + type.name + " does not take setup key " +
                                    detail::key_name(index, value.key) + " from its row");
            continue;
        }

        range_problems(index.keys[*used], value.value, add);
    }
}

} // namespace detail

/**
 * Whether an organizer may link class `name` to a device of type `device_type` (none: some type): a class with a
 * device adapter for it that is neither a guest's nor the root's own (tet/docs/distribution.md#linking-by-hand).
 */
inline bool linkable(const PackageIndex& index, std::string_view name,
                     const std::optional<std::string>& device_type = std::nullopt) {
    const auto at = index.find_class(name);

    if (!at || index.classes[*at].guest || index.classes[*at].singleton)
        return false;

    return std::ranges::any_of(index.adapters, [&](const auto& adapter) {
        return adapter.class_index == *at && (!device_type || adapter.device_type == *device_type);
    });
}

/// The class a device plays: its row's, if the row names one, else the one it declares.
inline const std::string& played_class(const Setup::Row* row, const std::string& declared) {
    return row && !row->class_name.empty() ? row->class_name : declared;
}

/**
 * @brief The values a device or card with row `row` (none: no row) resolves its setup initializers from: its row's,
 * the setup's game-wide values, and each identifier key's value of the name or colour the row matched by.
 * `keys` are the package's.
 */
inline std::vector<bayou::SetupEntry> setup_entries(std::span<const PackageIndex::Key> keys, const Setup& setup,
                                                    const Setup::Row* row) {
    std::vector<bayou::SetupEntry> out;
    const auto add = [&](std::uint32_t key, std::uint32_t value) { out.push_back({.key = key, .value = value}); };

    for (const auto& value : row ? std::span(row->values) : std::span<const Setup::Value>{})
        add(value.key, value.value);

    for (const auto& value : setup.info)
        add(value.key, value.value);

    for (const auto& key : keys) {
        if (key.source != PackageIndex::KeySource::Identifier)
            continue;

        if (const auto value = detail::identifier_value(key, row))
            add(key.key, *value);
    }

    return out;
}

/**
 * @brief Why device `mac` of type `device_type`, matched by `row` (none: no row), cannot join a run with class
 * `class_name`: the class must be the game's, a resident class, the singleton only on the root, have a device adapter
 * for the type (the root may run headless), and the row must hold exactly the keys the class takes from it, in range.
 * Each device checks itself before it joins, the root when it lists itself (tet/docs/distribution.md#joining).
 */
inline std::vector<SetupProblem> join_problems(const PackageIndex& index, std::uint64_t root_mac, std::uint64_t mac,
                                               const Setup::Row* row, std::string_view device_type,
                                               const std::string& class_name) {
    using Code = SetupProblem::Code;
    std::vector<SetupProblem> out;
    const auto add = [&](Code code, std::string text) { out.push_back({.code = code, .mac = mac, .text = std::move(text)}); };
    const auto class_index = index.find_class(class_name);

    if (!class_index) {
        add(Code::UnknownClass, "unknown class " + class_name);
        return out;
    }

    const auto& type = index.classes[*class_index];

    if (type.guest) {
        add(Code::GuestClass, "class " + class_name + " is a guest class: its devices visit hosts");
        return out;
    }

    if (type.singleton && mac != root_mac)
        add(Code::SingletonPlacement, "singleton class " + class_name + " must be played by the root");

    if (mac != root_mac && !index.adapter_range(*class_index, device_type))
        add(Code::NoAdapter, "class " + class_name + " has no device adapter for " + std::string(device_type));

    detail::value_problems(index, type, row, add);
    return out;
}

/**
 * @brief Every problem that keeps a setup from being played with a game by the root, matched by `root_row` (none: no
 * row), which plays `root_class` (empty: none): every singleton class must be the root's, the environment's setup keys
 * must be in the root's row, the game-wide values must hold exactly the game's game-wide keys, in range, and each row
 * must match by one identifier: a device row by MAC or name alone, naming a resident class or none, a card row by UID
 * alone or by colour and/or marking, naming a guest class and holding exactly its keys (`decode_setup` refuses a MAC,
 * name or UID listed twice), and no row may give more setup values with the game's and its identifier's than a device
 * resolves (`bayou::max_setup_entries`). Each device checks its own class and row with `join_problems`, the root's included.
 */
inline std::vector<SetupProblem> validate_setup(const PackageIndex& index, const Setup& setup,
                                                const Setup::Row* root_row, const std::string& root_class) {
    using Code = SetupProblem::Code;
    using Row = Setup::Row;
    std::vector<SetupProblem> out;
    const auto whole = [&](Code code, std::string text) {
        out.push_back({.code = code, .mac = 0, .text = std::move(text)});
    };

    for (const auto& type : index.classes) {
        if (type.singleton && type.name != root_class)
            whole(Code::SingletonNotOnRoot, "singleton class " + type.name + " must be played by the root");
    }

    for (const auto& initializer : index.environment) {
        const auto present =
            root_row && std::ranges::any_of(root_row->values, [&](const auto& v) { return v.key == initializer.a; });

        if (initializer.kind == PackageIndex::InitKind::RootRow && !present)
            whole(Code::MissingKey,
                  "the environment needs setup key " + detail::key_name(index, initializer.a) + " in the root's row");
    }

    for (const auto& key : index.keys) {
        const auto found = std::ranges::find(setup.info, key.key, &Setup::Value::key);

        if (key.source == PackageIndex::KeySource::Game && found == setup.info.end())
            whole(Code::MissingKey, "the game info needs setup key " + key.name);
        else if (key.source == PackageIndex::KeySource::Game)
            detail::range_problems(key, found->value, whole);
    }

    for (const auto& value : setup.info) {
        const auto* key = index.find_key(value.key);

        if (!key || key->source != PackageIndex::KeySource::Game)
            whole(Code::ExtraKey, "the game info does not take setup key " + detail::key_name(index, value.key));
    }

    for (std::size_t at = 0; at < setup.rows.size(); ++at) {
        const auto& row = setup.rows[at];
        const auto add = [&](Code code, std::string text) {
            out.push_back({.code = code,
                           .mac = row.match & (Row::mac_match | Row::uid_match) ? row.id : 0,
                           .text = "row " + std::to_string(at) + ": " + text});
        };
        const auto alone = row.match == Row::mac_match || row.match == Row::name_match || row.match == Row::uid_match;
        const auto label = row.match && !(row.match & ~(Row::colour_match | Row::marking_match));

        if (!alone && !label)
            add(Code::Row, "a row matches by a MAC, a name or a UID alone, or by colour and/or marking");

        if (row.match == Row::name_match && (row.name.empty() || !valid_device_identifier(row.name)))
            add(Code::Row, "a name is 1 to 12 ASCII letters, digits, '-' or '_'");

        // What a device or card of this row resolves its setup from, as `resolve_setup` takes at most.
        if (const auto entries = setup_entries(index.keys, setup, &row).size(); entries > bayou::max_setup_entries)
            add(Code::Row, "its values, the game's values and its identifier's together are " + std::to_string(entries) +
                               " setup values, over the " + std::to_string(bayou::max_setup_entries) +
                               " a device resolves");

        if (row.device() && row.class_name.empty())
            continue;

        const auto class_index = index.find_class(row.class_name);

        if (!class_index) {
            add(Code::UnknownClass, "unknown class " + row.class_name);
            continue;
        }

        const auto& type = index.classes[*class_index];

        if (row.device() && type.guest)
            add(Code::Row, "class " + row.class_name + " is a guest class, which cards play");
        else if (!row.device() && !type.guest)
            add(Code::Row, "class " + row.class_name + " is no guest class");
        else if (!row.device())
            detail::value_problems(index, type, &row, add);
    }

    for (const auto& device : setup.devices) {
        if (device.link && !device.link->empty() && !linkable(index, *device.link))
            out.push_back({.code = Code::Row, .mac = device.id, .text = "class " + *device.link + " cannot be linked"});
    }

    return out;
}

/**
 * @brief One random environment word, from the session nonce and the field code.
 *
 * Reuses the setup randomness `bayou::detail::setup_word`: the nonce's low 32 bits are the run seed, and its high
 * 32 bits, as a big-endian 48-bit MAC, take the device MAC's place. See tet/docs/scoped-setup.md.
 */
constexpr std::uint32_t environment_word(std::uint64_t nonce, std::uint32_t code) {
    const auto high = static_cast<std::uint32_t>(nonce >> 32);
    const bayou::SetupContext context{.mac = {0, 0, static_cast<std::uint8_t>(high >> 24),
                                              static_cast<std::uint8_t>(high >> 16),
                                              static_cast<std::uint8_t>(high >> 8), static_cast<std::uint8_t>(high)},
                                      .run_seed = static_cast<std::uint32_t>(nonce)};
    return bayou::detail::setup_word(context, code);
}

/**
 * @brief The environment start values of a new session, resolved once by its root.
 * @throws std::runtime_error If a value comes from a root setup row that lacks it; `validate_setup` reports that.
 */
inline std::vector<Session::Value> resolve_environment(const PackageIndex& index, const Setup::Row* root_row,
                                                       std::uint64_t nonce) {
    std::vector<Session::Value> out;

    for (const auto& initializer : index.environment) {
        std::uint32_t value = initializer.a;

        if (initializer.kind == PackageIndex::InitKind::Random)
            value =
                bayou::detail::bounded_capture(environment_word(nonce, initializer.code), initializer.a, initializer.b);

        if (initializer.kind == PackageIndex::InitKind::RootRow) {
            const auto found = root_row ? std::ranges::find(root_row->values, initializer.a, &Setup::Value::key)
                                        : std::vector<Setup::Value>::const_iterator{};

            if (!root_row || found == root_row->values.end())
                throw std::runtime_error("the environment needs a setup key missing from the root's row");

            value = found->value;
        }

        out.push_back({.code = initializer.code, .value = value});
    }

    return out;
}

} // namespace bricks::tet
