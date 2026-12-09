#include "support/recording_hardware.hpp"
#include <array>
#include <cassert>
#include <iostream>

namespace tet = bricks::tet;

struct Flash {
    esp_partition_t journal{16 * 4096}, a{32 * 4096}, b{32 * 4096};
    tet::test::Node::Storage storage() { return {&journal, &a, &b}; }
};

int main() {
    assert(tet::valid_device_identifier("A-01_blue"));
    assert(tet::valid_device_identifier(""));
    for (const auto* invalid : {"A B", "1234567890123", "A\n", "é", "a/b"})
        assert(!tet::valid_device_identifier(invalid));
    Flash root_flash, a_flash, b_flash;
    tet::test::Node root(root_flash.storage(), 1, "root", "", 1470, true, [] { return 1; });
    tet::test::Node a(a_flash.storage(), 2, "rg_box", "router", 1470, false, [] { return 2; });
    tet::test::Node b(b_flash.storage(), 3, "rg_box", "router", 1470, false, [] { return 3; });
    a.set_identifier("A");
    b.set_identifier("A");
    tet::Setup setup{.name = "round", .revision = 1, .game = "routing", .entries = {}};
    assert(!root.linkDeviceByIdentifier("A", 0));
    const auto advertise = [&](const auto& source, std::uint64_t now) {
        // Exercise real encoded discovery through Node::receive, including its airtime demultiplexer.
        auto& replicator = const_cast<tet::Replicator&>(source.replicator());
        std::array<std::uint8_t, 1470> buffer{};
        const auto frame = replicator.poll(now, buffer);
        assert(frame && buffer[0] == tet::Replicator::advertise_magic);
        root.receive(99, std::span(buffer).first(frame->bytes), now);
        return std::vector<std::uint8_t>(buffer.begin(), buffer.begin() + frame->bytes);
    };
    const auto v2 = advertise(a, 1000);
    assert(v2[1] == 2);
    assert(root.linkDeviceByIdentifier("A", 1000) == 2);
    assert(root.linkDeviceByIdentifier(setup, "A", {{123, 7}}, 1000) == 2);
    assert(setup.entries.size() == 1 && setup.find(2)->values[0].value == 7);
    bool refused = false;
    try { root.linkDeviceByIdentifier(setup, "A", {}, 1000); } catch (const std::runtime_error&) { refused = true; }
    assert(refused && setup.entries.size() == 1);
    assert(root.linkDeviceByIdentifier("A", 31'000) == 2);
    assert(!root.linkDeviceByIdentifier("A", 31'001));
    refused = false;
    try { root.linkDeviceByIdentifier(setup, "missing", {}, 1000); } catch (const std::runtime_error&) { refused = true; }
    assert(refused && setup.entries.size() == 1);
    advertise(b, 2000);
    refused = false;
    try { root.linkDeviceByIdentifier("A", 2000); } catch (const std::runtime_error&) { refused = true; }
    assert(refused);
    b.set_identifier("B");
    advertise(b, 2100);
    assert(root.linkDeviceByIdentifier("A", 2100) == 2);
    assert(root.linkDeviceByIdentifier("B", 2100) == 3);
    // Truncated/malformed discovery must not overwrite previously accepted aliases.
    root.receive(2, std::span(v2).first(v2.size() - 1), 3000);
    assert(root.linkDeviceByIdentifier("A", 31'001) == std::nullopt);
    a.set_identifier("");
    const auto v1 = advertise(a, 3100);
    assert(v1[1] == 1 && !root.linkDeviceByIdentifier("A", 3100));
    assert(root.replicator()._peers.at(2).identifier.empty());
    root.set_identifier("Base");
    assert(root.linkDeviceByIdentifier("Base", 4000) == 1);
    b.set_identifier("Base");
    advertise(b, 4100);
    refused = false;
    try { root.linkDeviceByIdentifier("Base", 4100); } catch (const std::runtime_error&) { refused = true; }
    assert(refused); // Local device also participates in ambiguity detection.
    std::cout << "device identifier discovery/linking tests passed\n";
}
