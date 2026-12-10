// Game with a partial root frames, LVar table, neighborhood and the state carrier (tet/docs/partial-root-games.md, step
// 6).

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/partial/corrections.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/lvar_table.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "support/neighborhood.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <source_location>
#include <vector>

namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::bayou::LvarKind;
using bricks::tet::bayou::Observation;
using Bytes = std::vector<std::uint8_t>;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

template <class Frame> Bytes encode(const Frame& frame) {
    Bytes out(tet::frame_bytes);
    const auto size = frame.write(out);
    require(size.has_value(), "the frame encodes");
    out.resize(*size);
    return out;
}

/// Every proper prefix of a frame, and the frame with a byte after it, are refused.
template <class Read> void refuses_cuts(const Bytes& bytes, Read read) {
    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!read(std::span(bytes).first(size)), "a truncated frame is refused");

    auto longer = bytes;
    longer.push_back(0);
    require(!read(longer), "a frame with trailing bytes is refused");
}

/// LVar slot widths as `slots` below gives them, 0 a Flag and 1 a Max of at most 300, then counters up to slot 255.
std::vector<std::uint8_t> slot_widths() {
    std::vector<std::uint8_t> out(256, 4);
    out[0] = 1;
    out[1] = 2;
    return out;
}

/// A beacon of the tests' class index 0: `lit` and `speed` u8s and `partner` a device id.
Bytes beacon(std::uint8_t lit, std::uint8_t speed, tet::DeviceId partner = 0) {
    Bytes out{lit, speed};

    for (std::size_t i = 0; i < tet::device_id_bytes; ++i)
        out.push_back(static_cast<std::uint8_t>(partner >> (8 * i)));

    return out;
}

Bytes encode(const partial::StateFrame& frame) {
    Bytes out(tet::frame_bytes);
    const auto size = frame.write(out, slot_widths());
    require(size.has_value(), "the frame encodes");
    out.resize(*size);
    return out;
}

std::optional<partial::StateFrame> read_state(std::span<const std::uint8_t> bytes) {
    return partial::StateFrame::read(bytes, slot_widths());
}

void state_frames() {
    const auto widths = slot_widths();
    partial::StateFrame frame{.run = 7, .owner = 3, .sequence = 300, .digest = 0xdeadbeef};
    require(frame.advertise(beacon(1, 70, 0x9abc'def0'1234)), "a beacon fits");
    require(frame.add(partial::StateFrame::Component{.owner = 4, .slot = 2, .value = 9}) &&
                frame.add(partial::StateFrame::Component{.owner = 0, .slot = 0, .value = 1}) &&
                frame.add(partial::StateFrame::Component{.owner = 0, .slot = 1, .value = 300}),
            "components fit");

    // Components by their slots' widths, then the beacon's eight bytes as they are, with no count.
    const auto bytes = encode(frame);
    require(bytes.size() == frame.bytes(widths) && bytes.size() == 1 + 1 + 6 + 2 + 4 + 1 + (7 + 4 + 7 + 1 + 7 + 2) + 8,
            "bytes() is the encoded size, every value at its width");
    const auto read = read_state(bytes);
    require(read && read->run == 7 && read->owner == 3 && read->sequence == 300 && read->digest == 0xdeadbeef,
            "the header round-trips");
    require(std::ranges::equal(read->beacon(), frame.beacon()) && std::ranges::equal(read->entries(), frame.entries()),
            "the beacon and components round-trip");

    // The beacon runs to the frame's end: a cut inside it reads as a shorter beacon, which the neighbor table refuses
    // as not its class's size (the transport's length and CRC catch the cut first); a cut before it is refused.
    const auto beacon_at = bytes.size() - 8;

    for (std::size_t size = 0; size < beacon_at; ++size)
        require(!read_state(std::span(bytes).first(size)), "a frame cut before its beacon is refused");

    require(read_state(std::span(bytes).first(beacon_at + 3))->beacon().size() == 3, "a cut beacon is shorter");

    // A component past its width is not written.
    Bytes output(tet::frame_bytes);
    auto wide = frame;
    wide.components[2].value = 0x1'0000;
    require(!wide.write(output, widths), "a component past its slot's width is not written");

    // Id 0 is no device; a varint with a redundant zero byte is not the canonical encoding.
    auto ownerless = bytes;
    std::fill_n(ownerless.begin() + 2, tet::device_id_bytes, 0);
    require(!read_state(ownerless), "owner 0 is refused");
    const Bytes padded{partial::StateFrame::tag, 0x87, 0x00, 3};
    require(!read_state(padded), "a non-canonical varint is refused");

    // The worst case: every header number at its widest, as many widest components as fit.
    partial::StateFrame worst{.run = 0xffffffffu, .owner = tet::max_device_id, .sequence = 0xffffffffu, .digest = 1};
    require(worst.bytes(widths) == partial::beacon_fixed_bytes, "the widest header is the build's fixed bytes");
    const partial::StateFrame::Component widest{.owner = tet::max_device_id, .slot = 255, .value = 0xffffffffu};

    while (worst.bytes(widths) + partial::StateFrame::bytes(widest, widths) <= tet::frame_bytes)
        require(worst.add(widest), "a component that fits is taken");

    require(encode(worst).size() <= tet::frame_bytes && read_state(encode(worst)).has_value(),
            "the fullest frame fits one datagram and decodes");
}

void message_frames() {
    // Request 1 a u8, 2 a u8, a u16 and a u32 at their widths, 3 no data.
    const std::array<std::uint8_t, 7> second{7, 0x2c, 0x01, 0x40, 0x42, 0x0f, 0x00};
    partial::RequestFrame request{.run = 2, .owner = 9, .first = 5};
    require(request.requests.add(1, std::array<std::uint8_t, 1>{1}) && request.requests.add(2, second) &&
                request.requests.add(3, {}),
            "requests fit");

    Bytes bytes(tet::frame_bytes);
    bytes.resize(*request.write(bytes));
    require(bytes.size() == request.bytes(), "bytes() is the encoded size");
    require(bytes.size() == 1 + 1 + 6 + 1 + 1 + (1 + 2) + (1 + 8) + (1 + 1), "each request's type and data bytes");
    const auto read = partial::RequestFrame::read(bytes);
    require(read && read->owner == 9 && read->first == 5 && read->requests.count() == 3, "a request frame round-trips");
    require(read->requests.type(1) == 2 && std::ranges::equal(read->requests.data(1), second), "request data round-trip");
    refuses_cuts(bytes, [&](auto span) { return partial::RequestFrame::read(span); });

    // Header worst cases are the build's fixed bytes: a lone request with no data.
    partial::RequestFrame lone{.run = 0xffffffffu, .owner = tet::max_device_id, .first = 0xffffffffu};
    require(lone.requests.add(3, {}) && lone.bytes() == partial::request_fixed_bytes, "a lone request's widest header");
}

/// An offer carries its data at the widths its type declares, with no count.
void offer_frames() {
    // A u16, a u8 and a u32: 60,000, 200 and 100,000.
    const std::array<std::uint8_t, 7> data{0x60, 0xea, 200, 0xa0, 0x86, 0x01, 0x00};
    partial::OfferFrame offer{
        .run = 2, .sender = 9, .type = 1, .responder = 7, .sequence = 3, .give_up = 9000, .data_bytes = 7};
    std::ranges::copy(data, offer.data.begin());

    Bytes bytes(tet::frame_bytes);
    bytes.resize(*offer.write(bytes));
    require(bytes.size() == 1 + 1 + 6 + 1 + 6 + 1 + 2 + 7, "the data at their widths, no count");
    const auto data_bytes = [](std::uint8_t type) { return type == 1 ? std::optional<std::size_t>(7) : std::nullopt; };
    const auto read = partial::OfferFrame::read(bytes, data_bytes);
    require(read && read->sender == 9 && read->responder == 7 && read->sequence == 3 && read->give_up == 9000 &&
                std::ranges::equal(read->values(), data),
            "an offer frame round-trips");
    refuses_cuts(bytes, [&](auto span) { return partial::OfferFrame::read(span, data_bytes); });
    require(!partial::OfferFrame::read(bytes, [](std::uint8_t) { return std::optional<std::size_t>{}; }),
            "a device that takes no part in the type does not read the frame");
    require(!partial::OfferFrame::read(bytes, [](std::uint8_t) { return std::optional<std::size_t>(6); }),
            "data of another length do not read as the frame");
}

void ack_frames() {
    tet::AckFrame ack{.run = 0xffffffffu};

    for (std::uint32_t i = 0; i < tet::AckFrame::max_owners; ++i)
        require(ack.add({.owner = tet::max_device_id - i, .sequence = 0xffffffffu}), "an ack entry fits");

    require(!ack.add({.owner = 1, .sequence = 1}), "past max_owners an ack entry is refused");
    const auto bytes = encode(ack);
    require(bytes.size() <= tet::frame_bytes, "the fullest ack fits one datagram");
    const auto read = tet::AckFrame::read(bytes);
    require(read && std::ranges::equal(read->entries(), ack.entries()), "an ack frame round-trips");
    refuses_cuts(bytes, [](auto span) { return tet::AckFrame::read(span); });
}

// Slots: a Flag, a Max to 300, a counter, and a KeyedCounter with keys 0 and 1.
const std::array slots{
    partial::LvarTable::Slot{.code = 10, .key = 0, .kind = LvarKind::Flag},
    partial::LvarTable::Slot{.code = 11, .key = 0, .kind = LvarKind::Max, .max = 300},
    partial::LvarTable::Slot{.code = 12, .key = 0, .kind = LvarKind::Counter},
    partial::LvarTable::Slot{.code = 13, .key = 0, .kind = LvarKind::Keyed},
    partial::LvarTable::Slot{.code = 13, .key = 1, .kind = LvarKind::Keyed},
};

using Entries = std::vector<partial::LvarTable::Entry>;

Entries sorted(const partial::LvarTable& table) {
    Entries out;

    for (std::size_t i = 0; i < table.size(); ++i)
        out.push_back(table.entry(i));

    std::ranges::sort(out, [](const auto& a, const auto& b) {
        return std::tie(a.slot, a.owner, a.value) < std::tie(b.slot, b.owner, b.value);
    });
    return out;
}

void lvar_table() {
    // Components grow; some arrive late, repeated, or smaller than one already joined.
    const Entries joins{
        {.owner = 0, .slot = 0, .value = 1},  {.owner = 0, .slot = 1, .value = 120},
        {.owner = 0, .slot = 1, .value = 90}, {.owner = 3, .slot = 2, .value = 2},
        {.owner = 3, .slot = 2, .value = 5},  {.owner = 4, .slot = 2, .value = 7},
        {.owner = 3, .slot = 3, .value = 1},  {.owner = 4, .slot = 4, .value = 10},
        {.owner = 4, .slot = 4, .value = 10}, {.owner = 0, .slot = 1, .value = 300},
        {.owner = 5, .slot = 2, .value = 0},
    };

    partial::LvarTable reference(slots);

    for (const auto& entry : joins)
        reference.join(entry);

    require(reference.value(0) == 1 && reference.value(1) == 300 && reference.value(2) == 12 &&
                reference.value(3) == 1 && reference.value(4) == 10,
            "joined values: flag, max, counter sum, keyed slots");
    require(reference.size() == 6, "zero values are not entries");
    require(reference.slot_of(13, 1) == std::uint8_t{4} && !reference.slot_of(13, 2),
            "slots are found by code and key");

    // Every order, repeated, gives the same table and digest.
    std::mt19937 shuffle(5);

    for (int round = 0; round < 50; ++round) {
        auto order = joins;
        order.insert(order.end(), joins.begin(), joins.begin() + round % joins.size());
        std::ranges::shuffle(order, shuffle);
        partial::LvarTable table(slots);

        for (const auto& entry : order)
            table.join(entry);

        require(sorted(table) == sorted(reference) && table.digest() == reference.digest(),
                "the same table and digest in every order");
    }

    partial::LvarTable table(slots);
    require(table.join({.owner = 128, .slot = 0, .value = 1}) == partial::LvarTable::Join::Invalid,
            "a flag names no writer, only a generation up to 127");
    require(table.join({.owner = 0, .slot = 0, .value = 2}) == partial::LvarTable::Join::Invalid, "a flag is 0 or 1");
    require(table.join({.owner = 0, .slot = 1, .value = 301}) == partial::LvarTable::Join::Invalid,
            "a max keeps its range");
    require(table.join({.owner = 0, .slot = 2, .value = 1}) == partial::LvarTable::Join::Invalid,
            "a counter names its writer");
    require(table.join({.owner = 1, .slot = 5, .value = 1}) == partial::LvarTable::Join::Invalid, "no such slot");
    require(table.size() == 0 && table.digest() == 0, "invalid entries change nothing");

    // A Flag's or Max's owner bytes carry its generation, raised by a pause correction: the higher generation wins,
    // also lower, and an older copy is known; within one generation the larger value.
    partial::LvarTable corrected(slots);
    require(corrected.join({.owner = 0, .slot = 1, .value = 300}) == partial::LvarTable::Join::Learned &&
                corrected.join({.owner = 1, .slot = 1, .value = 0}) == partial::LvarTable::Join::Learned &&
                corrected.value(1) == 0 && corrected.generation(1) == 1 && corrected.size() == 1,
            "a correction to 0 at generation 1 lowers the max");
    require(corrected.join({.owner = 0, .slot = 1, .value = 300}) == partial::LvarTable::Join::Known &&
                corrected.value(1) == 0,
            "an older copy does not raise it again");
    require(corrected.join({.owner = corrected.generation(1), .slot = 1, .value = 20}) ==
                    partial::LvarTable::Join::Learned &&
                corrected.join({.owner = 1, .slot = 1, .value = 10}) == partial::LvarTable::Join::Known &&
                corrected.value(1) == 20,
            "a later raise contributed at the slot's generation lands; within a generation, the max");
    require(corrected.join({.owner = 3, .slot = 1, .value = 5}) == partial::LvarTable::Join::Learned &&
                corrected.join({.owner = 2, .slot = 1, .value = 300}) == partial::LvarTable::Join::Known &&
                corrected.value(1) == 5,
            "the higher generation wins");
    require(!corrected.news() || corrected.news()->owner == 3, "the entry goes out with its generation");

    // News is passed on once, and again when the entry grows before it went out.
    require(table.join({.owner = 2, .slot = 2, .value = 3}) == partial::LvarTable::Join::Learned && table.has_news(),
            "a new entry is news");
    const auto news = table.news();
    require(table.join({.owner = 2, .slot = 2, .value = 4}) == partial::LvarTable::Join::Learned, "it grows");
    table.passed_on(*news);
    require(table.has_news() && table.news()->value == 4, "what went out was older: still news");
    table.passed_on(*table.news());
    require(!table.has_news() && table.join({.owner = 2, .slot = 2, .value = 4}) == partial::LvarTable::Join::Known,
            "passed on, and a repeat is not news");

    // No capacity: the table grows with the entries heard, in blocks that never move; counter sums saturate.
    partial::LvarTable grown(slots);
    std::uint32_t digest = 0;

    for (std::uint32_t owner = 1; owner <= 2000; ++owner) {
        const partial::LvarTable::Entry entry{.owner = owner, .slot = 2, .value = 0x01000000u};
        require(grown.join(entry) == partial::LvarTable::Join::Learned, "every owner's entry is learned");
        digest ^= partial::LvarTable::hash(entry);
    }

    require(grown.size() == 2000 && grown.digest() == digest && grown.entry(1999).owner == 2000,
            "2000 entries, in arrival order, digested");
    require(grown.value(2) == 0xffffffffu, "a sum past u32 saturates");
    require(grown.join({.owner = 1234, .slot = 2, .value = 0x01000000u}) == partial::LvarTable::Join::Known &&
                grown.join({.owner = 1234, .slot = 2, .value = 0x02000000u}) == partial::LvarTable::Join::Learned,
            "each found again through its bucket");

    std::size_t passed = 0;

    while (const auto entry = grown.news()) {
        grown.passed_on(*entry);
        ++passed;
    }

    require(passed == 2000 && !grown.has_news(), "each passed on once");
}

/**
 * A table hearing class index 0 (class code 1) with a 20 s leave time and class index 1 with 8 s. Class 0 advertises
 * `lit` (0x10001), `speed` (0x10002, declared minimum 3) and `partner` (0x10003), as `beacon` writes them; class 1
 * advertises `glow` (0x20001), a u8.
 */
partial::Neighborhood::Plan hearing(std::size_t capacity = 8) {
    return {.capacity = capacity,
            .leave_ms = {20'000, 8'000},
            .fields = {{{.code = 0x10001, .width = 1, .min = 0},
                        {.code = 0x10002, .width = 1, .min = 3},
                        {.code = 0x10003, .width = tet::device_id_bytes, .min = 0}},
                       {{.code = 0x20001, .width = 1, .min = 0}}},
            .thresholds = {.touch = -50, .near = -70}};
}

void neighborhood() {
    using Heard = partial::Neighborhood::Heard;
    partial::Neighborhood heard(hearing());
    constexpr std::uint32_t lit = 0x10001, speed = 0x10002;
    const auto one = beacon(1, 40);
    const auto two = beacon(1, 70);
    require(heard.hear(1, 0, 5, one, std::nullopt, 0) == Heard::Entered, "first advertisement: entered");
    require(heard.hear(2, 0, 1, two, std::nullopt, 100) == Heard::Entered, "second owner");
    require(tet::test::heard_by(heard, Observation::NeighborhoodSum, lit, 200) == 2 &&
                tet::test::heard_by(heard, Observation::NeighborhoodMax, speed, 200) == 70,
            "sum and max over the neighbors present");
    require(heard.find(1)->class_index == 0 && heard.find(1)->distance == partial::Distance::Far &&
                !heard.find(1)->measured,
            "a neighbor heard without a signal strength is anywhere in reach");

    const auto older = beacon(0, 99);
    require(heard.hear(1, 0, 4, older, std::nullopt, 300) == Heard::Older &&
                tet::test::heard_by(heard, Observation::NeighborhoodMax, speed, 300) == 70,
            "an older advertisement is ignored");

    // Owner 1 stays near (same sequence), owner 2 falls silent: after the class's 20 s leave time only owner 1 counts.
    require(heard.hear(1, 0, 5, one, std::nullopt, 15'000) == Heard::Same, "the same advertisement refreshes");
    require(tet::test::heard_by(heard, Observation::NeighborhoodSum, lit, 20'099) == 2, "owner 2 still present");
    require(tet::test::heard_by(heard, Observation::NeighborhoodSum, lit, 20'100) == 1 &&
                tet::test::heard_by(heard, Observation::NeighborhoodMax, speed, 20'100) == 40 &&
                !heard.present(*heard.find(2), 20'100),
            "owner 2 left 20 s after last heard");
    require(heard.hear(2, 0, 1, two, std::nullopt, 20'200) == Heard::Entered, "heard again after leaving: entered");

    // A newer advertisement replaces the owner's values.
    const auto dark = beacon(0, 10);
    require(heard.hear(1, 0, 9, dark, std::nullopt, 21'000) == Heard::Newer &&
                tet::test::heard_by(heard, Observation::NeighborhoodSum, lit, 21'000) == 1,
            "a newer advertisement replaces");

    // Nobody present: a max reads the field's declared minimum, a sum reads 0.
    require(tet::test::heard_by(heard, Observation::NeighborhoodMax, speed, 60'000) == 3 &&
                tet::test::heard_by(heard, Observation::NeighborhoodSum, speed, 60'000) == 0,
            "nobody present: the minimum for a max, 0 for a sum");
    require(tet::test::heard_by(heard, Observation::NeighborhoodMax, speed, 21'000) == 70, "someone present: their max");

    // The leave time is per class: class index 1 leaves after 8 s; a class not heard is ignored.
    constexpr std::uint32_t glow = 0x20001;
    require(heard.hear(7, 1, 1, Bytes{4}, std::nullopt, 30'000) == Heard::Entered,
            "a neighbor of the second class");
    require(tet::test::heard_by(heard, Observation::NeighborhoodSum, glow, 37'999) == 4 &&
                tet::test::heard_by(heard, Observation::NeighborhoodSum, glow, 38'000) == 0,
            "it leaves after its class's 8 s");
    require(heard.hear(8, 2, 1, Bytes{1}, std::nullopt, 30'000) == Heard::Ignored && !heard.find(8),
            "a class this one does not hear is ignored");
    require(heard.hear(9, 0, 1, Bytes{1, 2}, std::nullopt, 30'000) == Heard::Ignored && !heard.find(9),
            "a beacon that is not its class's size is ignored");

    // Full: the neighbor heard longest ago makes room; when it is heard again it enters again.
    partial::Neighborhood crowded(hearing(4));

    for (std::uint32_t owner = 1; owner <= 4; ++owner)
        crowded.hear(owner, 0, 1, beacon(1, 0), std::nullopt, owner);

    require(crowded.hear(100, 0, 1, beacon(0, 5), std::nullopt, 1000) == Heard::Entered,
            "a fifth neighbor");
    require(crowded.size() == 4 && !crowded.find(1) &&
                tet::test::heard_by(crowded, Observation::NeighborhoodSum, lit, 1000) == 3 &&
                tet::test::heard_by(crowded, Observation::NeighborhoodMax, speed, 1000) == 5,
            "the one heard longest ago made room");
    require(crowded.hear(1, 0, 1, beacon(1, 0), std::nullopt, 1001) == Heard::Entered && !crowded.find(2),
            "the dropped neighbor enters again, dropping the next oldest");

    // A device id field's value is kept whole, in its six bytes.
    constexpr std::uint32_t partner = 0x10003;
    require(crowded.hear(3, 0, 2, beacon(0, 0, tet::max_device_id), std::nullopt, 1002) == Heard::Newer &&
                crowded.value(*crowded.find(3), partner) == tet::max_device_id &&
                !crowded.value(*crowded.find(3), 0x20003),
            "a 6-byte id is kept whole, and read only as its own class's field");

    // A class that hears nobody keeps no table.
    partial::Neighborhood deaf;
    require(!deaf.listens() && deaf.hear(1, 0, 1, one, std::nullopt, 0) == Heard::Ignored && deaf.size() == 0,
            "no plan, no table");
    // An entry is 26 B and its beacon's bytes: 240 neighbors advertising two u32s.
    require(partial::Neighborhood::bytes(240, 8) <= tet::bayou::device_limits::neighborhood_bytes &&
                partial::Neighborhood::bytes(241, 8) > tet::bayou::device_limits::neighborhood_bytes,
            "the RAM budget holds 240 neighbors advertising 8 B");
}

/// Distance from a smoothed signal strength, with hysteresis at each threshold.
void distance() {
    using partial::Distance;
    partial::Neighborhood heard(hearing());
    const auto none = beacon(0, 0);
    const auto at = [&](std::uint32_t owner) { return heard.find(owner)->distance; };

    heard.hear(1, 0, 1, none, std::int8_t{-45}, 0);
    heard.hear(2, 0, 1, none, std::int8_t{-60}, 0);
    heard.hear(3, 0, 1, none, std::int8_t{-80}, 0);
    require(at(1) == Distance::Touch && at(2) == Distance::Near && at(3) == Distance::Far,
            "the first frame classifies by the thresholds alone");
    require(heard.find(1)->measured && heard.find(1)->signal == -45 * 16, "and sets the smoothed strength");

    // Owner 2 drifts around the near threshold (-70): one weak frame moves the smoothed value only a quarter of the
    // way.
    heard.hear(2, 0, 1, none, std::int8_t{-90}, 100);
    require(at(2) == Distance::Near && heard.find(2)->signal == -1080,
            "a single weak frame is smoothed out (-67.5 dBm)");

    // At the threshold, within the 2 dB margin, it stays where it was; only clearly below does it move away.
    for (int i = 0; i < 3; ++i)
        heard.hear(2, 0, 1, none, std::int8_t{-71}, 200 + i);

    require(heard.find(2)->signal > -72 * 16 && at(2) == Distance::Near, "within the margin it stays near");

    for (int i = 0; i < 20; ++i)
        heard.hear(2, 0, 1, none, std::int8_t{-80}, 300 + i);

    require(at(2) == Distance::Far, "well below the threshold it is far");

    // Coming back, it must pass the threshold by the margin before it is near again.
    for (int i = 0; i < 30; ++i)
        heard.hear(2, 0, 1, none, std::int8_t{-69}, 400 + i);

    require(at(2) == Distance::Far, "just above the threshold it stays far");

    for (int i = 0; i < 30; ++i)
        heard.hear(2, 0, 1, none, std::int8_t{-40}, 500 + i);

    require(at(2) == Distance::Touch, "very close it is at touch");

    // Hysteresis in the table's terms.
    const partial::Neighborhood::Thresholds thresholds{.touch = -50, .near = -70};
    require(partial::Neighborhood::classify(-51 * 16, Distance::Touch, thresholds) == Distance::Touch &&
                partial::Neighborhood::classify(-53 * 16, Distance::Touch, thresholds) == Distance::Near &&
                partial::Neighborhood::classify(-49 * 16, Distance::Near, thresholds) == Distance::Near &&
                partial::Neighborhood::classify(-48 * 16, Distance::Near, thresholds) == Distance::Touch &&
                partial::Neighborhood::classify(-95 * 16, Distance::Touch, thresholds) == Distance::Far,
            "2 dB either side of a threshold");

    // A neighbor that left and comes back starts its strength afresh.
    heard.hear(3, 0, 2, none, std::int8_t{-40}, 30'000);
    require(at(3) == Distance::Touch && heard.find(3)->signal == -40 * 16, "re-entering forgets the old strength");
}

/// The plan from a package and a device type: which classes are heard, their leave times, the table's size and
/// thresholds.
void plan_from_package() {
    using Value = tet::PackageIndex::Advertising::Value;
    tet::PackageIndex index;
    index.classes = {
        {.name = "charger",
         .singleton = false,
         .owner_scoped = true,
         .required = {},
         .logic = {},
         .advertises = tet::PackageIndex::Advertising{.period_ms = 2000, .values = std::vector<Value>(1)}},
        {.name = "ghost",
         .singleton = false,
         .owner_scoped = true,
         .required = {},
         .logic = {},
         .advertises = tet::PackageIndex::Advertising{.period_ms = 5000,
                                                      .values = std::vector<Value>(3, {.code = 0, .width = 4, .min = 0})}},
        {.name = "player",
         .singleton = false,
         .owner_scoped = true,
         .required = {},
         .logic = {},
         .hears = {{.class_index = 0, .leave_ms = 8000}, {.class_index = 1, .leave_ms = 20'000}}},
    };
    index.device_types = {{.device_type = "badge", .touch = -45, .near = -65, .neighborhood_bytes = 4096}};

    // An entry is 26 B and room for a ghost's three u32s.
    const auto plan = partial::neighborhood_plan(index, 2, "badge");
    require(plan.capacity == 4096 / 38 && plan.width() == 12 &&
                plan.leave_ms == std::vector<std::uint32_t>{8000, 20'000, 0},
            "a player's table holds what the device type's budget holds, with room for a ghost's three u32s");
    require(plan.thresholds.touch == -45 && plan.thresholds.near == -65, "the device type's thresholds");

    const auto other = partial::neighborhood_plan(index, 2, "other");
    require(other.thresholds.touch == -50 && other.capacity == 8192 / 38, "or the defaults");
    require(partial::neighborhood_plan(index, 0, "badge").capacity == 0, "a charger hears nobody");
}
/// Residents' MACs are their ids, 1 through 8, each playing class index 0 (`hearing`).
struct Setup final : partial::StateCarrier::Directory {
    bool has(std::uint64_t mac) const override {
        return mac >= 1 && mac <= 8;
    }

    std::optional<std::size_t> class_of(tet::DeviceId) const override {
        return 0;
    }
};

/// Residents of a class that hears its own class and advertises every 5 s.
partial::StateCarrier::Plan advertising_and_hearing() {
    return {.advertise_ms = 5000, .neighbors = hearing()};
}

struct Resident {
    std::unique_ptr<partial::StateCarrier> carrier;
    std::uint64_t next_poll = 0;
    std::size_t frames = 0;
};

/// A line of residents, each hearing only its neighbours, polled at 4 frames/s with a fixed share of frames lost.
struct Line {
    Setup setup;
    std::vector<Resident> residents;
    std::mt19937 radio{11};
    double loss;

    Line(std::size_t count, double lost) : loss(lost) {
        for (std::uint32_t owner = 1; owner <= count; ++owner) {
            auto random = [state = std::uint64_t{owner}]() mutable { return state = state * 6364136223846793005u + 1; };
            residents.push_back(
                {.carrier = std::make_unique<partial::StateCarrier>(random, setup, slots, advertising_and_hearing())});
            residents.back().carrier->open(4, owner);
        }
    }

    void run(std::uint64_t from, std::uint64_t until) {
        std::uniform_real_distribution<double> chance(0, 1);
        Bytes output(tet::frame_bytes);

        for (auto now = from; now < until; now += 10) {
            for (std::size_t i = 0; i < residents.size(); ++i) {
                auto& resident = residents[i];

                if (now < resident.next_poll)
                    continue;

                resident.next_poll = now + 250;
                const auto sent = resident.carrier->poll(now, output);

                if (!sent)
                    continue;

                require(sent->nearby && sent->bytes <= tet::frame_bytes, "state frames go to neighbours only");
                ++resident.frames;
                const auto frame = std::span(output).first(sent->bytes);

                for (const auto j : {i - 1, i + 1}) {
                    if (j < residents.size() && chance(radio) >= loss)
                        require(residents[j].carrier->receive(i + 1, frame, now), "a state frame is taken");
                }
            }
        }
    }
};

void carrier_line() {
    // Four residents in a line, 20 % of frames lost: each contributes its own counter component; resident 1 raises the
    // flag.
    Line line(4, 0.2);

    for (std::uint32_t owner = 1; owner <= 4; ++owner) {
        auto& carrier = *line.residents[owner - 1].carrier;
        require(carrier.contribute({.owner = owner, .slot = 2, .value = owner * 10}) ==
                    partial::LvarTable::Join::Learned,
                "its own component");
        carrier.beacon(1, beacon(static_cast<std::uint8_t>(owner), 0));
    }

    line.residents[0].carrier->contribute({.owner = 0, .slot = 0, .value = 1});
    line.run(0, 30'000);

    const auto digest = line.residents[0].carrier->lvars().digest();

    for (const auto& resident : line.residents) {
        require(resident.carrier->lvars().digest() == digest && resident.carrier->lvars().value(2) == 100 &&
                    resident.carrier->lvars().value(0) == 1,
                "every resident has every component within 30 s over three hops");
    }

    // Resident 2 hears residents 1 and 3 (their beacons' `lit`); its own is not counted.
    require(tet::test::heard_by(line.residents[1].carrier->neighborhood(), Observation::NeighborhoodSum, 0x10001, 30'000) == 4,
            "neighbours' beacons, not its own");

    // Once they agree, the line goes quiet: about a beacon every 5 s, far under the 1 frame/s budget.
    for (auto& resident : line.residents)
        resident.frames = 0;

    line.run(30'000, 90'000);

    for (const auto& resident : line.residents)
        require(resident.frames <= 20, "an agreeing resident sends little more than its beacon");

    // A late contribution travels too.
    line.residents[3].carrier->contribute({.owner = 4, .slot = 2, .value = 41});
    line.run(90'000, 110'000);
    require(line.residents[0].carrier->lvars().value(2) == 101, "growth reaches the far end");
}

void carrier_checks() {
    Setup setup;
    auto random = [] { return std::uint64_t{7}; };
    partial::StateCarrier carrier(random, setup, slots, advertising_and_hearing());
    carrier.open(4, 2);

    // Nobody in reach: a max reads the field's declared minimum from the package, a sum reads 0.
    require(tet::test::heard_by(carrier.neighborhood(), Observation::NeighborhoodMax, 0x10002, 0) == 3 &&
                tet::test::heard_by(carrier.neighborhood(), Observation::NeighborhoodMax, 0x10001, 0) == 0 &&
                tet::test::heard_by(carrier.neighborhood(), Observation::NeighborhoodSum, 0x10002, 0) == 0,
            "an empty neighborhood reads the declared minimum for a max");

    // Owner 1's beacon carried by a resident that is not owner 1 is not taken; its LVar entries are.
    partial::StateFrame forged{.run = 4, .owner = 1, .sequence = 3, .digest = 0};
    forged.advertise(beacon(9, 0));
    forged.add(partial::StateFrame::Component{.owner = 1, .slot = 2, .value = 6});
    require(carrier.receive(3, encode(forged), 0), "a state frame");
    require(carrier.neighborhood().size() == 0 && carrier.lvars().value(2) == 6,
            "a neighborhood value only from its owner's own device; LVar entries from anyone");

    // Another run, a beacon not of its class's size, and other frame types.
    auto other_run = forged;
    other_run.run = 5;
    other_run.components[0].value = 50;
    require(carrier.receive(1, encode(other_run), 0) && carrier.lvars().value(2) == 6, "another run is ignored");
    auto unknown = forged;
    unknown.advertise(Bytes{9});
    require(carrier.receive(1, encode(unknown), 0) && carrier.neighborhood().size() == 0,
            "a beacon that is not its class's size is not taken");
    require(carrier.receive(1, encode(forged), 0) && carrier.neighborhood().size() == 1, "from its owner, it is");
    require(tet::test::heard_by(carrier.neighborhood(), Observation::NeighborhoodMax, 0x10001, 0) == 9, "a heard value, not the minimum");
    require(!carrier.receive(1, Bytes{tet::AckFrame::tag, 4, 0}, 0), "not a state frame");

    // A differing digest starts the rotation; hearing this resident's digest back ends it.
    require(carrier.rotating(), "the sender's digest differed");
    partial::StateFrame agreeing{.run = 4, .owner = 1, .sequence = 4, .digest = carrier.lvars().digest()};
    carrier.receive(1, encode(agreeing), 10);
    require(!carrier.rotating(), "equal digests end it");

    // A closed carrier sends nothing and forgets the run.
    carrier.close();
    Bytes output(tet::frame_bytes);
    require(!carrier.poll(100, output) && carrier.lvars().size() == 0, "closed");

    // The signal strength of a frame straight from its owner sets the neighbor's distance.
    carrier.open(4, 2);
    require(carrier.receive(1, encode(forged), 0, std::int8_t{-40}), "a state frame with a strength");
    require(carrier.neighborhood().find(1)->distance == partial::Distance::Touch, "at touch");
}

/// Only a class another hears advertises, at its period; only a class that hears others keeps a table.
void who_advertises() {
    Setup setup;
    auto random = [] { return std::uint64_t{7}; };
    Bytes output(tet::frame_bytes);
    const auto frames = [&](partial::StateCarrier& carrier, std::uint64_t until) {
        std::size_t count = 0;
        partial::StateFrame last;

        for (std::uint64_t now = 0; now < until; now += 250) {
            if (const auto sent = carrier.poll(now, output)) {
                ++count;
                last = *read_state(std::span(output).first(sent->bytes));
            }
        }

        return std::pair(count, last);
    };

    // Advertising every 2 s: 30 frames in a minute, each with its values, and a few of the LVar Trickle's.
    partial::StateCarrier fast(random, setup, slots, {.advertise_ms = 2000, .neighbors = {}});
    fast.open(4, 2);
    fast.beacon(1, beacon(5, 0));
    const auto [advertised, carried] = frames(fast, 60'000);
    require(advertised >= 30 && advertised <= 40 && carried.beacon_size == 8 && fast.advertise_ms() == 2000,
            "an advertising class sends its values every period");

    // Not heard by anyone: no periodic frames and no values, only the LVar Trickle's rare frames.
    partial::StateCarrier quiet(random, setup, slots, {.advertise_ms = 0, .neighbors = {}});
    quiet.open(4, 2);
    quiet.beacon(1, beacon(5, 0));
    const auto [sent, plain] = frames(quiet, 60'000);
    require(sent <= 8 && plain.beacon_size == 0, "a class nobody hears does not advertise");

    // Hearing nobody: advertisements of others are not kept, while their LVar entries are.
    partial::StateFrame frame{.run = 4, .owner = 1, .sequence = 3, .digest = 0};
    frame.advertise(beacon(9, 0));
    frame.add(partial::StateFrame::Component{.owner = 1, .slot = 2, .value = 6});
    require(quiet.receive(1, encode(frame), 0) && quiet.neighborhood().size() == 0 && quiet.lvars().value(2) == 6,
            "a class that hears nobody keeps no neighbors");
}

} // namespace

/// A session source that wants a frame every 500 ms, as a carrier and publications might.
struct Session final : tet::Airtime::Source {
    std::uint64_t next = 0;

    std::optional<tet::Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        if (local_ms < next)
            return std::nullopt;

        next = local_ms + 500;
        output[0] = partial::StateFrame::tag;
        return tet::Airtime::Frame{.bytes = 100};
    }
};

/**
 * 20 devices with pending pause corrections: the root packs them into one frame a second at most, below the session
 * traffic, which still goes out (tet/docs/neighborhood-interactions.md#pause-corrections).
 */
void correction_frames() {
    partial::Corrections corrections;
    corrections.open(1);
    corrections.boundaries = [] { return 2u; };

    for (std::uint32_t i = 1; i <= 20; ++i)
        corrections.add({.device = i, .number = i, .pause = 2, .writes = {{.code = 0x1'0001, .value = i}}});

    Session session;
    tet::Airtime airtime(tet::frame_bytes);
    std::vector<partial::CorrectionFrame> frames;
    std::size_t session_frames = 0;
    airtime.attach(session, tet::Airtime::Priority::Session);
    airtime.attach(corrections, tet::Airtime::Priority::Corrections);
    airtime.send = [&](const std::vector<std::uint8_t>& bytes, std::uint8_t) {
        if (const auto frame = partial::CorrectionFrame::read(bytes))
            frames.push_back(*frame);
    };
    airtime.send_nearby = [&](const std::vector<std::uint8_t>&) { ++session_frames; };

    for (std::uint64_t now = 0; now <= 20'000; now += 10)
        airtime.poll(now);

    std::set<tet::DeviceId> reached;

    for (const auto& frame : frames.size() >= 3 ? std::span(frames).first(3) : std::span(frames)) {
        for (const auto& correction : frame.corrections)
            reached.insert(correction.device);
    }

    require(frames.size() <= 21, "at most one correction frame a second");
    require(session_frames == 41, "the session traffic all goes out");
    require(reached.size() == 20, "the first three frames reach every device, rotating");
    std::cout << "20 pending corrections: " << frames.size() / 20.0 << " correction frames/s, "
              << frames.front().corrections.size() << " corrections a frame, " << session_frames
              << " session frames in 20 s\n";

    for (std::uint32_t i = 1; i <= 20; ++i)
        corrections.delivered(i, i);

    const auto sent = frames.size();
    airtime.poll(30'000);
    require(frames.size() == sent, "nothing once every one is delivered");
}

int main() {
    state_frames();
    message_frames();
    offer_frames();
    ack_frames();
    lvar_table();
    neighborhood();
    distance();
    plan_from_package();
    carrier_line();
    carrier_checks();
    who_advertises();
    correction_frames();
    std::cout << "partial-root frames, LVar table, neighborhood and state carrier passed\n";
}
