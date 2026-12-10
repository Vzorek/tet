// The relay ring, the relay traffic class, and how HistoryRouter routes carried frames and shares
// its budget with them. Network behaviour through Node is in node_relay_schwi_tests.
#include "bricks/tet/bayou/relay.hpp"

#include <iostream>
#include <source_location>
#include <stdexcept>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using Carried = bayou::HistoryRouter::Carried;
using Bytes = std::vector<std::uint8_t>;

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": relay check failed\n";
        std::abort();
    }
}

/// A history datagram addressed to `owner`/`class_id` whose inner record starts with `kind` (0xb0 progress, 0xb1
/// operation), padded to `size` bytes with `fill`.
Bytes datagram(std::uint32_t owner, std::uint32_t class_id, std::uint8_t kind, std::uint8_t fill,
               std::size_t size = 40) {
    Bytes out(size, fill);
    out[9] = kind;
    require(bayou::LinkEnvelope<>::write_header({.owner = owner, .class_id = class_id}, out));
    return out;
}

Bytes carried(Carried direction, const Bytes& inner) {
    Bytes out{static_cast<std::uint8_t>(direction)};
    out.insert(out.end(), inner.begin(), inner.end());
    return out;
}

std::vector<std::uint8_t> fills(const bayou::RelayRing<256>& ring) {
    std::vector<std::uint8_t> out;
    ring.each([&](const auto& entry) { out.push_back(ring.datagram(entry).back()); });
    return out;
}

/// Capacity counts headers and datagrams; the oldest entry goes first; identical datagrams are stored once.
void ring_keeps_newest_within_its_bytes() {
    bayou::RelayRing<256> ring;
    using Push = bayou::RelayRing<256>::Push;
    const auto oldest_first = [](const auto&) { return 0; };

    // 20 header + 40 datagram = 60 bytes: four fit in 256, a fifth drops the oldest.
    for (std::uint8_t fill = 1; fill <= 4; ++fill)
        require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, fill), fill, oldest_first) == Push::Stored);

    require(ring.size() == 4 && ring.used_bytes() == 240 && ring._evicted == 0);
    require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, 5), 5, oldest_first) == Push::Stored);
    require(ring.size() == 4 && ring._evicted == 1 && (fills(ring) == std::vector<std::uint8_t>{2, 3, 4, 5}));

    // A larger entry drops as many of the oldest as it needs.
    require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, 6, 100), 6, oldest_first) == Push::Stored);
    require(ring.used_bytes() <= 256 && (fills(ring) == std::vector<std::uint8_t>{4, 5, 6}));

    // The same datagram the same way is a duplicate; the other way, or for another owner slot, it is not.
    require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, 5), 9, oldest_first) == Push::Duplicate);
    require(ring.size() == 3);
    require(ring.push(Carried::Down, 3, datagram(3, 1, 0xb1, 5), 9, oldest_first) == Push::Stored);
    require(ring.push(Carried::Up, 3, Bytes(241, 0xb4), 9, oldest_first) == Push::TooLarge);
    require(ring.push(Carried::Up, 3, {}, 9, oldest_first) == Push::TooLarge);

    require((fills(ring) == std::vector<std::uint8_t>{5, 6, 5}));

    // Of entries worth less than others, not the oldest, the first one goes.
    const auto fill_6_last = [&](const auto& entry) { return ring.datagram(entry).back() == 6 ? 0 : 1; };
    require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, 7), 9, fill_6_last) == Push::Stored);
    require((fills(ring) == std::vector<std::uint8_t>{5, 5, 7}));

    // Removal keeps the order of the rest; what an update sets is kept.
    require(ring.erase_if([](const auto& entry) { return entry.direction == Carried::Down; }) == 1);
    const auto oldest = [&] {
        std::optional<bayou::RelayRing<256>::Entry> out;
        ring.each([&](const auto& entry) { out = out ? out : entry; });
        return *out;
    };
    auto entry = oldest();
    entry.sends = 127;
    entry.delayed = true;
    entry.due = 70'000;
    ring.update(entry);
    require(oldest().sends == 127 && oldest().delayed && oldest().due == 70'000 && oldest().bytes == 40);
    ring.remove(oldest());
    require((fills(ring) == std::vector<std::uint8_t>{7}));
}

/// A relay stores an owner's datagrams while the root is out of its reach and sends them on once it hears the root,
/// each twice; it stores the root's answers only for owners it carried for and that are out of reach.
void relay_stores_until_the_destination_is_in_reach() {
    constexpr std::uint64_t root = 1, owner_mac = 7, other_mac = 8;
    bayou::Relay relay;
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    relay.open(root, 1);

    // Nothing heard of the root yet: the owner's operations are stored, an identical repeat once.
    const auto first = datagram(3, 1, 0xb1, 1), second = datagram(3, 1, 0xb1, 2);
    require(!relay.receive(owner_mac, first, 0) && !relay.receive(owner_mac, first, 10));
    require(!relay.receive(owner_mac, second, 20));
    require(relay.stored() == 2 && relay._stored_up == 2);
    require(!relay.poll(100, out));

    // A newer acknowledgment from the same resident replaces the older one.
    relay.receive(owner_mac, datagram(3, 1, 0xb0, 1), 30);
    relay.receive(owner_mac, datagram(3, 1, 0xb0, 2), 40);
    require(relay.stored() == 3);

    // In the root's reach: each is carried up, oldest first, twice, then dropped.
    relay.heard(root, 1000);
    std::vector<std::uint8_t> sent;

    for (std::uint64_t now = 1000; now <= 6000; now += 1000) {
        if (const auto bytes = relay.poll(now, out)) {
            require(out[0] == static_cast<std::uint8_t>(Carried::Up) && *bytes == 41);
            sent.push_back(out[*bytes - 1]);
        }
    }

    require((sent == std::vector<std::uint8_t>{1, 2, 2, 1, 2, 2}) && relay.stored() == 0);

    // While the root is in reach, an owner's datagram is not stored: Flood forwards it as it is.
    relay.receive(owner_mac, datagram(3, 1, 0xb1, 3), 1500);
    require(relay.stored() == 0);

    // The root's datagram for owner 3, out of reach, is kept; for owner 4, never carried for, it is not.
    relay.receive(other_mac, datagram(4, 1, 0xb1, 1), 1500);
    relay.receive(root, datagram(3, 1, 0xb0, 7), 7000);
    relay.receive(root, datagram(4, 1, 0xb0, 7), 7000);
    require(relay.stored() == 1 && relay._stored_down == 1);
    require(!relay.poll(7100, out));
    relay.heard(owner_mac, 7200);
    require(relay.poll(7300, out) == 41 && out[0] == static_cast<std::uint8_t>(Carried::Down) && out[10] == 0xb0);

    // Stored datagrams expire.
    relay.receive(owner_mac, datagram(3, 1, 0xb1, 9), 20'000);
    require(relay.stored() == 2);
    relay.poll(20'000 + 600'001, out);
    require(relay.stored() == 0 && relay._expired == 2);

    // A full ring drops its oldest entries and stays within its bytes.
    for (std::uint8_t i = 0; i < 200; ++i)
        relay.receive(owner_mac, datagram(3, 1, 0xb1, i, 120), 700'000 + i);

    require(relay.used_bytes() <= bayou::Relay::ring_bytes && relay.evicted() > 0);
    require(relay.stored() == bayou::Relay::ring_bytes / (20 + 120));
    std::cout << "relay ring: " << relay.stored() << " datagrams of 120 bytes in " << bayou::Relay::ring_bytes
              << " bytes; sizeof(Relay) " << sizeof(bayou::Relay) << '\n';
}

/// Stands in for an owner history in router tests.
class FakeHistory final : public bayou::OwnerSession {
  public:
    std::vector<std::uint32_t> senders;
    unsigned pending = 0;
    bool streaming = false;

    bayou::Result submit(const bayou::SessionGame::Payload&, bayou::TimePoint, std::uint32_t) override {
        return bayou::Result::Invalid;
    }

    bool input(const std::string&, bayou::TimePoint, bayou::DeviceTime) override {
        return false;
    }

    std::optional<bayou::Result> fire(bayou::TimePoint, std::uint32_t) override {
        return std::nullopt;
    }

    void maintain(bayou::TimePoint) override {}

    bool receive(std::uint32_t sender, bayou::TimePoint, std::span<const std::uint8_t>) override {
        senders.push_back(sender);
        return true;
    }

    std::optional<bayou::LinkDatagram> poll(bayou::TimePoint, std::span<std::uint8_t> output) override {
        if (!pending)
            return std::nullopt;

        --pending;
        output[0] = 0xb4;
        return bayou::LinkDatagram{.peer = 0, .bytes = 1};
    }

    void stream(bool on) override {
        streaming = on;
    }

    std::optional<std::string> render(bool, bayou::DeviceTime, const std::optional<bricks::tet::Guest>&,
                                      bricks::tet::RenderReason) override {
        return std::nullopt;
    }

    bayou::WriteResult checkpoint() override {
        return bayou::WriteResult::Accepted;
    }

    const bayou::SessionReplica& replica() const override {
        throw std::logic_error("not used");
    }

    bayou::TimePoint recovered_time() const override {
        return 0;
    }
};

/// Always has a frame of one tag.
class Busy final : public bricks::tet::TrafficClass {
  public:
    bool receive(std::uint64_t, std::span<const std::uint8_t>, std::uint64_t) override {
        return false;
    }

    std::optional<std::size_t> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        output[0] = 0xb9;
        return 1;
    }
};

/// An ack frame drops the stored uplink frames whose events the root holds by it, and no other; nothing
/// else does, not its sends nor another resident's, which only put its next send off. Frames of other runs are ignored.
void uplink_frames_are_kept_until_acknowledged() {
    constexpr std::uint64_t root = 1, owner_mac = 7, carrier_mac = 8;
    bayou::Relay relay;
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    relay.open(root, 1);
    relay.join({.owner = 3, .mac = owner_mac});

    // Run 1, owner 7, events 1 and 2 of one byte each; then event 3.
    const std::vector<std::uint8_t> two{0xc1, 1, 7, 0, 0, 0, 0, 0, 1, 2, 1, 9, 1, 9};
    const std::vector<std::uint8_t> third{0xc1, 1, 7, 0, 0, 0, 0, 0, 3, 1, 1, 9};
    relay.receive(owner_mac, two, 0);
    relay.receive(owner_mac, third, 10);
    require(relay.stored() == 2);

    const auto ack = [](std::uint32_t sequence, std::uint32_t run = 1) {
        bricks::tet::AckFrame frame{.run = run};
        require(frame.add({.owner = owner_mac, .sequence = sequence}));
        std::vector<std::uint8_t> bytes(64);
        bytes.resize(*frame.write(bytes));
        return bytes;
    };

    // From any sender, as the owner takes it; one that covers a frame in part keeps it.
    relay.receive(carrier_mac, ack(1), 20);
    require(relay.stored() == 2 && relay._acknowledged == 0);
    relay.receive(carrier_mac, ack(2), 30);
    require(relay.stored() == 1 && relay._acknowledged == 1);
    relay.receive(carrier_mac, ack(3), 40);
    require(relay.stored() == 0 && relay._acknowledged == 2);

    // Another resident's sends, heard out of the root's reach, do not drop a stored frame.
    relay.receive(owner_mac, two, 50);

    for (std::uint64_t now = 60; now < 70; ++now)
        relay.receive(carrier_mac, two, now);

    require(relay.stored() == 1 && relay._delayed == 1);

    // Its own sends are 4 s apart, each put off once at most, until 2 s after another's copy.
    std::vector<std::uint64_t> sent;

    for (std::uint64_t now = 10'000; now <= 30'000; now += 1000) {
        relay.heard(root, now);

        if (relay.poll(now, out))
            sent.push_back(now / 1000);

        if (now == 13'000 || now == 14'000)
            relay.receive(carrier_mac, two, now);
    }

    require((sent == std::vector<std::uint64_t>{10, 15, 19, 23, 27}) && relay.stored() == 1);

    // Another run's acks and frames are not this one's.
    relay.receive(carrier_mac, ack(9, 2), 111'000);
    require(relay.stored() == 1);
    auto other = third;
    other[1] = 2;
    relay.receive(owner_mac, other, 120'000);
    require(relay.stored() == 1);

    // Nor does an owner's later frame show that the root holds an earlier one: an owner may stream ahead of acks.
    relay.receive(owner_mac, third, 121'000);
    require(relay.stored() == 2);
}

/// Owners heard where the root is in reach take nothing from one left behind, and a full ring and full client slots
/// keep the owner left behind over those still near.
void owners_left_behind_come_first() {
    constexpr std::uint64_t root = 1;
    bayou::Relay relay;
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    relay.open(root, 1);

    for (std::uint8_t i = 0; i < 60; ++i)
        relay.join({.owner = 3u + i, .mac = 7u + i});

    const auto uplink = [](std::uint8_t mac, std::uint8_t first, std::uint8_t bytes) {
        std::vector<std::uint8_t> frame{0xc1, 1, mac, 0, 0, 0, 0, 0, first, 10};

        for (int i = 0; i < 10; ++i) {
            frame.push_back(bytes);
            frame.insert(frame.end(), bytes, 9);
        }

        return frame;
    };
    const auto stored_of_first = [&](std::uint64_t now) {
        relay.heard(root, now);
        bool out_of_it = false;

        for (; const auto bytes = relay.poll(now, out);)
            out_of_it = out_of_it || out[2] == 7;

        return out_of_it;
    };

    // One full frame of the first owner, sent in vain, then many of fifty others.
    relay.receive(7, uplink(7, 1, 120), 0);
    relay.heard(root, 1000);
    require(relay.poll(1000, out).has_value());

    for (std::uint64_t round = 0; round < 3; ++round) {
        for (std::uint8_t i = 1; i <= 50; ++i)
            relay.receive(7u + i, uplink(7 + i, static_cast<std::uint8_t>(1 + 10 * round), 30), 10'000 + 1000 * round + i);
    }

    require(relay.evicted() > 0 && stored_of_first(20'000));

    // With the root in reach fifty more are heard; its ack for the first is still kept.
    for (std::uint8_t i = 1; i <= 50; ++i)
        relay.receive(7u + i, uplink(7 + i, 100, 30), 20'001 + i);

    bricks::tet::AckFrame acks{.run = 1};
    require(acks.add({.owner = 7, .sequence = 10}));
    std::vector<std::uint8_t> bytes(64);
    bytes.resize(*acks.write(bytes));
    relay.receive(root, bytes, 21'000);
    require(relay._stored_down == 1);

    // Others' sends of it say nothing while its owner is out of reach here; in reach, two are enough, as the root sends
    // it again if it was lost.
    const auto stored = relay.stored();
    relay.receive(9, bytes, 21'010);
    relay.receive(9, bytes, 21'020);
    require(relay.stored() == stored);
    relay.heard(7, 21'050);
    relay.receive(9, bytes, 21'100);
    require(relay.stored() == stored);
    relay.receive(9, bytes, 21'200);
    require(relay.stored() == stored - 1);
}

/// The root takes a carried-up datagram as if from its owner, a resident a carried-down one as if from the root; a
/// history and the traffic classes take turns, and a history streams while its peer is out of reach.
void router_routes_carried_frames_and_alternates() {
    const auto now = [] { return bayou::TimePoint{5}; };
    const auto history = datagram(3, 2, 0xb1, 1);

    bayou::HistoryRouter root(1, true);
    root.open(1, true);
    auto& at_root = static_cast<FakeHistory&>(
        root.add({.mac = 7, .id = 3, .class_id = 2, .history = std::make_unique<FakeHistory>()}));
    require(root.receive(99, carried(Carried::Up, history), 0, now) &&
            at_root.senders == std::vector<std::uint32_t>{3});
    require(root.receive(99, history, 0, now) && at_root.senders.size() == 1);
    require(!root.receive(99, carried(Carried::Down, history), 0, now));
    require(!root.receive(99, carried(Carried::Up, datagram(4, 2, 0xb1, 1)), 0, now));
    require(root.receive(7, history, 0, now) && at_root.senders.size() == 2);

    bayou::HistoryRouter resident(7, false);
    std::vector<std::uint8_t> sent;
    resident.send = [&](const auto& bytes) { sent.push_back(bytes.at(0)); };
    resident.open(1, true);
    auto& own = static_cast<FakeHistory&>(
        resident.add({.mac = 7, .id = 3, .class_id = 2, .history = std::make_unique<FakeHistory>()}));
    require(resident.receive(99, carried(Carried::Down, history), 0, now) &&
            own.senders == std::vector<std::uint32_t>{1});
    require(!resident.receive(99, carried(Carried::Up, history), 0, now));

    Busy busy;
    resident.attach(busy);
    own.pending = 3;

    for (std::uint64_t local_ms = 0; local_ms < 8000; local_ms += 1000)
        resident.poll(local_ms, now);

    require((sent == std::vector<std::uint8_t>{0xb4, 0xb9, 0xb4, 0xb9, 0xb4, 0xb9, 0xb9, 0xb9}));
    require(own.streaming);
    resident.heard(1, 8000);
    own.pending = 1;
    resident.poll(8000, now);
    require(!own.streaming);
    resident.poll(13'500, now);
    resident.poll(14'500, now);
    require(own.streaming);
}

} // namespace

int main() {
    ring_keeps_newest_within_its_bytes();
    relay_stores_until_the_destination_is_in_reach();
    uplink_frames_are_kept_until_acknowledged();
    owners_left_behind_come_first();
    router_routes_carried_frames_and_alternates();
    std::cout << "relay ring, relay and carried routing passed\n";
}
