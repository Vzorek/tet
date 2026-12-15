#pragma once

#include "bricks/tet/device_limits.hpp"
#include "bricks/tet/format.hpp"
#include "bricks/tet/root_type.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace bricks::tet {

namespace detail {

constexpr std::uint8_t package_magic = 'G';

} // namespace detail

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
 * @brief Everything in a package except its code, which stays in storage as ranges.
 *
 * Wire format, little endian; strN is a uN length followed by that many bytes:
 * 'G', u16 format version (`format_version`), str16 name, u32 revision, u8 pause and corrections (b0 0, b1-b2
 * 0 "pausedCorrectionsOnly" or 2 "liveCorrections", b3-b4 a pause heard late: `Late`),
 * u8 root requirement,
 * u32 setup schema hash,
 * u16 keys x {u32 key, str8 name, u8 kind (b0 flag, b1-b2 source), u32 min, u32 max, u8 labels x {str8 label,
 * u32 value}},
 * u8 environment x {u32 code, u8 init kind, u32 a, u32 b},
 * u16 classes x {str16 name, u8 flags, [guest], [advertises], [hears], [responds], [provisions],
 * u8 required x u16 key index, str32 logic},
 * u16 adapters x {u16 class index, str8 device_type, str32 code}, one per device adapter,
 * u8 device types x {str8 device_type, i8 touch dBm, i8 near dBm, u16 neighborhood bytes, u16 transaction bytes},
 * u8 published x {u32 code, u8 width}: every global and environment value, codes ascending
 * (docs/radio.md). u8 expected hours, 1 to 255 (definePackage's `expectedHours`;
 * docs/storage.md). u32 ms after which a merge marked "auto" applies by itself (`autoMergeAfter`; docs/state.md).
 * str32 invariants: the code a full root checks its game invariants with, empty
 * for none (docs/full-root.md). u8 schedule steps x {u8 action (0 start, 1 pause, 2 provisioning begins, 3 it ends, 4 a
 * timeline event the root's step event sends), u8 clock (0 game time, 1 after the previous step, 2 since the first start),
 * u8 flags (b0 prepared, b1 the time is the game-wide setup value of the key that follows), u32 seconds or setup key}: the
 * game's schedule (docs/rules.md#schedule). u8 late x {u8 timeline event type, u8 `Late`}: the types a device that
 * hears one late does not take now (docs/sessions.md#late-entries). Class flags: b0 the game itself, which the root plays, b1 owner scoped, b2
 * guest, b3 advertises, b4 hears, b5 responds, b6 provisions. A guest class has its card layout after the flags: u32
 * host class mask, u8 state pages. See docs/storage.md. A class another class hears (b3) then has u32
 * advertisement period ms, u8 values x {u32 field code, u8 width, u32 min} in beacon order; a class that hears others
 * (b4) u32 class mask, then u32 leave ms per class in the mask, ascending; a class that responds to transactions (b5) a
 * u32 mask of the classes that initiate them; a host class that provisions cards (b6) the u8 index of the guest class
 * it gives a card no setup row names (docs/cards.md). Device types are sorted by their bytes, unique,
 * touch above near. See docs/rules.md.
 * Canonical and enforced: keys ascending by key, labels by value, environment by code, required key indexes
 * ascending, device adapters by class index then device type bytes. The schema hash is FNV-1a 32 over the encoded key
 * table, from its count to its last label byte; it is for diagnostics and not checked. See
 * docs/storage.md.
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

    /// `Names`: a list of names the setup gives, as many as its range allows (`Setup::names`).
    enum class KeyKind : std::uint8_t { Number = 0, Flag = 1, Names = 2 };

    /**
     * @brief Where a key's value comes from (docs/storage.md): the device's or card's setup row, the
     * setup's game-wide values (`game.params`), or the identifier the row matched by: a device's persistent name, through
     * the key's labels, or a card's colour.
     */
    enum class KeySource : std::uint8_t { Row = 0, Game = 1, Identifier = 2 };

    struct Label {
        std::string name;
        std::uint32_t value;

        bool operator==(const Label&) const = default;
    };

    /**
     * @brief A setup key: a value that every device of the classes requiring it takes from its source.
     *
     * With labels, only their values are allowed; otherwise any value in `min..max`. An identifier key has labels: a
     * device's name must be one of them, and a card's colour one of their values.
     */
    struct Key {
        std::uint32_t key;
        std::string name;
        KeyKind kind;
        std::uint32_t min;
        std::uint32_t max;
        std::vector<Label> labels;
        KeySource source = KeySource::Row;
        std::uint32_t names = 0; ///< Of a key that picks one of a list of names, the list's key; 0 for none.

        bool operator==(const Key&) const = default;
    };

    enum class InitKind : std::uint8_t { Literal = 0, Random = 1, Setup = 2 };

    /**
     * @brief How the root computes one environment start value when it creates a session.
     *
     * Literal: `a`. Random: in `a..b`, from the session nonce and `code`. Setup: the setup's game-wide value of key `a`.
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
     * Pages from `device_limits::card_first_page`: a header, then two state slots of the state's pages. See
     * docs/storage.md.
     */
    struct Guest {
        std::uint32_t hosts;      ///< Bit i: hosts playing class index i may run this class.
        std::uint8_t state_pages; ///< Card pages of the class's state bytes in a state slot, the last one padded.

        static constexpr std::size_t header_words = 6;
        static constexpr std::size_t slot_overhead = 4; ///< Revision, event count, timeline count, checksum.

        constexpr std::size_t slot_words() const {
            return std::size_t{state_pages} + slot_overhead;
        }

        constexpr std::size_t used_pages() const {
            return header_words + 2 * slot_words();
        }

        /// Whether the layout fits card model `model`'s user memory after the persistent page.
        constexpr bool fits(std::size_t model) const {
            namespace limits = bayou::device_limits;
            return used_pages() <=
                   limits::card_model_pages[model] - limits::card_config_pages - limits::card_first_page;
        }

        bool operator==(const Guest&) const = default;
    };

    /**
     * @brief How a class another class hears advertises itself. See docs/rules.md.
     */
    struct Advertising {
        /// A neighborhood value on its beacon: a scalar field or, under a partial root, an LVar's own component. A
        /// beacon holds them in the order the class's logic numbers values (`SessionGame::value`), at their widths.
        struct Value {
            std::uint32_t code; ///< Its field code.
            std::uint8_t width;
            std::uint32_t min; ///< What its max reads with nobody in reach.

            bool operator==(const Value&) const = default;
        };

        std::uint32_t period_ms; ///< The shortest period any class hearing it asks for.
        std::vector<Value> values;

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
     * @brief What a game sets per device type: the signal strengths in dBm separating a neighbor's distances, and the
     * RAM budgets of its neighbor and transaction tables. A device type the package does not name
     * has the defaults.
     */
    struct DeviceType {
        std::string device_type;
        std::int8_t touch = -50;
        std::int8_t near = -70;
        std::uint16_t neighborhood_bytes = bayou::device_limits::neighborhood_bytes;
        std::uint16_t transaction_bytes = bayou::device_limits::transaction_bytes;

        bool operator==(const DeviceType&) const = default;
    };

    struct Class {
        std::string name;
        bool root; ///< The game itself, which the root plays.
        bool owner_scoped;
        std::vector<std::uint16_t> required; ///< Indexes into `keys`.
        Range logic;
        std::optional<Guest> guest{};            ///< Set for a guest class, which cards carry instead of residents.
        std::optional<Advertising> advertises{}; ///< Set when another class hears this one.
        std::vector<Hearing> hears{};            ///< The classes it hears, ascending; empty: it keeps no neighbors.
        std::uint32_t initiators = 0;            ///< Mask of the classes whose transactions it responds to.
        /// A host class: the index of the guest class it gives a card that no setup row names.
        std::optional<std::uint8_t> provisions{};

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
    /// Whether the full root may change a device's own state while the game runs (`corrections: "liveCorrections"`); a
    /// game with a partial root has only `Never`. See docs/full-root.md.
    Reconciliation reconciliation = Reconciliation::Never;
    /// What a device that hears a pause late does (`late.pause`; docs/sessions.md#late-entries).
    Late late_pause = Late::Now;
    /// What a device that hears a timeline event late does, by type; a type not listed is taken `Now`.
    std::vector<std::pair<std::uint8_t, Late>> late_events;

    /// What a device that hears a timeline event of `type` late does.
    Late late_event(std::uint8_t type) const {
        for (const auto& [listed, late] : late_events) {
            if (listed == type)
                return late;
        }

        return Late::Now;
    }
    RootType required_root = RootType::Partial;
    std::uint32_t setup_schema_hash = 0; ///< Diagnostics only.
    std::vector<Key> keys;
    std::vector<Environment> environment;
    std::vector<Class> classes; ///< A class's code is its index plus one.
    std::vector<Adapter> adapters;
    std::vector<DeviceType> device_types; ///< Only the device types the game sets anything for.

    /// A value publications carry: its code (owner class × 65536 + field) and width.
    struct Published {
        std::uint32_t code;
        std::uint8_t width;

        bool operator==(const Published&) const = default;
    };

    std::vector<Published> published; ///< Every global and environment value, by code.
    std::uint8_t expected_hours = 8; ///< How long a session is expected to last; a full root checks its journal against it.
    std::uint32_t auto_merge_ms = 120'000; ///< How long after its event a merge marked "auto" applies by itself.
    Range invariants{}; ///< The game invariants' code, empty for none; only a full root runs it.

    /// A step of the game's schedule as the package holds it: its time a number of seconds, or a game-wide setup key's
    /// value, which is seconds too.
    struct Step {
        static constexpr std::size_t max = 64;

        std::uint8_t action = 0; ///< `ScheduleStep::Action`.
        std::uint8_t clock = 0;  ///< `ScheduleStep::Clock`.
        bool prepared = false;
        bool keyed = false;      ///< `time` is a setup key.
        std::uint32_t time = 0;  ///< Seconds, or the setup key.

        bool operator==(const Step&) const = default;
    };

    std::vector<Step> schedule{}; ///< The game's schedule, in order (docs/rules.md#schedule).

    /// What the game sets for `device_type`, or the defaults.
    DeviceType device_type(std::string_view device_type) const {
        for (const auto& item : device_types) {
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
        const auto flag = (kind & 1) != 0;
        const auto source = (kind >> 1) & 3;
        const auto names = (kind & 8) != 0;
        const auto picks = (kind & 16) != 0;

        if (picks)
            key.names = static_cast<std::uint32_t>(in.get(4));

        if (source > static_cast<std::uint8_t>(PackageIndex::KeySource::Identifier) || key.min > key.max ||
            (flag && key.max > 1) || kind >= 32 || (names && (flag || picks || source != 1 || key.min == 0)) ||
            (picks && (flag || key.names == 0)))
            throw std::runtime_error("invalid package setup key");

        key.kind = flag ? PackageIndex::KeyKind::Flag : names ? PackageIndex::KeyKind::Names : PackageIndex::KeyKind::Number;
        key.source = static_cast<PackageIndex::KeySource>(source);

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

        if (key.source == PackageIndex::KeySource::Identifier && key.labels.empty())
            throw std::runtime_error("an identifier setup key needs labels");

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
        const auto from_setup = initializer.kind == PackageIndex::InitKind::Setup;

        if (kind > static_cast<std::uint8_t>(PackageIndex::InitKind::Setup) ||
            (random && initializer.a > initializer.b) || (from_setup && !out.find_key(initializer.a)))
            throw std::runtime_error("invalid package environment initializer");

        if (!out.environment.empty() && out.environment.back().code >= code)
            throw std::runtime_error("package environment codes are duplicate or unsorted");

        out.environment.push_back(initializer);
    }
}

/// A guest class's card layout; its host mask is checked once every class is known.
inline PackageIndex::Guest read_guest(RangedReader& in) {
    namespace limits = bayou::device_limits;
    const PackageIndex::Guest guest{.hosts = static_cast<std::uint32_t>(in.get(4)),
                                    .state_pages = static_cast<std::uint8_t>(in.get(1))};

    // The largest class fits an NTAG216, so every class fits a model.
    static_assert(PackageIndex::Guest{0, limits::state_bytes / 4}.fits(limits::card_models - 1));

    if (!guest.hosts || guest.state_pages > limits::state_bytes / 4)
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
            .name = in.get_string(2), .root = false, .owner_scoped = false, .required = {}, .logic = {}};
        const auto flags = in.get(1);

        // A guest class runs on no resident of its own, so it cannot be the game, and has no radio to advertise,
        // hear or answer transactions with, nor hosts cards.
        if (flags > 127 || (flags & 5) == 5 || ((flags & 4) && (flags & 120)))
            throw std::runtime_error("invalid package class flags");

        type.root = (flags & 1) != 0;
        type.owner_scoped = (flags & 2) != 0;

        if (flags & 4)
            type.guest = read_guest(in);

        if (flags & 8) {
            type.advertises = PackageIndex::Advertising{.period_ms = static_cast<std::uint32_t>(in.get(4)), .values = {}};

            if (!type.advertises->period_ms)
                throw std::runtime_error("invalid package advertisement period");

            for (auto values = in.get(1); values; --values) {
                const PackageIndex::Advertising::Value value{.code = static_cast<std::uint32_t>(in.get(4)),
                                                             .width = static_cast<std::uint8_t>(in.get(1)),
                                                             .min = static_cast<std::uint32_t>(in.get(4))};

                if (value.width != 1 && value.width != 2 && value.width != 4 && value.width != 6)
                    throw std::runtime_error("invalid package advertised value");

                type.advertises->values.push_back(value);
            }
        }

        if (flags & 16)
            type.hears = read_hearing(in);

        if (flags & 32) {
            type.initiators = static_cast<std::uint32_t>(in.get(4));

            if (!type.initiators)
                throw std::runtime_error("invalid package initiator mask");
        }

        if (flags & 64)
            type.provisions = static_cast<std::uint8_t>(in.get(1));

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

        const auto second_root = type.root && std::any_of(out.classes.begin(), out.classes.end(),
                                                                    [](const auto& c) { return c.root; });

        if (second_root)
            throw std::runtime_error("package has more than one game class");

        out.classes.push_back(std::move(type));
    }

    // A class is heard only if it advertises; a responder answers residents.
    for (const auto& type : out.classes) {
        for (const auto& heard : type.hears) {
            if (heard.class_index >= out.classes.size() || !out.classes[heard.class_index].advertises)
                throw std::runtime_error("package class hears a class that does not advertise");
        }

        for (std::uint16_t index = 0; index < 32; ++index) {
            if (((type.initiators >> index) & 1) && (index >= out.classes.size() || out.classes[index].guest))
                throw std::runtime_error("package class responds to a class that is no resident");
        }
    }

    // A host class provisions a guest class it hosts, one that needs no setup row.
    for (std::size_t index = 0; index < out.classes.size(); ++index) {
        const auto provisions = out.classes[index].provisions;

        if (!provisions)
            continue;

        const auto* guest = *provisions < out.classes.size() ? &out.classes[*provisions] : nullptr;

        if (!guest || !guest->guest || !((guest->guest->hosts >> index) & 1) || !guest->required.empty())
            throw std::runtime_error("invalid package provisioned class");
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

inline void read_device_types(RangedReader& in, PackageIndex& out) {
    const auto count = in.get(1);

    for (std::uint64_t i = 0; i < count; ++i) {
        PackageIndex::DeviceType type{.device_type = in.get_string(1),
                                      .touch = static_cast<std::int8_t>(in.get(1)),
                                      .near = static_cast<std::int8_t>(in.get(1)),
                                      .neighborhood_bytes = static_cast<std::uint16_t>(in.get(2)),
                                      .transaction_bytes = static_cast<std::uint16_t>(in.get(2))};

        if (type.device_type.empty() || type.touch <= type.near)
            throw std::runtime_error("invalid package device type");

        // Unique and in order, so that a device type has one entry.
        if (!out.device_types.empty() && !(out.device_types.back().device_type < type.device_type))
            throw std::runtime_error("package device types are duplicate or unsorted");

        out.device_types.push_back(std::move(type));
    }
}

inline void read_published(RangedReader& in, PackageIndex& out) {
    for (auto count = in.get(1); count; --count) {
        const PackageIndex::Published value{.code = static_cast<std::uint32_t>(in.get(4)),
                                            .width = static_cast<std::uint8_t>(in.get(1))};

        if ((value.width != 1 && value.width != 2 && value.width != 4 && value.width != 6) ||
            (!out.published.empty() && out.published.back().code >= value.code))
            throw std::runtime_error("invalid package published value");

        out.published.push_back(value);
    }
}

} // namespace detail

/// The format version a package says, read before anything else of it; nothing if the bytes are no package.
inline std::optional<std::uint16_t> package_format(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 3 || bytes[0] != detail::package_magic)
        return std::nullopt;

    return static_cast<std::uint16_t>(bytes[1] | bytes[2] << 8);
}

/**
 * @brief Decode a package's index, passing over its code.
 * @param reads If given, receives the number of source reads: the cost of decoding the index.
 * @throws std::runtime_error If the bytes are malformed.
 */
inline PackageIndex decode_package_index(const PackageSource& source, std::size_t* reads = nullptr) {
    detail::RangedReader in(source);

    if (in.get(1) != detail::package_magic)
        throw std::runtime_error("unsupported Tet package");

    require_format("this game", in.get(2));
    PackageIndex out;
    out.name = in.get_string(2);
    out.revision = static_cast<std::uint32_t>(in.get(4));

    const auto pause = in.get(1);

    // b1–b2 corrections (0 "pausedCorrectionsOnly", 2 "liveCorrections"), b3–b4 a pause heard late (`Late`); b0 is 0.
    // Every game may be paused.
    if ((pause & 0xe7) != 0 && (pause & 0xe7) != 4)
        throw std::runtime_error("invalid package pause flag");

    if ((pause >> 3) > static_cast<std::uint8_t>(Late::AtItsTime))
        throw std::runtime_error("invalid package pause flag");

    out.reconciliation = static_cast<Reconciliation>((pause >> 1) & 3);
    out.late_pause = static_cast<Late>(pause >> 3);

    const auto root = in.get(1);

    if (root > static_cast<std::uint8_t>(RootType::Full))
        throw std::runtime_error("invalid package root requirement");

    out.required_root = static_cast<RootType>(root);

    if (out.reconciliation == Reconciliation::Always && out.required_root != RootType::Full)
        throw std::runtime_error("live corrections need a full root");

    out.setup_schema_hash = static_cast<std::uint32_t>(in.get(4));
    detail::read_keys(in, out);
    detail::read_environment(in, out);
    detail::read_classes(in, out);
    detail::read_adapters(in, out);
    detail::read_device_types(in, out);
    detail::read_published(in, out);
    out.expected_hours = static_cast<std::uint8_t>(in.get(1));

    if (out.expected_hours == 0)
        throw std::runtime_error("invalid package expected hours");

    out.auto_merge_ms = static_cast<std::uint32_t>(in.get(4));

    // As the build allows: whole seconds from 1 s to 24 h. 0 would settle every merge at once, and one near 2^32 wraps.
    if (out.auto_merge_ms < 1000 || out.auto_merge_ms > 86'400'000 || out.auto_merge_ms % 1000)
        throw std::runtime_error("invalid package auto merge delay");

    out.invariants = in.skip_string(4);
    out.schedule.resize(in.get(1));

    if (out.schedule.size() > PackageIndex::Step::max)
        throw std::runtime_error("too many schedule steps");

    for (auto& step : out.schedule) {
        step.action = static_cast<std::uint8_t>(in.get(1));
        step.clock = static_cast<std::uint8_t>(in.get(1));
        const auto flags = in.get(1);
        step.prepared = (flags & 1) != 0;
        step.keyed = (flags & 2) != 0;
        step.time = static_cast<std::uint32_t>(in.get(4));

        // A start, a pause or a timeline event is prepared, an entry a device applies by its own clock; provisioning,
        // the organizer's at the root, is not.
        if (step.action > 4 || step.clock > 2 || flags > 3 || (step.prepared && (step.action == 2 || step.action == 3)))
            throw std::runtime_error("invalid schedule step");
    }

    out.late_events.resize(in.get(1));

    for (auto& [type, late] : out.late_events) {
        type = static_cast<std::uint8_t>(in.get(1));
        const auto how = in.get(1);

        if (type == 0 || how == 0 || how > static_cast<std::uint8_t>(Late::AtItsTime))
            throw std::runtime_error("invalid late timeline event");

        late = static_cast<Late>(how);
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing bytes in Tet package");

    if (reads)
        *reads = in._reads;

    return out;
}

inline PackageIndex decode_package_index(std::span<const std::uint8_t> bytes) {
    return decode_package_index(detail::span_source(bytes));
}

} // namespace bricks::tet
