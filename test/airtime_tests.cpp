// Airtime: one token bucket for every frame a resident sends, asked in fixed priority, with a guaranteed share for the
// object transfer.
#include "bricks/tet/airtime.hpp"
#include "bricks/tet/codec.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <source_location>
#include <span>
#include <vector>

namespace {

using bricks::tet::Airtime;
using Priority = Airtime::Priority;

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ":" << where.line() << ": " << message << "\n";
    std::exit(1);
}

/// Sends a one-byte frame tagged `tag` whenever it has one left; `remaining` 0 means it never runs out.
class Queue final : public Airtime::Source {
  public:
    Queue(std::uint8_t tag, std::size_t remaining = 0, bool nearby = true)
        : m_tag(tag), m_remaining(remaining), m_endless(remaining == 0), m_nearby(nearby) {}

    std::optional<Airtime::Frame> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        if (!m_endless && m_remaining == 0)
            return std::nullopt;

        if (!m_endless)
            --m_remaining;

        output[0] = m_tag;
        return Airtime::Frame{.bytes = 1, .nearby = m_nearby};
    }

    void add(std::size_t frames) {
        m_remaining += frames;
    }

    std::size_t left() const {
        return m_remaining;
    }

  private:
    std::uint8_t m_tag;
    std::size_t m_remaining;
    bool m_endless;
    bool m_nearby;
};

/// One frame each period, like a Trickle-limited session source.
class Beacon final : public Airtime::Source {
  public:
    Beacon(std::uint8_t tag, std::uint64_t period_ms) : m_tag(tag), m_period_ms(period_ms) {}

    std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        if (local_ms < m_next_ms)
            return std::nullopt;

        m_next_ms = local_ms + m_period_ms;
        output[0] = m_tag;
        return Airtime::Frame{.bytes = 1};
    }

  private:
    std::uint8_t m_tag;
    std::uint64_t m_period_ms;
    std::uint64_t m_next_ms = 0;
};

/// Frames of `bytes` each, without end.
class Wide final : public Airtime::Source {
  public:
    explicit Wide(std::size_t bytes) : m_bytes(bytes) {}

    std::optional<Airtime::Frame> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        std::fill_n(output.begin(), m_bytes, std::uint8_t{'w'});
        return Airtime::Frame{.bytes = m_bytes};
    }

  private:
    std::size_t m_bytes;
};

struct Resident {
    Airtime airtime;
    std::vector<std::uint8_t> sent;
    std::vector<bool> flooded;
    std::vector<std::uint8_t> ttls; ///< The TTL of each frame flooded or sent toward the root.
    std::vector<bricks::disnet::mesh::SendOptions> options;
    bool writable = true;
    std::optional<std::uint8_t> most_urgent_writable; ///< Set: only frames at least this urgent are writable.

    explicit Resident(bricks::tet::AirtimeConfig config = {})
        : airtime(bricks::tet::bayou::link_datagram_bytes, config) {
        airtime.send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            sent.push_back(payload[0]);
            flooded.push_back(options.kind != bricks::disnet::mesh::Kind::Neighborhood);
            this->options.push_back(options);

            if (options.kind != bricks::disnet::mesh::Kind::Neighborhood)
                ttls.push_back(options.ttl);

            return bricks::disnet::mesh::SendResult::Queued;
        };
        airtime.writable = [this](std::uint8_t priority) {
            return writable || (most_urgent_writable && priority <= *most_urgent_writable);
        };
    }

    /// Polls every 20 ms, as the firmware loop does, from `from_ms` up to `to_ms`.
    void run(std::uint64_t from_ms, std::uint64_t to_ms) {
        for (auto now = from_ms; now <= to_ms; now += 20)
            airtime.poll(now);
    }
};

void burst_then_rate() {
    Resident resident;
    Queue endless('s');
    resident.airtime.attach(endless, Priority::Session);

    resident.airtime.poll(0);
    require(resident.sent.size() == 4, "a full bucket sends a burst of four at once");

    resident.run(20, 60'000);
    const auto sent = resident.sent.size();
    require(sent >= 4 + 239 && sent <= 4 + 240, "then four frames a second");
    require(resident.airtime.sent(endless) == sent && resident.airtime.total() == sent,
            "frames are counted per source");
}

void priority_and_routing() {
    Resident resident;
    Queue transfer('t', 10);
    Queue session('s', 2);
    Queue command('c', 1, false);
    // Attached out of order on purpose: priority decides, not the order of attachment.
    resident.airtime.attach(transfer, Priority::Transfer);
    resident.airtime.attach(session, Priority::Session);
    resident.airtime.attach(command, Priority::Command);

    resident.airtime.poll(0);
    require(resident.sent == std::vector<std::uint8_t>{'c', 's', 's', 't'}, "sources are asked in priority order");
    require(resident.flooded == std::vector<bool>{true, false, false, false},
            "each frame goes the way its source says");
    require(resident.ttls == std::vector<std::uint8_t>{bricks::tet::fixed_flood_ttl},
            "without a partial-root session adapting it, Flood gets the fixed TTL");
}

/// The Flood TTL starts at 10 once adapting, rises by 2 after 3 misses since it last changed up to 16, drops by 1
/// after 60 s without a change down to 2, and goes back to the fixed TTL when adapting stops.
void flood_ttl_adapts() {
    using bricks::tet::FloodTtl;
    FloodTtl flood;
    require(flood.ttl() == bricks::tet::fixed_flood_ttl, "fixed until a partial-root session adapts it");
    flood.missed(0);
    flood.missed(0);
    flood.missed(0);
    require(flood.ttl() == bricks::tet::fixed_flood_ttl && flood._raised == 0, "misses count only while adapting");

    flood.adapt(true);
    require(flood.ttl() == 10, "adapting starts at 10");
    flood.poll(1000);
    flood.missed(2000);
    flood.missed(3000);
    require(flood.ttl() == 10, "two misses are not enough");
    flood.missed(4000);
    require(flood.ttl() == 12 && flood._raised == 1, "the third raises it by 2");

    for (int i = 0; i < 9; ++i)
        flood.missed(5000);

    require(flood.ttl() == 16, "up to 16 and no further");
    flood.poll(5000 + 59'999);
    require(flood.ttl() == 16, "held for less than 60 s");
    flood.poll(5000 + 60'000);
    require(flood.ttl() == 15 && flood._lowered == 1, "60 s without a change drops it by 1");
    flood.missed(70'000);
    flood.missed(70'000);
    flood.poll(65'000 + 60'000);
    require(flood.ttl() == 14, "misses below the count do not stop the drop, and the count restarts after it");

    for (std::uint64_t now = 125'000; now <= 125'000 + 20 * 60'000; now += 1000)
        flood.poll(now);

    require(flood.ttl() == 2, "down to 2 and no further");
    flood.adapt(false);
    require(flood.ttl() == bricks::tet::fixed_flood_ttl, "back to the fixed TTL when adapting stops");

    Resident resident;
    Queue request('r', 1, false);
    resident.airtime.attach(request, Priority::Requests);
    resident.airtime.flood().adapt(true);
    resident.airtime.poll(0);
    require(resident.ttls == std::vector<std::uint8_t>{10}, "Airtime sends with the adapting TTL");
}

/// Misses in a busy channel are congestion's: they do not raise the TTL. The same misses in a quiet one do.
void congestion_does_not_raise_ttl() {
    using bricks::tet::FloodTtl;
    FloodTtl flood;
    flood.adapt(true);

    // A crowd: a 200-byte message heard every 10 ms takes about a fifth of the air.
    std::uint64_t now = 0;
    for (; now < 60'000; now += 10) {
        flood.heard(now, 200);

        if (now >= 5000 && now % 1000 == 0)
            flood.missed(now);
    }

    require(!flood.quiet(now) && flood.ttl() == 10 && flood._raised == 0 && flood._held == 55,
            "55 misses in a busy channel leave the TTL where it was");

    // The crowd is gone; the same misses now raise it.
    now += 10'000;
    require(flood.quiet(now), "a channel nobody spoke on for a while is quiet");
    flood.missed(now);
    flood.missed(now + 1000);
    flood.missed(now + 2000);
    require(flood.ttl() == 12 && flood._raised == 1, "three misses in a quiet channel raise it by 2");

    // A message now and then keeps the channel quiet.
    FloodTtl sparse;
    sparse.adapt(true);
    for (std::uint64_t at = 0; at < 3000; at += 100)
        sparse.heard(at, 100);

    require(sparse.quiet(3000), "a 100-byte message every 100 ms is about 1 % of the air");
}

/// No TTL above 63 is ever given to the mesh, whatever the configuration says.
void flood_ttl_at_most_63() {
    using bricks::tet::FloodTtl;
    FloodTtl flood({.start = 62, .max = 200, .step_up = 2, .misses = 1});
    flood.adapt(true);
    flood.missed(0);
    flood.missed(1);
    require(flood.ttl() == bricks::disnet::mesh::max_ttl, "capped at 63");
}

/// However it is configured, a flooded frame or one toward the root never goes with TTL 1, which would reach the
/// neighbours only.
void flood_ttl_is_at_least_two() {
    using bricks::tet::FloodTtl;
    FloodTtl flood({.start = 1, .min = 0, .max = 1});
    flood.adapt(true);
    require(flood.ttl() == 2, "the start is raised to 2");

    for (std::uint64_t now = 0; now <= 10 * 60'000; now += 1000)
        flood.poll(now);

    require(flood.ttl() == 2, "it never drops below 2");
    flood.configure({.start = 1, .min = 1, .max = 16});
    flood.adapt(true);
    require(flood.ttl() == 2, "nor after configuring it again");
}

/// Uplink frames go toward the root, others flooded or to the neighbours; each with its source's priority, the root's
/// commands the most urgent.
void kinds_and_priorities() {
    using bricks::disnet::mesh::Kind;
    Resident resident;
    Queue command('c', 1, false);
    Queue request('r', 1, false);
    Queue session('s', 1);
    resident.airtime.attach(command, Priority::Command);
    resident.airtime.attach(request, Priority::Requests);
    resident.airtime.attach(session, Priority::Session);
    resident.airtime.poll(0);
    require(resident.sent == std::vector<std::uint8_t>{'c', 'r', 's'}, "all three go");
    require(resident.options[0].kind == Kind::Flood && resident.options[0].priority == 0, "commands flood, first");
    require(resident.options[1].kind == Kind::Root && resident.options[1].ttl >= 2, "requests go toward the root");
    require(resident.options[2].kind == Kind::Neighborhood && resident.options[2].ttl == 1, "sessions to neighbours");
    require(resident.options[1].priority < resident.options[2].priority, "in the order of their sources");
}

/// While the network takes no frame, no source is asked, so none loses one.
void waits_while_not_writable() {
    Resident resident;
    Queue session('s', 4);
    resident.airtime.attach(session, Priority::Session);
    resident.writable = false;
    resident.run(0, 1000);
    require(resident.sent.empty() && session.left() == 4, "nothing is asked for");
    resident.writable = true;
    resident.airtime.poll(1020);
    require(!resident.sent.empty(), "then they go");

    // A full mesh takes an urgent frame in place of a less urgent forwarded one: such a source is still asked.
    Resident full;
    Queue command('c', 1, false);
    Queue state('s', 4);
    full.airtime.attach(command, Priority::Command);
    full.airtime.attach(state, Priority::Session);
    full.writable = false;
    full.most_urgent_writable = Airtime::priority(Priority::Ack);
    full.run(0, 1000);
    require(full.sent == std::vector<std::uint8_t>{'c'} && state.left() == 4,
            "only the source the network takes a frame of is asked");
}

/// The root's rate grows by a frame a second for every 8 devices it serves, up to 16; other devices keep 4.
void root_budget_grows_with_devices() {
    Resident root;
    require(root.airtime.rate() == 4, "4 frames/s before it serves anyone");
    root.airtime.serve(7);
    require(root.airtime.rate() == 4, "7 devices are not yet worth a frame");
    root.airtime.serve(40);
    require(root.airtime.rate() == 9, "40 devices: 4 + 5");
    root.airtime.serve(100);
    require(root.airtime.rate() == 16, "100 devices: capped at 16");
    root.airtime.serve(0);
    require(root.airtime.rate() == 4, "back to 4 when it serves nobody");

    root.airtime.serve(100);
    Queue endless('a');
    root.airtime.attach(endless, Priority::Ack);
    root.run(0, 10'000);
    require(root.sent.size() >= 160 && root.sent.size() <= 4 + 16 * 10 + 1, "16 frames a second, after the burst");
}

/// A token pays for 250 bytes: a full datagram costs six, so such frames go out at 4/6 a second, the bucket going
/// into debt for each and paying it back before the next.
void large_frames_cost_tokens() {
    Resident resident;
    require(resident.airtime.tokens(1) == 1 && resident.airtime.tokens(250) == 1 && resident.airtime.tokens(251) == 2 &&
                resident.airtime.tokens(bricks::tet::bayou::link_datagram_bytes) == 6,
            "a frame costs a token per 250 bytes, at least one");

    Wide wide(bricks::tet::bayou::link_datagram_bytes);
    resident.airtime.attach(wide, Priority::Session);
    resident.airtime.poll(0);
    require(resident.sent.size() == 1, "a full bucket sends one datagram and goes into debt");

    resident.run(20, 60'000);
    const auto sent = resident.sent.size();
    require(sent >= 40 && sent <= 42, "then two datagrams every three seconds");
    require(resident.airtime.bytes(wide) == sent * bricks::tet::bayou::link_datagram_bytes &&
                resident.airtime.total_bytes() == resident.airtime.bytes(wide),
            "bytes are counted per source");

    // A small frame waits for the debt like any other: the budget is airtime, not frames.
    Resident mixed;
    Wide large(bricks::tet::bayou::link_datagram_bytes);
    Queue small('s', 4);
    mixed.airtime.attach(large, Priority::Command);
    mixed.airtime.attach(small, Priority::Session);
    mixed.airtime.poll(0);
    mixed.airtime.poll(20);
    require(mixed.sent.size() == 1 && mixed.sent[0] == 'w', "after a large frame nothing goes out until the debt is paid");
}

/// The root's transfer pays a token of an ordinary device per frame, whatever its length: a game's pieces go at 4 a
/// second. Its other sources still pay by bytes, and residents' transfers too.
void root_transfer_costs_a_token_a_frame() {
    const bricks::tet::AirtimeConfig flat{.flat_transfer = true};
    Resident root(flat);
    Wide pieces(bricks::tet::bayou::link_datagram_bytes);
    root.airtime.attach(pieces, Priority::Transfer);
    root.run(0, 10'000);
    require(root.sent.size() == 4 + 40, "full datagrams of the root's transfer go at 4 a second, after the burst");

    Resident grown(flat);
    Wide more(bricks::tet::bayou::link_datagram_bytes);
    grown.airtime.serve(96);
    grown.airtime.attach(more, Priority::Transfer);
    grown.run(0, 10'000);
    require(grown.sent.size() >= 40 && grown.sent.size() <= 4 + 40,
            "also on a root whose rate grew, at most 4 a second: they cost a token of an ordinary device");

    Resident other(flat);
    Wide wide(bricks::tet::bayou::link_datagram_bytes);
    other.airtime.attach(wide, Priority::Session);
    other.run(0, 60'000);
    require(other.sent.size() >= 40 && other.sent.size() <= 42, "its other sources pay by bytes");

    Resident resident;
    Wide transfer(bricks::tet::bayou::link_datagram_bytes);
    resident.airtime.attach(transfer, Priority::Transfer);
    resident.run(0, 60'000);
    require(resident.sent.size() >= 40 && resident.sent.size() <= 42, "a resident's transfer pays by bytes");
}

void idle_tokens_are_kept() {
    Resident resident;
    Queue later('l', 0);
    resident.airtime.attach(later, Priority::Session);

    resident.run(0, 10'000);
    require(resident.sent.size() == 4 + 40, "an endless source takes every token");

    Resident quiet;
    Queue some('q', 2);
    quiet.airtime.attach(some, Priority::Session);
    quiet.run(0, 10'000);
    some.add(10);
    quiet.airtime.poll(10'020);
    require(quiet.sent.size() == 2 + 4, "unused tokens are kept up to the burst");
}

void transfer_gets_one_in_four() {
    Resident resident;
    Queue session('s');
    Queue transfer('t');
    resident.airtime.attach(session, Priority::Session);
    resident.airtime.attach(transfer, Priority::Transfer);

    resident.run(0, 60'000);
    const auto transfers = resident.airtime.sent(transfer);
    const auto total = resident.airtime.total();
    require(transfers * 4 >= total - 3 && transfers * 4 <= total + 3,
            "an endless session source leaves the transfer one token in four");

    for (std::size_t i = 0; i + 4 <= resident.sent.size(); ++i) {
        const auto window = std::span(resident.sent).subspan(i, 4);
        require(std::count(window.begin(), window.end(), 't') >= 1, "in every four frames");
    }
}

void transfer_takes_what_is_left() {
    Resident resident;
    Beacon beacon('b', 1000);
    Queue transfer('t');
    resident.airtime.attach(beacon, Priority::Register);
    resident.airtime.attach(transfer, Priority::Transfer);

    resident.run(0, 60'000);
    const auto beacons = resident.airtime.sent(beacon);
    require(beacons >= 60 && beacons <= 61, "a beacon keeps its pace under a transfer backlog");
    require(resident.airtime.total() >= 4 + 239, "the transfer fills the rest of the budget");
}

void detach_and_slots() {
    Resident resident;
    Queue session('s');
    Queue transfer('t');
    resident.airtime.attach(session, Priority::Session);
    resident.airtime.attach(transfer, Priority::Transfer);
    resident.airtime.detach(session);
    resident.airtime.poll(0);
    require(resident.sent == std::vector<std::uint8_t>(4, 't'), "a detached source is not asked");
    require(resident.airtime.sent(session) == 0, "nor counted");

    bool refused = false;

    try {
        resident.airtime.attach(session, Priority::Transfer);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "there is one transfer source");
}

} // namespace

int main() {
    burst_then_rate();
    large_frames_cost_tokens();
    root_transfer_costs_a_token_a_frame();
    priority_and_routing();
    idle_tokens_are_kept();
    transfer_gets_one_in_four();
    transfer_takes_what_is_left();
    detach_and_slots();
    flood_ttl_adapts();
    flood_ttl_is_at_least_two();
    congestion_does_not_raise_ttl();
    flood_ttl_at_most_63();
    kinds_and_priorities();
    waits_while_not_writable();
    root_budget_grows_with_devices();
    std::cout << "Airtime tests passed\n";
}
