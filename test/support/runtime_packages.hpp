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
 * @brief Contents of a version 4 package, for encoding test packages.
 */
struct PackageSpec {
    struct Class {
        std::string name;
        bool singleton = false;
        bool owner_scoped = false;
        std::vector<std::uint16_t> required{};
        std::string logic{};
        std::optional<PackageIndex::Guest> guest{};
        std::optional<PackageIndex::Advertising> advertises{};
        std::vector<PackageIndex::Hearing> hears{};
        std::uint32_t initiators = 0;
    };

    struct Adapter {
        std::uint16_t class_index;
        std::string device_type;
        std::string code;
    };

    std::string name;
    std::uint32_t revision = 1;
    bool allow_pause = false;
    Reconciliation reconciliation = Reconciliation::Never;
    RootType required_root = RootType::Partial;
    Package::Execution execution = Package::Execution::BayouJs;
    std::uint32_t setup_schema_hash = 0;
    std::vector<PackageIndex::Key> keys{};
    std::vector<PackageIndex::Environment> environment{};
    std::vector<Class> classes{};
    std::vector<Adapter> adapters{}; ///< Sorted when encoded.
    std::vector<PackageIndex::Distance> distances{};
};

/// Version 4 bytes, as documented in package.hpp. An independent test encoder: the TypeScript build is the real one.
inline std::vector<std::uint8_t> encode_package(const PackageSpec& spec) {
    std::vector<std::uint8_t> out{detail::package_magic, detail::indexed_package_version};
    detail::put_string(out, spec.name, 2);
    detail::put(out, spec.revision, 4);
    detail::put(out, static_cast<std::uint8_t>(spec.allow_pause | static_cast<unsigned>(spec.reconciliation) << 1), 1);
    detail::put(out, static_cast<std::uint8_t>(spec.required_root), 1);
    detail::put(out, static_cast<std::uint8_t>(spec.execution), 1);

    detail::put(out, spec.setup_schema_hash, 4);
    detail::put_count(out, spec.keys.size());

    for (const auto& key : spec.keys) {
        detail::put(out, key.key, 4);
        detail::put_string(out, key.name, 1);
        detail::put(out, static_cast<std::uint8_t>(key.kind), 1);
        detail::put(out, key.min, 4);
        detail::put(out, key.max, 4);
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
                    (type.singleton ? 1 : 0) | (type.owner_scoped ? 2 : 0) | (type.guest ? 4 : 0) |
                        (type.advertises ? 8 : 0) | (type.hears.empty() ? 0 : 16) | (type.initiators ? 32 : 0),
                    1);

        if (const auto& guest = type.guest) {
            detail::put(out, guest->hosts, 4);

            for (const auto byte :
                 {guest->first_page, guest->pages, guest->ring, guest->state_pages, guest->targets, guest->entry_words})
                detail::put(out, byte, 1);

            detail::put(out, guest->recorded, 8);
        }

        if (const auto& advertises = type.advertises) {
            detail::put(out, advertises->period_ms, 4);
            detail::put(out, advertises->values, 1);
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

    detail::put(out, spec.distances.size(), 1);

    for (const auto& distance : spec.distances) {
        detail::put_string(out, distance.device_type, 1);
        detail::put(out, static_cast<std::uint8_t>(distance.touch), 1);
        detail::put(out, static_cast<std::uint8_t>(distance.near), 1);
    }

    return out;
}

/// The contents of version 4 bytes, code included.
inline PackageSpec decode_spec(std::span<const std::uint8_t> bytes) {
    const auto index = decode_package_index(bytes);
    const auto text = [&](PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    PackageSpec out{.name = index.name,
                    .revision = index.revision,
                    .allow_pause = index.allow_pause,
                    .reconciliation = index.reconciliation,
                    .required_root = index.required_root,
                    .execution = index.execution,
                    .setup_schema_hash = index.setup_schema_hash,
                    .keys = index.keys,
                    .environment = index.environment,
                    .distances = index.distances};

    for (const auto& type : index.classes)
        out.classes.push_back({.name = type.name,
                               .singleton = type.singleton,
                               .owner_scoped = type.owner_scoped,
                               .required = type.required,
                               .logic = text(type.logic),
                               .guest = type.guest,
                               .advertises = type.advertises,
                               .hears = type.hears,
                               .initiators = type.initiators});

    for (const auto& adapter : index.adapters)
        out.adapters.push_back(
            {.class_index = adapter.class_index, .device_type = adapter.device_type, .code = text(adapter.code)});

    return out;
}

/**
 * @brief The same game as a superseded version 3 package: one bundle per device adapter, its class's logic followed
 * by the device adapter, as the build used to emit them. Only for checking that such packages are refused.
 */
inline std::vector<std::uint8_t> encode_version3(const PackageSpec& spec) {
    std::vector<std::uint8_t> out{detail::package_magic, detail::runtime_package_version};
    detail::put_string(out, spec.name, 2);
    detail::put(out, spec.revision, 4);
    detail::put(out, static_cast<std::uint8_t>(spec.allow_pause), 1);
    detail::put(out, static_cast<std::uint8_t>(spec.required_root), 1);
    detail::put(out, static_cast<std::uint8_t>(Package::Execution::BayouJs), 1);
    detail::put_string(out, "", 4);
    detail::put_count(out, spec.classes.size());

    for (const auto& type : spec.classes) {
        detail::put_string(out, type.name, 2);
        detail::put_count(out, 0);
    }

    detail::put_count(out, spec.adapters.size());

    for (const auto& adapter : spec.adapters) {
        const auto& type = spec.classes.at(adapter.class_index);
        detail::put_string(out, type.name, 2);
        detail::put_string(out, adapter.device_type, 2);
        detail::put_string(out, type.logic + adapter.code, 4);
    }

    return out;
}

inline std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};

    if (bytes.empty())
        throw std::runtime_error("missing " + path);

    return bytes;
}

/// A version 4 runtime package built by CMake from a TypeScript example game.
inline std::vector<std::uint8_t> read_package(const std::string& directory, const std::string& game) {
    return read_file(directory + "/" + game + "/package.bin");
}

/**
 * @brief The scoped-setup example with another start for its environment field `discoveries` (code 131074, field 2
 * of the singleton `root`, class code 2), which the build declares as the literal 0.
 */
inline std::vector<std::uint8_t> scoped_package(const std::string& directory,
                                                PackageIndex::Environment discovery_start) {
    auto spec = decode_spec(read_package(directory, "scoped"));

    if (spec.environment.size() != 1 || spec.environment[0].code != discovery_start.code)
        throw std::runtime_error("the scoped example's environment changed");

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
