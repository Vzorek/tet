#pragma once

#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/root_type.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace bricks::tet {

/**
 * @brief A game version in a superseded format, versions 1 to 3, as still found in caches.
 *
 * Node refuses these for sessions; runtime packages are version 4, read through `PackageIndex`.
 *
 * Version 2 wire format, little endian: 'G', u8 version, str16 name, u32 revision, u8 pause (0 or 1),
 * u8 root requirement, str32 schema,
 * u16 classes x {str16 name, u16 choices x {str16 name, u16 allowed x str16}},
 * u16 bundles x {str16 class, str16 device_type, str32 code}. strN is a uN length
 * followed by that many bytes. Version 3 inserts a u8 execution ABI after the
 * root requirement (0 = legacy, 1 = runtime Bayou JS). Versions 1 and 2 remain supported.
 */
struct Package {
    /// Legacy and BayouJs in versions 3 and 4; Partial (the partial-root runtime's generated exports) only in
    /// version 4.
    enum class Execution : std::uint8_t { Legacy = 0, BayouJs = 1, Partial = 2 };

    /**
     * @brief Per-device value a class declares with `configuredChoice`.
     */
    struct Choice {
        std::string name;
        std::vector<std::string> allowed;

        bool operator==(const Choice&) const = default;
    };

    /**
     * @brief Device class descriptor, for offering valid assignments.
     */
    struct Class {
        std::string name;
        std::vector<Choice> choices;
    };

    /**
     * @brief A class bundled with its device adapter for one device type.
     */
    struct Bundle {
        std::string class_name;
        std::string device_type;
        std::string code; ///< ES module importing `tet`, the firmware runtime.
    };

    std::string name;                        ///< Stable across versions.
    std::uint32_t revision = 0;              ///< Increases per version of the same name.
    bool allow_pause = false;                ///< Not read by any runtime; versions 1 to 3 cannot be played.
    Reconciliation reconciliation = Reconciliation::Never; ///< Not read by any runtime.
    RootType required_root = RootType::Partial; ///< Version 1 packages default to partial.
    Execution execution = Execution::Legacy; ///< Version 3: select the native runtime binding ABI.
    std::string schema;                      ///< State definition, as passed to `defineState`.
    std::vector<Class> classes;
    std::vector<Bundle> bundles;

    /**
     * @brief Find the bundle running a class on a device type.
     * @throws std::runtime_error If the class has no device adapter for that device type.
     */
    const Bundle& bundle(std::string_view class_name, std::string_view device_type) const {
        const auto it = std::find_if(bundles.begin(), bundles.end(), [&](const Bundle& b) {
            return b.class_name == class_name && b.device_type == device_type;
        });

        if (it == bundles.end())
            throw std::runtime_error("class " + std::string(class_name) + " has no device adapter for " +
                                     std::string(device_type));

        return *it;
    }
};

namespace detail {

constexpr std::uint8_t package_magic = 'G';
constexpr std::uint8_t package_version = 2;
constexpr std::uint8_t runtime_package_version = 3;
constexpr std::uint8_t indexed_package_version = 4;

} // namespace detail

/**
 * @brief Parse and validate a game package of version 1 to 3.
 * @throws std::runtime_error If the bytes are malformed or inconsistent.
 */
inline Package decode_package(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != detail::package_magic)
        throw std::runtime_error("unsupported Tet package");

    const auto version = in.get(1);
    if (version < 1 || version > detail::runtime_package_version)
        throw std::runtime_error("unsupported Tet package");

    Package out;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));

    const auto pause = in.get(1);

    // b0 pausable, b1–b2 remote reconciliation.
    if (pause > 5)
        throw std::runtime_error("invalid package pause flag");

    out.allow_pause = (pause & 1) != 0;
    out.reconciliation = static_cast<Reconciliation>(pause >> 1);
    if (version >= 2) {
        const auto root = in.get(1);
        if (root > static_cast<std::uint8_t>(RootType::Full))
            throw std::runtime_error("invalid package root requirement");

        out.required_root = static_cast<RootType>(root);
    }

    if (version >= 3) {
        const auto execution = in.get(1);
        if (execution > static_cast<std::uint8_t>(Package::Execution::BayouJs))
            throw std::runtime_error("unsupported package execution ABI");

        out.execution = static_cast<Package::Execution>(execution);
    }

    out.schema = in.get_string(4);

    const auto class_count = in.get(2);

    for (std::uint64_t i = 0; i < class_count; ++i) {
        Package::Class type{.name = in.get_string(2), .choices = {}};
        const auto choice_count = in.get(2);

        for (std::uint64_t j = 0; j < choice_count; ++j) {
            Package::Choice choice{.name = in.get_string(2), .allowed = {}};
            const auto allowed_count = in.get(2);

            for (std::uint64_t k = 0; k < allowed_count; ++k)
                choice.allowed.push_back(in.get_string(2));

            if (choice.allowed.empty())
                throw std::runtime_error("package choice without values");

            type.choices.push_back(std::move(choice));
        }

        const auto duplicate = std::any_of(out.classes.begin(), out.classes.end(),
                                           [&](const Package::Class& c) { return c.name == type.name; });

        if (duplicate)
            throw std::runtime_error("duplicate package class");

        out.classes.push_back(std::move(type));
    }

    const auto bundle_count = in.get(2);

    for (std::uint64_t i = 0; i < bundle_count; ++i) {
        Package::Bundle bundle{
            .class_name = in.get_string(2), .device_type = in.get_string(2), .code = in.get_string(4)};

        const auto known = std::any_of(out.classes.begin(), out.classes.end(),
                                       [&](const Package::Class& c) { return c.name == bundle.class_name; });

        if (!known)
            throw std::runtime_error("package bundle for unknown class");

        const auto duplicate = std::any_of(out.bundles.begin(), out.bundles.end(), [&](const Package::Bundle& b) {
            return b.class_name == bundle.class_name && b.device_type == bundle.device_type;
        });

        if (duplicate)
            throw std::runtime_error("duplicate package bundle");

        out.bundles.push_back(std::move(bundle));
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in Tet package");

    return out;
}

/**
 * @brief Ranged access to one stored package, so that its code is never held whole.
 *
 * `read(offset, size)` returns exactly the requested bytes; callers never ask past `size`.
 */
struct PackageSource {
    std::size_t size;
    std::function<std::string(std::size_t offset, std::size_t size)> read;
};

/**
 * @brief Everything in a version 4 package except its code, which stays in storage as ranges.
 *
 * Wire format, little endian; strN is a uN length followed by that many bytes:
 * 'G', u8 4, str16 name, u32 revision, u8 pause (0 or 1), u8 root requirement, u8 execution ABI (1 Bayou, 2 partial),
 * u32 setup schema hash,
 * u16 keys x {u32 key, str8 name, u8 kind, u32 min, u32 max, u8 labels x {str8 label, u32 value}},
 * u8 environment x {u32 code, u8 init kind, u32 a, u32 b},
 * u16 classes x {str16 name, u8 flags, [guest], [advertises], [hears], [responds], u8 required x u16 key index,
 * str32 logic},
 * u16 adapters x {u16 class index, str8 device_type, str32 code}, one per device adapter,
 * u8 distances x {str8 device_type, i8 touch dBm, i8 near dBm}.
 * Class flags: b0 singleton, b1 owner scoped, b2 guest, b3 advertises, b4 hears, b5 responds. A guest class has its card layout
 * after the flags: u32 host class mask, u8 first page, u8 pages, u8 ring entries, u8 fields, u8 targets, u8 entry
 * payload words, u64 recorded event mask (bit e - 1 for event e). See tet/docs/guests.md#card-layout. A class another
 * class hears (b3) then has u32 advertisement period ms, u8 advertised values; a class that hears others (b4) u32 class
 * mask, then u32 leave ms per class in the mask, ascending; a class that responds to transactions (b5) a u32 mask of
 * the classes that initiate them, each of which it hears. Distances are sorted by device type bytes, unique, touch
 * above near. See tet/docs/neighborhood-interactions.md#what-the-package-carries.
 * Canonical and enforced: keys ascending by key, labels by value, environment by code, required key indexes
 * ascending, device adapters by class index then device type bytes. The schema hash is FNV-1a 32 over the encoded key
 * table, from its count to its last label byte; it is for diagnostics and not checked. See
 * tet/docs/distribution.md#package-format.
 */
struct PackageIndex {
    static constexpr std::size_t max_keys = 64;
    static constexpr std::size_t max_labels = 128; ///< Across all keys.
    static constexpr std::size_t max_environment = 64;
    static constexpr std::size_t max_classes = 32;
    static constexpr std::size_t max_adapters = 64;

    /**
     * @brief Where a piece of code lies in the package.
     */
    struct Range {
        std::uint32_t offset;
        std::uint32_t size;

        bool operator==(const Range&) const = default;
    };

    enum class KeyKind : std::uint8_t { Number = 0, Flag = 1 };

    struct Label {
        std::string name;
        std::uint32_t value;

        bool operator==(const Label&) const = default;
    };

    /**
     * @brief A setup key: a value that every device of the classes requiring it takes from its setup row.
     *
     * With labels, only their values are allowed; otherwise any value in `min..max`.
     */
    struct Key {
        std::uint32_t key;
        std::string name;
        KeyKind kind;
        std::uint32_t min;
        std::uint32_t max;
        std::vector<Label> labels;

        bool operator==(const Key&) const = default;
    };

    enum class InitKind : std::uint8_t { Literal = 0, Random = 1, RootRow = 2 };

    /**
     * @brief How the root computes one environment start value when it creates a session.
     *
     * Literal: `a`. Random: in `a..b`, from the session nonce and `code`. RootRow: the root's setup value of key `a`.
     */
    struct Environment {
        std::uint32_t code;
        InitKind kind;
        std::uint32_t a;
        std::uint32_t b;

        bool operator==(const Environment&) const = default;
    };

    /**
     * @brief Card layout of a guest class: a card carries its state between hosts of the host classes.
     *
     * Pages from `first_page`: a header, two state slots of `fields + targets` words and a ring of `ring` events of
     * `entry_words` payload words each. See tet/docs/guests.md#card-layout.
     */
    struct Guest {
        std::uint32_t hosts;      ///< Bit i: hosts playing class index i may run this class.
        std::uint8_t first_page;  ///< First card page used.
        std::uint8_t pages;       ///< Card pages reserved from `first_page`.
        std::uint8_t ring;        ///< Ring entries.
        std::uint8_t state_pages; ///< Card pages of the class's state bytes in a state slot, the last one padded.
        std::uint8_t targets;     ///< Monotonic fields in a state slot, a word each after the state.
        std::uint8_t entry_words; ///< Payload words in a ring entry: the event code and recorded inputs.
        std::uint64_t recorded;   ///< Bit e - 1: event e is kept in the ring until the root confirms its report.

        static constexpr std::size_t header_words = 7;
        static constexpr std::size_t slot_overhead = 4;  ///< Revision, event count, pending mask, checksum.
        static constexpr std::size_t entry_overhead = 3; ///< Event number, executing host, checksum.

        std::size_t slot_words() const {
            return std::size_t{state_pages} + targets + slot_overhead;
        }

        std::size_t entry_size() const {
            return std::size_t{entry_words} + entry_overhead;
        }

        /// Pages the layout occupies from `first_page`.
        std::size_t used_pages() const {
            return header_words + 2 * slot_words() + std::size_t{ring} * entry_size();
        }

        bool operator==(const Guest&) const = default;
    };

    /**
     * @brief How a class another class hears advertises itself. See tet/docs/neighborhood-interactions.md.
     */
    struct Advertising {
        std::uint32_t period_ms; ///< The shortest period any class hearing it asks for.
        std::uint8_t values;     ///< Neighborhood values it advertises.

        bool operator==(const Advertising&) const = default;
    };

    /**
     * @brief One class a class hears, and how long it keeps a neighbor of that class it no longer hears.
     */
    struct Hearing {
        std::uint16_t class_index;
        std::uint32_t leave_ms;

        bool operator==(const Hearing&) const = default;
    };

    /**
     * @brief Signal strengths in dBm separating a neighbor's distances on one device type.
     */
    struct Distance {
        static constexpr std::int8_t default_touch = -50; ///< For a device type the package gives no thresholds.
        static constexpr std::int8_t default_near = -70;

        std::string device_type;
        std::int8_t touch = default_touch;
        std::int8_t near = default_near;

        bool operator==(const Distance&) const = default;
    };

    struct Class {
        std::string name;
        bool singleton;
        bool owner_scoped;
        std::vector<std::uint16_t> required; ///< Indexes into `keys`.
        Range logic;
        std::optional<Guest> guest{};            ///< Set for a guest class, which cards carry instead of residents.
        std::optional<Advertising> advertises{}; ///< Set when another class hears this one.
        std::vector<Hearing> hears{};            ///< The classes it hears, ascending; empty: it keeps no neighbors.
        std::uint32_t initiators = 0;            ///< Mask of the classes whose transactions it responds to.

        bool operator==(const Class&) const = default;
    };

    struct Adapter {
        std::uint16_t class_index;
        std::string device_type;
        Range code;

        bool operator==(const Adapter&) const = default;
    };

    std::string name;
    std::uint32_t revision = 0;
    /// Whether the root may pause a run. A pausable game discards events made during a pause; see runtime.md.
    bool allow_pause = false;
    /// Whether the full root may reconcile local state; a game with a partial root has only `Never`. See
    /// tet/docs/neighborhood-interactions.md#remote-reconciliation.
    Reconciliation reconciliation = Reconciliation::Never;
    RootType required_root = RootType::Partial;
    /// BayouJs: classes run on Bayou replicas. Partial: they use the partial-root runtime's exports (requests,
    /// timeline events, reactions, LVars), which firmware before ABI 2 does not have. See
    /// tet/docs/game-build.md#partial-or-full.
    Package::Execution execution = Package::Execution::BayouJs;
    std::uint32_t setup_schema_hash = 0; ///< Diagnostics only.
    std::vector<Key> keys;
    std::vector<Environment> environment;
    std::vector<Class> classes; ///< A class's code is its index plus one.
    std::vector<Adapter> adapters;
    std::vector<Distance> distances; ///< Only the device types the game gives thresholds for.

    /// The distance thresholds of `device_type`: the package's, or the defaults.
    Distance distance(std::string_view device_type) const {
        for (const auto& item : distances) {
            if (item.device_type == device_type)
                return item;
        }

        return {.device_type = std::string(device_type)};
    }

    std::optional<std::size_t> find_class(std::string_view class_name) const {
        for (std::size_t i = 0; i < classes.size(); ++i) {
            if (classes[i].name == class_name)
                return i;
        }

        return std::nullopt;
    }

    const Key* find_key(std::uint32_t key) const {
        const auto it = std::find_if(keys.begin(), keys.end(), [&](const Key& k) { return k.key == key; });
        return it == keys.end() ? nullptr : &*it;
    }

    /**
     * @throws std::runtime_error If there is no such class.
     */
    Range logic_range(std::size_t class_index) const {
        if (class_index >= classes.size())
            throw std::runtime_error("unknown package class");

        return classes[class_index].logic;
    }

    /**
     * @brief The device adapter running a class on a device type, or nothing if the class has none for it.
     */
    std::optional<Range> adapter_range(std::size_t class_index, std::string_view device_type) const {
        for (const auto& adapter : adapters) {
            if (adapter.class_index == class_index && adapter.device_type == device_type)
                return adapter.code;
        }

        return std::nullopt;
    }

    bool operator==(const PackageIndex&) const = default;
};

/// Reads one range of package code, such as a class's logic or one device adapter.
using PackageCode = std::function<std::string(PackageIndex::Range)>;

namespace detail {

/**
 * @brief Sequential reader over a package source that fetches a small window at a time and skips code.
 */
class RangedReader {
  public:
    static constexpr std::size_t window_bytes = 64;

    std::size_t _reads = 0; ///< Source reads so far: the cost of decoding an index.

    explicit RangedReader(const PackageSource& source) : m_source(source) {}

    std::size_t remaining() const {
        return m_source.size - m_offset;
    }

    /**
     * @throws std::runtime_error On truncated input.
     */
    std::uint64_t get(unsigned width) {
        fetch(width);
        std::uint64_t value = 0;

        for (unsigned i = 0; i < width; ++i) {
            const auto byte = static_cast<std::uint8_t>(m_window[m_offset - m_window_offset + i]);
            value |= static_cast<std::uint64_t>(byte) << (8 * i);
        }

        m_offset += width;
        return value;
    }

    std::string get_string(unsigned width) {
        const auto size = static_cast<std::size_t>(get(width));
        fetch(size);
        auto out = m_window.substr(m_offset - m_window_offset, size);
        m_offset += size;
        return out;
    }

    /**
     * @brief Pass over a length-prefixed blob without reading it.
     * @return Where it lies.
     */
    PackageIndex::Range skip_string(unsigned width) {
        const auto size = static_cast<std::size_t>(get(width));

        if (remaining() < size)
            throw std::runtime_error("truncated Tet data");

        const PackageIndex::Range range{.offset = static_cast<std::uint32_t>(m_offset),
                                        .size = static_cast<std::uint32_t>(size)};
        m_offset += size;
        return range;
    }

  private:
    const PackageSource& m_source;
    std::size_t m_offset = 0;
    std::string m_window;
    std::size_t m_window_offset = 0;

    void fetch(std::size_t count) {
        if (remaining() < count)
            throw std::runtime_error("truncated Tet data");

        if (m_offset >= m_window_offset && m_offset + count <= m_window_offset + m_window.size())
            return;

        const auto size = std::min(std::max(count, window_bytes), remaining());
        m_window = m_source.read(m_offset, size);
        m_window_offset = m_offset;
        ++_reads;

        if (m_window.size() != size)
            throw std::runtime_error("package source returned a short read");
    }
};

inline PackageSource span_source(std::span<const std::uint8_t> bytes) {
    return {.size = bytes.size(), .read = [bytes](std::size_t offset, std::size_t size) {
                const auto part = bytes.subspan(offset, size);
                return std::string(reinterpret_cast<const char*>(part.data()), part.size());
            }};
}

inline void read_keys(RangedReader& in, PackageIndex& out) {
    const auto count = in.get(2);

    if (count > PackageIndex::max_keys)
        throw std::runtime_error("package setup key capacity exceeded");

    std::size_t labels = 0;

    for (std::uint64_t i = 0; i < count; ++i) {
        PackageIndex::Key key{.key = static_cast<std::uint32_t>(in.get(4)),
                              .name = in.get_string(1),
                              .kind = PackageIndex::KeyKind::Number,
                              .min = 0,
                              .max = 0,
                              .labels = {}};
        const auto kind = in.get(1);
        key.min = static_cast<std::uint32_t>(in.get(4));
        key.max = static_cast<std::uint32_t>(in.get(4));
        const auto flag = kind == static_cast<std::uint8_t>(PackageIndex::KeyKind::Flag);

        if (kind > static_cast<std::uint8_t>(PackageIndex::KeyKind::Flag) || key.min > key.max || (flag && key.max > 1))
            throw std::runtime_error("invalid package setup key");

        key.kind = static_cast<PackageIndex::KeyKind>(kind);

        const auto label_count = in.get(1);
        labels += label_count;

        if (labels > PackageIndex::max_labels)
            throw std::runtime_error("package setup label capacity exceeded");

        for (std::uint64_t j = 0; j < label_count; ++j) {
            PackageIndex::Label label{.name = in.get_string(1), .value = static_cast<std::uint32_t>(in.get(4))};
            // Sorted by value, so values are distinct.
            const auto unordered = !key.labels.empty() && key.labels.back().value >= label.value;
            const auto duplicate = std::any_of(key.labels.begin(), key.labels.end(),
                                               [&](const auto& other) { return other.name == label.name; });

            if (unordered || duplicate || label.value < key.min || label.value > key.max)
                throw std::runtime_error("invalid package setup label");

            key.labels.push_back(std::move(label));
        }

        // Sorted by key, so keys are distinct; class key indexes refer to this order.
        const auto unordered = !out.keys.empty() && out.keys.back().key >= key.key;
        const auto duplicate =
            std::any_of(out.keys.begin(), out.keys.end(), [&](const auto& other) { return other.name == key.name; });

        if (unordered || duplicate)
            throw std::runtime_error("package setup keys are duplicate or unsorted");

        out.keys.push_back(std::move(key));
    }
}

inline void read_environment(RangedReader& in, PackageIndex& out) {
    const auto count = in.get(1);

    if (count > PackageIndex::max_environment)
        throw std::runtime_error("package environment capacity exceeded");

    for (std::uint64_t i = 0; i < count; ++i) {
        const auto code = static_cast<std::uint32_t>(in.get(4));
        const auto kind = in.get(1);
        const PackageIndex::Environment initializer{.code = code,
                                                    .kind = static_cast<PackageIndex::InitKind>(kind),
                                                    .a = static_cast<std::uint32_t>(in.get(4)),
                                                    .b = static_cast<std::uint32_t>(in.get(4))};
        const auto random = initializer.kind == PackageIndex::InitKind::Random;
        const auto root_row = initializer.kind == PackageIndex::InitKind::RootRow;

        if (kind > static_cast<std::uint8_t>(PackageIndex::InitKind::RootRow) ||
            (random && initializer.a > initializer.b) || (root_row && !out.find_key(initializer.a)))
            throw std::runtime_error("invalid package environment initializer");

        if (!out.environment.empty() && out.environment.back().code >= code)
            throw std::runtime_error("package environment codes are duplicate or unsorted");

        out.environment.push_back(initializer);
    }
}

/// A guest class's card layout; its host mask is checked once every class is known.
inline PackageIndex::Guest read_guest(RangedReader& in) {
    namespace limits = bayou::device_limits;
    PackageIndex::Guest guest{.hosts = static_cast<std::uint32_t>(in.get(4)),
                              .first_page = static_cast<std::uint8_t>(in.get(1)),
                              .pages = static_cast<std::uint8_t>(in.get(1)),
                              .ring = static_cast<std::uint8_t>(in.get(1)),
                              .state_pages = static_cast<std::uint8_t>(in.get(1)),
                              .targets = static_cast<std::uint8_t>(in.get(1)),
                              .entry_words = static_cast<std::uint8_t>(in.get(1)),
                              .recorded = in.get(8)};

    const auto fits = guest.first_page >= limits::card_first_page && guest.used_pages() <= guest.pages &&
                      guest.first_page + std::size_t{guest.pages} <= limits::card_first_page + limits::card_pages;
    const auto sized = guest.ring <= limits::card_ring && guest.state_pages <= limits::state_bytes / 4 &&
                       guest.targets <= limits::targets && guest.entry_words >= 1 &&
                       guest.entry_words <= limits::card_payload_words;

    if (!guest.hosts || !fits || !sized || (guest.recorded && !guest.ring))
        throw std::runtime_error("invalid guest class card layout");

    return guest;
}

/// The classes one class hears: a class mask, then each one's leave time.
inline std::vector<PackageIndex::Hearing> read_hearing(RangedReader& in) {
    const auto mask = static_cast<std::uint32_t>(in.get(4));
    std::vector<PackageIndex::Hearing> out;

    if (!mask)
        throw std::runtime_error("invalid package hearing mask");

    for (std::uint16_t index = 0; index < 32; ++index) {
        if (!((mask >> index) & 1))
            continue;

        const auto leave = static_cast<std::uint32_t>(in.get(4));

        if (!leave)
            throw std::runtime_error("invalid package leave time");

        out.push_back({.class_index = index, .leave_ms = leave});
    }

    return out;
}

inline void read_classes(RangedReader& in, PackageIndex& out) {
    const auto count = in.get(2);

    if (count == 0 || count > PackageIndex::max_classes)
        throw std::runtime_error("package class count out of range");

    for (std::uint64_t i = 0; i < count; ++i) {
        PackageIndex::Class type{
            .name = in.get_string(2), .singleton = false, .owner_scoped = false, .required = {}, .logic = {}};
        const auto flags = in.get(1);

        // A guest class runs on no resident of its own, so it cannot be the singleton, and has no radio to advertise,
        // hear or answer transactions with.
        if (flags > 63 || (flags & 5) == 5 || ((flags & 4) && (flags & 56)))
            throw std::runtime_error("invalid package class flags");

        type.singleton = (flags & 1) != 0;
        type.owner_scoped = (flags & 2) != 0;

        if (flags & 4)
            type.guest = read_guest(in);

        if (flags & 8) {
            type.advertises = PackageIndex::Advertising{.period_ms = static_cast<std::uint32_t>(in.get(4)),
                                                        .values = static_cast<std::uint8_t>(in.get(1))};

            if (!type.advertises->period_ms)
                throw std::runtime_error("invalid package advertisement period");
        }

        if (flags & 16)
            type.hears = read_hearing(in);

        if (flags & 32) {
            type.initiators = static_cast<std::uint32_t>(in.get(4));

            if (!type.initiators)
                throw std::runtime_error("invalid package initiator mask");
        }

        const auto required = in.get(1);

        for (std::uint64_t j = 0; j < required; ++j) {
            const auto index = static_cast<std::uint16_t>(in.get(2));
            // Ascending, so each key is required once.
            const auto unordered = !type.required.empty() && type.required.back() >= index;

            if (index >= out.keys.size() || unordered)
                throw std::runtime_error("invalid package class key index");

            type.required.push_back(index);
        }

        type.logic = in.skip_string(4);

        if (out.find_class(type.name))
            throw std::runtime_error("duplicate package class");

        const auto second_singleton = type.singleton && std::any_of(out.classes.begin(), out.classes.end(),
                                                                    [](const auto& c) { return c.singleton; });

        if (second_singleton)
            throw std::runtime_error("package has more than one singleton class");

        out.classes.push_back(std::move(type));
    }

    // A class is heard only if it advertises; a responder hears its initiators, which are residents.
    for (const auto& type : out.classes) {
        for (const auto& heard : type.hears) {
            if (heard.class_index >= out.classes.size() || !out.classes[heard.class_index].advertises)
                throw std::runtime_error("package class hears a class that does not advertise");
        }

        for (std::uint16_t index = 0; index < 32; ++index) {
            const auto initiates = (type.initiators >> index) & 1;
            const auto heard = std::any_of(type.hears.begin(), type.hears.end(),
                                           [&](const auto& hearing) { return hearing.class_index == index; });

            if (initiates && (index >= out.classes.size() || out.classes[index].guest || !heard))
                throw std::runtime_error("package class responds to a class it does not hear");
        }
    }

    // A card runs on hosts that play a class of their own, never on another guest class's cards.
    for (const auto& type : out.classes) {
        if (!type.guest)
            continue;

        for (std::size_t host = 0; host < 32; ++host) {
            const auto selected = (type.guest->hosts >> host) & 1;

            if (selected && (host >= out.classes.size() || out.classes[host].guest))
                throw std::runtime_error("invalid guest class hosts");
        }
    }
}

inline void read_adapters(RangedReader& in, PackageIndex& out) {
    const auto count = in.get(2);

    if (count > PackageIndex::max_adapters)
        throw std::runtime_error("package device adapter capacity exceeded");

    for (std::uint64_t i = 0; i < count; ++i) {
        PackageIndex::Adapter adapter{
            .class_index = static_cast<std::uint16_t>(in.get(2)), .device_type = in.get_string(1), .code = {}};
        adapter.code = in.skip_string(4);

        if (adapter.class_index >= out.classes.size())
            throw std::runtime_error("package device adapter for unknown class");

        if (adapter.device_type.empty())
            throw std::runtime_error("package device adapter without device type");

        // Unique and in order, so that a device type has at most one device adapter per class.
        if (!out.adapters.empty()) {
            const auto& previous = out.adapters.back();
            const auto ordered = std::pair(previous.class_index, std::string_view(previous.device_type)) <
                                 std::pair(adapter.class_index, std::string_view(adapter.device_type));

            if (!ordered)
                throw std::runtime_error("package device adapters are duplicate or unsorted");
        }

        out.adapters.push_back(std::move(adapter));
    }
}

inline void read_distances(RangedReader& in, PackageIndex& out) {
    const auto count = in.get(1);

    for (std::uint64_t i = 0; i < count; ++i) {
        PackageIndex::Distance distance{.device_type = in.get_string(1),
                                        .touch = static_cast<std::int8_t>(in.get(1)),
                                        .near = static_cast<std::int8_t>(in.get(1))};

        if (distance.device_type.empty() || distance.touch <= distance.near)
            throw std::runtime_error("invalid package distance thresholds");

        // Unique and in order, so that a device type has one pair of thresholds.
        if (!out.distances.empty() && !(out.distances.back().device_type < distance.device_type))
            throw std::runtime_error("package distance thresholds are duplicate or unsorted");

        out.distances.push_back(std::move(distance));
    }
}

} // namespace detail

/**
 * @brief Decode a version 4 package's index, passing over its code.
 * @param reads If given, receives the number of source reads: the cost of decoding the index.
 * @throws std::runtime_error If the bytes are malformed, or "rebuild this game" for versions 1 to 3.
 */
inline PackageIndex decode_package_index(const PackageSource& source, std::size_t* reads = nullptr) {
    detail::RangedReader in(source);

    if (in.get(1) != detail::package_magic)
        throw std::runtime_error("unsupported Tet package");

    const auto version = in.get(1);

    if (version >= 1 && version < detail::indexed_package_version)
        throw std::runtime_error("rebuild this game: package version " + std::to_string(version) +
                                 " is no longer playable");

    if (version != detail::indexed_package_version)
        throw std::runtime_error("unsupported Tet package");

    PackageIndex out;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));

    const auto pause = in.get(1);

    // b0 pausable, b1–b2 remote reconciliation, which only a game with a full root may relax.
    if (pause > 5)
        throw std::runtime_error("invalid package pause flag");

    out.allow_pause = (pause & 1) != 0;
    out.reconciliation = static_cast<Reconciliation>(pause >> 1);

    const auto root = in.get(1);

    if (root > static_cast<std::uint8_t>(RootType::Full))
        throw std::runtime_error("invalid package root requirement");

    out.required_root = static_cast<RootType>(root);

    const auto execution = in.get(1);

    if (execution != static_cast<std::uint8_t>(Package::Execution::BayouJs) &&
        execution != static_cast<std::uint8_t>(Package::Execution::Partial))
        throw std::runtime_error("unsupported package execution ABI");

    out.execution = static_cast<Package::Execution>(execution);

    if (out.execution == Package::Execution::Partial && out.reconciliation != Reconciliation::Never)
        throw std::runtime_error("a game with a partial root reconciles nothing");

    out.setup_schema_hash = static_cast<std::uint32_t>(in.get(4));
    detail::read_keys(in, out);
    detail::read_environment(in, out);
    detail::read_classes(in, out);
    detail::read_adapters(in, out);
    detail::read_distances(in, out);

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in Tet package");

    if (reads)
        *reads = in._reads;

    return out;
}

inline PackageIndex decode_package_index(std::span<const std::uint8_t> bytes) {
    return decode_package_index(detail::span_source(bytes));
}

/**
 * @brief Check a package of any version before storing it: caches keep superseded versions.
 * @throws std::runtime_error If it is malformed.
 */
inline void validate_package(std::span<const std::uint8_t> bytes) {
    if (bytes.size() >= 2 && bytes[1] >= detail::indexed_package_version)
        decode_package_index(bytes);
    else
        decode_package(bytes);
}

} // namespace bricks::tet
