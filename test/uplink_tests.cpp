// The uplink: a resident's unacknowledged events to the root, shared by games with a partial or a full root
// (docs/radio.md).
#include "bricks/tet/radio/uplink.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <random>
#include <source_location>
#include <span>
#include <vector>

namespace {

namespace tet = bricks::tet;
using Bytes = std::vector<std::uint8_t>;

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ":" << where.line() << ": " << message << "\n";
    std::exit(1);
}

/// Events of `size` bytes each, all `sequence & 0xff`; remembers the last acknowledgment.
class Events final : public tet::Uplink::Events {
  public:
    explicit Events(std::size_t size) : m_size(size) {}

    std::uint32_t made_count = 0;
    std::uint32_t acknowledged_up_to = 0;

    std::uint32_t made() const override {
        return made_count;
    }

    std::optional<std::size_t> write(std::uint32_t sequence, std::span<std::uint8_t> output) const override {
        if (output.size() < m_size)
            return std::nullopt;

        for (std::size_t i = 0; i < m_size; ++i)
            output[i] = static_cast<std::uint8_t>(sequence);

        return m_size;
    }

    void acknowledged(std::uint32_t sequence) override {
        acknowledged_up_to = sequence;
    }

  private:
    std::size_t m_size;
};

std::optional<tet::UplinkFrame> sent(tet::Uplink& uplink, std::uint64_t now, Bytes& out) {
    out.assign(tet::frame_bytes, 0);
    const auto frame = uplink.poll(now, out);

    if (!frame)
        return std::nullopt;

    require(!frame->nearby, "uplink frames go by Flood");
    out.resize(frame->bytes);
    return tet::UplinkFrame::read(out);
}

Bytes ack(std::uint32_t session, tet::DeviceId owner, std::uint32_t sequence) {
    tet::AckFrame frame{.session = session};
    frame.add({.owner = owner, .sequence = sequence});
    Bytes out(tet::frame_bytes);
    out.resize(*frame.write(out));
    return out;
}

/// The oldest unacknowledged event and as many following as fit, sent at once, then after 1 s doubling to 8 s; each
/// timed-out resend is a miss for the Flood TTL, something new is not.
void window_backoff_and_misses() {
    // 300-byte events take two length bytes each: four fit one datagram, five would not.
    Events events(300);
    tet::Uplink uplink;
    tet::FloodTtl flood;
    flood.adapt(true);
    uplink.report(flood);
    uplink.open(7, 3, events);
    Bytes out;

    require(!sent(uplink, 0, out), "nothing made, nothing sent");
    events.made_count = 6;
    uplink.sooner();
    const auto first = sent(uplink, 0, out);
    require(first && first->session == 7 && first->owner == 3 && first->first == 1, "from the oldest event");
    require(first->count == 4 && first->events[3].size() == 300 && first->events[3][0] == 4, "four of 300 bytes fit");

    require(!sent(uplink, 999, out), "the first retry waits 1 s");
    require(sent(uplink, 1000, out) && flood._raised == 0, "a timed-out resend is one miss");
    require(!sent(uplink, 2999, out) && sent(uplink, 3000, out) && flood._raised == 0, "then 2 s");
    require(!sent(uplink, 6999, out) && sent(uplink, 7000, out), "then 4 s");
    require(flood._raised == 1 && flood.ttl() == 12, "the third miss raises the TTL");
    require(sent(uplink, 15'000, out) && !sent(uplink, 22'999, out) && sent(uplink, 23'000, out), "and 8 s at most");

    events.made_count = 7;
    uplink.sooner();
    const auto misses = flood._raised;
    require(sent(uplink, 23'001, out) && flood._raised == misses, "something new goes at once, no miss");
}

/// Cumulative acks from `0xc2` frames of this session and owner move the window and tell the events.
void cumulative_acks() {
    Events events(10);
    tet::Uplink uplink;
    uplink.open(7, 3, events, 2);
    events.made_count = 5;
    Bytes out;

    require(sent(uplink, 0, out)->first == 3, "a session reopened with acknowledged events starts after them");
    require(uplink.receive(ack(8, 3, 4)) && uplink.acked() == 2, "another session's ack is ignored");
    require(uplink.receive(ack(7, 9, 4)) && uplink.acked() == 2, "another owner's too");
    require(uplink.receive(ack(7, 3, 9)) && uplink.acked() == 2, "beyond what was made too");
    require(uplink.receive(ack(7, 3, 4)) && uplink.acked() == 4 && events.acknowledged_up_to == 4, "acknowledged");
    require(sent(uplink, 1, out)->first == 5, "and the next frame starts after it at once");
    uplink.acknowledge(5);
    require(!sent(uplink, 10'000, out), "all acknowledged, nothing to send");
    require(!uplink.receive(Bytes{0xc1}), "an uplink frame is no ack");
}

/// While streaming, each frame continues after the last, back to the oldest after the newest, every second, with no
/// misses.
void streaming() {
    Events events(600);
    tet::Uplink uplink;
    tet::FloodTtl flood;
    flood.adapt(true);
    uplink.report(flood);
    uplink.open(1, 2, events);
    events.made_count = 5;
    uplink.stream(true);
    Bytes out;

    std::vector<std::uint32_t> firsts;

    for (std::uint64_t now = 0; now <= 4000; now += 500) {
        if (const auto frame = sent(uplink, now, out))
            firsts.push_back(frame->first);
    }

    require(firsts == std::vector<std::uint32_t>{1, 3, 5, 1, 3}, "the backlog in turn, a frame a second");
    require(flood._raised == 0 && flood.ttl() == 10, "no misses while streaming");

    uplink.stream(false);
    require(sent(uplink, 4001, out)->first == 1, "back to stop-and-wait from the oldest, at once");
}

/// While giving way: a frame waits a minute or until it is full, rests ten times as long as the last took to be
/// acknowledged, and is sent again after 5 s, doubling to 5 minutes.
void giving_way() {
    Events events(100);
    tet::Uplink uplink;
    uplink.open(7, 3, events);
    uplink.give_way(true);
    Bytes out;

    events.made_count = 1;
    uplink.sooner();
    require(!sent(uplink, 1000, out) && !sent(uplink, 60'999, out), "one event waits");
    require(sent(uplink, 61'000, out)->count == 1, "for a minute");
    uplink.acknowledge(1);
    events.made_count = 4;
    require(!sent(uplink, 63'000, out) && !sent(uplink, 82'999, out), "rests 20 s after an ack in 2 s");
    require(sent(uplink, 83'000, out)->count == 2 && out.size() <= 250, "a full one does not wait longer");
    require(!sent(uplink, 87'999, out) && sent(uplink, 88'000, out) && !sent(uplink, 97'999, out) &&
                sent(uplink, 98'000, out),
            "again after 5 s, 10 s");
    std::uint64_t now = 98'000;

    for (int i = 0; i < 12; ++i)
        sent(uplink, now += 300'000, out);

    require(!sent(uplink, now + 299'999, out) && sent(uplink, now + 300'000, out), "every 5 minutes at most");
    uplink.acknowledge(2);
    require(!sent(uplink, now + 301'000, out) && !sent(uplink, now + 315'999, out), "an ack right after a wait may be late");
    uplink.give_way(false);
    require(sent(uplink, now + 316'000, out)->count == 2, "the rest at once when it need not");

    Events large(400);
    tet::Uplink other;
    other.open(7, 3, large);
    other.give_way(true);
    large.made_count = 1;
    require(sent(other, 0, out)->count == 1, "one larger than a frame of 250 B goes alone");
}

/// A device with a long backlog sends the less the later it is answered, or at least not more.
void late_acks() {
    int before = 1000, first = 1000;

    for (const std::uint64_t delay : {900, 1100, 2900, 3100, 7200, 15'500}) {
        Events events(20);
        events.made_count = 60'000;
        tet::Uplink uplink;
        uplink.open(7, 3, events);
        uplink.give_way(true);
        Bytes out;
        std::vector<std::pair<std::uint64_t, std::uint32_t>> acks;
        int frames = 0;

        for (std::uint64_t now = 0; now < 3'600'000; now += 100) {
            while (!acks.empty() && acks.front().first <= now) {
                uplink.acknowledge(acks.front().second);
                acks.erase(acks.begin());
            }

            if (const auto frame = sent(uplink, now, out)) {
                ++frames;
                acks.emplace_back(now + delay, frame->first + frame->count - 1);
            }
        }

        require(frames > 10 && frames < (delay < 5000 ? before : first), "fewer frames an hour");
        before = frames;

        if (delay == 900)
            first = frames;
    }
}

/// Giving way, a device that is near the root for 4 minutes of every 34, which loses `lost` of ten frames, still hands
/// over more than `least` percent of what it made.
void visits(unsigned lost, unsigned least) {
    constexpr std::uint64_t minute = 60'000;
    std::mt19937 random(1);
    unsigned made = 0, arrived = 0;

    for (int device = 0; device < 20; ++device) {
        Events events(20);
        tet::Uplink uplink;
        uplink.open(7, 3, events);
        uplink.give_way(true);
        Bytes out;
        std::optional<std::pair<std::uint64_t, std::uint32_t>> ack;
        const auto start = random() % 10'000;

        for (std::uint64_t now = start; now < 240 * minute; now += 100) {
            if ((now - start) % 30'000 == 0)
                ++events.made_count;

            if (ack && now >= ack->first) {
                uplink.acknowledge(ack->second);
                ack.reset();
            }

            if (const auto frame = sent(uplink, now, out);
                frame && now % (34 * minute) >= 30 * minute && random() % 10 >= lost)
                ack = {now + 500, frame->first + frame->count - 1};
        }

        made += events.made_count;
        arrived += events.acknowledged_up_to;
    }

    require(arrived * 100 > made * least, "what a visitor made arrives");
}

/// A frame reads back its events, and a malformed one is refused.
void frames() {
    Events events(3);
    tet::Uplink uplink;
    uplink.open(0xffffffffu, tet::max_device_id, events, 0xfffffff0u, 0xffffffffu);
    events.made_count = 0xfffffff2u;
    Bytes out;
    const auto frame = sent(uplink, 0, out);
    require(frame && frame->owner == tet::max_device_id && frame->epoch == 0xffffffffu && frame->first == 0xfffffff1u &&
                frame->count == 2,
            "the widest header round-trips");
    // Tag, run (5), the 6-byte id, owner number (5), first (5) and the count.
    require(tet::UplinkFrame::header_bytes == 23 && out.size() == 23 + 2 * 4, "header and length-prefixed events");

    for (std::size_t cut = 1; cut < out.size(); ++cut)
        require(!tet::UplinkFrame::read(std::span(out).first(cut)), "a cut frame is refused");

    auto bad = out;
    bad[18] = 0;
    require(!tet::UplinkFrame::read(bad), "an empty event is refused");
}

} // namespace

int main() {
    window_backoff_and_misses();
    cumulative_acks();
    streaming();
    giving_way();
    visits(0, 95);
    visits(3, 70);
    late_acks();
    frames();
    std::cout << "Uplink tests passed\n";
}
