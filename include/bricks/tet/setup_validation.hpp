#pragma once

#include "bricks/tet/bayou/setup.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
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
        CardRow,            ///< A card row matches nothing, repeats a UID, or names a class that is no guest class.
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

/// The values of a setup entry or card row against the keys `type` requires: each present once, in range.
template <class Add>
void value_problems(const PackageIndex& index, const PackageIndex::Class& type, const std::vector<Setup::Value>& values,
                    const Add& add) {
    using Code = SetupProblem::Code;

    for (const auto required : type.required) {
        const auto& key = index.keys[required];

        if (std::none_of(values.begin(), values.end(), [&](const auto& value) { return value.key == key.key; }))
            add(Code::MissingKey, "class " + type.name + " requires setup key " + key.name);
    }

    for (const auto& value : values) {
        const auto used = std::find_if(type.required.begin(), type.required.end(),
                                       [&](auto required) { return index.keys[required].key == value.key; });

        if (used == type.required.end()) {
            add(Code::ExtraKey, "class " + type.name + " does not use setup key " + detail::key_name(index, value.key));
            continue;
        }

        const auto& key = index.keys[*used];
        const auto labelled = std::any_of(key.labels.begin(), key.labels.end(),
                                          [&](const auto& label) { return label.value == value.value; });
        const auto text = "setup key " + key.name + " value " + std::to_string(value.value);

        if (value.value < key.min || value.value > key.max)
            add(Code::OutOfRange, text + " is outside " + std::to_string(key.min) + ".." + std::to_string(key.max));
        else if (!key.labels.empty() && !labelled)
            add(Code::LabelNotAllowed, text + " is not one of its labels");
    }
}

} // namespace detail

/**
 * @brief Why device `mac` of type `device_type` cannot join a run with class `class_name`: the class must be the
 * game's, a resident class, the singleton only on the root, have a device adapter for the type (the root may run
 * headless), and the device's setup entry, or none, must hold exactly the keys the class requires, in range. Each
 * device checks itself before it joins, the root when it lists itself (tet/docs/distribution.md#joining).
 */
inline std::vector<SetupProblem> join_problems(const PackageIndex& index, const Setup& setup, std::uint64_t root_mac,
                                               std::uint64_t mac, std::string_view device_type,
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

    static const std::vector<Setup::Value> none;
    const auto* entry = setup.find(mac);
    detail::value_problems(index, type, entry ? entry->values : none, add);
    return out;
}

/**
 * @brief Every problem that keeps a setup from being played with a game by root `root_mac`, which declares
 * `root_class` (empty: none): every singleton class must be the root's, the environment's setup keys must be in
 * the root's entry, and each card row must match by UID alone or by its persistent page, name a guest class and hold
 * exactly its keys; no UID may be listed twice. Classes are each device's own to check, the root's included, with
 * `join_problems`.
 */
inline std::vector<SetupProblem> validate_setup(const PackageIndex& index, const Setup& setup, std::uint64_t root_mac,
                                                const std::string& root_class) {
    using Code = SetupProblem::Code;
    std::vector<SetupProblem> out;

    for (const auto& type : index.classes) {
        if (type.singleton && type.name != root_class)
            out.push_back({.code = Code::SingletonNotOnRoot,
                           .mac = 0,
                           .text = "singleton class " + type.name + " must be declared by the root"});
    }

    const auto* root = setup.find(root_mac);

    for (const auto& initializer : index.environment) {
        const auto present = root && std::any_of(root->values.begin(), root->values.end(),
                                                 [&](const auto& v) { return v.key == initializer.a; });

        if (initializer.kind == PackageIndex::InitKind::RootRow && !present)
            out.push_back({.code = Code::MissingKey,
                           .mac = root_mac,
                           .text = "the environment needs setup key " + detail::key_name(index, initializer.a) +
                                   " in the root's entry"});
    }

    for (std::size_t row = 0; row < setup.cards.size(); ++row) {
        const auto& card = setup.cards[row];
        const auto uid = (card.match & Setup::Card::uid_match) != 0;
        const auto add = [&](Code code, std::string text) {
            out.push_back({.code = code, .mac = uid ? card.uid : 0, .text = "card row " + std::to_string(row) + ": " + text});
        };
        const auto earlier = std::span(setup.cards).first(row);
        const auto repeated = uid && std::any_of(earlier.begin(), earlier.end(), [&](const auto& other) {
            return (other.match & Setup::Card::uid_match) && other.uid == card.uid;
        });

        if (!card.match || (uid && card.match != Setup::Card::uid_match))
            add(Code::CardRow, "a row matches by UID alone or by colour and marking");

        if (repeated)
            add(Code::CardRow, "the UID is listed twice");

        const auto class_index = index.find_class(card.class_name);

        if (!class_index) {
            add(Code::UnknownClass, "unknown class " + card.class_name);
            continue;
        }

        const auto& type = index.classes[*class_index];

        if (!type.guest) {
            add(Code::CardRow, "class " + card.class_name + " is no guest class");
            continue;
        }

        detail::value_problems(index, type, card.values, add);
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
inline std::vector<Session::Value> resolve_environment(const PackageIndex& index, const Setup& setup,
                                                       std::uint64_t root_mac, std::uint64_t nonce) {
    std::vector<Session::Value> out;

    for (const auto& initializer : index.environment) {
        std::uint32_t value = initializer.a;

        if (initializer.kind == PackageIndex::InitKind::Random)
            value =
                bayou::detail::bounded_capture(environment_word(nonce, initializer.code), initializer.a, initializer.b);

        if (initializer.kind == PackageIndex::InitKind::RootRow) {
            const auto* root = setup.find(root_mac);
            const auto found = root ? std::find_if(root->values.begin(), root->values.end(),
                                                   [&](const auto& v) { return v.key == initializer.a; })
                                    : std::vector<Setup::Value>::const_iterator{};

            if (!root || found == root->values.end())
                throw std::runtime_error("the environment needs a setup key missing from the root's entry");

            value = found->value;
        }

        out.push_back({.code = initializer.code, .value = value});
    }

    return out;
}

} // namespace bricks::tet
