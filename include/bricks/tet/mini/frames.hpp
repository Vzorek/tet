#pragma once

#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/bayou/owner_link.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

/**
 * The radio frames of mini games (tet/docs/mini-root-games.md): `0xc0` state, `0xc1` requests, `0xc2` acks,
 * `0xc3` fetch and `0xc4` notices. Each fits one Disnet datagram; numbers are varints, as in the rest of tet.
 */
namespace bricks::tet::mini {

/// One Disnet datagram.
inline constexpr std::size_t frame_bytes = bayou::link_datagram_bytes;
/// Owner ids travel in at most two varint bytes.
inline constexpr std::uint32_t max_owner = 16'383;

/// Worst-case fixed bytes of the build's one-frame check (`miniFrames` in tet/ts/analysis/mini-frames.ts).
inline constexpr std::size_t event_fixed_bytes = 2;     ///< Journal record `E`: u8 kind, u8 event code.
inline constexpr std::size_t reaction_fixed_bytes = 12; ///< Journal record `N`: kind, number, type, game time.
inline constexpr std::size_t request_fixed_bytes = 15;  ///< A request alone in a `0xc1` frame.
inline constexpr std::size_t notice_fixed_bytes = 13;   ///< A notice alone in a `0xc4` frame.
inline constexpr std::size_t beacon_fixed_bytes = 19;   ///< A `0xc0` frame with a beacon and no LVar entries.

/// Bytes of `value` as a varint.
constexpr std::size_t varint_bytes(std::uint32_t value) {
    std::size_t bytes = 1;

    for (; value >= 128; value >>= 7)
        ++bytes;

    return bytes;
}

inline constexpr std::size_t run_bytes = 5;      ///< A run id, worst case.
inline constexpr std::size_t owner_bytes = 2;    ///< An owner id, worst case.
inline constexpr std::size_t sequence_bytes = 5; ///< A sequence or notice number, worst case.

/**
 * @brief Data words per request or notification type, from the package: 255 for a type it does not declare.
 *
 * Frames carry no data counts, so a decoder needs these.
 */
using DataWords = std::array<std::uint8_t, 256>;
inline constexpr std::uint8_t undeclared = 255;

/**
 * @brief Typed items of a `0xc1` or `0xc4` frame: each a u8 type and its data words.
 */
struct Messages {
    static constexpr std::size_t max_items = frame_bytes - (request_fixed_bytes - 1);
    static constexpr std::size_t max_words = max_items;

    struct Item {
        std::uint8_t type = 0;
        std::uint8_t begin = 0;
        std::uint8_t count = 0;
    };

    std::uint8_t count = 0;
    std::uint8_t used = 0; ///< Data words taken.
    std::array<Item, max_items> items{};
    std::array<std::uint32_t, max_words> words{};

    /// Adds an item; false if the arrays are full.
    bool add(std::uint8_t type, std::span<const std::uint32_t> data) {
        if (count == max_items || data.size() > max_words - used)
            return false;

        items[count++] = {.type = type, .begin = used, .count = static_cast<std::uint8_t>(data.size())};
        std::copy(data.begin(), data.end(), words.begin() + used);
        used = static_cast<std::uint8_t>(used + data.size());
        return true;
    }

    std::uint8_t type(std::size_t index) const {
        return items[index].type;
    }

    std::span<const std::uint32_t> data(std::size_t index) const {
        return std::span(words).subspan(items[index].begin, items[index].count);
    }

    /// Encoded bytes of the items after the count byte.
    std::size_t bytes() const {
        std::size_t out = 0;

        for (std::size_t i = 0; i < count; ++i) {
            out += 1;

            for (const auto word : data(i))
                out += varint_bytes(word);
        }

        return out;
    }

    bool write(bayou::detail::PacketWriter& writer) const {
        if (!writer.byte(count))
            return false;

        for (std::size_t i = 0; i < count; ++i) {
            if (!writer.byte(items[i].type))
                return false;

            for (const auto word : data(i)) {
                if (!writer.number(word))
                    return false;
            }
        }

        return true;
    }

    /// Reads a count and its items; false on an undeclared type or short bytes.
    bool read(bayou::detail::PacketReader& reader, const DataWords& layout) {
        std::uint8_t items_count = 0;

        if (!reader.byte(items_count))
            return false;

        std::array<std::uint32_t, max_words> data{};

        for (std::size_t i = 0; i < items_count; ++i) {
            std::uint8_t item_type = 0;

            if (!reader.byte(item_type) || layout[item_type] == undeclared)
                return false;

            const auto length = layout[item_type];

            for (std::size_t j = 0; j < length; ++j) {
                if (j == max_words || !reader.number(data[j]))
                    return false;
            }

            if (!add(item_type, std::span(data).first(length)))
                return false;
        }

        return true;
    }
};

/**
 * @brief `0xc0`: a board's beacon (its neighborhood values) and LVar entries, sent to neighbours only.
 */
struct StateFrame {
    static constexpr std::uint8_t tag = 0xc0;
    static constexpr std::size_t header_bytes = 1 + run_bytes + owner_bytes + sequence_bytes + 4 + 1 + 1;
    static constexpr std::size_t value_bytes = 1 + 5;
    static constexpr std::size_t component_bytes = owner_bytes + 1 + 5;
    static constexpr std::size_t max_values = (frame_bytes - header_bytes) / 2;
    static constexpr std::size_t max_components = (frame_bytes - header_bytes) / 3;
    static_assert(header_bytes == beacon_fixed_bytes);

    /// One neighborhood value: the state word index in the sender's class, and its value.
    struct Value {
        std::uint8_t index = 0;
        std::uint32_t value = 0;
        bool operator==(const Value&) const = default;
    };

    /// One LVar entry: the writer (0 for a Flag or Max), the package's LVar slot, and the value.
    struct Component {
        std::uint32_t owner = 0;
        std::uint8_t slot = 0;
        std::uint32_t value = 0;
        bool operator==(const Component&) const = default;
    };

    std::uint32_t run = 0;
    std::uint32_t owner = 0;
    std::uint32_t sequence = 0; ///< The sender's local sequence; orders its beacons.
    std::uint32_t digest = 0;   ///< The sender's LVar digest.
    std::uint8_t value_count = 0;
    std::uint8_t component_count = 0;
    std::array<Value, max_values> values{};
    std::array<Component, max_components> components{};

    std::span<const Value> beacon() const {
        return std::span(values).first(value_count);
    }

    std::span<const Component> entries() const {
        return std::span(components).first(component_count);
    }

    bool add(Value value) {
        if (value_count == max_values)
            return false;

        values[value_count++] = value;
        return true;
    }

    bool add(Component component) {
        if (component_count == max_components || component.owner > max_owner)
            return false;

        components[component_count++] = component;
        return true;
    }

    std::size_t bytes() const {
        std::size_t out = 1 + varint_bytes(run) + varint_bytes(owner) + varint_bytes(sequence) + 4 + 2;

        for (const auto& value : beacon())
            out += 1 + varint_bytes(value.value);

        for (const auto& component : entries())
            out += varint_bytes(component.owner) + 1 + varint_bytes(component.value);

        return out;
    }

    static std::size_t bytes(const Component& component) {
        return varint_bytes(component.owner) + 1 + varint_bytes(component.value);
    }

    /// The frame's size, or nothing if it does not fit `output`.
    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        bool fits = writer.byte(tag) && writer.number(run) && writer.number(owner) && writer.number(sequence);

        for (unsigned shift = 0; shift < 32 && fits; shift += 8)
            fits = writer.byte(static_cast<std::uint8_t>(digest >> shift));

        fits = fits && writer.byte(value_count);

        for (const auto& value : beacon())
            fits = fits && writer.byte(value.index) && writer.number(value.value);

        fits = fits && writer.byte(component_count);

        for (const auto& component : entries())
            fits = fits && writer.number(component.owner) && writer.byte(component.slot) &&
                   writer.number(component.value);

        if (!fits)
            return std::nullopt;

        return writer.size();
    }

    static std::optional<StateFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        StateFrame out;

        if (!reader.number(out.run) || !reader.number(out.owner) || out.owner == 0 || out.owner > max_owner ||
            !reader.number(out.sequence))
            return std::nullopt;

        for (unsigned shift = 0; shift < 32; shift += 8) {
            std::uint8_t part = 0;

            if (!reader.byte(part))
                return std::nullopt;

            out.digest |= static_cast<std::uint32_t>(part) << shift;
        }

        std::uint8_t values = 0;

        if (!reader.byte(values) || values > max_values)
            return std::nullopt;

        for (std::size_t i = 0; i < values; ++i) {
            Value value;

            if (!reader.byte(value.index) || !reader.number(value.value))
                return std::nullopt;

            out.add(value);
        }

        std::uint8_t components = 0;

        if (!reader.byte(components) || components > max_components)
            return std::nullopt;

        for (std::size_t i = 0; i < components; ++i) {
            Component component;

            if (!reader.number(component.owner) || !reader.byte(component.slot) || !reader.number(component.value) ||
                !out.add(component))
                return std::nullopt;
        }

        if (!reader.done())
            return std::nullopt;

        return out;
    }
};

/**
 * @brief `0xc1`: a board's unacknowledged requests from `first` on, by Flood to the root.
 */
struct RequestFrame {
    static constexpr std::uint8_t tag = 0xc1;
    static constexpr std::size_t header_bytes = 1 + run_bytes + owner_bytes + sequence_bytes + 1;
    static_assert(header_bytes + 1 == request_fixed_bytes);

    std::uint32_t run = 0;
    std::uint32_t owner = 0;
    std::uint32_t first = 0; ///< Sequence of the first request; the others follow it.
    Messages requests{};

    std::size_t bytes() const {
        return 1 + varint_bytes(run) + varint_bytes(owner) + varint_bytes(first) + 1 + requests.bytes();
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));

        if (owner == 0 || owner > max_owner || !writer.byte(tag) || !writer.number(run) || !writer.number(owner) ||
            !writer.number(first) || !requests.write(writer))
            return std::nullopt;

        return writer.size();
    }

    static std::optional<RequestFrame> read(std::span<const std::uint8_t> bytes, const DataWords& layout) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        RequestFrame out;

        if (!reader.number(out.run) || !reader.number(out.owner) || out.owner == 0 || out.owner > max_owner ||
            !reader.number(out.first) || !out.requests.read(reader, layout) || !reader.done())
            return std::nullopt;

        return out;
    }
};

/**
 * @brief `0xc2`: the root's acknowledgements, per owner the highest request sequence it has applied.
 */
struct AckFrame {
    static constexpr std::uint8_t tag = 0xc2;
    static constexpr std::size_t header_bytes = 1 + run_bytes + 1;
    static constexpr std::size_t entry_bytes = owner_bytes + sequence_bytes;
    static constexpr std::size_t max_owners = (frame_bytes - header_bytes) / entry_bytes;
    static_assert(header_bytes + max_owners * entry_bytes <= frame_bytes);

    struct Acked {
        std::uint32_t owner = 0;
        std::uint32_t sequence = 0;
        bool operator==(const Acked&) const = default;
    };

    std::uint32_t run = 0;
    std::uint8_t count = 0;
    std::array<Acked, max_owners> acked{};

    std::span<const Acked> entries() const {
        return std::span(acked).first(count);
    }

    bool add(Acked entry) {
        if (count == max_owners || entry.owner == 0 || entry.owner > max_owner)
            return false;

        acked[count++] = entry;
        return true;
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        bool fits = writer.byte(tag) && writer.number(run) && writer.byte(count);

        for (const auto& entry : entries())
            fits = fits && writer.number(entry.owner) && writer.number(entry.sequence);

        if (!fits)
            return std::nullopt;

        return writer.size();
    }

    static std::optional<AckFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        AckFrame out;
        std::uint8_t entries = 0;

        if (!reader.number(out.run) || !reader.byte(entries) || entries > max_owners)
            return std::nullopt;

        for (std::size_t i = 0; i < entries; ++i) {
            Acked entry;

            if (!reader.number(entry.owner) || !reader.number(entry.sequence) || !out.add(entry))
                return std::nullopt;
        }

        if (!reader.done())
            return std::nullopt;

        return out;
    }
};

/**
 * @brief `0xc3`: a board behind on notices asks its neighbours for `count` of them from `first` on.
 */
struct FetchFrame {
    static constexpr std::uint8_t tag = 0xc3;
    static constexpr std::size_t max_bytes = 1 + run_bytes + sequence_bytes + 1;
    static_assert(max_bytes == 12);

    std::uint32_t run = 0;
    std::uint32_t first = 0;
    std::uint8_t count = 0;

    bool operator==(const FetchFrame&) const = default;

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));

        if (first == 0 || count == 0 || !writer.byte(tag) || !writer.number(run) || !writer.number(first) ||
            !writer.byte(count))
            return std::nullopt;

        return writer.size();
    }

    static std::optional<FetchFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != tag)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        FetchFrame out;

        if (!reader.number(out.run) || !reader.number(out.first) || out.first == 0 || !reader.byte(out.count) ||
            out.count == 0 || !reader.done())
            return std::nullopt;

        return out;
    }
};

/**
 * @brief `0xc4`: notices numbered from `first` on, pushed by the root or sent in answer to a fetch.
 */
struct NoticesFrame {
    static constexpr std::uint8_t tag = 0xc4;
    static constexpr std::size_t header_bytes = 1 + run_bytes + sequence_bytes + 1;
    static_assert(header_bytes + 1 == notice_fixed_bytes);

    std::uint32_t run = 0;
    std::uint32_t first = 0; ///< Number of the first notice, counting from 1.
    Messages notices{};

    std::size_t bytes() const {
        return 1 + varint_bytes(run) + varint_bytes(first) + 1 + notices.bytes();
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));

        if (first == 0 || !writer.byte(tag) || !writer.number(run) || !writer.number(first) ||
            !notices.write(writer))
            return std::nullopt;

        return writer.size();
    }

    static std::optional<NoticesFrame> read(std::span<const std::uint8_t> bytes, const DataWords& layout) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        NoticesFrame out;

        if (!reader.number(out.run) || !reader.number(out.first) || out.first == 0 ||
            !out.notices.read(reader, layout) || !reader.done())
            return std::nullopt;

        return out;
    }
};

} // namespace bricks::tet::mini
