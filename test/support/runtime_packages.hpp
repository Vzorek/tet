#pragma once

#include "bricks/tet/objects.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

// Runtime packages built by the `bayou_js_packages` CMake target, and variants of them for loading tests.
namespace bricks::tet::test {

/**
 * @brief Contents of a package, for encoding test packages.
 */
struct PackageSpec {
    struct Class {
        std::string name;
        bool root = false;
        bool owner_scoped = false;
        std::vector<std::uint16_t> required{};
        std::string logic{};
        std::optional<PackageIndex::Guest> guest{};
        std::optional<PackageIndex::Advertising> advertises{};
        std::vector<PackageIndex::Hearing> hears{};
        std::uint32_t initiators = 0;
        std::optional<std::uint8_t> provisions{};
    };

    struct Adapter {
        std::uint16_t class_index;
        std::string device_type;
        std::string code;
    };

    std::string name;
    std::uint32_t revision = 1;
    Reconciliation reconciliation = Reconciliation::Never;
    Late late_pause = Late::Now;
    RootType required_root = RootType::Partial;
    std::uint16_t format = format_version; ///< Another number is refused.
    std::uint32_t setup_schema_hash = 0;
    std::vector<PackageIndex::Key> keys{};
    std::vector<PackageIndex::Environment> environment{};
    std::vector<Class> classes{};
    std::vector<Adapter> adapters{}; ///< Sorted when encoded.
    std::vector<PackageIndex::DeviceType> device_types{};
    std::vector<PackageIndex::Published> published{};
    std::uint8_t expected_hours = 8;
    std::uint32_t auto_merge_ms = 120'000;
    std::string invariants{};
    std::vector<PackageIndex::Step> schedule{};
    std::vector<std::pair<std::uint8_t, Late>> late_events{};
};

/// Package bytes, as documented in package.hpp. An independent test encoder: the TypeScript build is the real one.
inline std::vector<std::uint8_t> encode_package(const PackageSpec& spec) {
    std::vector<std::uint8_t> out{detail::package_magic};
    detail::put(out, spec.format, 2);
    detail::put_string(out, spec.name, 2);
    detail::put(out, spec.revision, 4);
    detail::put(out,
                static_cast<std::uint8_t>(static_cast<unsigned>(spec.reconciliation) << 1 |
                                          static_cast<unsigned>(spec.late_pause) << 3),
                1);
    detail::put(out, static_cast<std::uint8_t>(spec.required_root), 1);

    detail::put(out, spec.setup_schema_hash, 4);
    detail::put_count(out, spec.keys.size());

    for (const auto& key : spec.keys) {
        detail::put(out, key.key, 4);
        detail::put_string(out, key.name, 1);
        using Kind = PackageIndex::KeyKind;
        detail::put(out,
                    static_cast<std::uint8_t>((key.kind == Kind::Flag ? 1 : 0) | static_cast<unsigned>(key.source) << 1 |
                                              (key.kind == Kind::Names ? 8 : 0) | (key.names ? 16 : 0)),
                    1);
        detail::put(out, key.min, 4);
        detail::put(out, key.max, 4);

        if (key.names)
            detail::put(out, key.names, 4);
        detail::put(out, key.labels.size(), 1);

        for (const auto& label : key.labels) {
            detail::put_string(out, label.name, 1);
            detail::put(out, label.value, 4);
        }
    }

    detail::put(out, spec.environment.size(), 1);

    for (const auto& initializer : spec.environment) {
        detail::put(out, initializer.code, 4);
        detail::put(out, static_cast<std::uint8_t>(initializer.kind), 1);
        detail::put(out, initializer.a, 4);
        detail::put(out, initializer.b, 4);
    }

    detail::put_count(out, spec.classes.size());

    for (const auto& type : spec.classes) {
        detail::put_string(out, type.name, 2);
        detail::put(out,
                    (type.root ? 1 : 0) | (type.owner_scoped ? 2 : 0) | (type.guest ? 4 : 0) |
                        (type.advertises ? 8 : 0) | (type.hears.empty() ? 0 : 16) | (type.initiators ? 32 : 0) |
                        (type.provisions ? 64 : 0),
                    1);

        if (const auto& guest = type.guest) {
            detail::put(out, guest->hosts, 4);
            detail::put(out, guest->state_pages, 1);
        }

        if (const auto& advertises = type.advertises) {
            detail::put(out, advertises->period_ms, 4);
            detail::put(out, advertises->values.size(), 1);

            for (const auto& value : advertises->values) {
                detail::put(out, value.code, 4);
                detail::put(out, value.width, 1);
                detail::put(out, value.min, 4);
            }
        }

        if (!type.hears.empty()) {
            std::uint32_t mask = 0;

            for (const auto& heard : type.hears)
                mask |= 1u << heard.class_index;

            detail::put(out, mask, 4);

            for (const auto& heard : type.hears)
                detail::put(out, heard.leave_ms, 4);
        }

        if (type.initiators)
            detail::put(out, type.initiators, 4);

        if (type.provisions)
            detail::put(out, *type.provisions, 1);

        detail::put(out, type.required.size(), 1);

        for (const auto index : type.required)
            detail::put(out, index, 2);

        detail::put_string(out, type.logic, 4);
    }

    auto adapters = spec.adapters;
    std::sort(adapters.begin(), adapters.end(), [](const auto& a, const auto& b) {
        return std::pair(a.class_index, a.device_type) < std::pair(b.class_index, b.device_type);
    });
    detail::put_count(out, adapters.size());

    for (const auto& adapter : adapters) {
        detail::put(out, adapter.class_index, 2);
        detail::put_string(out, adapter.device_type, 1);
        detail::put_string(out, adapter.code, 4);
    }

    detail::put(out, spec.device_types.size(), 1);

    for (const auto& type : spec.device_types) {
        detail::put_string(out, type.device_type, 1);
        detail::put(out, static_cast<std::uint8_t>(type.touch), 1);
        detail::put(out, static_cast<std::uint8_t>(type.near), 1);
        detail::put(out, type.neighborhood_bytes, 2);
        detail::put(out, type.transaction_bytes, 2);
    }

    detail::put(out, spec.published.size(), 1);

    for (const auto& value : spec.published) {
        detail::put(out, value.code, 4);
        detail::put(out, value.width, 1);
    }

    detail::put(out, spec.expected_hours, 1);
    detail::put(out, spec.auto_merge_ms, 4);
    detail::put_string(out, spec.invariants, 4);
    detail::put(out, spec.schedule.size(), 1);

    for (const auto& step : spec.schedule) {
        detail::put(out, step.action, 1);
        detail::put(out, step.clock, 1);
        detail::put(out, static_cast<std::uint8_t>(step.prepared | step.keyed << 1), 1);
        detail::put(out, step.time, 4);
    }

    detail::put(out, spec.late_events.size(), 1);

    for (const auto& [type, late] : spec.late_events) {
        detail::put(out, type, 1);
        detail::put(out, static_cast<std::uint8_t>(late), 1);
    }

    return out;
}

/// The contents of package bytes, code included.
inline PackageSpec decode_spec(std::span<const std::uint8_t> bytes) {
    const auto index = decode_package_index(bytes);
    const auto text = [&](PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    PackageSpec out{.name = index.name,
                    .revision = index.revision,
                    .reconciliation = index.reconciliation,
                    .late_pause = index.late_pause,
                    .required_root = index.required_root,
                    .setup_schema_hash = index.setup_schema_hash,
                    .keys = index.keys,
                    .environment = index.environment,
                    .device_types = index.device_types,
                    .published = index.published,
                    .expected_hours = index.expected_hours,
                    .auto_merge_ms = index.auto_merge_ms,
                    .invariants = text(index.invariants),
                    .schedule = index.schedule,
                    .late_events = index.late_events};

    for (const auto& type : index.classes)
        out.classes.push_back({.name = type.name,
                               .root = type.root,
                               .owner_scoped = type.owner_scoped,
                               .required = type.required,
                               .logic = text(type.logic),
                               .guest = type.guest,
                               .advertises = type.advertises,
                               .hears = type.hears,
                               .initiators = type.initiators,
                               .provisions = type.provisions});

    for (const auto& adapter : index.adapters)
        out.adapters.push_back(
            {.class_index = adapter.class_index, .device_type = adapter.device_type, .code = text(adapter.code)});

    return out;
}

inline std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};

    if (bytes.empty())
        throw std::runtime_error("missing " + path);

    return bytes;
}

/// A runtime package built by CMake from a TypeScript example game.
inline std::vector<std::uint8_t> read_package(const std::string& directory, const std::string& game) {
    return read_file(directory + "/" + game + "/package.bin");
}

/**
 * @brief The scoped-setup example with another start for the game's value `discoveries` (code 131075, field 3 of the
 * class `game`, code 2), which the build declares as the literal 0.
 */
inline std::vector<std::uint8_t> scoped_package(const std::string& directory,
                                                PackageIndex::Environment discovery_start) {
    auto spec = decode_spec(read_package(directory, "scoped"));

    if (spec.environment.size() != 1 || spec.environment[0].code != discovery_start.code)
        throw std::runtime_error("the scoped example's game values changed");

    spec.environment = {discovery_start};
    return encode_package(spec);
}

/**
 * @brief Another game from the same code: a new name or revision, logic padded to `padding` more bytes, or every
 * class's logic replaced by `code`.
 */
struct PackageVariant {
    std::string name;
    std::uint32_t revision = 1;
    std::size_t padding = 0;
    std::string code{};
};

inline std::vector<std::uint8_t> package_variant(std::span<const std::uint8_t> original,
                                                 const PackageVariant& variant) {
    auto spec = decode_spec(original);
    spec.name = variant.name;
    spec.revision = variant.revision;

    for (auto& type : spec.classes) {
        if (!variant.code.empty())
            type.logic = variant.code;

        if (variant.padding)
            type.logic += "\n//" + std::string(variant.padding, 'x') + "\n";
    }

    const auto out = encode_package(spec);

    if (decode_package_index(out).name != variant.name)
        throw std::runtime_error("package variant does not round-trip");

    return out;
}

} // namespace bricks::tet::test
