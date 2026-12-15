#pragma once

#include "bricks/disnet/mesh_protocol.hpp"
#include "bricks/tet/codec.hpp"
#include "bricks/tet/device_limits.hpp"
#include "bricks/tet/radio/frames.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/**
 * The radio frames of games with a partial root (docs/architecture.md): `0xc0` state, `0xc5` transaction
 * offers and `0xc6` their answers, and the request events of the shared `0xc1` uplink (docs/radio.md). Each fits one Disnet datagram; numbers are varints, as in the rest of tet.
 */
namespace bricks::tet::partial {

/// Worst-case fixed bytes of the build's one-frame check (`partialFrames` in ts/analysis/partial-frames.ts).
inline constexpr std::size_t event_fixed_bytes = 6; ///< Journal record `E`: u8 kind, u32 session clock, u8 event code.
inline constexpr std::size_t reaction_fixed_bytes = 9;  ///< Journal record `L`: its fixed values.
inline constexpr std::size_t request_fixed_bytes = 25;  ///< A request alone in a `0xc1` frame.
inline constexpr std::size_t beacon_fixed_bytes = 17;   ///< A `0xc0` frame with no beacon and no LVar entries.
inline constexpr std::size_t offer_fixed_bytes = 18;    ///< A `0xc5` frame without its data.
inline constexpr std::size_t answer_fixed_bytes = 14;   ///< A `0xc6` frame with one answer, without its values.

/**
 * A request's sequence in records (`R`, the root's `Q` and `P`) is a u32, as on the radio: a device makes at most
 * 4,294,967,295 requests in a session, and one that needs more stops with `Error::Requests` rather than wrap
 * (docs/errors.md#limits).
 */
inline constexpr std::uint8_t request_sequence_width = 4;
inline constexpr std::uint32_t max_request_sequence = 0xffff'ffff;

/**
 * @brief Typed items of a `0xc1` frame: each a u8 type and its data bytes, its values at their widths.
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
        std::uint16_t size = 0;
    };

    std::vector<Item> items;
    std::vector<std::uint8_t> bytes; ///< Every item's data, in order.

    std::size_t count() const {
        return items.size();
    }

    void clear() {
        items.clear();
        bytes.clear();
    }

    /// Adds an item; false if the frame holds as many as it can.
    bool add(std::uint8_t type, std::span<const std::uint8_t> data) {
        if (items.size() == max_items || bytes.size() + data.size() > frame_bytes)
            return false;

        items.push_back({.type = type,
                         .begin = static_cast<std::uint16_t>(bytes.size()),
                         .size = static_cast<std::uint16_t>(data.size())});
        bytes.insert(bytes.end(), data.begin(), data.end());
        return true;
    }

    std::uint8_t type(std::size_t index) const {
        return items[index].type;
    }

    std::span<const std::uint8_t> data(std::size_t index) const {
        return std::span(bytes).subspan(items[index].begin, items[index].size);
    }
};

/**
 * @brief `0xc0`: a resident's LVar entries and beacon (its neighborhood values), sent to neighbours only.
 *
 * Each LVar component travels at its slot's width (`LvarTable::width`), with no length
 * (docs/radio.md). The beacon is last and runs to the frame's end: the sender class's
 * advertised values as one block, in the package's order at their widths, with no index or count. A reader that knows
 * the class reads it at its placements (`Neighborhood`); one that does not still reads the LVar entries before it.
 * The sender names the class it plays, so that no device needs a list of the others.
 */
struct StateFrame {
    static constexpr std::uint8_t tag = 0xc0;
    /// Tag, session, class, sequence, digest and the entry count, worst case. The sender is the mesh's origin.
    static constexpr std::size_t header_bytes = 1 + session_bytes + 1 + sequence_bytes + 4 + 1;
    /// An LVar entry at its widest: the writer's id, the slot and a u32 component.
    static constexpr std::size_t component_bytes = device_id_bytes + 1 + 4;
    /// A beacon at its largest: a class's whole state.
    static constexpr std::size_t max_beacon_bytes = bayou::device_limits::state_bytes;
    /// LVar entries of one frame, as many as its count byte says; a carrier stops there.
    static constexpr std::size_t max_components = 255;
    static_assert(header_bytes == beacon_fixed_bytes);

    /// One LVar entry: the writer's id (0 for a Flag or Max), the package's LVar slot, and the value.
    struct Component {
        DeviceId owner = 0;
        std::uint8_t slot = 0;
        std::uint32_t value = 0;
        bool operator==(const Component&) const = default;
    };

    std::uint32_t session = 0;
    std::uint8_t class_index = 0; ///< The class the sender plays.
    std::uint32_t sequence = 0;   ///< The sender's local sequence; orders its beacons.
    std::uint32_t digest = 0;   ///< The sender's LVar digest.
    std::uint16_t beacon_size = 0;
    std::uint8_t component_count = 0;
    std::array<std::uint8_t, max_beacon_bytes> block{};
    std::array<Component, max_components> components{};

    std::span<const std::uint8_t> beacon() const {
        return std::span(block).first(beacon_size);
    }

    std::span<const Component> entries() const {
        return std::span(components).first(component_count);
    }

    /// Sets the beacon; false if it is larger than a class's state.
    bool advertise(std::span<const std::uint8_t> values) {
        if (values.size() > max_beacon_bytes)
            return false;

        std::ranges::copy(values, block.begin());
        beacon_size = static_cast<std::uint16_t>(values.size());
        return true;
    }

    bool add(Component component) {
        if (component_count == max_components)
            return false;

        components[component_count++] = component;
        return true;
    }

    /// The frame's size, its LVar components at the widths `slots` gives each slot; 0 for a slot it does not have.
    std::size_t bytes(std::span<const std::uint8_t> slots) const {
        std::size_t out = 1 + varint_bytes(session) + 1 + varint_bytes(sequence) + 4 + 1 + beacon_size;

        for (const auto& component : entries())
            out += bytes(component, slots);

        return out;
    }

    static std::size_t bytes(const Component& component, std::span<const std::uint8_t> slots) {
        return device_id_bytes + 1 + (component.slot < slots.size() ? slots[component.slot] : 0);
    }

    /// The frame's size, or nothing if it does not fit `output` or a component does not fit its width.
    std::optional<std::size_t> write(std::span<std::uint8_t> output, std::span<const std::uint8_t> slots) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        bool fits = writer.byte(tag) && writer.number(session) && writer.byte(class_index) && writer.number(sequence) && writer.value(digest, 4) &&
                    writer.byte(component_count);

        for (const auto& component : entries())
            fits = fits && component.slot < slots.size() && writer.value(component.owner, device_id_bytes) &&
                   writer.byte(component.slot) && writer.value(component.value, slots[component.slot]);

        if (!fits || !writer.bytes(beacon()))
            return std::nullopt;

        return writer.size();
    }

    /// Reads a frame, its LVar components at the widths `slots` gives each slot; the rest is its beacon.
    static std::optional<StateFrame> read(std::span<const std::uint8_t> bytes, std::span<const std::uint8_t> slots) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        StateFrame out;

        if (!reader.number(out.session) || !reader.byte(out.class_index) || !reader.number(out.sequence) ||
            !reader.value(out.digest, 4))
            return std::nullopt;

        std::uint8_t components = 0;

        if (!reader.byte(components))
            return std::nullopt;

        for (std::size_t i = 0; i < components; ++i) {
            Component component;

            if (!reader.value(component.owner, device_id_bytes) || !reader.byte(component.slot) || component.slot >= slots.size() ||
                !reader.value(component.value, slots[component.slot]) || !out.add(component))
                return std::nullopt;
        }

        if (!reader.ok() || !out.advertise(reader.rest()))
            return std::nullopt;

        return out;
    }
};

/**
 * @brief The `0xc1` uplink frame of a game with a partial root, typed: the requests from `first` on, each one event of
 * its u8 type and data bytes (docs/radio.md). The event's own length bounds its data; the root's rule
 * checks they are its type's.
 */
struct RequestFrame {
    static constexpr std::uint8_t tag = UplinkFrame::tag;
    static_assert(UplinkFrame::header_bytes + 2 == request_fixed_bytes);

    std::uint32_t session = 0;
    DeviceId owner = 0;
    std::uint32_t epoch = 0;
    std::uint32_t first = 0; ///< Sequence of the first request; the others follow it.
    Messages requests{};

    std::size_t bytes() const {
        std::size_t out = 1 + varint_bytes(session) + device_id_bytes + varint_bytes(epoch) + varint_bytes(first) + 1;

        for (std::size_t i = 0; i < requests.count(); ++i) {
            const auto event = 1 + requests.data(i).size();
            out += varint_bytes(static_cast<std::uint32_t>(event)) + event;
        }

        return out;
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));

        if (owner == 0 || first == 0)
            return std::nullopt;

        writer.byte(tag);
        writer.number(session);
        writer.value(owner, device_id_bytes);
        writer.number(epoch);
        writer.number(first);
        writer.byte(static_cast<std::uint8_t>(requests.count()));

        for (std::size_t i = 0; i < requests.count(); ++i) {
            writer.number(static_cast<std::uint32_t>(1 + requests.data(i).size()));
            writer.byte(requests.type(i));
            writer.bytes(requests.data(i));
        }

        return writer.ok() ? std::optional(writer.size()) : std::nullopt;
    }

    static std::optional<RequestFrame> read(std::span<const std::uint8_t> bytes) {
        RequestFrame out;
        return read(bytes, out) ? std::optional(std::move(out)) : std::nullopt;
    }

    /// Reads into `out`, reusing its lists; false unless it is an uplink frame whose every event has a type.
    static bool read(std::span<const std::uint8_t> bytes, RequestFrame& out) {
        const auto frame = UplinkFrame::read(bytes);
        out.requests.clear();

        if (!frame)
            return false;

        out.session = frame->session;
        out.owner = frame->owner;
        out.epoch = frame->epoch;
        out.first = frame->first;

        for (const auto event : frame->entries()) {
            if (event.empty() || !out.requests.add(event[0], event.subspan(1)))
                return false;
        }

        return true;
    }
};

/**
 * @brief `0xc5`: one transaction offer of one initiator to one of its neighbors, sent to neighbours only, the mesh's
 * header naming the responder as its one target; the initiator is the mesh's origin. Neither is in the frame.
 *
 * It names the transaction type, the transaction (the initiator's event sequence, which with the
 * initiator's device id is unique in the session), the game time at which the initiator gives up, and its data and then its
 * offer at the widths the type declares (docs/storage.md), with no count: the type fixes the
 * data's layout on both sides and the frame's own length bounds it. A device that takes no part in
 * the type does not know its layout, and the offer is not for it. See
 * docs/architecture.md.
 */
struct OfferFrame {
    static constexpr std::uint8_t tag = 0xc5;
    /// Tag, session, the sender's class and the type, then the sequence and give-up time, worst case.
    static constexpr std::size_t fixed_bytes = 1 + session_bytes + 1 + 1 + sequence_bytes + 5;
    static constexpr std::size_t max_data_bytes =
        bayou::device_limits::transaction_data_bytes + bayou::device_limits::transaction_message_bytes;
    static_assert(fixed_bytes == offer_fixed_bytes);

    std::uint32_t session = 0;
    std::uint8_t class_index = 0; ///< The class the sender plays.
    std::uint8_t type = 0;
    std::uint32_t sequence = 0;
    std::uint32_t give_up = 0;                       ///< The initiator's game time at which it gives up.
    std::uint8_t data_bytes = 0;                     ///< In RAM only: the frame carries no count.
    std::array<std::uint8_t, max_data_bytes> data{}; ///< The data at their widths.

    std::span<const std::uint8_t> values() const {
        return std::span(data).first(data_bytes);
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        writer.byte(tag);
        writer.number(session);
        writer.byte(class_index);
        writer.byte(type);
        writer.number(sequence);
        writer.number(give_up);
        writer.bytes(values());
        return writer.ok() ? std::optional(writer.size()) : std::nullopt;
    }

    /**
     * Reads a frame, its data `data_bytes(type)` bytes; nothing if `data_bytes` does not know the frame's type, as a
     * device that takes no part in it does not.
     */
    template <class DataBytes>
    static std::optional<OfferFrame> read(std::span<const std::uint8_t> bytes, DataBytes&& data_bytes) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        OfferFrame out;

        if (!reader.number(out.session) || !reader.byte(out.class_index) || !reader.byte(out.type) || out.type == 0)
            return std::nullopt;

        const std::optional<std::size_t> data = data_bytes(out.type);

        if (!data || *data > max_data_bytes || !reader.number(out.sequence) || out.sequence == 0 || !reader.number(out.give_up))
            return std::nullopt;

        out.data_bytes = static_cast<std::uint8_t>(*data);

        for (auto& byte : std::span(out.data).first(out.data_bytes)) {
            if (!reader.byte(byte))
                return std::nullopt;
        }

        return reader.done() ? std::optional(out) : std::nullopt;
    }
};

/**
 * @brief `0xc6`: answers about transactions, sent to neighbours only: from a responder to an initiator (accept, refuse,
 * stale) or back (confirm, decline, abandoned).
 *
 * The mesh's header names the devices the answers are for as its targets, up to `max_targets`, and the sender is its
 * origin; each answer names its device by its place among the targets (one byte) and the transaction by its sequence.
 * One frame thus answers several neighbours at once. The initiator receives an accept, refuse or stale, which the
 * responder sends, and sends a confirm, decline or abandoned. An accept of a transaction type that declares an answer
 * carries the answer's entries at their widths: the answer's kind byte holds the kind in its low three bits and the
 * count of those bytes in its high five, so that any device can step over an answer that is not for it without knowing
 * the type. See docs/architecture.md.
 */
struct AnswerFrame {
    static constexpr std::uint8_t tag = 0xc6;
    static constexpr std::size_t header_bytes = 1 + session_bytes + 1;
    /// An answer's target index, transaction sequence and kind byte, worst case.
    static constexpr std::size_t answer_bytes = 1 + sequence_bytes + 1;
    static_assert(header_bytes + answer_bytes == answer_fixed_bytes);
    /// Answers of one frame: more than a device's transaction tables ever owe at once.
    static constexpr std::size_t max_answers = 64;
    /// Devices one frame answers: as many targets as the mesh's header names.
    static constexpr std::size_t max_targets = disnet::mesh::max_targets;
    /// The bytes of one accept's answer at most, and of the answers of all the accepts of one frame.
    static constexpr std::size_t max_read_bytes = bayou::device_limits::transaction_message_bytes;
    static constexpr std::size_t max_values_bytes = 16 * max_read_bytes;
    static_assert(max_read_bytes < 32, "an accept's value count fits the kind byte's high five bits");

    /**
     * Accept: the responder agreed; one that holds its part back (it gives, or the initiator may decline) has applied
     * nothing yet and waits for the initiator's answer, one that holds nothing has ended its part. Refuse: it refused,
     * for good. Stale: it already resolved a later transaction of the initiator. Confirm: the initiator settled.
     * Decline: the initiator's request no longer held on the accept's values, and it settled nothing. Abandoned: the
     * initiator gave the transaction up.
     */
    enum class Kind : std::uint8_t { Accept = 1, Refuse = 2, Stale = 3, Confirm = 4, Abandoned = 5, Decline = 6 };

    struct Answer {
        DeviceId counterpart = 0; ///< The device the answer is for; on the air, its place among the frame's targets.
        std::uint32_t sequence = 0;
        Kind kind = Kind::Accept;
        /// In RAM only, for an accept that a device owes: its transaction type, whose values it reads as it sends it.
        std::uint8_t type = 0;
        std::uint8_t value_bytes = 0; ///< The accept's values in the frame's `values`, after the answers' before it.

        bool operator==(const Answer&) const = default;
    };

    std::uint32_t session = 0;
    std::uint8_t count = 0;
    std::array<Answer, max_answers> answers{};
    std::uint8_t target_count = 0;
    std::array<DeviceId, max_targets> targets{}; ///< The devices answered, in the order the mesh's header names them.
    std::uint16_t values_used = 0;
    std::array<std::uint8_t, max_values_bytes> values{}; ///< The accepts' answers, back to back, in order.

    std::span<const Answer> items() const {
        return std::span(answers).first(count);
    }

    /// The devices the frame answers: the mesh's targets to send it to.
    std::span<const DeviceId> to() const {
        return std::span(targets).first(target_count);
    }

    /// The values the `index`th answer carries.
    std::span<const std::uint8_t> values_of(std::size_t index) const {
        std::size_t at = 0;

        for (std::size_t i = 0; i < index && i < count; ++i)
            at += answers[i].value_bytes;

        return index < count ? std::span(values).subspan(at, answers[index].value_bytes) : std::span<const std::uint8_t>{};
    }

    static std::size_t bytes(const Answer& answer) {
        return 1 + varint_bytes(answer.sequence) + 1 + answer.value_bytes;
    }

    std::size_t bytes() const {
        auto out = 1 + varint_bytes(session) + 1;

        for (const auto& answer : items())
            out += bytes(answer);

        return out;
    }

    /// Whether adding an answer for `device` keeps the frame within `limit`, a datagram's room for one target: each
    /// further target takes six of its bytes (`Airtime::room`).
    bool fits(const Answer& answer, std::size_t limit) const {
        const auto known = std::ranges::find(to(), answer.counterpart) != to().end();
        const std::size_t targets = target_count + (known ? 0 : 1);

        if (targets > max_targets)
            return false;

        const auto taken = targets > 1 ? (targets - 1) * disnet::mesh::target_bytes : 0;
        return limit > taken && bytes() + bytes(answer) <= limit - taken;
    }

    /// Adds `answer` with `read`, an accept's values (none for any other kind). False if the frame has no room.
    bool add(Answer answer, std::span<const std::uint8_t> read = {}) {
        if (count == max_answers || read.size() > max_read_bytes || (!read.empty() && answer.kind != Kind::Accept) ||
            values_used + read.size() > values.size() || answer.counterpart == 0)
            return false;

        if (std::ranges::find(to(), answer.counterpart) == to().end()) {
            if (target_count == max_targets)
                return false;

            targets[target_count++] = answer.counterpart;
        }

        answer.value_bytes = static_cast<std::uint8_t>(read.size());
        std::ranges::copy(read, values.begin() + values_used);
        values_used = static_cast<std::uint16_t>(values_used + read.size());
        answers[count++] = answer;
        return true;
    }

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        bool fits = count != 0 && writer.byte(tag) && writer.number(session) && writer.byte(count);

        for (std::size_t i = 0; i < count; ++i) {
            const auto& answer = answers[i];
            const auto place = std::ranges::find(to(), answer.counterpart) - to().begin();
            fits = fits && writer.byte(static_cast<std::uint8_t>(place)) && writer.number(answer.sequence) &&
                   writer.byte(static_cast<std::uint8_t>(static_cast<std::uint8_t>(answer.kind) | answer.value_bytes << 3)) &&
                   writer.bytes(values_of(i));
        }

        if (!fits)
            return std::nullopt;

        return writer.size();
    }

    /// Reads a frame whose mesh header named `to` as its targets; an answer naming a place past them is malformed.
    static std::optional<AnswerFrame> read(std::span<const std::uint8_t> bytes, std::span<const DeviceId> to) {
        if (bytes.empty() || bytes[0] != tag || bytes.size() > frame_bytes || to.empty() || to.size() > max_targets)
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        AnswerFrame out;
        std::uint8_t count = 0;

        if (!reader.number(out.session) || !reader.byte(count) || count == 0 || count > max_answers)
            return std::nullopt;

        for (std::uint8_t i = 0; i < count; ++i) {
            Answer answer;
            std::uint8_t place = 0;
            std::uint8_t byte = 0;
            std::array<std::uint8_t, max_read_bytes> read{};

            if (!reader.byte(place) || place >= to.size() || to[place] == 0 || !reader.number(answer.sequence) ||
                answer.sequence == 0 || !reader.byte(byte))
                return std::nullopt;

            answer.counterpart = to[place];
            const auto kind = static_cast<std::uint8_t>(byte & 7);
            const auto length = static_cast<std::size_t>(byte >> 3);

            if (kind == 0 || kind > static_cast<std::uint8_t>(Kind::Decline) || length > max_read_bytes ||
                (length && kind != static_cast<std::uint8_t>(Kind::Accept)))
                return std::nullopt;

            for (auto& value : std::span(read).first(length)) {
                if (!reader.byte(value))
                    return std::nullopt;
            }

            answer.kind = static_cast<Kind>(kind);

            if (!out.add(answer, std::span(read).first(length)))
                return std::nullopt;
        }

        if (!reader.done())
            return std::nullopt;

        return out;
    }
};

} // namespace bricks::tet::partial
