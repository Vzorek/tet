#include "bricks/tet/bayou/replica.hpp"
#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/bayou/owner_link.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <vector>

namespace {
using namespace bricks::tet::bayou;

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
    std::abort();
}

constexpr Epoch<2> alpha_epoch{.epoch = 42, .members = {11, 0x11223344}, .authority = 0};
constexpr Epoch<2> beta_epoch{.epoch = 42, .members = {11, 0x55667788}, .authority = 0};
constexpr std::uint32_t alpha_class = 0xaabbccdd;
constexpr std::uint32_t beta_class = 0x12345678;
constexpr DeltaTiming timing{.minimum_ms = 3, .heartbeat_ms = 20, .jitter_ms = 0};
constexpr CommitPolicy immediate{.select = CommitPolicy::timeout_only, .timeout = 0};
using Payload = WordPayload<1>;
using Store = Replica<unsigned, Payload, 2, 8>;
using Link = OwnerLink<1>;
using Envelope = LinkEnvelope<>;
using Scratch = std::array<std::uint8_t, link_datagram_bytes>;

constexpr Application<unsigned, Payload> app{
    .initial = 0,
    .check = nullptr,
    .apply = [](unsigned& state, const Payload& payload, const ExecutionContext&) { state += payload[0]; },
    .reconcile = nullptr,
};

static_assert(link_datagram_bytes == max_datagram_bytes);
static_assert(OwnerLink<25>::max_packet_bytes <= link_datagram_bytes);
// With the link envelope, two members' operations of 277 words (and their word count) fit the datagram; 278 would not.
static_assert(Envelope::header_bytes + PacketCodec<2, 277>::max_packet_bytes <= link_datagram_bytes);
static_assert(Envelope::header_bytes + PacketCodec<2, 278>::max_operation_bytes > link_datagram_bytes);

std::span<const std::uint8_t> frame(Scratch& scratch, const Store::OperationType& operation, LinkAddress address,
                                    std::uint32_t epoch = alpha_epoch.epoch) {
    const auto size = PacketCodec<2, 1>(epoch).encode(operation, Envelope::payload_buffer(scratch));
    require(size.has_value(), "inner operation encoded");
    const auto bytes = std::span(scratch).first(Envelope::header_bytes + *size);
    require(Envelope::write_header(address, bytes), "owner and class encoded");
    return bytes;
}

void reject_mismatched_address_before_replay() {
    Store root(alpha_epoch, 0, app);
    Store player(alpha_epoch, 1, app);
    Link link(alpha_epoch, 0, alpha_class, timing);
    require(!link.observe(beta_epoch.members[1]), "another owner cannot register as a peer");
    require(player.submit({4}, 0) == Result::Applied && player.submit({5}, 1) == Result::Applied,
            "two owner operations ready");
    Scratch scratch{};
    const auto owner = alpha_epoch.members[1];
    const auto& second = *player.operation({.origin = 1, .sequence = 2});
    const auto valid = frame(scratch, second, {.owner = owner, .class_id = alpha_class});
    require(scratch[1] == 0x44 && scratch[4] == 0x11 && scratch[5] == 0xdd && scratch[8] == 0xaa,
            "numeric owner and class use a fixed little-endian wire representation");
    for (std::size_t length = 0; length < valid.size(); ++length)
        require(!link.receive(root, owner, 99, valid.first(length)), "truncated frame rejected");

    require(!link.receive(root, beta_epoch.members[1], 99, valid), "wrong physical sender rejected");
    require(!link.receive(root, owner, 99,
                          frame(scratch, second, {.owner = beta_epoch.members[1], .class_id = alpha_class})),
            "another owner's operation rejected");
    require(!link.receive(root, owner, 99, frame(scratch, second, {.owner = owner, .class_id = beta_class})),
            "another class with the same operation encoding rejected");
    require(!link.receive(root, owner, 99, frame(scratch, second, {.owner = owner, .class_id = alpha_class}, 43)),
            "unrelated epoch rejected");
    frame(scratch, second, link.address());
    scratch[0] = 0;
    require(!link.receive(root, owner, 99, valid), "unknown envelope tag rejected");
    std::array<std::uint8_t, link_datagram_bytes + 1> oversized{};
    require(!Envelope::write_header(link.address(), oversized) && !Envelope::decode(oversized),
            "datagrams beyond the wire budget are refused");
    require(root.retained_operations() == 0 && !link.poll(root, 0, scratch),
            "rejected datagrams make no progress and schedule no acknowledgment");
    const auto second_wire = frame(scratch, second, link.address());
    require(link.receive(root, owner, 1, second_wire) && link.receive(root, owner, 1, second_wire),
            "out-of-order record and its duplicate accepted");
    require(root.retained_operations() == 1 && root.progress().received[1] == 0 && root.view() == 0,
            "duplicate uses one record slot and a missing predecessor delays application");
    require(
        link.receive(root, owner, 2, frame(scratch, *player.operation({.origin = 1, .sequence = 1}), link.address())),
        "predecessor fills the gap");
    require(root.progress().received[1] == 2 && root.view() == 9, "causal prefix replays exactly once");
}

void share_airtime_across_independent_links() {
    Store root_alpha(alpha_epoch, 0, app, {}, immediate);
    Store root_beta(beta_epoch, 0, app, {}, immediate);
    Store alpha(alpha_epoch, 1, app);
    Store beta(beta_epoch, 1, app);
    std::array roots{&root_alpha, &root_beta};
    std::array owners{&alpha, &beta};
    std::array root_links{Link(alpha_epoch, 0, alpha_class, timing), Link(beta_epoch, 0, beta_class, timing)};
    std::array owner_links{Link(alpha_epoch, 1, alpha_class, timing), Link(beta_epoch, 1, beta_class, timing)};
    LinkAirtime<2> airtime(timing.minimum_ms);
    require(root_alpha.submit({10}, 0) == Result::Applied && root_beta.submit({20}, 0) == Result::Applied &&
                alpha.submit({1}, 0) == Result::Applied && beta.submit({2}, 0) == Result::Applied,
            "separate links submit at both origins");
    for (std::size_t i = 0; i < roots.size(); ++i) {
        require(root_links[i].observe(root_links[i].peer()) && owner_links[i].observe(owner_links[i].peer()),
                "each link discovers its configured peer");
    }

    Scratch scratch{};
    std::array<unsigned, 2> root_sends{};
    std::optional<std::uint32_t> last_send;
    for (std::uint32_t now = 0; now < 150; ++now) {
        for (std::size_t i = 0; i < roots.size(); ++i) {
            roots[i]->commit(now);
            if (const auto packet = owner_links[i].poll(*owners[i], now, scratch)) {
                require(packet->peer == alpha_epoch.members[0], "owner sends to the root identity");
                root_links[i].receive(*roots[i], owner_links[i].address().owner, now,
                                      std::span(scratch).first(packet->bytes));
            }
        }

        const auto packet = airtime.poll(now, scratch, [&](std::size_t index, std::uint32_t time, auto output) {
            return root_links[index].poll(*roots[index], time, output);
        });
        if (!packet)
            continue;

        require(!last_send || now - *last_send >= timing.minimum_ms, "both root links share one send interval");
        last_send = now;
        require(packet->bytes <= Link::max_packet_bytes, "addressed packets stay within their compiled bound");
        const auto bytes = std::span(scratch).first(packet->bytes);
        const auto envelope = Envelope::decode(bytes);
        require(envelope.has_value(), "root datagram carries a valid envelope");
        const std::size_t index = packet->peer == alpha_epoch.members[1] ? 0 : 1;
        require(packet->peer == root_links[index].peer() && envelope->address == owner_links[index].address(),
                "root destination and frame address agree");
        ++root_sends[index];
        if (now == 3)
            require(index == 1, "round robin schedules the second ready owner next");

        if (root_sends[index] % 4 == 1)
            continue;

        owner_links[index].receive(*owners[index], alpha_epoch.members[0], now, bytes);
    }

    require(root_sends[0] > 4 && root_sends[1] > 4, "each owner receives retries under shared pacing");
    require(root_alpha.committed_view() == 11 && alpha.committed_view() == 11 && root_beta.committed_view() == 22 &&
                beta.committed_view() == 22,
            "each committed history converges with its own owner after packet loss");
}

void reject_unusable_poll_inputs() {
    Store root(alpha_epoch, 0, app);
    Link link(alpha_epoch, 0, alpha_class, timing);
    Scratch scratch{};
    require(link.observe(link.peer()), "observe the configured owner");
    require(!link.poll(root, 1, std::span(scratch).first(Link::max_packet_bytes - 1)),
            "short buffers cannot start a send cycle unable to carry every record");
    require(link.poll(root, 1, scratch).has_value(), "short buffer did not consume the send slot");

    unsigned calls = 0;
    const auto callback = [&](std::size_t, std::uint32_t, std::span<std::uint8_t>) -> std::optional<LinkDatagram> {
        ++calls;
        return LinkDatagram{.peer = link.peer(), .bytes = 1};
    };
    LinkAirtime<1> disabled(0);
    require(!disabled.poll(1, scratch, callback) && calls == 0, "zero interval disables polling");
    LinkAirtime<1> paced(3);
    require(paced.poll(std::numeric_limits<std::uint32_t>::max() - 1, scratch, callback).has_value(),
            "maximum-range session time can send");
    require(!paced.poll(2, scratch, callback) && calls == 1, "clock reset does not bypass pacing by unsigned wrap");
}
} // namespace

/**
 * A full-root event's payload, 23 words, travels as its word count and its words up to the last that is not zero: it
 * round-trips whole or short, and a frame whose last carried word is zero, or that carries more words than the payload
 * holds, is refused.
 */
void payloads_travel_trimmed() {
    using Codec = PacketCodec<2, device_limits::payload_words>;
    using Record = Codec::Record;
    const Codec codec(alpha_epoch.epoch);
    Scratch scratch{};

    const auto round_trip = [&](const Record& record) {
        const auto size = codec.encode(record, scratch);
        require(size.has_value(), "the operation encodes");
        const auto decoded = codec.decode(std::span(scratch).first(*size));
        require(decoded && std::get<Record>(*decoded).payload == record.payload, "and decodes to the same payload");
        return *size;
    };

    Record record{};
    record.id = {.origin = 1, .sequence = 1};
    record.timestamp = 10;
    record.payload[0] = 5;
    const auto small = round_trip(record);

    for (std::size_t i = 0; i < device_limits::payload_words; ++i)
        record.payload[i] = 0xffffffffu - static_cast<std::uint32_t>(i);

    const auto full = round_trip(record);
    require(full == small + 5 * device_limits::payload_words - 1, "every further word costs its own bytes");

    // A last carried word of zero, or a word count past the payload, is no operation.
    record.payload = {};
    record.payload[0] = 5;
    record.payload[1] = 0x55;
    const auto size = *codec.encode(record, scratch);
    std::vector<std::uint8_t> bytes(scratch.begin(), scratch.begin() + size);
    const std::array<std::uint8_t, 3> carried{2, 5, 0x55};
    const auto at = std::search(bytes.begin(), bytes.end(), carried.begin(), carried.end()) - bytes.begin();
    require(at < static_cast<std::ptrdiff_t>(size), "the count, then the carried words");
    require(codec.decode(bytes).has_value(), "as encoded it decodes");
    bytes[at + 2] = 0;
    require(!codec.decode(bytes), "a trailing zero word is refused");
    bytes[at + 2] = 0x55;
    bytes[at] = device_limits::payload_words + 1;
    require(!codec.decode(bytes), "more words than the payload holds are refused");
    std::cout << "payload " << device_limits::payload_words << " words: " << small << " B with one word, " << full
              << " B whole\n";
}

int main() {
    payloads_travel_trimmed();
    reject_mismatched_address_before_replay();
    share_airtime_across_independent_links();
    reject_unusable_poll_inputs();
}
