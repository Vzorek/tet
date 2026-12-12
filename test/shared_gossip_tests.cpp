// Gossip of shared values (docs/radio.md) at its largest: 100 devices in one place that
// lose half of what they hear. All end on the root's value, also after the root was off for minutes and
// for a device that comes late, and the frames it takes stay few. No radio: a frame is heard at once or not at all.
#include "bricks/tet/shared/gossip.hpp"
#include "bricks/tet/shared/held.hpp"
#include "bricks/tet/shared/order.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <random>
#include <source_location>
#include <vector>

namespace {

using namespace bricks::tet;
using namespace bricks::tet::shared;

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::exit(1);
    }
}

const std::array slots{Slot{.kind = Kind::Sum}};
constexpr std::size_t devices = 100;

struct Device final : Store {
    DeviceId id;
    Held has;

    explicit Device(DeviceId own) : id(own), has(slots, own) {}

    std::uint32_t number() const override { return has.number(); }
    Confirmation answer(std::uint32_t) override { return has.confirmation(); }
    std::vector<Counter> uncounted() const override { return has.uncounted(); }
    std::uint16_t heard(DeviceId device) const override { return has.heard(device); }
    std::uint16_t counted(DeviceId device) const override { return has.counted(device); }
    std::optional<Write> held(DeviceId device, std::uint16_t n) const override { return has.write(device, n); }
    bool take(const Write& write, std::uint32_t) override { return has.hold(write); }
    void take(const Confirmation& answer, std::uint32_t) override { has.confirm(answer); }
};

struct Root final : Store {
    Order order{slots};

    std::uint32_t number() const override { return order.number(); }
    Confirmation answer(std::uint32_t since) override { return order.confirm(since); }
    std::vector<Counter> uncounted() const override { return {}; }
    std::uint16_t heard(DeviceId device) const override { return order.counted(device); }
    std::uint16_t counted(DeviceId device) const override { return order.counted(device); }
    std::optional<Write> held(DeviceId, std::uint16_t) const override { return std::nullopt; }
    bool take(const Write& write, std::uint32_t session) override { return order.count(write, session); }
    void take(const Confirmation&, std::uint32_t) override {}
};

struct Area {
    std::mt19937_64 random{1};
    Root root;
    std::vector<std::unique_ptr<Device>> players;
    std::vector<std::unique_ptr<Gossip>> gossip; ///< The root's, then each player's.
    std::vector<bool> on = std::vector<bool>(devices + 1, true);
    std::uint64_t now = 0;
    std::size_t floods = 0, frames = 0, bytes = 0;

    Area() {
        for (std::size_t i = 0; i <= devices; ++i) {
            if (i)
                players.push_back(std::make_unique<Device>(i));

            Store& store = i ? static_cast<Store&>(*players.back()) : root;
            gossip.push_back(std::make_unique<Gossip>(
                store, 7, i, [this] { return random(); },
                [](std::uint64_t at) { return static_cast<std::uint32_t>(at); }));
        }
    }

    /// Passes time, each device making a write about every 30 s if they `play`; the frames it took.
    void pass(const char* what, std::uint32_t seconds, bool play) {
        floods = frames = bytes = 0;

        for (const auto end = now + seconds * 1000; now < end; now += 20) {
            for (std::size_t i = 0; i <= devices; ++i) {
                if (!on[i])
                    continue;

                if (i && play && random() % 1500 == 0) {
                    auto& has = players[i - 1]->has;
                    has.hold({.device = i,
                              .number = static_cast<std::uint16_t>(has.heard(i) + 1),
                              .when = static_cast<std::uint32_t>(now),
                              .parts = {{Operation::Add, 0, 1}}});
                }

                std::array<std::uint8_t, 1447> output{};

                while (const auto frame = gossip[i]->poll(now, output))
                    tell(i, *frame, std::span(output).first(frame->bytes));
            }
        }

        std::cout << what << ": " << seconds << " s, per second " << double(floods) / seconds << " frames by Flood and "
                  << double(frames) / seconds << " to neighbours, " << double(bytes) / seconds << " B; root counts " << root.order.number() << "\n";
    }

    void tell(std::size_t from, const Airtime::Frame& frame, std::span<const std::uint8_t> sent) {
        ++(frame.nearby ? frames : floods);
        bytes += sent.size();

        for (std::size_t i = 0; i <= devices; ++i) {
            if (i != from && on[i] && random() % 2)
                gossip[i]->receive(sent, now);
        }
    }

    /// Every device shows the root's value, which counts all that was made, and holds nothing more.
    bool settled() {
        std::int32_t made = 0;

        for (const auto& player : players)
            made += player->has.heard(player->id);

        return made > 0 && root.order.values()[0].value == made && std::ranges::all_of(players, [&](const auto& player) {
                   return player->has.shown(0) == made && player->has.writes() == 0;
               });
    }
};

/// No device writes for the organizer over the air.
void no_one_is_the_organizer() {
    Device device(1);
    Gossip gossip(device, 7, 1, [] { return 0; }, [](std::uint64_t) { return 0u; });
    std::array<std::uint8_t, 100> output{};

    for (const DeviceId id : {organizer, DeviceId{2}}) {
        bool given = false;
        const auto bytes = WriteFrame::write(
            output, 7,
            [&] {
                return std::exchange(given, true)
                           ? std::nullopt
                           : std::optional(Write{.device = id, .number = 1, .when = 1, .event = 0, .parts = {{Operation::Add, 0, 1}}});
            },
            [](const Write&) {});
        gossip.receive(std::span(output).first(*bytes), 0);
        require(device.has.heard(id) == (id != organizer), "only the root writes for the organizer");
    }
}

/// A write still on its way is not repaired, and once its flood is past it is.
void repairs_wait() {
    Device device(1);
    Gossip gossip(device, 7, 1, [] { return 0; }, [](std::uint64_t at) { return static_cast<std::uint32_t>(at); });
    std::array<std::uint8_t, 100> output{}, digest{};
    const auto asked = *AnswerFrame::write(digest, 7, AnswerFrame::digest_tag, {});

    const auto given = [&](std::uint64_t from) {
        bool out = false;
        gossip.receive(std::span(digest).first(asked), from);

        for (auto now = from; now < from + 600; now += 20) {
            const auto frame = gossip.poll(now, output);
            out = out || (frame && frame->nearby && output[0] == WriteFrame::tag);
        }

        return out;
    };

    device.has.hold({.device = 1, .number = 1, .when = 1000, .event = 0, .parts = {{Operation::Add, 0, 1}}});
    require(gossip.poll(1000, output) && output[0] == WriteFrame::tag, "flooded");
    require(!given(2000) && given(3000), "handed over 2 s after it was made");
}

/// An answer that does not fit its frame is not taken as sent: the root tries again.
void an_answer_that_did_not_fit_is_sent_again() {
    Root root;
    Gossip gossip(root, 7, 0, [] { return 0; }, [](std::uint64_t at) { return static_cast<std::uint32_t>(at); });
    require(root.order.count({.device = 1, .number = 1, .when = 1, .event = 0, .parts = {{Operation::Add, 0, 1}}}, 1),
            "counted");
    std::array<std::uint8_t, 4> small{};
    require(!gossip.poll(1000, small), "no room for the answer");
    std::array<std::uint8_t, 1447> output{};
    const auto frame = gossip.poll(2000, output);
    require(frame && !frame->nearby && output[0] == AnswerFrame::tag, "sent once it fits");
}

} // namespace

int main() {
    an_answer_that_did_not_fit_is_sent_again();
    repairs_wait();
    no_one_is_the_organizer();
    Area place;
    place.on[devices] = false;
    place.pass("root on", 120, true);
    require(place.floods + place.frames < 120 * devices / 4, "a quarter of a frame a second each is enough");

    place.on[0] = false;
    place.pass("root off", 120, true);
    require(place.floods + place.frames < 120 * devices / 2, "nor much more with the root off");
    require(place.players[0]->has.writes() > 300, "everyone holds everyone's");

    place.on[0] = place.on[devices] = true;

    for (int i = 0; i < 12 && !place.settled(); ++i)
        place.pass("root back, and one late", 5, false);

    require(place.settled(), "all end on the root's value");

    place.pass("quiet", 60, false);
    require(place.floods == 0 && place.frames < 60 * devices / 4, "and say little more");
}
