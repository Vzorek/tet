#pragma once

#include "bricks/tet/bayou/setup.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/transactions.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet {

/**
 * @brief Why a setup cannot be played with a game, or a warning about it. See tet/docs/scoped-setup.md.
 */
struct SetupProblem {
    enum class Code : std::uint8_t {
        LegacySetup,        ///< A version 1 or 2 setup: save it again.
        UnknownClass,       ///< The entry names a class the game does not have.
        MissingKey,         ///< A setup key the class requires is not in the entry.
        ExtraKey,           ///< The entry has a key its class does not use.
        OutOfRange,         ///< A value outside the key's range.
        LabelNotAllowed,    ///< A value in range, but not one of the key's labels.
        SingletonCount,     ///< The singleton class is not assigned exactly once.
        SingletonPlacement, ///< The singleton class is assigned to a device other than the root.
        DuplicateMac,       ///< A device is listed twice.
        NoAdapter,          ///< The device was heard with a device type its class has no device adapter for.
        UnseenDeviceType,   ///< Warning: the device was never heard, so its device adapter cannot be checked.
        GuestClass,         ///< The entry assigns a guest class, whose devices visit hosts, to a resident.
        NeighborTable,      ///< A class hears more devices than a device's neighbor table can hold.
        TransactionTable,   ///< A class answers more initiators than a device's transaction tables can hold.
    };

    Code code;
    std::uint64_t mac; ///< The entry's device, or 0 for the whole setup.
    std::string text;

    /// Warnings do not prevent a session.
    bool warning() const {
        return code == Code::UnseenDeviceType;
    }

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

/// Device type of every device heard, by MAC, including the root itself.
using SeenDeviceTypes = std::map<std::uint64_t, std::string>;

namespace detail {

class SetupValidator {
  public:
    SetupValidator(const PackageIndex& index, const Setup& setup, std::uint64_t root_mac, const SeenDeviceTypes& seen)
        : m_index(index), m_setup(setup), m_root_mac(root_mac), m_seen(seen) {}

    std::vector<SetupProblem> run() {
        if (m_setup.version < Setup::current_version) {
            add(SetupProblem::Code::LegacySetup, 0,
                "re-save setup: version " + std::to_string(m_setup.version) + " setups predate numeric setup keys");
            return std::move(m_problems);
        }

        for (std::size_t i = 0; i < m_setup.entries.size(); ++i)
            check_entry(i);

        check_singleton();
        check_environment();
        check_neighbors();
        return std::move(m_problems);
    }

  private:
    using Code = SetupProblem::Code;

    const PackageIndex& m_index;
    const Setup& m_setup;
    std::uint64_t m_root_mac;
    const SeenDeviceTypes& m_seen;
    std::vector<SetupProblem> m_problems;

    void add(Code code, std::uint64_t mac, std::string text) {
        m_problems.push_back({.code = code, .mac = mac, .text = std::move(text)});
    }

    void check_entry(std::size_t position) {
        const auto& entry = m_setup.entries[position];
        const auto earlier = std::any_of(m_setup.entries.begin(), m_setup.entries.begin() + position,
                                         [&](const auto& other) { return other.mac == entry.mac; });

        if (earlier)
            add(Code::DuplicateMac, entry.mac, "device listed twice");

        const auto class_index = m_index.find_class(entry.class_name);

        if (!class_index) {
            add(Code::UnknownClass, entry.mac, "unknown class " + entry.class_name);
            return;
        }

        const auto& type = m_index.classes[*class_index];

        if (type.guest) {
            add(Code::GuestClass, entry.mac,
                "class " + entry.class_name + " is a guest class: its devices visit hosts and are not in the setup");
            return;
        }

        check_values(entry, type);
        check_adapter(entry, *class_index);
    }

    void check_values(const Setup::Entry& entry, const PackageIndex::Class& type) {
        for (const auto required : type.required) {
            const auto& key = m_index.keys[required];
            const auto present = std::any_of(entry.values.begin(), entry.values.end(),
                                             [&](const auto& value) { return value.key == key.key; });

            if (!present)
                add(Code::MissingKey, entry.mac, "class " + type.name + " requires setup key " + key.name);
        }

        for (const auto& value : entry.values) {
            const auto used = std::find_if(type.required.begin(), type.required.end(),
                                           [&](auto required) { return m_index.keys[required].key == value.key; });

            if (used == type.required.end()) {
                add(Code::ExtraKey, entry.mac, "class " + type.name + " does not use setup key " + key_name(value.key));
                continue;
            }

            check_value(entry.mac, m_index.keys[*used], value.value);
        }
    }

    void check_value(std::uint64_t mac, const PackageIndex::Key& key, std::uint32_t value) {
        if (value < key.min || value > key.max) {
            add(Code::OutOfRange, mac,
                "setup key " + key.name + " value " + std::to_string(value) + " is outside " + std::to_string(key.min) +
                    ".." + std::to_string(key.max));
            return;
        }

        const auto labelled =
            std::any_of(key.labels.begin(), key.labels.end(), [&](const auto& label) { return label.value == value; });

        if (!key.labels.empty() && !labelled)
            add(Code::LabelNotAllowed, mac,
                "setup key " + key.name + " value " + std::to_string(value) + " is not one of its labels");
    }

    /// The root may play a class without a device adapter for its device type: it then runs headless.
    void check_adapter(const Setup::Entry& entry, std::size_t class_index) {
        if (entry.mac == m_root_mac)
            return;

        const auto seen = m_seen.find(entry.mac);

        if (seen == m_seen.end()) {
            add(Code::UnseenDeviceType, entry.mac, "device was never heard, so its device adapter cannot be checked");
            return;
        }

        if (!m_index.adapter_range(class_index, seen->second))
            add(Code::NoAdapter, entry.mac, "class " + entry.class_name + " has no device adapter for " + seen->second);
    }

    /// A device's neighbor table holds every other device of the classes its class hears, and its transaction tables
    /// every device of the classes whose transactions it answers, each within its RAM budget.
    void check_neighbors() {
        for (std::size_t i = 0; i < m_index.classes.size(); ++i) {
            const auto& type = m_index.classes[i];
            const auto entry = std::find_if(m_setup.entries.begin(), m_setup.entries.end(),
                                            [&](const auto& item) { return item.class_name == type.name; });

            if (type.hears.empty() || entry == m_setup.entries.end())
                continue;

            const auto plan = partial::neighborhood_plan(m_index, i, m_setup, entry->mac, {});

            if (!partial::fits(plan))
                add(Code::NeighborTable, 0,
                    "class " + type.name + " hears " + std::to_string(plan.capacity) + " devices, a " +
                        std::to_string(partial::Neighborhood::bytes(plan.capacity, plan.width)) +
                        " B neighbor table; a device holds at most " +
                        std::to_string(bayou::device_limits::neighborhood_bytes) + " B");

            const auto initiators = partial::transaction_initiators(m_index, i, m_setup);

            if (!partial::Transactions::fits(initiators))
                add(Code::TransactionTable, 0,
                    "class " + type.name + " answers transactions of " + std::to_string(initiators) +
                        " devices, " + std::to_string(partial::Transactions::bytes(initiators)) +
                        " B of transaction tables; a device holds at most " +
                        std::to_string(bayou::device_limits::transaction_bytes) + " B");
        }
    }

    void check_singleton() {
        for (const auto& type : m_index.classes) {
            if (!type.singleton)
                continue;

            std::size_t count = 0;

            for (const auto& entry : m_setup.entries) {
                if (entry.class_name != type.name)
                    continue;

                ++count;

                if (entry.mac != m_root_mac)
                    add(Code::SingletonPlacement, entry.mac,
                        "singleton class " + type.name + " must be played by the root");
            }

            if (count != 1)
                add(Code::SingletonCount, 0,
                    "singleton class " + type.name + " is assigned " + std::to_string(count) + " times, not once");
        }
    }

    /// Environment values taken from the root's setup row need that row to have the key.
    void check_environment() {
        const auto* root = m_setup.find(m_root_mac);

        for (const auto& initializer : m_index.environment) {
            if (initializer.kind != PackageIndex::InitKind::RootRow)
                continue;

            const auto present = root && std::any_of(root->values.begin(), root->values.end(),
                                                     [&](const auto& v) { return v.key == initializer.a; });

            if (!present && !reported_for_root_class(root, initializer.a))
                add(Code::MissingKey, m_root_mac,
                    "the environment needs setup key " + key_name(initializer.a) + " in the root's entry");
        }
    }

    /// The build makes the singleton require the keys its environment reads, so the row check already reported it.
    bool reported_for_root_class(const Setup::Entry* root, std::uint32_t key) const {
        const auto class_index = root ? m_index.find_class(root->class_name) : std::nullopt;

        if (!class_index)
            return false;

        const auto& required = m_index.classes[*class_index].required;
        return std::any_of(required.begin(), required.end(),
                           [&](auto index) { return m_index.keys[index].key == key; });
    }

    std::string key_name(std::uint32_t key) const {
        if (const auto* known = m_index.find_key(key))
            return known->name;

        return std::to_string(key);
    }
};

} // namespace detail

/**
 * @brief Every problem that keeps a setup from being played with a game, and warnings.
 * @param root_mac The root that creates or runs the session; only it may play the singleton class, and it may play
 * a class without a device adapter for its device type.
 * @param seen_device_types Device types heard, by MAC; a device that was never heard gets a warning.
 */
inline std::vector<SetupProblem> validate_setup(const PackageIndex& index, const Setup& setup, std::uint64_t root_mac,
                                                const SeenDeviceTypes& seen_device_types) {
    return detail::SetupValidator(index, setup, root_mac, seen_device_types).run();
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
