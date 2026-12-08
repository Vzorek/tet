// Publication frames and the publication traffic class between residents without a history: acceptance rules,
// keeping frames by revision, reading them at the package's layout, passing global values and environment components
// on opaquely, refresh and capacity. Publishing a device's own history's values through Node is in node_publication_schwi_tests.
#include "bricks/tet/radio/publication_traffic.hpp"

#include <algorithm>
#include <iostream>
#include <random>
#include <source_location>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using Frame = bayou::PublicationFrame;
using Kind = Frame::Kind;
using Entry = Frame::Entry;
using Traffic = bayou::PublicationTraffic;
using Bytes = std::vector<std::uint8_t>;

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": publication check failed\n";
        std::abort();
    }
}

constexpr std::uint32_t epoch = 9;
constexpr std::uint32_t player_class = 2;
constexpr std::uint32_t root_class = 1;
constexpr std::uint32_t environment_code = root_class * 65536 + 1;

constexpr std::uint32_t code(std::uint32_t field) {
    return player_class * 65536 + field;
}

Bytes encode(const Frame& frame) {
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    const auto size = frame.encode(out);
    require(size.has_value());
    return {out.begin(), out.begin() + static_cast<std::ptrdiff_t>(*size)};
}

/// A player's global frame: `score` (field 1, a u32) and `level` (field 3, a u8), as the package lays them out.
Bytes global(std::uint32_t owner, std::uint32_t revision, std::uint32_t score, std::uint8_t level,
             std::uint32_t time = 0) {
    const Bytes block{static_cast<std::uint8_t>(score), static_cast<std::uint8_t>(score >> 8),
                      static_cast<std::uint8_t>(score >> 16), static_cast<std::uint8_t>(score >> 24), level};
    return encode(
        {.epoch = epoch,
         .entries = {{.kind = Kind::Global, .owner = owner, .revision = revision, .time = time, .block = block}}});
}

/// A history's environment frame: its component of the one environment field, a u32, at committed count `revision`.
Bytes environment(std::uint32_t owner, std::uint32_t revision, std::uint32_t component) {
    const Bytes block{static_cast<std::uint8_t>(component), static_cast<std::uint8_t>(component >> 8),
                      static_cast<std::uint8_t>(component >> 16), static_cast<std::uint8_t>(component >> 24)};
    return encode({.epoch = epoch,
                   .entries = {{.kind = Kind::Environment, .owner = owner, .revision = revision, .block = block}}});
}

/// Owners 2 to 5 on residents with MACs 102 to 105, playing the player class; the environment field starts at 10.
Traffic::Run run(std::uint32_t player = player_class) {
    Traffic::Run out{.epoch = epoch,
                     .layout = {{.code = environment_code, .width = 4}, {.code = code(1), .width = 4}, {.code = code(3), .width = 1}}};

    for (std::uint32_t owner = 2; owner <= 5; ++owner)
        out.roster.push_back({.owner = owner, .mac = 100 + owner, .class_id = player});

    out.environment.push_back({.key = environment_code, .value = 10});
    return out;
}

std::optional<Bytes> poll(Traffic& traffic, std::uint64_t now) {
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    const auto size = traffic.poll(now, out);

    if (!size)
        return std::nullopt;

    return Bytes(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(*size));
}

void frames_round_trip_and_reject_malformed_bytes() {
    // Tag and epoch, then each entry: kind, owner, revision, time, the block's length and the block, a u32 and a u8,
    // with no codes or widths.
    const auto bytes = global(3, 41, 90'000, 7, 5);
    require(bytes.size() == 2 + 5 + 5);
    const auto decoded = Frame::decode(bytes);
    require(decoded && decoded->epoch == epoch && decoded->entries.size() == 1);
    const auto& entry = decoded->entries[0];
    require(entry.kind == Kind::Global && entry.owner == 3 && entry.revision == 41 && entry.time == 5 &&
            std::ranges::equal(entry.block, std::span(bytes).last(5)) && entry.bytes() == bytes.size() - 2);
    require(environment(3, 2, 1).size() == 2 + 4 + 4);

    // There are no neighborhood publications (kind 1); another kind, another tag, owner 0, no entry and a cut entry
    // are refused.
    for (const std::uint8_t kind : {1, 4}) {
        auto other = bytes;
        other[2] = kind;
        require(!Frame::decode(other));
    }

    auto tag = bytes;
    tag[0] = 0xbb;
    require(!Frame::decode(tag));
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    require(!Frame{.epoch = epoch, .entries = {{.owner = 0}}}.encode(out) && !Frame{.epoch = epoch}.encode(out));
    require(!Frame::decode(std::span(bytes).first(2)) && !Frame::decode(std::span(bytes).first(bytes.size() - 1)));

    // Entries of several owners and kinds in one frame.
    const Bytes score{1, 0, 0, 0, 2}, component{1, 0, 0, 0};
    const auto both = encode({.epoch = epoch,
                              .entries = {{.kind = Kind::Global, .owner = 2, .revision = 1, .block = score},
                                          {.kind = Kind::Environment, .owner = 3, .revision = 4, .block = component}}});
    const auto two = Frame::decode(both);
    require(two && two->entries.size() == 2 && two->entries[1].owner == 3 && two->entries[1].revision == 4);

    // A resident with the package reads nothing from a block that is not the layout's size.
    Traffic traffic;
    traffic.open(run());
    const Bytes cut{1, 2, 3, 4};
    traffic.receive(103, encode({.epoch = epoch, .entries = {{.owner = 3, .revision = 41, .block = cut}}}), 0);
    require(!traffic.global(3, code(1)));
    traffic.receive(103, global(3, 42, 90'000, 7, 5), 0);
    require(traffic.global(3, code(1)) == Traffic::Value{.value = 90'000, .revision = 42, .time = 5});
    require(traffic.global(3, code(3))->value == 7 && !traffic.global(3, code(2)) && !traffic.global(3, environment_code));
    traffic.receive(103, both, 0);
    require(traffic.global(2, code(3))->value == 2 && traffic.component(3, environment_code) == 1u);
}

void frames_are_kept_by_revision() {
    // Every order of the same frames ends with the newest; a newer revision wins even with a smaller value, as a
    // reconciled global value may decrease.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> updates{{1, 4}, {2, 8}, {3, 6}, {3, 6}, {5, 2}, {4, 9}};
    std::mt19937 random(5);

    for (int round = 0; round < 20; ++round) {
        std::shuffle(updates.begin(), updates.end(), random);
        Traffic traffic;
        traffic.open(run());

        for (const auto& [revision, score] : updates)
            traffic.receive(102, global(2, revision, score, 0), 0);

        require(traffic.global(2, code(1)) == Traffic::Value{.value = 2, .revision = 5});
    }
}

void frames_cross_several_hops() {
    std::array<Traffic, 4> line;

    for (auto& traffic : line)
        traffic.open(run());

    const auto send = [&](std::size_t from, const Bytes& bytes, std::uint64_t now) {
        for (const auto to : {from - 1, from + 1}) {
            if (to < line.size())
                line[to].receive(200 + from, bytes, now);
        }
    };

    // Resident 0 hears owner 4's global frame and its environment frame, out of order with older ones.
    line[0].receive(104, global(4, 8, 30, 2), 0);
    line[0].receive(104, global(4, 7, 50, 1), 0);
    line[0].receive(104, environment(4, 3, 6), 0);
    line[0].receive(104, environment(4, 2, 4), 0);

    std::uint64_t now = 0;

    for (int step = 0; step < 12; ++step, now += 1000) {
        for (std::size_t resident = 0; resident < line.size(); ++resident) {
            if (const auto bytes = poll(line[resident], now))
                send(resident, *bytes, now);
        }
    }

    for (const auto& traffic : line) {
        require(traffic.global(4, code(1)) == Traffic::Value{.value = 30, .revision = 8});
        require(traffic.global(4, code(3)) == Traffic::Value{.value = 2, .revision = 8});
        require(traffic.component(4, environment_code) == 6u);
        // Without a class this resident cannot tell a Flag from a GCounter, so it reads no environment value.
        require(!traffic.environment(environment_code));
    }

    // Each resident passed each entry on once: one global and one environment entry, then nothing until a refresh.
    require(line[3]._forwarded == 2 && line[1]._forwarded == 2);
    const auto before = line[1]._forwarded;
    require(!poll(line[1], now));

    // A refresh repeats kept entries in one frame, but only those no neighbour has repeated lately.
    now += Traffic::refresh_ms;
    const auto refreshed = poll(line[1], now);
    require(refreshed && Frame::decode(*refreshed)->entries.size() == 2 && line[1]._forwarded == before + 2);
}

/// A resident without the package keeps and passes frames on as they are, and reads nothing from them.
void residents_without_the_package_relay_opaquely() {
    auto blind = run(0);
    blind.layout.clear();
    Traffic traffic;
    traffic.open(std::move(blind));
    const auto bytes = global(2, 4, 9, 1, 3);
    traffic.receive(102, bytes, 0);
    require(!traffic.global(2, code(1)) && poll(traffic, 0) == bytes);
}

/**
 * A neighbour with an older frame is answered. One with the same frame does not cancel passing news on, as it may not
 * reach everyone this resident reaches, but it postpones this resident's refresh of it.
 */
void older_neighbours_are_answered_and_equal_ones_postpone_refresh() {
    Traffic a, b;
    a.open(run());
    b.open(run());
    a.receive(102, global(2, 4, 9, 0), 0);
    b.receive(102, global(2, 4, 9, 0), 0);
    const auto first = poll(a, 0);
    require(first.has_value());
    b.receive(201, *first, 0);
    require(poll(b, 0) == first && !poll(b, 0));

    // b hears a neighbour with revision 3: it answers with 4.
    b.receive(203, global(2, 3, 1, 0), 10);
    const auto answer = poll(b, 10);
    require(answer && Frame::decode(*answer)->entries[0].revision == 4);

    // A refresh is due 15 s after b last sent or heard the frame; hearing it again postpones it.
    require(!poll(b, 10 + Traffic::refresh_ms - 1));
    b.receive(201, *first, 10 + Traffic::refresh_ms - 1);
    require(!poll(b, 10 + Traffic::refresh_ms + 5000));
    require(poll(b, 10 + 2 * Traffic::refresh_ms + 5000).has_value());
}

void environment_frames_order_by_committed_count() {
    Traffic traffic;
    traffic.open(run());

    // Owners outside the setup are rejected; each history's frame with the larger committed count wins.
    traffic.receive(1, environment(9, 1, 5), 0);
    require(traffic._rejected == 1);
    traffic.receive(1, environment(2, 2, 5), 0);
    traffic.receive(1, environment(2, 1, 3), 0);
    traffic.receive(1, environment(3, 1, 1), 0);
    require(traffic.component(2, environment_code) == 5u && traffic.component(3, environment_code) == 1u);
}

void frames_refused_past_capacity() {
    Traffic traffic;
    auto many = run();

    for (std::uint32_t owner = 6; owner < 6 + Traffic::slots; ++owner)
        many.roster.push_back({.owner = owner, .mac = 1000 + owner, .class_id = player_class});

    traffic.open(std::move(many));

    for (std::uint32_t owner = 2; owner < 2 + Traffic::slots; ++owner)
        traffic.receive(1, global(owner, 1, owner, 0), 0);

    require(traffic._refused == 0);
    traffic.receive(1, global(2 + Traffic::slots, 1, 1, 0), 0);
    require(traffic._refused == 1 && !traffic.global(2 + Traffic::slots, code(1)));
    require(traffic.global(2, code(1))->value == 2);
}

/// Values of one owner that a test sets.
struct Fixed final : Traffic::Values {
    std::uint32_t revision_ = 1;
    std::uint32_t score = 0;

    std::uint32_t revision() const override {
        return revision_;
    }

    std::uint64_t value(const Traffic::Field& field) const override {
        return field.code == code(1) ? score : 0;
    }
};

/**
 * A full root publishing 200 devices' values: the first frames pack as many
 * as fit, from where the last stopped; a change waits `batch_ms` after the last frame of own values and goes with the
 * others that changed meanwhile; the refresh packs every device due.
 */
void own_values_are_packed_and_batched() {
    constexpr std::uint32_t devices = 200;
    auto many = run();
    std::vector<Fixed> values(devices);
    Traffic traffic;

    for (std::uint32_t owner = 6; owner < 2 + devices; ++owner)
        many.roster.push_back({.owner = owner, .mac = 1000 + owner, .class_id = player_class});

    traffic.open(std::move(many));

    for (std::uint32_t i = 0; i < devices; ++i)
        traffic.add({.owner = 2 + i,
                     .values = &values[i],
                     .fields = {{.code = code(1), .index = 0, .place = {.offset = 0, .width = 4}},
                                {.code = code(3), .index = 1, .place = {.offset = 4, .width = 1}}},
                     .own = true});

    const auto entries = [](const std::optional<Bytes>& bytes) {
        return bytes ? Frame::decode(*bytes)->entries.size() : 0;
    };
    const auto first = poll(traffic, 0);
    const auto second = poll(traffic, 0);
    require(entries(first) > 100 && entries(first) + entries(second) == devices && !poll(traffic, 0));
    require(Frame::decode(*second)->entries[0].owner == 2 + entries(first) && traffic._sent == devices);

    values[3].score = 7;
    values[150].score = 9;
    ++values[3].revision_;
    ++values[150].revision_;
    require(!poll(traffic, Traffic::batch_ms - 1));
    const auto changed = poll(traffic, Traffic::batch_ms);
    require(entries(changed) == 2 && Frame::decode(*changed)->entries[1].owner == 152);

    const auto refreshed = poll(traffic, Traffic::refresh_ms);
    require(entries(refreshed) + entries(poll(traffic, Traffic::refresh_ms)) == devices - 2);
}

} // namespace

int main() {
    frames_round_trip_and_reject_malformed_bytes();
    frames_are_kept_by_revision();
    frames_cross_several_hops();
    residents_without_the_package_relay_opaquely();
    older_neighbours_are_answered_and_equal_ones_postpone_refresh();
    environment_frames_order_by_committed_count();
    frames_refused_past_capacity();
    own_values_are_packed_and_batched();
    std::cout << "sizeof(PublicationTraffic) = " << sizeof(Traffic) << " bytes\n";
    std::cout << "Publication traffic tests passed\n";
}
