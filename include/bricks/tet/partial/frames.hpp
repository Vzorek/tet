#pragma once

#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/radio/frames.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/**
 * The radio frames of games with a partial root (tet/docs/partial-root-games.md): `0xc0` state, `0xc3` fetch, `0xc4`
 * notices, `0xc5` transaction offers and `0xc6` their answers, and the request events of the shared `0xc1` uplink
 * (tet/docs/radio.md). Each fits one Disnet datagram; numbers are varints, as in the rest of tet.
 */
namespace bricks::tet::partial {

/// Worst-case fixed bytes of the build's one-frame check (`partialFrames` in tet/ts/analysis/partial-frames.ts).
inline constexpr std::size_t event_fixed_bytes = 2;     ///< Journal record `E`: u8 kind, u8 event code.
inline constexpr std::size_t reaction_fixed_bytes = 12; ///< Journal record `N`: kind, number, type, game time.
inline constexpr std::size_t request_fixed_bytes = 16;  ///< A request alone in a `0xc1` frame.
inline constexpr std::size_t notice_fixed_bytes = 13;   ///< A notice alone in a `0xc4` frame.
inline constexpr std::size_t beacon_fixed_bytes = 19;   ///< A `0xc0` frame with a beacon and no LVar entries.
inline constexpr std::size_t offer_fixed_bytes = 23;    ///< A `0xc5` frame with one offer and no data.
inline constexpr std::size_t answer_fixed_bytes = 20;   ///< Journal record `A` without its words.

/**
 * @brief Data words per request or notification type, from the package: 255 for a type it does not declare.
 *
 * Frames carry no data counts, so a decoder needs these.
 */
using DataWords = std::array<std::uint8_t, 256>;
inline constexpr std::uint8_t undeclared = 255;

/**
 * @brief Typed items of a `0xc1` or `0xc4` frame: each a u8 type and its data words.
 *
 * The lists grow as items are added and keep their capacity when cleared, so a reader that reuses one allocates only
 * while its frames grow.
 */
struct Messages {
    /// Items of one frame: as many events as an uplink frame holds.
    static constexpr std::size_t max_items = UplinkFrame::max_events;

    struct Item {
        std::uint8_t type = 0;
        std::uint16_t begin = 0;
        std::uint16_t count = 0;
    };

    std::vector<Item> items;
    std::vector<std::uint32_t> words; ///< Every item's data words, in order.

    std::size_t count() const {
        return items.size();
    }

    void clear() {
        items.clear();
        words.clear();
    }

    /// Adds an item; false if the frame holds as many as it can.
    bool add(std::uint8_t type, std::span<const std::uint32_t> data) {
        if (items.size() == max_items || words.size() + data.size() > frame_bytes)
            return false;

        items.push_back({.type = type,
                         .begin = static_cast<std::uint16_t>(words.size()),
                         .count = static_cast<std::uint16_t>(data.size())});
        words.insert(words.end(), data.begin(), data.end());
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

        for (std::size_t i = 0; i < count(); ++i) {
            out += 1;

            for (const auto word : data(i))
                out += varint_bytes(word);
        }

        return out;
    }

    bool write(bayou::detail::PacketWriter& writer) const {
        if (!writer.byte(static_cast<std::uint8_t>(count())))
            return false;

        for (std::size_t i = 0; i < count(); ++i) {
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

        for (std::size_t i = 0; i < items_count; ++i) {
            if (!read_one(reader, layout))
                return false;
        }

        return true;
    }

    /// Reads one item, its type and data words; false on an undeclared type or short bytes.
    bool read_one(bayou::detail::PacketReader& reader, const DataWords& layout) {
        std::uint8_t item_type = 0;

        if (!reader.byte(item_type) || layout[item_type] == undeclared || items.size() == max_items)
            return false;

        const auto length = layout[item_type];
        const auto begin = words.size();

        for (std::size_t j = 0; j < length; ++j) {
            std::uint32_t word = 0;

            if (!reader.number(word))
                return false;

            words.push_back(word);
        }

        items.push_back({.type = item_type,
                         .begin = static_cast<std::uint16_t>(begin),
                         .count = static_cast<std::uint16_t>(length)});
        return true;
    }
};

/**
 * @brief `0xc0`: a resident's beacon (its neighborhood values) and LVar entries, sent to neighbours only.
 */
struct StateFrame {
    static constexpr std::uint8_t tag = 0xc0;
    static constexpr std::size_t header_bytes = 1 + run_bytes + owner_bytes + sequence_bytes + 4 + 1 + 1;
    static constexpr std::size_t value_bytes = 1 + 5;
    static constexpr std::size_t component_bytes = owner_bytes + 1 + 5;
    /// Neighborhood values of one beacon: one per state word of a class.
    static constexpr std::size_t max_values = bayou::device_limits::fields;
    /// LVar entries of one frame, as many as its count byte says; a carrier stops there.
    static constexpr std::size_t max_components = 255;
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
            fits =
                fits && writer.number(component.owner) && writer.byte(component.slot) && writer.number(component.value);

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
 * @brief The `0xc1` uplink frame of a game with a partial root, typed: the requests from `first` on, each one event of
 * its u8 type and data words (tet/docs/radio.md#uplink).
 */
struct RequestFrame {
    static constexpr std::uint8_t tag = UplinkFrame::tag;
    static_assert(UplinkFrame::header_bytes + 2 == request_fixed_bytes);

    std::uint32_t run = 0;
    std::uint32_t owner = 0;
    std::uint32_t first = 0; ///< Sequence of the first request; the others follow it.
    Messages requests{};

    /// Bytes of request `index` as an event.
    std::size_t event_bytes(std::size_t index) const {
        std::size_t out = 1;

        for (const auto word : requests.data(index))
            out += varint_bytes(word);

        return out;
    }

    std::size_t bytes() const {
        std::size_t out = 1 + varint_bytes(run) + varint_bytes(owner) + varint_bytes(first) + 1;

        for (std::size_t i = 0; i < requests.count(); ++i)
            out += varint_bytes(static_cast<std::uint32_t>(event_bytes(i))) + event_bytes(i);

        return out;
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));

        if (owner == 0 || owner > max_owner || first == 0 || !writer.byte(tag) || !writer.number(run) ||
            !writer.number(owner) || !writer.number(first) || !writer.byte(static_cast<std::uint8_t>(requests.count())))
            return std::nullopt;

        for (std::size_t i = 0; i < requests.count(); ++i) {
            if (!writer.number(static_cast<std::uint32_t>(event_bytes(i))) || !writer.byte(requests.type(i)))
                return std::nullopt;

            for (const auto word : requests.data(i)) {
                if (!writer.number(word))
                    return std::nullopt;
            }
        }

        return writer.size();
    }

    /// Nothing unless every request has a type in `layout` and exactly its data words.
    static std::optional<RequestFrame> read(std::span<const std::uint8_t> bytes, const DataWords& layout) {
        RequestFrame out;
        return read(bytes, layout, out) ? std::optional(std::move(out)) : std::nullopt;
    }

    /// Reads into `out`, reusing its lists; false unless every request has a type in `layout` and exactly its words.
    static bool read(std::span<const std::uint8_t> bytes, const DataWords& layout, RequestFrame& out) {
        const auto frame = UplinkFrame::read(bytes);
        out.requests.clear();

        if (!frame)
            return false;

        out.run = frame->run;
        out.owner = frame->owner;
        out.first = frame->first;

        for (const auto event : frame->entries()) {
            bayou::detail::PacketReader reader(event);

            if (!out.requests.read_one(reader, layout) || !reader.done())
                return false;
        }

        return true;
    }
};

/**
 * @brief `0xc3`: a resident behind on notices asks its neighbours for `count` of them from `first` on.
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

        if (first == 0 || !writer.byte(tag) || !writer.number(run) || !writer.number(first) || !notices.write(writer))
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

/**
 * @brief `0xc5`: transaction offers of one initiator, each to one of its neighbors, sent to neighbours only.
 *
 * An offer names its responder, the transaction (the initiator's event sequence, which with the sender's owner id is
 * unique in the run), its type, the game time at which the initiator gives up, and its data words, counted. See
 * tet/docs/neighborhood-interactions.md#the-transaction-protocol.
 */
struct OfferFrame {
    static constexpr std::uint8_t tag = 0xc5;
    static constexpr std::size_t header_bytes = 1 + run_bytes + owner_bytes + 1;
    /// Responder, sequence, type, give-up time and the data count, worst case.
    static constexpr std::size_t offer_bytes = owner_bytes + sequence_bytes + 1 + 5 + 1;
    static constexpr std::size_t max_offers = 8;
    static constexpr std::size_t max_data = 4;
    static_assert(header_bytes + offer_bytes == offer_fixed_bytes);

    struct Offer {
        std::uint32_t responder = 0;
        std::uint32_t sequence = 0;
        std::uint8_t type = 0;
        std::uint32_t give_up = 0; ///< The initiator's game time at which it gives up.
        std::uint8_t data_count = 0;
        std::array<std::uint32_t, max_data> data{};

        std::span<const std::uint32_t> words() const {
            return std::span(data).first(data_count);
        }

        bool operator==(const Offer&) const = default;
    };

    std::uint32_t run = 0;
    std::uint32_t sender = 0;
    std::uint8_t count = 0;
    std::array<Offer, max_offers> offers{};

    std::span<const Offer> items() const {
        return std::span(offers).first(count);
    }

    static std::size_t bytes(const Offer& offer) {
        auto out = varint_bytes(offer.responder) + varint_bytes(offer.sequence) + 1 + varint_bytes(offer.give_up) + 1;

        for (const auto word : offer.words())
            out += varint_bytes(word);

        return out;
    }

    std::size_t bytes() const {
        auto out = 1 + varint_bytes(run) + varint_bytes(sender) + 1;

        for (const auto& offer : items())
            out += bytes(offer);

        return out;
    }

    bool add(const Offer& offer) {
        if (count == max_offers || offer.data_count > max_data)
            return false;

        offers[count++] = offer;
        return true;
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        bool fits = sender != 0 && sender <= max_owner && count != 0 && writer.byte(tag) && writer.number(run) &&
                    writer.number(sender) && writer.byte(count);

        for (const auto& offer : items()) {
            fits = fits && offer.responder <= max_owner && writer.number(offer.responder) &&
                   writer.number(offer.sequence) && writer.byte(offer.type) && writer.number(offer.give_up) &&
                   writer.byte(offer.data_count);

            for (const auto word : offer.words())
                fits = fits && writer.number(word);
        }

        if (!fits)
            return std::nullopt;

        return writer.size();
    }

    static std::optional<OfferFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        OfferFrame out;

        if (!reader.number(out.run) || !reader.number(out.sender) || out.sender == 0 || out.sender > max_owner ||
            !reader.byte(out.count) || out.count == 0 || out.count > max_offers)
            return std::nullopt;

        for (auto& offer : std::span(out.offers).first(out.count)) {
            if (!reader.number(offer.responder) || offer.responder == 0 || offer.responder > max_owner ||
                !reader.number(offer.sequence) || offer.sequence == 0 || !reader.byte(offer.type) ||
                offer.type == 0 || !reader.number(offer.give_up) || !reader.byte(offer.data_count) ||
                offer.data_count > max_data)
                return std::nullopt;

            for (auto& word : std::span(offer.data).first(offer.data_count)) {
                if (!reader.number(word))
                    return std::nullopt;
            }
        }

        if (!reader.done())
            return std::nullopt;

        return out;
    }
};

/**
 * @brief `0xc6`: answers about transactions, sent to neighbours only: from a responder to an initiator (accept, refuse,
 * stale, busy) or back (confirm, abandoned).
 *
 * An answer names the device it is for and the transaction's sequence; the initiator is the sender of an accept,
 * refuse, stale or busy, and the receiver of a confirm or abandoned. See
 * tet/docs/neighborhood-interactions.md#the-transaction-protocol.
 */
struct AnswerFrame {
    static constexpr std::uint8_t tag = 0xc6;
    static constexpr std::size_t header_bytes = 1 + run_bytes + owner_bytes + 1;
    static constexpr std::size_t answer_bytes = owner_bytes + sequence_bytes + 1;
    /// Answers of one frame: more than a device's transaction tables ever owe at once.
    static constexpr std::size_t max_answers = 64;

    /**
     * Accept: the responder credited the initiator's legs and holds its own in escrow. Refuse: it refused, for good.
     * Stale: it already resolved a later transaction of the initiator. Busy: its table of initiators is full, try
     * again. Confirm: the initiator credited the responder's legs. Abandoned: the initiator gave the transaction up.
     */
    enum class Kind : std::uint8_t { Accept = 1, Refuse = 2, Stale = 3, Busy = 4, Confirm = 5, Abandoned = 6 };

    struct Answer {
        std::uint32_t counterpart = 0; ///< The device the answer is for.
        std::uint32_t sequence = 0;
        Kind kind = Kind::Accept;

        bool operator==(const Answer&) const = default;
    };

    std::uint32_t run = 0;
    std::uint32_t sender = 0;
    std::uint8_t count = 0;
    std::array<Answer, max_answers> answers{};

    std::span<const Answer> items() const {
        return std::span(answers).first(count);
    }

    static std::size_t bytes(const Answer& answer) {
        return varint_bytes(answer.counterpart) + varint_bytes(answer.sequence) + 1;
    }

    std::size_t bytes() const {
        auto out = 1 + varint_bytes(run) + varint_bytes(sender) + 1;

        for (const auto& answer : items())
            out += bytes(answer);

        return out;
    }

    bool add(const Answer& answer) {
        if (count == max_answers)
            return false;

        answers[count++] = answer;
        return true;
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        bool fits = sender != 0 && sender <= max_owner && count != 0 && writer.byte(tag) && writer.number(run) &&
                    writer.number(sender) && writer.byte(count);

        for (const auto& answer : items())
            fits = fits && answer.counterpart <= max_owner && writer.number(answer.counterpart) &&
                   writer.number(answer.sequence) && writer.byte(static_cast<std::uint8_t>(answer.kind));

        if (!fits)
            return std::nullopt;

        return writer.size();
    }

    static std::optional<AnswerFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        AnswerFrame out;

        if (!reader.number(out.run) || !reader.number(out.sender) || out.sender == 0 || out.sender > max_owner ||
            !reader.byte(out.count) || out.count == 0 || out.count > max_answers)
            return std::nullopt;

        for (auto& answer : std::span(out.answers).first(out.count)) {
            std::uint8_t kind = 0;

            if (!reader.number(answer.counterpart) || answer.counterpart == 0 || answer.counterpart > max_owner ||
                !reader.number(answer.sequence) || answer.sequence == 0 || !reader.byte(kind) || kind == 0 ||
                kind > static_cast<std::uint8_t>(Kind::Abandoned))
                return std::nullopt;

            answer.kind = static_cast<Kind>(kind);
        }

        if (!reader.done())
            return std::nullopt;

        return out;
    }
};

} // namespace bricks::tet::partial
