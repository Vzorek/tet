// Transactions between neighbors in games with a partial root, on the ghostbuster example's `sale` (loss: a pack buys
// 100 charge for 10 points at a charger) and `trap` (doubling: a ghost hands a pack its ectoplasm). Every scenario of
// tet/docs/neighborhood-interactions.md#the-transaction-protocol, asserted by conservation counts (loss never
// doubles, doubling never loses); restarts and torn records; the escrow ring and the responder table; and a
// randomized property test of loss, partitions, walking and restarts. Then reservations against the holders' own
// rules on the barter test game (tet/ts/native/barter: `swap`, doubling, and `sell`, loss, each with legs both ways),
// with a property test where those rules add to and take from the reserved fields.

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/transactions.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <source_location>
#include <string>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;
using Play = partial::LocalPlay;
using Ending = partial::Ending;
using Kind = partial::AnswerFrame::Kind;
using Role = bayou::TransactionRole;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

/// The ghostbuster example's codes: class indexes base 0, charger 1, ghost 2, pack 3; the advertised `open` and
/// `beam`; each class's state words in name order; the transactions, in declaration order; the base's `shots`.
constexpr std::size_t Charger = 1, Ghost = 2, Pack = 3;
constexpr std::uint32_t open_code = 0x20001, beam_code = 0x40001, shots = 65537;
enum PackWord : std::size_t { Beam, Busted, Cell, Charge, Points, Shielded, Shots, Trapped };
enum ChargerWord : std::size_t { Open, Stock, Till };
enum GhostWord : std::size_t { Health, Soul };
constexpr std::uint8_t sale = 1, trap = 2;
constexpr std::uint32_t give_up_ms = 20'000;

/// The barter test game's codes: class indexes hub 0, stall 1, trader 2; each class's state words in name order;
/// the transactions; the stall's advertised `open`.
constexpr std::size_t Stall = 1, Trader = 2;
enum StallWord : std::size_t { StallCoins, StallGems, StallGold, StallGoods, Made, StallOpen, Used };
enum TraderWord : std::size_t { Coins, Earned, Gems, Gold, Goods, Leaking, Spent, Tapped };
constexpr std::uint8_t sell = 1, swap = 2; // Coded by name.
constexpr std::uint32_t stall_open_code = 0x20006;

using Loader = std::function<std::unique_ptr<bayou::SessionGame>(std::size_t)>;

/// Who plays which class, by owner id, which is also the device's MAC.
struct Directory final : partial::StateCarrier::Directory {
    std::map<std::uint32_t, std::size_t> classes;
    bool barter = false; ///< The barter test game, not ghostbuster.

    std::optional<std::uint32_t> owner(std::uint64_t mac) const override {
        return classes.contains(static_cast<std::uint32_t>(mac)) ? std::optional(static_cast<std::uint32_t>(mac))
                                                                  : std::nullopt;
    }

    std::optional<std::size_t> class_of(std::uint32_t owner) const override {
        const auto found = classes.find(owner);
        return found == classes.end() ? std::nullopt : std::optional(found->second);
    }

    std::optional<std::uint32_t> neighborhood_code(std::uint32_t owner, std::uint8_t index) const override {
        const auto type = class_of(owner);

        if (barter)
            return index == StallOpen && type == Stall ? std::optional(stall_open_code) : std::nullopt;

        if (index != 0 || !type || (*type != Charger && *type != Pack))
            return std::nullopt;

        return *type == Charger ? open_code : beam_code;
    }

    /// Devices of the classes `type` hears: packs hear chargers and ghosts, the others packs; traders and stalls hear
    /// each other.
    std::size_t heard(std::size_t type) const {
        std::size_t count = 0;

        for (const auto& [owner, other] : classes) {
            if (barter)
                count += type == Trader ? other == Stall : other == Trader;
            else
                count += type == Pack ? other == Charger || other == Ghost : other == Pack;
        }

        return count;
    }

    /// Devices of the classes whose transactions `type` answers: chargers answer packs, packs ghosts, stalls traders.
    std::size_t initiators(std::size_t type) const {
        std::size_t count = 0;

        for (const auto& [owner, other] : classes) {
            if (barter)
                count += type == Stall && other == Trader;
            else
                count += (type == Charger && other == Pack) || (type == Pack && other == Ghost);
        }

        return count;
    }
};

/// A pack's hardware: the trigger as the "button" reading, and the battery.
struct Sensors final : tet::Sensors {
    std::int32_t button = 0;
    std::uint32_t _version = 0;

    std::uint32_t version() const override {
        return _version;
    }

    std::optional<std::int32_t> reading(std::string_view name) const override {
        if (name == "button")
            return button;

        return name == "battery" ? std::optional<std::int32_t>(50) : std::nullopt;
    }
};

const std::array slots{partial::LvarTable::Slot{.code = shots, .key = 0, .kind = bayou::LvarKind::Counter}};

/// One resident: its class's play over a journal that outlives restarts; the rest is RAM, rebuilt at boot.
struct Device {
    std::size_t type;
    std::uint32_t owner;
    esp_partition_t flash{64 * 4096};
    Sensors sensors;
    std::unique_ptr<bayou::SessionGame> game;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    std::unique_ptr<partial::Outbox> outbox;
    std::unique_ptr<Play> play;
    std::size_t initiators = 0; ///< The responder table's entries; 0 takes the directory's count.

    Device(std::size_t type, std::uint32_t owner) : type(type), owner(owner) {}

    bool up() const {
        return play != nullptr;
    }

    /// Boots with the run going on, or starts run `run` on a fresh journal.
    void boot(const Loader& load, const Directory& directory, bool fresh = false, std::uint32_t run = 5) {
        play.reset();
        game = load(type);
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_run(Bytes{static_cast<std::uint8_t>(run)}), "a run starts");

        partial::Neighborhood::Plan plan{.capacity = directory.heard(type),
                                         .width = 1,
                                         .leave_ms = {0, 0, 0, 0},
                                         .thresholds = {.touch = -34, .near = -42}};

        if (directory.barter)
            plan.leave_ms = type == Trader ? std::vector<std::uint32_t>{0, 4000, 0}
                                           : std::vector<std::uint32_t>{0, 0, 4000};
        else if (type == Pack)
            plan.leave_ms = {0, 4000, 4000, 0};
        else
            plan.leave_ms = {0, 0, 0, 4000};

        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{3}; }, directory, slots,
                                                          partial::StateCarrier::Plan{.advertise_ms = 1000,
                                                                                      .neighbors = plan});
        outbox = std::make_unique<partial::Outbox>();
        play = std::make_unique<Play>(*game, *journal, *carrier, *outbox);
        play->interactions().sensors = &sensors;
        play->initiators = initiators ? initiators : directory.initiators(type);
        play->open(run, owner,
                   {.mac = {0, 0, 0, 0, 0, static_cast<std::uint8_t>(owner)}, .run_seed = 9});
    }

    void down() {
        play.reset();
        outbox.reset();
        carrier.reset();
        journal.reset();
        game.reset();
    }

    std::uint32_t operator[](std::size_t word) const {
        return play->state()[word];
    }

    /// The units of `word` its open transactions reserve to give, and the room they reserve for units to come.
    std::uint32_t out(std::size_t word) const {
        return play->reserved().out[word];
    }

    std::uint32_t in(std::size_t word) const {
        return play->reserved().in[word];
    }

    /// Open escrows of transaction `type` in role `role`.
    std::size_t escrows(std::uint8_t transaction, Role role) const {
        std::size_t count = 0;

        for (const auto& escrow : play->transactions().escrows())
            count += escrow.type == transaction && escrow.role == role;

        return count;
    }

    /// Every game record's kind, oldest first.
    std::string kinds() const {
        std::string out;

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            out.push_back(static_cast<char>(bytes[0]));
            return true;
        });

        return out;
    }
};

/**
 * Residents on a line, game time equal to the clock unless paused. Two hear each other within `reach`; a frame is
 * lost with probability `loss`, on a cut link, or when `drop` says so. The root takes every request from the outboxes
 * at once and keeps the reports; it never misses one.
 */
struct World {
    const Loader& load;
    Directory directory;
    std::vector<std::unique_ptr<Device>> devices;
    std::map<std::uint32_t, int> x;
    std::uint64_t now = 1000;
    std::uint32_t game = 1000;
    bool paused = false;
    int reach = 5;
    double loss = 0;
    std::set<std::pair<std::uint32_t, std::uint32_t>> cut;
    std::function<bool(const Device&, std::uint8_t tag, Kind)> drop;
    std::mt19937 rng{1};
    std::map<std::pair<std::uint32_t, std::uint32_t>, partial::TransactionReport> ledger;
    std::size_t offers = 0, answers = 0, exchange_bytes = 0, adverts = 0;

    explicit World(const Loader& load, bool barter = false) : load(load) {
        directory.barter = barter;
    }

    Device& add(std::size_t type, std::uint32_t owner, int at) {
        directory.classes[owner] = type;
        x[owner] = at;
        return *devices.emplace_back(std::make_unique<Device>(type, owner));
    }

    void start() {
        for (auto& device : devices)
            device->boot(load, directory, true);
    }

    Device& operator()(std::uint32_t owner) {
        for (auto& device : devices) {
            if (device->owner == owner)
                return *device;
        }

        throw std::runtime_error("no such device");
    }

    bayou::DeviceTime time() const {
        return {.now = now, .game = game};
    }

    bool hears(const Device& from, const Device& to) {
        if (&from == &to || !to.up() || std::abs(x[from.owner] - x[to.owner]) > reach ||
            cut.contains({from.owner, to.owner}))
            return false;

        return loss == 0 || std::uniform_real_distribution<double>(0, 1)(rng) >= loss;
    }

    /// The root: takes every request and acknowledges it, keeping the reports by (owner, request sequence).
    void collect(Device& device) {
        std::array<std::uint32_t, partial::TransactionReport::words> data{};

        for (const auto& request : device.outbox->requests()) {
            if (request.type != partial::TransactionReport::type)
                continue;

            const auto report = partial::TransactionReport::decode(request.decode(data));
            require(report.has_value(), "a report request decodes");
            const auto key = std::pair(device.owner, request.sequence);
            const auto known = ledger.find(key);
            require(known == ledger.end() || known->second == *report, "a report sent again is the same report");
            ledger[key] = *report;
        }

        device.outbox->acknowledge(device.outbox->made());
    }

    void exchange(Device& from, std::span<const std::uint8_t> bytes) {
        const auto offered = partial::OfferFrame::read(bytes);
        const auto answered = offered ? std::nullopt : partial::AnswerFrame::read(bytes);
        require(offered || answered, "an exchange frame decodes");
        offers += offered.has_value();
        answers += answered.has_value();
        exchange_bytes += bytes.size();

        for (auto& to : devices) {
            if (!hears(from, *to))
                continue;

            for (const auto& offer : offered ? offered->items() : std::span<const partial::OfferFrame::Offer>{}) {
                if ((!drop || !drop(from, partial::OfferFrame::tag, Kind::Accept)) && to->up())
                    powered(*to, [&] { to->play->offer(from.owner, from.type, offer, time()); });
            }

            for (const auto& answer : answered ? answered->items() : std::span<const partial::AnswerFrame::Answer>{}) {
                if ((!drop || !drop(from, partial::AnswerFrame::tag, answer.kind)) && to->up())
                    powered(*to, [&] { to->play->answer(from.owner, answer, time()); });
            }
        }
    }

    /// Runs `work` on `device`; the simulated flash failing part way through a write cuts its power.
    static void powered(Device& device, const std::function<void()>& work) {
        try {
            work();
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()) != "simulated ESP flash failure")
                throw;

            device.down();
        }
    }

    /// 100 ms: each device ticks (unless paused), gives up what is past its time, reports, advertises and exchanges.
    void step() {
        now += 100;
        game += paused ? 0 : 100;

        for (auto& device : devices) {
            if (!device->up())
                continue;

            powered(*device, [&] {
                if (!paused)
                    device->play->tick(time());

                device->play->expire(time());
                device->play->flush();
            });

            if (!device->up())
                continue;

            collect(*device);
            Bytes buffer(tet::frame_bytes);

            if (const auto frame = device->carrier->poll(now, buffer)) {
                ++adverts;

                for (auto& to : devices) {
                    if (hears(*device, *to))
                        to->carrier->receive(device->owner, std::span(buffer).first(frame->bytes), now, -30);
                }
            }

            if (!device->up())
                continue;

            if (const auto bytes = device->play->exchange(now, buffer))
                exchange(*device, std::span(buffer).first(*bytes));
        }
    }

    void run(std::uint64_t ms) {
        for (std::uint64_t i = 0; i < ms; i += 100)
            step();
    }

    void restart(Device& device) {
        device.down();
        device.boot(load, directory);
    }

    Play::Result press(Device& pack, const char* event = "buy") {
        return pack.play->input(event, time());
    }

    /// Reports kept by the root of `transaction` by `role` that ended with `ending`, the newest taken first.
    std::size_t reported(std::uint8_t transaction, Role role, Ending ending) {
        for (auto& device : devices) {
            if (device->up())
                collect(*device);
        }

        std::size_t count = 0;

        for (const auto& [key, report] : ledger)
            count += report.transaction == transaction && report.role == role && report.ending == ending;

        return count;
    }

    /// Whether `responder` accepted transaction (`initiator`, `sequence`), as its responder table says.
    bool accepted(std::uint32_t responder, std::uint32_t initiator, std::uint32_t sequence) {
        const auto* last = (*this)(responder).play->transactions().last(initiator);
        return last && last->sequence == sequence && last->accepted;
    }

    /// Whether the initiator of transaction (`initiator`, `sequence`) of type `transaction` credited the responder's
    /// legs, as it reports.
    bool credited(std::uint8_t transaction, std::uint32_t initiator, std::uint32_t sequence) const {
        const auto settled = [&](const partial::TransactionReport& report) {
            return report.transaction == transaction && report.role == Role::Initiator &&
                   report.initiator == initiator && report.sequence == sequence && report.ending == Ending::Settled;
        };

        for (const auto& [key, report] : ledger) {
            if (settled(report))
                return true;
        }

        for (const auto& device : devices) {
            if (std::ranges::any_of(device->play->reports(), settled))
                return true;
        }

        return false;
    }

    /// Settled reports of `transaction` by its initiators, kept by the root or still waiting.
    long settled(std::uint8_t transaction) {
        auto count = static_cast<long>(reported(transaction, Role::Initiator, Ending::Settled));

        for (const auto& device : devices)
            count += std::ranges::count_if(device->play->reports(), [&](const auto& report) {
                return report.transaction == transaction && report.role == Role::Initiator &&
                       report.ending == Ending::Settled;
            });

        return count;
    }

    /**
     * Sums of the fields the transactions move, reserved units counted once. Ghostbuster: `a` points (sale, loss), `b`
     * stock (sale, loss), `c` ectoplasm (trap, doubling). Barter: `a` gold and `b` gems (sell, loss), `c` coins and
     * `d` goods (swap, doubling), less what the holders' own rules made and plus what they used, as they count it.
     */
    struct Ledger {
        long a = 0, b = 0, c = 0, d = 0;
        long a0 = 0, b0 = 0, c0 = 0, d0 = 0;
    };

    /**
     * Counts every unit, whenever every device is up. Reserved units are still in the giver's field: one the receiver
     * already has (an initiator's that the responder accepted, a responder's that the initiator credited) counts on
     * the receiving side only.
     */
    Ledger count() {
        Ledger out;
        reported(sale, Role::Initiator, Ending::Settled); // Takes the newest reports first.

        for (const auto& device : devices) {
            require(device->up(), "every device is up when units are counted");
            require(device->play->reservations_consistent(), "the reservations are what the open escrows add up to");
            const auto& d = *device;

            // Units the initiator reserved that the responder already took, and the reverse.
            const auto taken = [&](std::uint8_t transaction) {
                long count = 0;

                for (const auto& escrow : d.play->transactions().escrows())
                    count += escrow.type == transaction &&
                             (escrow.role == Role::Initiator
                                  ? accepted(escrow.counterpart, escrow.initiator, escrow.sequence)
                                  : credited(transaction, escrow.initiator, escrow.sequence));

                return count;
            };

            if (directory.barter && d.type == Trader) {
                const long made = static_cast<long>(d[Earned]) - static_cast<long>(d[Spent]);
                out.a += d[Gold] - 2 * taken(sell) - made;
                out.b += d[Gems];
                out.c += d[Coins] - 2 * taken(swap) - made;
                out.d += d[Goods];
                out.a0 += 10;
                out.c0 += 10;
            } else if (directory.barter && d.type == Stall) {
                const long made = static_cast<long>(d[Made]) - static_cast<long>(d[Used]);
                out.a += d[StallGold];
                out.b += d[StallGems] - taken(sell) - made;
                out.c += d[StallCoins];
                out.d += d[StallGoods] - taken(swap) - made;
                out.b0 += 10;
                out.d0 += 10;
            } else if (d.type == Pack) {
                out.a += d[Points] - 10 * taken(sale);
                out.c += d[Trapped];
                out.a0 += 30;
            } else if (d.type == Charger) {
                out.a += d[Till];
                out.b += d[Stock] - 100 * taken(sale);
                out.b0 += 100'000;
            } else if (d.type == Ghost) {
                out.c += d[Soul] - taken(trap);
                out.c0 += 1;
            }
        }

        // A pack's own rules drain the charge it bought: what reached it is counted by its settled reports.
        if (!directory.barter)
            out.b += 100 * settled(sale);

        return out;
    }

    /// Loss never doubles a unit; doubling never loses one.
    Ledger conserve() {
        const auto counted = count();
        require(counted.a <= counted.a0 && counted.b <= counted.b0, "loss never doubles");
        require(counted.c >= counted.c0 && counted.d >= counted.d0, "doubling never loses");
        return counted;
    }

    /// Steps until `done`, at most `ms`; false if it never was.
    bool until(const std::function<bool()>& done, std::uint64_t ms = 60'000) {
        for (std::uint64_t i = 0; i < ms && !done(); i += 100)
            step();

        return done();
    }
};

/// A ghost worn down to no health beside a beaming pack: the charger beside it keeps the pack's charge up.
void wear_down(World& world, Device& pack, Device& ghost) {
    pack.sensors.button = 1;
    ++pack.sensors._version;
    require(world.until([&] { return ghost[Health] == 0; }, 40'000), "a beaming pack wears the ghost down");
}

/// The doc's normal sale: `E` with the points in escrow, `A` with till and stock moved, `O` with the charge, `F`.
void normal(const Loader& load) {
    World world(load);
    auto& pack = world.add(Pack, 10, 0);
    auto& charger = world.add(Charger, 20, 1);
    world.start();
    world.run(2000);

    require(world.press(pack) == Play::Result::Applied, "the pack buys at the open charger");
    require(pack[Points] == 30 && pack.out(Points) == 10 && pack.escrows(sale, Role::Initiator) == 1,
            "its 10 points are reserved, still in the field");
    require(pack.in(Charge) == 100, "and room for the 100 charge");
    require(pack.play->transactions().escrows()[0].counterpart == 20, "bound to the charger near it");
    require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0 && charger[Till] == 10; }),
            "the sale closes");

    require(pack[Charge] >= 140 && pack.escrows(sale, Role::Initiator) == 0, "the pack has its charge");
    require(charger[Stock] == 99'900 && charger[Till] == 10, "the charger has the points, the charge left");
    require(world.reported(sale, Role::Initiator, Ending::Settled) == 1 &&
                world.reported(sale, Role::Responder, Ending::Settled) == 1,
            "both sides report it settled");

    const auto kinds = charger.kinds();
    require(kinds.find('A') != std::string::npos && kinds.find('F') > kinds.find('A'), "the charger journals A, then F");
    require(pack.kinds().find('O') != std::string::npos, "the pack journals O");

    const auto counted = world.conserve();
    require(counted.a == counted.a0 && counted.b == counted.b0, "nothing lost when it settles");
    std::cout << "normal sale: " << world.offers << " offer and " << world.answers << " answer frames, "
              << world.exchange_bytes << " B\n";
}

/// The offer is lost: in loss mode the points stay in escrow while they meet again, and a later meeting completes
/// it; if they part past the give-up time, the points are lost. In doubling mode the ectoplasm comes back.
void offer_lost(const Loader& load) {
    {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        std::size_t dropped = 0;
        world.drop = [&](const Device&, std::uint8_t tag, Kind) {
            return tag == partial::OfferFrame::tag && dropped++ < 3;
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        require(world.until([&] { return charger[Till] == 10 && pack.escrows(sale, Role::Initiator) == 0; }),
                "the offer sent again completes the sale");
        require(dropped == 4, "three offers lost, the fourth, after 1 + 2 + 4 s, heard");
    }

    {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        world.x[10] = 100; // They part.
        world.run(give_up_ms + 1000);

        require(pack.escrows(sale, Role::Initiator) == 0 && pack[Points] == 20, "loss: the escrowed points are lost");
        require(charger[Till] == 0 && charger[Stock] == 100'000, "the charger never had them");
        require(world.reported(sale, Role::Initiator, Ending::GivenUp) == 1, "the pack reports the give-up");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 - 10, "10 points lost, none doubled");
    }

    {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& ghost = world.add(Ghost, 30, 1);
        world.add(Charger, 20, 0);
        world.start();
        world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };
        wear_down(world, pack, ghost);
        require(world.until([&] { return ghost.escrows(trap, Role::Initiator) == 1; }, 5000), "the ghost releases");
        require(ghost[Soul] == 1 && ghost.out(Soul) == 1, "its soul is reserved");
        world.x[30] = 100;
        world.run(give_up_ms + 1000);

        require(ghost[Soul] == 1 && pack[Trapped] == 0, "doubling: the ectoplasm returns to the ghost");
        const auto counted = world.conserve();
        require(counted.c == counted.c0, "nothing failed, nothing doubled");
    }
}

/// The accept is lost. Loss: the pack gives up and its points stay the charger's; a late accept gets abandoned and
/// the charger's 100 charge are lost. Doubling: the ghost takes its ectoplasm back, the pack keeps it: doubled.
void accept_lost(const Loader& load) {
    {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [](const Device& from, std::uint8_t tag, Kind kind) {
            return from.type == Charger && tag == partial::AnswerFrame::tag && kind == Kind::Accept;
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        world.run(give_up_ms + 1000);
        require(pack.escrows(sale, Role::Initiator) == 0 && pack[Points] == 20, "the pack gave up: points dropped");
        require(charger.escrows(sale, Role::Responder) == 0 || charger[Till] == 10, "the charger took the points");

        world.drop = nullptr;
        world.run(give_up_ms + 1000);
        require(charger.escrows(sale, Role::Responder) == 0 && charger[Stock] == 99'900 && charger[Till] == 10,
                "the charger's escrow is gone: the 100 charge are lost");
        require(world.reported(sale, Role::Initiator, Ending::GivenUp) == 1, "the pack reports its give-up");

        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0 - 100,
                "the points moved, the charge was lost, nothing doubled");
    }

    {
        // The offer is lost for 5 s, so the charger accepts later and gives up later than the pack.
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        const auto pressed = world.now;
        world.drop = [&](const Device& from, std::uint8_t tag, Kind kind) {
            return (tag == partial::OfferFrame::tag && world.now < pressed + 5000) ||
                   (from.type == Charger && kind == Kind::Accept && world.now < pressed + give_up_ms + 500);
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        world.run(give_up_ms + 500);
        require(pack.escrows(sale, Role::Initiator) == 0 && charger.escrows(sale, Role::Responder) == 1,
                "the pack gave up, the charger still waits");
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0; }),
                "a late accept is answered abandoned");
        require(world.reported(sale, Role::Responder, Ending::Abandoned) == 1, "the charger reports abandoned");
        require(charger[Stock] == 99'900 && charger[Till] == 10, "loss: the abandoned charge is dropped");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0 - 100, "lost, never doubled");
    }

    {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& ghost = world.add(Ghost, 30, 1);
        world.add(Charger, 20, 0);
        world.start();
        world.drop = [](const Device& from, std::uint8_t tag, Kind) {
            return from.type == Pack && tag == partial::AnswerFrame::tag;
        };
        wear_down(world, pack, ghost);
        require(world.until([&] { return pack[Trapped] == 1; }, 5000), "the pack accepts the trap");
        require(pack[Busted] == 1, "and runs its rule's action");
        require(world.until([&] { return ghost.escrows(trap, Role::Initiator) == 0; }, give_up_ms + 2000),
                "the ghost gives up");

        require(ghost[Soul] == 1 && pack[Trapped] == 1, "doubling: the ectoplasm is on both sides");
        const auto counted = world.conserve();
        require(counted.c == counted.c0 + 1, "doubled, never lost");
    }
}

/// The confirm is lost: the pack has its charge; the charger drops its escrow at its give-up time (loss: the charge
/// went to the pack, nothing lost). If they meet before, the pack confirms again.
void confirm_lost(const Loader& load) {
    {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [](const Device& from, std::uint8_t tag, Kind kind) {
            return from.type == Pack && tag == partial::AnswerFrame::tag && kind == Kind::Confirm;
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        require(world.until([&] { return pack.escrows(sale, Role::Initiator) == 0; }), "the pack settles");
        require(charger.escrows(sale, Role::Responder) == 1, "the charger waits for the confirm");
        world.run(give_up_ms + 1000);

        require(charger.escrows(sale, Role::Responder) == 0 && charger[Stock] == 99'900, "loss: it drops the escrow");
        require(world.reported(sale, Role::Responder, Ending::GivenUp) == 1, "and reports the give-up");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0, "nothing lost, nothing doubled");
    }

    {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        std::size_t dropped = 0;
        world.drop = [&](const Device& from, std::uint8_t tag, Kind kind) {
            return from.type == Pack && tag == partial::AnswerFrame::tag && kind == Kind::Confirm && dropped++ < 2;
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        require(world.until([&] { return charger[Till] == 10 && charger.escrows(sale, Role::Responder) == 0; }),
                "the accept sent again gets the confirm again");
        require(world.reported(sale, Role::Responder, Ending::Settled) == 1 && dropped == 3,
                "the charger settles on the third confirm");
    }
}

/// A refusal (the charger closed): `A` refused, refuse, `O` refused, the points back.
void refusal(const Loader& load) {
    World world(load);
    auto& pack = world.add(Pack, 10, 0);
    auto& charger = world.add(Charger, 20, 1);
    world.start();
    world.run(2000);

    require(world.press(pack) == Play::Result::Applied, "the pack buys while the charger is open");
    require(charger.play->input("close", world.time()) == Play::Result::Applied, "the charger closes at once");
    require(world.until([&] { return pack.escrows(sale, Role::Initiator) == 0; }), "the sale ends");

    require(pack[Points] == 30 && charger[Till] == 0 && charger[Stock] == 100'000, "refused: the points are back");
    require(world.reported(sale, Role::Initiator, Ending::Refused) == 1 &&
                world.reported(sale, Role::Responder, Ending::Refused) == 1,
            "both sides report the refusal");
    world.conserve();
}

/// Restarts at every step: each record is durable before the frame that depends on it, so a restarted side replays
/// to where it was and sends again; the other side's tables turn what it sends into duplicates.
void restarts(const Loader& load) {
    // `phase` 0: the pack restarts after its E, before the offer; 1: the charger after its A, before the accept; 2:
    // the pack after its O, before the confirm.
    for (int phase = 0; phase < 3; ++phase) {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        bool once = true;
        world.drop = [&](const Device& from, std::uint8_t tag, Kind kind) {
            const auto hit = (phase == 0 && tag == partial::OfferFrame::tag) ||
                             (phase == 1 && from.type == Charger && kind == Kind::Accept) ||
                             (phase == 2 && from.type == Pack && kind == Kind::Confirm);
            return hit && once;
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        world.run(300);
        once = false;
        world.restart(phase == 1 ? charger : pack);
        require(world.until([&] {
                    return charger.escrows(sale, Role::Responder) == 0 && pack.escrows(sale, Role::Initiator) == 0 &&
                           charger[Till] == 10;
                }),
                "the restarted side picks up where it was");

        require(pack[Points] == 20 && charger[Stock] == 99'900 && charger[Till] == 10, "settled exactly once");
        require(world.reported(sale, Role::Initiator, Ending::Settled) == 1 &&
                    world.reported(sale, Role::Responder, Ending::Settled) == 1,
                "each side reports once");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0, "nothing lost or doubled");
    }

    // A torn `A` record: the charger's flash fails part way through it. Chronicler drops it, the offer did not
    // happen, and the offer sent again after the restart settles the sale.
    for (int writes = 0; writes < 4; ++writes) {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        charger.flash.writes_until_failure = writes;
        world.run(200);
        require(!charger.up() || charger.play->full() || charger[Till] == 10,
                "the power was cut, the write failed, or it went through first");
        charger.flash.writes_until_failure = -1;
        world.restart(charger);
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0 && charger[Till] == 10; }),
                "the sale settles after the torn record");
        require(charger[Stock] == 99'900 && pack[Points] == 20, "exactly once");
        world.conserve();
    }
}

/// Two packs at one charger are two transactions; a pack's second sale with the same charger waits for the first;
/// each reserves its points and room for its charge, so a third finds no room for its charge.
void neighbors(const Loader& load) {
    World world(load);
    auto& a = world.add(Pack, 10, 0);
    auto& b = world.add(Pack, 11, 2);
    auto& charger = world.add(Charger, 20, 1);
    world.start();
    world.run(2000);

    require(a[Charge] + 200 <= 360 && a[Charge] + 300 > 360, "a has room for two sales' charge, not three");
    require(world.press(a) == Play::Result::Applied && world.press(b) == Play::Result::Applied, "both buy");
    require(world.press(a) == Play::Result::Applied, "a buys once more");
    require(a.escrows(sale, Role::Initiator) == 2 && a[Points] == 30 && a.out(Points) == 20 && a.in(Charge) == 200,
            "two sales of a reserve 20 points and room for 200 charge");
    require(world.press(a) == Play::Result::Refused, "its guard holds, but no room is left for a third sale's charge");

    const auto& first = a.play->transactions().escrows()[0];
    const auto& second = a.play->transactions().escrows()[1];
    require(a.play->transactions().first_with(first) && !a.play->transactions().first_with(second),
            "only a's oldest sale with the charger is offered");
    require(world.until([&] {
                return charger[Till] == 30 && charger.escrows(sale, Role::Responder) == 0 &&
                       a.escrows(sale, Role::Initiator) == 0;
            }),
            "three sales close, a's in order");

    require(a[Points] == 10 && a.out(Points) == 0 && a.in(Charge) == 0, "a's points went, its room filled");
    require(world.reported(sale, Role::Initiator, Ending::Abandoned) == 0, "the room was reserved: none abandoned");
    const auto counted = world.conserve();
    require(counted.a == counted.a0 && counted.b == counted.b0, "nothing lost or doubled");
}

/// While paused, offers, answers, confirms and give-ups go on; game time stands still, so nothing comes due.
void pause(const Loader& load) {
    World world(load);
    auto& pack = world.add(Pack, 10, 0);
    auto& charger = world.add(Charger, 20, 1);
    world.start();
    world.run(2000);

    require(world.press(pack) == Play::Result::Applied, "the pack buys");
    world.paused = true;
    require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0 && charger[Till] == 10; }, 10'000),
            "the sale settles while paused");

    world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };
    world.paused = false;
    require(world.press(pack) == Play::Result::Applied, "the pack buys again");
    world.paused = true;
    world.run(give_up_ms * 2);
    require(pack.escrows(sale, Role::Initiator) == 1, "no give-up while game time stands still");
    world.paused = false;
    world.run(give_up_ms + 500);
    require(pack.escrows(sale, Role::Initiator) == 0, "it gives up once game time has passed its time");
}

/// A new run drops every escrow and table with the run's state.
void new_run(const Loader& load) {
    World world(load);
    auto& pack = world.add(Pack, 10, 0);
    world.add(Charger, 20, 1);
    world.start();
    world.run(2000);
    world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };

    require(world.press(pack) == Play::Result::Applied, "the pack buys");
    require(pack.escrows(sale, Role::Initiator) == 1, "in escrow");
    pack.down();
    pack.boot(load, world.directory, true, 6);
    require(pack.play->transactions().escrows().empty() && pack[Points] == 30, "a new run starts with nothing open");
}

/// Offers from initiators that are never heard (so nothing is sent again but owed answers), straight to a charger.
struct Offers {
    World& world;
    Device& charger;
    std::uint32_t game = 0;

    partial::OfferFrame::Offer offer(std::uint32_t sequence, std::uint32_t give_up) const {
        return {.responder = charger.owner, .sequence = sequence, .type = sale, .give_up = give_up};
    }

    Play::Result send(std::uint32_t from, std::uint32_t sequence, std::optional<std::uint32_t> give_up = {}) {
        return charger.play->offer(from, Pack, offer(sequence, give_up.value_or(world.game + give_up_ms)),
                                   world.time());
    }

    /// The answers the charger owes, in the next frame it sends.
    std::vector<partial::AnswerFrame::Answer> owed() {
        Bytes buffer(tet::frame_bytes);
        const auto bytes = charger.play->exchange(world.now, buffer);

        if (!bytes || buffer[0] != partial::AnswerFrame::tag)
            return {};

        const auto frame = partial::AnswerFrame::read(std::span(buffer).first(*bytes));
        return {frame->items().begin(), frame->items().end()};
    }
};

/// The responder table: a duplicate offer gets the stored answer, an older one stale; a full table answers busy
/// until an entry's give-up time has passed; a late offer is refused. The escrow ring: a fifth escrow gives up the
/// oldest, journaled and reported as a give-up. All of it replays exactly.
void tables(const Loader& load) {
    World world(load);
    auto& charger = world.add(Charger, 20, 0);

    for (std::uint32_t owner = 10; owner < 16; ++owner)
        world.add(Pack, owner, 100);

    charger.initiators = 5;
    world.start();
    Offers offers{world, charger};

    require(offers.send(10, 4) == Play::Result::Applied, "an offer is accepted");
    require(offers.send(10, 4) == Play::Result::Ignored, "a duplicate journals nothing");
    require(offers.send(10, 3) == Play::Result::Ignored, "an older one neither");
    auto owed = offers.owed();
    require(owed.size() == 2 && owed[0].kind == Kind::Accept && owed[1].kind == Kind::Stale,
            "the duplicate gets the stored accept, the older one stale");
    require(charger[Till] == 10 && charger.escrows(sale, Role::Responder) == 1, "accepted once");

    for (std::uint32_t owner = 11; owner < 14; ++owner)
        require(offers.send(owner, 1) == Play::Result::Applied, "more initiators");

    require(charger.escrows(sale, Role::Responder) == 4, "the escrow ring is full");
    require(offers.send(14, 1) == Play::Result::Applied, "a fifth accept");
    require(charger.escrows(sale, Role::Responder) == 4 &&
                charger.play->transactions().find(Role::Responder, 10, 4) == nullptr,
            "gives up the oldest escrow for its slot");
    world.run(100);
    require(world.reported(sale, Role::Responder, Ending::GivenUp) == 1, "reported as a give-up");
    require(charger.kinds().find('F') != std::string::npos, "journaled as F");
    require(charger.play->transactions().resolved().size() == 5, "the responder table is full");

    require(offers.send(15, 1) == Play::Result::Ignored, "a sixth initiator finds no entry whose time has passed");
    owed = offers.owed();
    require(owed.size() == 1 && owed[0].kind == Kind::Busy, "it is answered busy");

    world.run(give_up_ms + 100);
    require(charger.escrows(sale, Role::Responder) == 0, "every escrow was given up");
    require(world.reported(sale, Role::Responder, Ending::GivenUp) == 5, "and reported");
    require(offers.send(15, 1) == Play::Result::Applied, "once entries have expired, the busy initiator is taken");
    require(offers.send(10, 5, world.game) == Play::Result::Applied, "a late offer is journaled");
    owed = offers.owed();
    require(!owed.empty() && owed.back().kind == Kind::Refuse && charger[Till] == 60, "and refused");

    const auto counted = world.count();
    require(counted.a == counted.a0 + 60, "the initiators are not playing: the till holds their 60 points");
    require(counted.b == counted.b0 - 500, "five escrows given up: loss drops their charge");

    // The tables replay exactly.
    const std::vector escrows(charger.play->transactions().escrows().begin(),
                              charger.play->transactions().escrows().end());
    const std::vector resolved(charger.play->transactions().resolved().begin(),
                               charger.play->transactions().resolved().end());
    const auto state = charger.play->state();
    world.restart(charger);
    require(std::ranges::equal(escrows, charger.play->transactions().escrows(),
                               [](const auto& a, const auto& b) { return a.same(b); }),
            "replay restores the escrows");
    require(std::ranges::equal(resolved, charger.play->transactions().resolved()), "and the responder table");
    require(charger.play->state() == state, "and the state");
    require(offers.send(15, 1) == Play::Result::Ignored, "a duplicate after the restart");
    owed = offers.owed();
    require(!owed.empty() && owed.front().kind == Kind::Accept, "gets the stored accept");
}

/// A `P` snapshot carries the escrows and tables: a restart after one replays only what follows it.
void snapshots(const Loader& load) {
    World world(load);
    auto& charger = world.add(Charger, 20, 0);
    world.add(Pack, 10, 100);
    world.add(Pack, 11, 100);
    world.start();
    Offers offers{world, charger};

    require(offers.send(10, 1) == Play::Result::Applied && offers.send(11, 1) == Play::Result::Applied, "two escrows");

    for (int i = 0; i < 150; ++i) {
        require(charger.play->input("close", world.time()) == Play::Result::Applied, "closes");
        require(charger.play->input("open", world.time()) == Play::Result::Applied, "opens");
    }

    require(charger.kinds().find('P') != std::string::npos, "the charger wrote a snapshot");
    const std::vector escrows(charger.play->transactions().escrows().begin(),
                              charger.play->transactions().escrows().end());
    const std::vector resolved(charger.play->transactions().resolved().begin(),
                               charger.play->transactions().resolved().end());
    const auto state = charger.play->state();
    world.restart(charger);
    require(charger.play->replayed() < 100, "boot replays from the snapshot");
    require(std::ranges::equal(escrows, charger.play->transactions().escrows(),
                               [](const auto& a, const auto& b) { return a.same(b); }),
            "the snapshot restores the escrows");
    require(std::ranges::equal(resolved, charger.play->transactions().resolved()), "and the responder table");
    require(charger.play->state() == state, "and the state");
    require(offers.send(11, 1) == Play::Result::Ignored, "a duplicate is still a duplicate");
}

/**
 * Seeds of a randomized run: 3 packs, 2 chargers and 2 ghosts walk a line; frames are lost, links cut, devices
 * restarted, and packs buy and fire at random. Whenever every device is up, loss never doubled and doubling never
 * lost; after the network heals, every escrow has ended and every ending is reported by both sides.
 */
void property(const Loader& load, unsigned seeds) {
    long lost_points = 0, lost_stock = 0, doubled = 0, settled = 0, transactions = 0;
    std::size_t frames = 0, bytes = 0;

    for (unsigned seed = 1; seed <= seeds; ++seed) {
        World world(load);
        world.rng.seed(seed);
        std::mt19937 rng(seed * 7919);
        world.add(Pack, 10, 0);
        world.add(Pack, 11, 3);
        world.add(Pack, 12, 6);
        world.add(Charger, 20, 2);
        world.add(Charger, 21, 7);
        world.add(Ghost, 30, 1);
        world.add(Ghost, 31, 5);
        world.start();
        world.loss = std::uniform_real_distribution<double>(0, 0.4)(rng);
        std::map<std::uint32_t, std::uint64_t> back; // Down devices, when they boot again.

        for (int t = 0; t < 4000; ++t) {
            for (auto& device : world.devices) {
                const auto roll = rng() % 1000;
                auto& at = world.x[device->owner];

                if (roll < 20)
                    at = std::clamp(at + (rng() % 2 ? 1 : -1), 0, 16);

                if (!device->up()) {
                    if (back[device->owner] <= world.now)
                        device->boot(load, world.directory);

                    continue;
                }

                if (roll >= 990) {
                    device->down();
                    back[device->owner] = world.now + 100 * (rng() % 50);
                    continue;
                }

                if (device->type == Pack && roll >= 900 && roll < 915)
                    world.press(*device);

                if (device->type == Pack && roll >= 800 && roll < 810) {
                    device->sensors.button = !device->sensors.button;
                    ++device->sensors._version;
                }
            }

            if (rng() % 200 == 0) {
                const auto a = 10 + rng() % 3, b = 20 + rng() % 2;
                world.cut.insert({a, b});
                world.cut.insert({b, a});
            }

            if (rng() % 300 == 0)
                world.cut.clear();

            world.step();

            if (std::ranges::all_of(world.devices, [](const auto& device) { return device->up(); }))
                world.conserve();
        }

        // Heal: everyone up, together, nothing lost; open transactions end by settling or by their give-up time.
        for (auto& device : world.devices) {
            if (!device->up())
                device->boot(load, world.directory);

            world.x[device->owner] = 0;
            device->sensors.button = 0;
            ++device->sensors._version;
        }

        world.cut.clear();
        world.loss = 0;
        require(world.until(
                    [&] {
                        return std::ranges::all_of(world.devices, [](const auto& device) {
                            return device->play->transactions().escrows().empty() && device->play->reports().empty();
                        });
                    },
                    3 * give_up_ms),
                "every escrow ends once the network heals");
        world.run(2000);

        const auto counted = world.conserve();
        lost_points += counted.a0 - counted.a;
        lost_stock += counted.b0 - counted.b;
        doubled += counted.c - counted.c0;

        // Each transaction is reported by its initiator, and by its responder if an offer reached it.
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> sides;

        for (const auto& [key, report] : world.ledger) {
            sides[{report.initiator, report.sequence}] += report.role == Role::Initiator ? 1 : 2;
            settled += report.role == Role::Initiator && report.ending == Ending::Settled;
        }

        for (const auto& [id, mask] : sides)
            require(mask == 1 || mask == 3, "every transaction has one initiator report and at most one responder's");

        transactions += static_cast<long>(sides.size());
        frames += world.offers + world.answers;
        bytes += world.exchange_bytes;
    }

    std::cout << "property: " << seeds << " seeds, " << transactions << " transactions, " << settled
              << " settled; lost " << lost_points << " points and " << lost_stock << " charge (loss), doubled "
              << doubled << " ectoplasm (doubling), none the other way; " << frames << " exchange frames, " << bytes
              << " B\n";
}

/// A trader beside a stall in the barter test game, two seconds in, so that each hears the other.
struct Barter {
    World world;
    Device& trader;
    Device& stall;

    explicit Barter(const Loader& load)
        : world(load, true), trader(world.add(Trader, 10, 0)), stall(world.add(Stall, 20, 1)) {
        world.start();
        world.run(2000);
    }

    void press(Device& device, const char* event, std::size_t times = 1) {
        for (std::size_t i = 0; i < times; ++i)
            require(world.press(device, event) == Play::Result::Applied, event);
    }
};

/**
 * The gap reservations close. Units that left a field into escrow came back on a refund only up
 * to the field's maximum, so a doubling transaction whose holder's own rules filled the field meanwhile lost them.
 * Now they never leave: the holder's rule fills only the room there is, and the give-up adds nothing back.
 */
void refund_at_maximum(const Loader& load) {
    Barter b(load);
    auto& world = b.world;
    auto& trader = b.trader;
    b.press(trader, "earn", 8);
    world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };

    b.press(trader, "swap");
    require(trader[Coins] == 18 && trader.out(Coins) == 2, "the swap reserves 2 of the trader's 18 coins");
    b.press(trader, "earn", 2);
    require(trader[Coins] == 20, "the trader's own rule fills the field to its maximum");
    require(world.press(trader, "earn") == Play::Result::Refused, "and no further");

    world.run(give_up_ms + 1000);
    require(trader.escrows(swap, Role::Initiator) == 0 && trader[Coins] == 20 && trader.out(Coins) == 0,
            "doubling: the give-up drops the reservation; nothing is added back, so nothing stops at the maximum");
    require(world.reported(swap, Role::Initiator, Ending::GivenUp) == 1, "reported as a give-up");
    const auto counted = world.conserve();
    require(counted.c == counted.c0 && counted.d == counted.d0, "no coin lost");
}

/**
 * The holder's own rules cannot spend reserved units: `subtract` fails, and a merged tick's `subtractClamped` stops at
 * the declared minimum plus the reserve, the same in replay. A guard that reads the whole value still holds.
 */
void reserved_units(const Loader& load) {
    Barter b(load);
    auto& world = b.world;
    auto& trader = b.trader;
    auto& stall = b.stall;
    world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };

    b.press(trader, "swap");
    require(trader[Coins] == 10 && trader.out(Coins) == 2 && trader.in(Goods) == 1,
            "the swap reserves 2 coins and room for a good");
    b.press(trader, "spend", 8);
    require(trader[Coins] == 2 && trader[Gold] == 2, "the rules spend what is not reserved");
    require(world.press(trader, "spend") == Play::Result::Refused,
            "its guard reads 2 coins and holds, but the subtract may not spend the 2 reserved");
    require(trader[Coins] == 2 && trader[Spent] == 8, "nothing spent");

    b.press(trader, "earn", 6);
    b.press(trader, "leak");
    world.run(5000);
    require(trader[Coins] == 2, "the drip's subtractClamped stops at the 2 reserved, not at 0");
    b.press(trader, "seal");
    require(trader.kinds().find('C') != std::string::npos, "the drips merged into a C record");

    const auto state = trader.play->state();
    const auto reserved = trader.play->reserved();
    world.restart(trader);
    require(trader.play->state() == state && trader.play->reserved() == reserved, "replay equals live");

    world.drop = nullptr;
    require(world.until([&] {
                return trader.escrows(swap, Role::Initiator) == 0 && stall.escrows(swap, Role::Responder) == 0;
            }),
            "the swap settles");
    require(trader[Coins] == 0 && trader[Goods] == 1 && stall[StallCoins] == 2 && stall[StallGoods] == 9,
            "the reserved coins went to the stall, its good to the trader");
    const auto counted = world.count();
    require(counted.c == counted.c0 - 6 && counted.d == counted.d0,
            "the drip took 6 coins, which the rules do not count; the swap lost or doubled nothing");
}

/**
 * The holder's own rules cannot fill reserved room: a merged tick's `addClamped` stops at the declared maximum, or with
 * an open swap at the maximum less the room reserved for its good, the same in replay.
 */
void reserved_room(const Loader& load) {
    {
        Barter b(load);
        auto& trader = b.trader;
        b.press(trader, "tap");
        b.world.run(5000);
        require(trader[Goods] == 1000, "the pour's addClamped stops at the maximum: 300, 600, 900, then 1000");
        b.press(trader, "untap");
        require(trader.kinds().find('C') != std::string::npos, "the pours merged into a C record");

        const auto state = trader.play->state();
        b.world.restart(trader);
        require(trader.play->state() == state, "replay equals live");
    }

    Barter b(load);
    auto& world = b.world;
    auto& trader = b.trader;
    auto& stall = b.stall;
    world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };

    b.press(trader, "swap");
    require(trader.in(Goods) == 1, "the swap reserves room for a good");
    b.press(trader, "tap");
    world.run(5000);
    require(trader[Goods] == 999, "the pour's addClamped stops below the room reserved, not at 1000");
    b.press(trader, "untap");
    require(trader.kinds().find('C') != std::string::npos, "the pours merged into a C record");

    const auto state = trader.play->state();
    const auto reserved = trader.play->reserved();
    world.restart(trader);
    require(trader.play->state() == state && trader.play->reserved() == reserved, "replay equals live");

    world.drop = nullptr;
    require(world.until([&] {
                return trader.escrows(swap, Role::Initiator) == 0 && stall.escrows(swap, Role::Responder) == 0;
            }),
            "the swap settles");
    require(trader[Goods] == 1000 && trader.in(Goods) == 0 && stall[StallGoods] == 9,
            "the stall's good fills the room reserved for it");
    const auto counted = world.count();
    require(counted.d == counted.d0 + 999 && counted.c == counted.c0,
            "the pour made 999 goods, which the rules do not count; the swap lost or doubled nothing");
}

/**
 * The confirm is lost in a transaction with legs both ways. Doubling (`swap`): the trader has the good, the stall
 * keeps its reserved good past its give-up time, which its own rules could not spend: doubled, never lost. Loss
 * (`sell`): the stall's gem vanishes at its give-up time; the trader has it: nothing lost or doubled.
 */
void confirm_lost_both_ways(const Loader& load) {
    for (const auto type : {swap, sell}) {
        Barter b(load);
        auto& world = b.world;
        auto& trader = b.trader;
        auto& stall = b.stall;
        const auto doubling = type == swap;
        const auto given = doubling ? StallGoods : StallGems;
        world.drop = [](const Device& from, std::uint8_t tag, Kind kind) {
            return from.type == Trader && tag == partial::AnswerFrame::tag && kind == Kind::Confirm;
        };

        b.press(trader, doubling ? "swap" : "sell");
        require(world.until([&] { return trader.escrows(type, Role::Initiator) == 0; }), "the trader settles");
        require(trader[doubling ? Coins : Gold] == 8 && trader[doubling ? Goods : Gems] == 1,
                "and has the stall's unit");
        require(stall.escrows(type, Role::Responder) == 1 && stall[given] == 10 && stall.out(given) == 1,
                "the stall waits for the confirm with its unit reserved");

        b.press(stall, "use", 9);
        require(world.press(stall, "use") == Play::Result::Refused, "its own rules cannot spend the reserved unit");
        world.run(give_up_ms + 1000);
        require(stall.escrows(type, Role::Responder) == 0 && stall.out(given) == 0, "the stall gives up");
        require(world.reported(type, Role::Responder, Ending::GivenUp) == 1, "and reports it");

        const auto counted = world.conserve();

        if (doubling) {
            require(stall[given] == 1, "doubling: the stall keeps its good");
            require(counted.c == counted.c0 && counted.d == counted.d0 + 1, "the good doubled, never lost");
        } else {
            require(stall[given] == 0, "loss: the stall's gem vanishes, as the trader has it");
            require(counted.a == counted.a0 && counted.b == counted.b0, "nothing lost or doubled");
        }
    }
}

/**
 * Seeds of a randomized barter run: 3 traders and 2 stalls walk a line; frames are lost, links cut, devices
 * restarted; traders swap, sell, earn and spend, stalls make and use, at random, so the holders' own rules add to and
 * take from the fields their open transactions reserve. Whenever every device is up the doubling legs lost nothing and
 * the loss legs doubled nothing; after the network heals every escrow has ended.
 */
void barter_property(const Loader& load, unsigned seeds) {
    long lost_gold = 0, lost_gems = 0, doubled_coins = 0, doubled_goods = 0, transactions = 0, settled = 0;
    long refused_spends = 0;
    std::map<std::uint8_t, long> by_type;

    for (unsigned seed = 1; seed <= seeds; ++seed) {
        World world(load, true);
        world.rng.seed(seed);
        std::mt19937 rng(seed * 104'729);
        world.add(Trader, 10, 0);
        world.add(Trader, 11, 3);
        world.add(Trader, 12, 6);
        world.add(Stall, 20, 2);
        world.add(Stall, 21, 5);
        world.start();
        world.loss = std::uniform_real_distribution<double>(0, 0.4)(rng);
        std::map<std::uint32_t, std::uint64_t> back;

        for (int t = 0; t < 3000; ++t) {
            for (auto& device : world.devices) {
                const auto roll = rng() % 1000;
                auto& at = world.x[device->owner];

                if (roll < 20)
                    at = std::clamp(at + (rng() % 2 ? 1 : -1), 0, 8);

                if (!device->up()) {
                    if (back[device->owner] <= world.now)
                        device->boot(load, world.directory);

                    continue;
                }

                if (roll >= 992) {
                    device->down();
                    back[device->owner] = world.now + 100 * (rng() % 50);
                    continue;
                }

                const char* event = nullptr;

                if (device->type == Trader)
                    event = roll >= 900 && roll < 912   ? "swap"
                            : roll >= 912 && roll < 924 ? "sell"
                            : roll >= 924 && roll < 950 ? "earn"
                            : roll >= 950 && roll < 976 ? "spend"
                                                        : nullptr;
                else
                    event = roll >= 924 && roll < 950 ? "make" : roll >= 950 && roll < 976 ? "use" : nullptr;

                if (event) {
                    // A spend whose guard holds on the whole value, refused only because the units are reserved.
                    const auto& d = *device;
                    const auto reserved = std::string_view(event) == "spend"
                                              ? d[Coins] >= 1 && d[Gold] >= 1
                                              : std::string_view(event) == "use" && d[StallGoods] >= 1 &&
                                                    d[StallGems] >= 1;
                    const auto result = world.press(*device, event);
                    refused_spends += reserved && result == Play::Result::Refused;
                }
            }

            if (rng() % 200 == 0) {
                const auto a = 10 + rng() % 3, b = 20 + rng() % 2;
                world.cut.insert({a, b});
                world.cut.insert({b, a});
            }

            if (rng() % 300 == 0)
                world.cut.clear();

            world.step();

            if (std::ranges::all_of(world.devices, [](const auto& device) { return device->up(); }))
                world.conserve();
        }

        for (auto& device : world.devices) {
            if (!device->up())
                device->boot(load, world.directory);

            world.x[device->owner] = 0;
        }

        world.cut.clear();
        world.loss = 0;
        require(world.until(
                    [&] {
                        return std::ranges::all_of(world.devices, [](const auto& device) {
                            return device->play->transactions().escrows().empty() && device->play->reports().empty();
                        });
                    },
                    3 * give_up_ms),
                "every escrow ends once the network heals");
        world.run(2000);

        const auto counted = world.conserve();
        lost_gold += counted.a0 - counted.a;
        lost_gems += counted.b0 - counted.b;
        doubled_coins += counted.c - counted.c0;
        doubled_goods += counted.d - counted.d0;

        for (const auto& device : world.devices)
            require(device->play->reserved() == Play::Reserve{}, "no reservation outlives its escrow");

        std::map<std::pair<std::uint32_t, std::uint32_t>, int> sides;

        for (const auto& [key, report] : world.ledger) {
            sides[{report.initiator, report.sequence}] += report.role == Role::Initiator ? 1 : 2;

            if (report.role == Role::Initiator) {
                settled += report.ending == Ending::Settled;
                ++by_type[report.transaction];
            }
        }

        for (const auto& [id, mask] : sides)
            require(mask == 1 || mask == 3, "every transaction has one initiator report and at most one responder's");

        transactions += static_cast<long>(sides.size());
    }

    std::cout << "barter property: " << seeds << " seeds, " << transactions << " transactions (" << by_type[swap]
              << " swaps, doubling; " << by_type[sell] << " sells, loss), " << settled << " settled, "
              << refused_spends << " own spends refused for reserved units; doubling lost 0 and doubled "
              << doubled_coins << " coins and " << doubled_goods << " goods; loss doubled 0 and lost " << lost_gold
              << " gold and " << lost_gems << " gems\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc >= 3, "usage: partial_transaction_tests <ghostbuster/package.bin> <barter/package.bin> [seeds]");

    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    tet::Library library(&cache_a, &cache_b);
    const auto put = [&](const char* path) {
        std::ifstream input(path, std::ios::binary);
        return library.put(Bytes{std::istreambuf_iterator<char>(input), {}});
    };
    const auto id = put(argv[1]);
    const auto barter_id = put(argv[2]);
    const auto index = tet::decode_package_index(library.package_source(id));
    const auto barter_index = tet::decode_package_index(library.package_source(barter_id));
    const Loader load = [&](std::size_t class_index) {
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };
    const Loader barter = [&](std::size_t class_index) {
        return bayou::load_class<bayou::SessionGame>(barter_index, library.package_code(barter_id), class_index,
                                                     barter_index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    require(index.classes[Charger].name == "charger" && index.classes[Ghost].name == "ghost" &&
                index.classes[Pack].name == "pack",
            "the example's class order");
    require(barter_index.classes[Stall].name == "stall" && barter_index.classes[Trader].name == "trader",
            "the barter game's class order");

    std::cout << "transaction tables: " << partial::Transactions::bytes(0) << " B and "
              << sizeof(partial::Transactions::Resolved) << " B an initiator; "
              << (bayou::device_limits::transaction_bytes - partial::Transactions::bytes(0)) /
                     sizeof(partial::Transactions::Resolved)
              << " initiators fit " << bayou::device_limits::transaction_bytes << " B\n";

    normal(load);
    offer_lost(load);
    accept_lost(load);
    confirm_lost(load);
    refusal(load);
    restarts(load);
    neighbors(load);
    pause(load);
    new_run(load);
    tables(load);
    snapshots(load);

    refund_at_maximum(barter);
    reserved_units(barter);
    reserved_room(barter);
    confirm_lost_both_ways(barter);

    const auto seeds = argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 20;
    const auto started = std::chrono::steady_clock::now();
    property(load, seeds);
    barter_property(barter, seeds);
    std::cout << "property took "
              << std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count()
              << " s\n";
    std::cout << "partial-root transactions passed\n";
}
