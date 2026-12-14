// Transactions between neighbors in games with a partial root, on the partial-packs example's `sale` (assumeFailed: a
// pack buys 100 charge for 10 points at a charger) and `trap` (assumeSucceeded: a ghost hands a pack its ectoplasm).
// Every scenario of docs/architecture.md, asserted by counts of what each side made: all of its part or none, by its
// ending and mode, so units are lost or doubled only where one side made its part and the other did not; reboots,
// which abandon open transactions but for a giving responder's held part, which a boot ends given up, torn records and
// snapshots mid-transaction; the escrow ring and the responder table. Then reservations against the holders' own rules
// on the barter test game (ts/games/barter: `swap`, assumeSucceeded, and `sell`, assumeFailed, each writing in both
// halves): an event that would eat into one is refused, clamps included; a `tip` that moves as many coins as its offer
// says, over the radio. One randomized harness runs both games with frame loss, partitions, walking and restarts.

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/device_view.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/record_uplink.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/transactions.hpp"

#include <algorithm>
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

/// The partial-packs example's codes: class indexes charger 0, ghost 1, pack 2; the advertised `open` and
/// `beam`; each class's state words in name order; the transactions; the game's `shots`.
constexpr std::size_t Charger = 0, Ghost = 1, Pack = 2;
constexpr std::uint32_t open_code = 0x10001, beam_code = 0x30001, shots = 0x50002;
enum PackWord : std::size_t { Beam, Busted, Cell, Charge, Points, Shielded, Shots, Trapped };
enum ChargerWord : std::size_t { Open, Stock, Till };
enum GhostWord : std::size_t { Health, Soul };
constexpr std::uint8_t trap = 1, sale = 2; // Coded in the order the classes are read.
constexpr std::uint32_t give_up_ms = 20'000;

/// The barter test game's codes: class indexes stall 0, trader 1; each class's state words in name order;
/// the transactions; the stall's advertised `open`.
constexpr std::size_t Stall = 0, Trader = 1;
enum StallWord : std::size_t { StallCoins, StallGems, StallGold, StallGoods, Made, StallOpen, Used };
enum StallZWord : std::size_t { ZPrice = 7, ZStock, ZBuyer, ZRang, ZSeen, ZShut, ZSold }; // By name.
enum TraderWord : std::size_t { Coins, Earned, Gems, Gold, Goods, Leaking, Spent, Tapped, Tip, Wealth, Bid, Who, Key };
constexpr std::uint8_t mix = 3, sell = 5, swap = 6, tip = 7, vend = 8, ward = 9, quote = 13, stock = 14, keep = 15,
                       kept = 16; // Coded in the order the rules are read, by name.
constexpr std::uint32_t stall_open_code = 0x10006;

/// The teammates test game's codes: its one class, its state words in name order, and its one transaction.
constexpr std::size_t Teammate = 0;
enum TeammateWord : std::size_t { Given, TeamGold, Got, TeamOpen };
constexpr std::uint8_t give = 1;

using Loader = std::function<std::unique_ptr<bayou::SessionGame>(std::size_t)>;

/// Who plays which class, by owner id, which is also the device's MAC.
struct Directory final {
    std::map<bricks::tet::DeviceId, std::size_t> classes;
    bool barter = false; ///< The barter test game, not partial-packs.
    bool same = false;   ///< The teammates test game: players trade with each other.
    std::vector<std::vector<partial::Neighborhood::Field>> fields; ///< By class index: what its beacon carries.



    /// Learns what class `type`'s beacon carries, as the package would list it: its neighborhood fields in order.
    void learn(std::size_t type, const bayou::SessionGame& game) {
        fields.resize(std::max(fields.size(), type + 1));
        fields[type].clear();

        for (std::size_t i = 0; i < game.field_count(); ++i) {
            if (game.field(i).scope == bayou::FieldScope::Neighborhood)
                fields[type].push_back({.code = game.field(i).code, .width = game.placement(i).width, .min = 0});
        }
    }

    /// Devices of the classes `type` hears: packs hear chargers and ghosts, the others packs; traders and stalls hear
    /// each other. Responders hear their initiators here, as one that read them would, so resends wait for them.
    std::size_t heard(std::size_t type) const {
        std::size_t count = 0;

        for (const auto& [owner, other] : classes) {
            if (same)
                ++count;
            else if (barter)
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
            if (same)
                ++count;
            else if (barter)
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
    bool full = false;          ///< Under a full root: its records go out through `records`, not the outbox.
    std::unique_ptr<partial::RecordUplink> records;

    Device(std::size_t type, std::uint32_t owner) : type(type), owner(owner) {}

    bool up() const {
        return play != nullptr;
    }

    /// Boots with the session going on, or starts session `session` on a fresh journal.
    void boot(const Loader& load, const Directory& directory, bool fresh = false, std::uint32_t session = 5) {
        play.reset();
        game = load(type);
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_session(Bytes{static_cast<std::uint8_t>(session)}), "a session starts");

        partial::Neighborhood::Plan plan{.capacity = directory.heard(type),
                                         .leave_ms = {0, 0, 0, 0},
                                         .fields = directory.fields,
                                         .thresholds = {.touch = -34, .near = -42}};

        if (directory.same)
            plan.leave_ms = {4000};
        else if (directory.barter)
            plan.leave_ms = type == Trader ? std::vector<std::uint32_t>{4000, 0}
                                           : std::vector<std::uint32_t>{0, 4000};
        else if (type == Pack)
            plan.leave_ms = {4000, 4000, 0};
        else
            plan.leave_ms = {0, 0, 4000};

        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{3}; }, slots,
                                                          partial::StateCarrier::Plan{.class_index = static_cast<std::uint8_t>(type),
                                                                                      .advertise_ms = 1000,
                                                                                      .neighbors = plan});
        outbox = std::make_unique<partial::Outbox>();
        play = std::make_unique<Play>(*game, *journal, *carrier, *outbox);
        play->interactions().sensors = &sensors;
        play->initiators = initiators ? initiators : directory.initiators(type);

        if (full) {
            records = std::make_unique<partial::RecordUplink>();
            records->open(session, owner, *journal, 0);
            journal->use(records.get());
            play->uploads = records.get();
        }

        play->open(session, owner,
                   {.mac = {0, 0, 0, 0, 0, static_cast<std::uint8_t>(owner)}, .session_seed = 9});
    }

    void down() {
        play.reset();
        outbox.reset();
        carrier.reset();
        journal.reset();
        records.reset();
        game.reset();
    }

    /// What a full root may have of its records: those the uplink lets go, oldest first, by kind.
    std::string uploaded() const {
        std::string out;

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (partial::RecordUplink::sent(bytes[0]) && out.size() < records->made())
                out.push_back(static_cast<char>(bytes[0]));

            return true;
        });

        return out;
    }

    std::uint32_t operator[](std::size_t word) const {
        return play->value(word);
    }

    /// The units of `word` its open transactions reserve to give, and the room they reserve for units to come.
    std::uint32_t out(std::size_t word) const {
        return play->reserved().out[word];
    }

    std::uint32_t in(std::size_t word) const {
        return play->reserved().in[word];
    }

    /// Why the last trade this device started failed since it booted, if one did: what its render was told.
    std::optional<tet::FailedTrade::Why> failure() const {
        const auto failed = play->last_failure();
        return failed ? std::optional(failed->why) : std::nullopt;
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
    std::map<std::pair<std::uint32_t, std::uint32_t>, partial::Report> ledger; ///< By (reporter, record).
    std::size_t offers = 0, answers = 0, exchange_bytes = 0, adverts = 0;
    bool acks = true; ///< Whether the root is in reach and acknowledges requests.
    std::map<std::uint32_t, int> reboots; ///< Times each device went down.
    long held_settled = 0; ///< Reboots of a giving responder whose initiator had settled (`forget`).

    explicit World(const Loader& load, bool barter = false, bool same = false) : load(load) {
        directory.barter = barter;
        directory.same = same;
        const auto types = same     ? std::vector<std::size_t>{Teammate}
                           : barter ? std::vector<std::size_t>{Stall, Trader}
                                    : std::vector<std::size_t>{Charger, Ghost, Pack};

        for (const auto type : types)
            directory.learn(type, *load(type));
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

    const Device& operator()(std::uint32_t owner) const {
        return const_cast<World&>(*this)(owner);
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

    /// The initiator of the transaction `report`, which device `reporter` sent.
    static std::uint32_t initiator(std::uint32_t reporter, const partial::Report& report) {
        return report.role == Role::Initiator ? reporter : static_cast<std::uint32_t>(report.counterpart);
    }

    /// The root: acknowledges every request. Endings stay on their devices: the ledger reads them from the journals, by
    /// (owner, record).
    void collect(Device& device) {
        require(std::ranges::none_of(device.outbox->requests(),
                                     [](const auto& request) { return request.type == partial::Report::type; }),
                "an ending is never sent");

        device.journal->records([&](const auto& entry, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] != partial::LocalRecords::request_kind)
                return true;

            auto request = partial::LocalRecords::request<partial::Outbox::Request>(bytes);

            if (request.type != partial::Report::type)
                return true;

            require(request.sequence == 0, "an ending is numbered 0");
            request.data.resize(partial::Report::bytes);
            const auto report = partial::Report::decode(request.data);
            require(report.has_value(), "an ending decodes");
            ledger[std::pair(device.owner, entry.handle.entry_id)] = *report;
            return true;
        });

        if (acks)
            device.outbox->acknowledge(device.outbox->made());
    }

    /// A frame of `from` for the devices `to`, as the mesh delivers it: to those of them that hear `from`.
    void exchange(Device& from, std::span<const std::uint8_t> bytes, std::span<const tet::DeviceId> to_devices) {
        const auto offered = to_devices.size() == 1 ? partial::OfferFrame::read(bytes, [&](std::uint8_t type) {
            return from.play->offer_bytes(type);
        })
                                                    : std::nullopt;
        const auto answered = offered ? std::nullopt : partial::AnswerFrame::read(bytes, to_devices);
        require(offered || answered, "an exchange frame decodes");
        offers += offered.has_value();
        answers += answered.has_value();
        exchange_bytes += bytes.size();

        for (auto& to : devices) {
            if (!hears(from, *to) || std::ranges::find(to_devices, to->owner) == to_devices.end())
                continue;

            if (offered && (!drop || !drop(from, partial::OfferFrame::tag, Kind::Accept)) && to->up())
                powered(*to, [&] { to->play->offer(from.owner, to->owner, from.type, *offered, time()); });

            for (std::size_t i = 0; answered && i < answered->count; ++i) {
                const auto& answer = answered->answers[i];

                if ((!drop || !drop(from, partial::AnswerFrame::tag, answer.kind)) && to->up())
                    powered(*to, [&] { to->play->answer(from.owner, answer, time(), answered->values_of(i)); });
            }
        }
    }

    /// Runs `work` on `device`; the simulated flash failing part way through a write cuts its power.
    void powered(Device& device, const std::function<void()>& work) {
        try {
            work();
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()) != "simulated ESP flash failure")
                throw;

            down(device);
        }
    }

    /// 100 ms: each device ticks and fires its due timers (unless paused), gives up what is past its time, reports, advertises and exchanges.
    void step() {
        now += 100;
        game += paused ? 0 : 100;

        for (auto& device : devices) {
            if (!device->up())
                continue;

            powered(*device, [&] {
                if (!paused) {
                    device->play->tick(time());
                    device->play->due(time());
                }

                device->play->expire(time());
            });

            // An acknowledgement marks records synced, a flash write too.
            if (device->up())
                powered(*device, [&] { collect(*device); });

            if (!device->up())
                continue;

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

            if (const auto frame = device->play->exchange(now, buffer))
                exchange(*device, std::span(buffer).first(frame->bytes), frame->to);
        }
    }

    void run(std::uint64_t ms) {
        for (std::uint64_t i = 0; i < ms; i += 100)
            step();
    }

    void restart(Device& device) {
        down(device);
        device.boot(load, directory);
    }

    /// Cuts `device`'s power, counting its held parts whose initiator had settled (`forget`).
    void down(Device& device) {
        if (device.up())
            forget(device);

        device.down();
    }

    /**
     * Counts the parts `device` holds as a responder whose initiator had settled: a reboot ends them given up at boot
     * from their held marks, so they make what the mode assumes, the initiator having made its half.
     */
    void forget(const Device& device) {
        ++reboots[device.owner];

        for (const auto& escrow : device.play->transactions().escrows()) {
            if (escrow.role == Role::Responder)
                held_settled += credited(escrow.type, escrow.initiator, escrow.sequence);
        }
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

    /// Whether `responder` took its half of transaction (`initiator`, `sequence`): its responder table says it
    /// accepted it, and its part has ended, as a responder applies nothing before its ending.
    bool took(std::uint32_t responder, std::uint32_t initiator, std::uint32_t sequence) {
        const auto& book = (*this)(responder).play->transactions();
        const auto* last = book.last(initiator);
        return last && last->sequence == sequence && last->accepted && !book.find(Role::Responder, initiator, sequence);
    }

    /// Whether the initiator of transaction (`initiator`, `sequence`) of type `transaction` credited the responder's
    /// half, as it reports.
    bool credited(std::uint8_t transaction, std::uint32_t initiator, std::uint32_t sequence) const {
        return std::ranges::any_of(ledger, [&](const auto& entry) {
            const auto& [key, report] = entry;
            return report.transaction == transaction && report.role == Role::Initiator &&
                   World::initiator(key.first, report) == initiator && report.sequence == sequence &&
                   report.ending == Ending::Settled;
        });
    }

    /**
     * Sums of the fields the transactions move, reserved units counted once. Partial-packs: `a` points (sale), `b`
     * stock (sale, assumeFailed), `c` ectoplasm (trap, assumeSucceeded). Barter: `a` gold and `b` gems (sell,
     * assumeFailed), `c` coins and `d` goods (swap, assumeSucceeded), less what the holders' own rules made and plus what they used, as they count it.
     */
    struct Ledger {
        long a = 0, b = 0, c = 0, d = 0;
        long a0 = 0, b0 = 0, c0 = 0, d0 = 0;
        long ea = 0, eb = 0, ec = 0, ed = 0; ///< What the endings' modes make of them (`expected`).
    };

    /// What the initiator of `transaction` changes of the counts `a` to `d`; its responder changes the opposite.
    std::array<long, 4> moves(std::uint8_t transaction) const {
        if (directory.barter)
            return transaction == sell ? std::array<long, 4>{-2, 1, 0, 0}
                   : transaction == swap ? std::array<long, 4>{0, 0, -2, 1}
                                         : std::array<long, 4>{};

        return transaction == sale ? std::array<long, 4>{-10, 100, 0, 0}
               : transaction == trap ? std::array<long, 4>{0, 0, -1, 0}
                                     : std::array<long, 4>{};
    }

    /**
     * The counts as the endings make them, all of a side's part or none (`Replay::lands`): a transaction whose initiator
     * made its part and whose responder did not (one that cannot tell how it ended, under `assumeFailed`) moves what
     * the initiator gives out of the counts and what it takes into them; the other way round, the opposite. An
     * initiator that a reboot made forget its part made none of it; a responder may have ended once for each boot.
     */
    std::array<long, 4> expected() const {
        std::map<std::tuple<std::uint8_t, std::uint32_t, std::uint32_t>, long> made; // Initiator's less responders'.

        for (const auto& [key, report] : ledger) {
            const auto initiator = World::initiator(key.first, report);
            const auto& side = *(*this)(key.first).game->transaction(report.transaction, report.role);
            made[{report.transaction, initiator, report.sequence}] +=
                partial::Replay::lands(side, report.ending) ? (report.role == Role::Initiator ? 1 : -1) : 0;
        }

        std::array<long, 4> out{};

        for (const auto& [id, net] : made) {
            const auto move = moves(std::get<0>(id));

            for (std::size_t i = 0; i < out.size(); ++i)
                out[i] += net * move[i];
        }

        return out;
    }

    /**
     * Counts every unit, whenever every device is up. Reserved units are still in the giver's field: one the receiver
     * already has (an initiator's that the responder took at its ending, a responder's that the initiator credited)
     * counts on the receiving side only. An initiator's units that it gave when it settled, while the responder waits
     * for its confirm to take them, count on the responder's side.
     */
    Ledger count() {
        Ledger out;
        reported(sale, Role::Initiator, Ending::Settled); // Takes the newest reports first.

        for (const auto& device : devices) {
            require(device->up(), "every device is up when units are counted");
            const auto& d = *device;

            // Units the initiator reserved that the responder already took; for a responder's escrow, its units that
            // the initiator credited, and the initiator's that it gave.
            const auto taken = [&](std::uint8_t transaction) {
                long count = 0;

                for (const auto& escrow : d.play->transactions().escrows())
                    count +=
                        escrow.type == transaction &&
                        (escrow.role == Role::Initiator ? took(escrow.counterpart, escrow.initiator, escrow.sequence)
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
                out.a += d[StallGold] + 2 * taken(sell);
                out.b += d[StallGems] - taken(sell) - made;
                out.c += d[StallCoins] + 2 * taken(swap);
                out.d += d[StallGoods] - taken(swap) - made;
                out.b0 += 10;
                out.d0 += 10;
            } else if (d.type == Pack) {
                out.a += d[Points] - 10 * taken(sale);
                out.c += d[Trapped] + taken(trap);
                out.a0 += 30;
            } else if (d.type == Charger) {
                out.a += d[Till] + 10 * taken(sale);
                out.b += d[Stock] - 100 * taken(sale);
                out.b0 += 100'000;
            } else if (d.type == Ghost) {
                out.c += d[Soul] - taken(trap);
                out.c0 += 1;
            }
        }

        // A pack's own rules drain the charge it bought: what reached it is counted by its settled reports.
        if (!directory.barter)
            out.b += 100 * static_cast<long>(reported(sale, Role::Initiator, Ending::Settled));

        const auto [ea, eb, ec, ed] = expected();
        out.ea = out.a0 + ea;
        out.eb = out.b0 + eb;
        out.ec = out.c0 + ec;
        out.ed = out.d0 + ed;
        return out;
    }

    /**
     * Every unit is where the endings put it, once no transaction is open: each side made all of its part or none, by
     * its ending and mode, so what one side made and the other did not is the only unit lost or doubled. Neither mode
     * promises more (docs/rules.md#transactions).
     */
    Ledger conserve() {
        const auto counted = count();
        const auto open = std::ranges::any_of(
            devices, [](const auto& device) { return !device->play->transactions().escrows().empty(); });
        require(open || (counted.a == counted.ea && counted.b == counted.eb && counted.c == counted.ec &&
                         counted.d == counted.ed),
                "each side makes all of its part or none, as its ending and mode say");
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

/// The doc's normal sale: `E` with the points in escrow, the charger's accept with its stock and room for the points
/// reserved and nothing applied, the pack's ending with the charge, the charger's ending with the points.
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
    require(world.until([&] { return charger.escrows(sale, Role::Responder) == 1; }), "the charger accepts");
    require(charger[Till] == 0 && charger.out(Stock) == 100 && charger.in(Till) == 10 &&
                charger.kinds().find('R') == std::string::npos,
            "it reserves its stock and room for the points, and applies and journals nothing before its ending");
    require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0 && charger[Till] == 10; }),
            "the sale closes");

    require(pack[Charge] >= 140 && pack.escrows(sale, Role::Initiator) == 0, "the pack has its charge");
    require(charger[Stock] == 99'900 && charger[Till] == 10, "the charger has the points, the charge left");
    require(world.reported(sale, Role::Initiator, Ending::Settled) == 1 &&
                world.reported(sale, Role::Responder, Ending::Settled) == 1,
            "both sides report it settled");

    require(std::ranges::count(charger.kinds(), 'R') == 1, "the charger journals its part as one record, its ending");
    require(pack.kinds().find('R') != std::string::npos, "the pack journals its ending as an R");

    const auto counted = world.conserve();
    require(counted.a == counted.a0 && counted.b == counted.b0, "nothing lost when it settles");
    std::cout << "normal sale: " << world.offers << " offer and " << world.answers << " answer frames, "
              << world.exchange_bytes << " B\n";
}

/// A visit whose card left before its commit staged a request and journaled nothing: the host's next record, its part's
/// ending, sends none of it.
void torn_visit_then_ending(const Loader& load) {
    World world(load);
    auto& pack = world.add(Pack, 10, 0);
    world.add(Charger, 20, 1);
    world.start();
    world.run(2000);

    require(world.press(pack) == Play::Result::Applied, "the pack buys");
    const std::array<std::uint8_t, 1> data{1};
    bayou::Host::Held sent;
    sent.request(1, data);
    const auto turn = pack.play->begin(world.time());
    bayou::CardImage::Slot slot{};
    bayou::Host::Guest guest{.game = *pack.game,
                             .card = 9,
                             .class_index = 0,
                             .reads = turn.reads,
                             .slot = slot,
                             .session = 1};
    require(pack.play->take(sent, guest), "the visit's request fits");
    require(world.until([&] { return pack.escrows(sale, Role::Initiator) == 0; }), "the sale settles");
    require(std::ranges::count(pack.kinds(), 'R') == 1 && world.reported(sale, Role::Initiator, Ending::Settled) == 1,
            "the pack journals its ending alone");
}

/// The offer is lost: the points stay in escrow while they meet again, and a later meeting completes it. If they part
/// past the give-up time, the pack cannot tell whether the charger accepted: `assumeFailed`, it keeps its points and
/// has no charge. The ghost, `assumeSucceeded`, gives its ectoplasm as if the pack took it, so it is lost.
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

        require(pack.escrows(sale, Role::Initiator) == 0 && pack[Points] == 30,
                "assumeFailed: the pack keeps its points, as if the sale failed");
        require(charger[Till] == 0 && charger[Stock] == 100'000, "the charger never had them");
        require(world.reported(sale, Role::Initiator, Ending::GivenUp) == 1, "the pack reports the give-up");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0, "nothing moved");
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

        require(ghost[Soul] == 0 && pack[Trapped] == 0, "assumeSucceeded: the ghost gives its ectoplasm, never taken");
        const auto counted = world.conserve();
        require(counted.c == counted.c0 - 1, "the ectoplasm is lost");
    }
}

/// The accept is lost. `assumeFailed`: the pack gives up and keeps its points; the charger, which cannot tell, gives up
/// or answers a late accept abandoned, and makes none of its part: nothing moved. `assumeSucceeded`: the ghost gives
/// up and gives its ectoplasm, the pack never confirmed takes it at its give-up: it moved.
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
        require(pack.escrows(sale, Role::Initiator) == 0 && pack[Points] == 30, "the pack gave up: points kept");
        require(charger[Till] == 0, "the charger has not taken the points");

        world.drop = nullptr;
        world.run(give_up_ms + 1000);
        require(charger.escrows(sale, Role::Responder) == 0 && charger[Stock] == 100'000 && charger[Till] == 0,
                "the charger's escrow is gone: it makes none of its part");
        require(world.reported(sale, Role::Initiator, Ending::GivenUp) == 1, "the pack reports its give-up");

        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0, "assumeFailed: both sides as if it failed");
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
        require(charger[Stock] == 100'000 && charger[Till] == 0, "assumeFailed: the abandoned part makes nothing");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0, "nothing moved");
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
        // The pack's response writes, so it holds it back; never confirmed, it takes it at its give-up (assumeSucceeded).
        require(world.until([&] { return pack[Trapped] == 1; }, give_up_ms + 5000), "the pack accepts the trap");
        require(pack[Busted] == 1, "and runs its rule's action");
        require(world.until([&] { return ghost.escrows(trap, Role::Initiator) == 0; }, give_up_ms + 2000),
                "the ghost gives up");

        require(ghost[Soul] == 0 && pack[Trapped] == 1, "assumeSucceeded: both sides as if it succeeded");
        const auto counted = world.conserve();
        require(counted.c == counted.c0, "the ectoplasm moved");
    }
}

/// The confirm is lost: the pack has its charge; the charger, which cannot tell, gives up at its give-up time and makes
/// none of its part (`assumeFailed`): the pack paid points the charger never took, and the charge is on both sides. If
/// they meet before, the pack confirms again.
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

        require(charger.escrows(sale, Role::Responder) == 0 && charger[Stock] == 100'000 && charger[Till] == 0,
                "assumeFailed: it drops the escrow, keeps its charge and takes no points");
        require(world.reported(sale, Role::Responder, Ending::GivenUp) == 1, "and reports the give-up");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 - 10 && counted.b == counted.b0 + 100,
                "the paid points vanish and the charge doubles");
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

/// A refusal (the charger closed): its ending refused, refuse, the pack's ending refused, the points back.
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
    require(world.reported(sale, Role::Initiator, Ending::Refused) == 0 &&
                world.reported(sale, Role::Responder, Ending::Refused) == 0,
            "a refused trade did not happen: neither side journals or reports it");
    require(pack.failure() == tet::FailedTrade::Why::Refused, "the pack's render is told");
    world.conserve();
}

/**
 * A reboot abandons the open transactions:
 * the restarted side's reservations are gone and its units intact, whatever the mode; nothing journals or reports the
 * part, and the counterpart's resends meet no escrow and end by the counterpart's own mode.
 */
void reboots(const Loader& load) {
    {
        // The pack restarts after its E, before any offer is heard: its 10 points and room for 100 charge are free again.
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };

        require(world.press(pack) == Play::Result::Applied && pack.out(Points) == 10 && pack.in(Charge) == 100,
                "the pack buys: 10 points and room for 100 charge reserved");
        world.restart(pack);
        require(pack.escrows(sale, Role::Initiator) == 0 && pack.out(Points) == 0 && pack.in(Charge) == 0,
                "the reboot drops the escrow and its reservations");
        require(pack[Points] == 30, "the points are intact");

        world.drop = nullptr;
        world.run(give_up_ms + 1000);
        require(world.reported(sale, Role::Initiator, Ending::Abandoned) == 0, "the pack reports nothing of it");
        require(charger[Till] == 0 && charger[Stock] == 100'000, "the charger never heard of it");

        world.restart(pack);
        require(pack[Points] == 30 && pack.escrows(sale, Role::Initiator) == 0, "a second boot reopens nothing");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 && counted.b == counted.b0, "nothing lost or doubled");
    }

    {
        // The pack restarts after its O, before its confirm: it forgot the sale, so the charger's resent accept gets
        // abandoned, and assumeFailed makes none of the charger's part: it keeps the 100 charge, which the pack already
        // has, and takes none of the points the pack paid: they vanish, the charge doubles.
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
        world.restart(pack);
        world.drop = nullptr;
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0; }),
                "the charger's resent accept is answered abandoned");
        require(pack[Points] == 20 && charger[Till] == 0 && charger[Stock] == 100'000,
                "the pack paid once, the charger made nothing");
        require(world.reported(sale, Role::Responder, Ending::Abandoned) == 1, "the charger reports abandoned");
        const auto counted = world.conserve();
        require(counted.a == counted.a0 - 10 && counted.b == counted.b0 + 100, "the points vanish, the charge doubles");
    }

    {
        // The charger restarts with the accept lost: it applied nothing before its ending, so its reservations go and
        // its state is as before the offer.
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [](const Device& from, std::uint8_t tag, Kind) {
            return from.type == Charger && tag == partial::AnswerFrame::tag;
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 1; }), "the charger accepts");
        require(charger[Till] == 0 && charger.out(Stock) == 100 && charger.in(Till) == 10,
                "nothing credited, its stock and room for the points reserved");
        world.restart(charger);
        require(charger.escrows(sale, Role::Responder) == 1 && charger[Stock] == 100'000 && charger[Till] == 0 &&
                    charger.kinds().find('R') == std::string::npos,
                "its held mark brings the part back, nothing applied");
        world.run(100);
        require(charger.escrows(sale, Role::Responder) == 0 && charger[Till] == 0 && charger[Stock] == 100'000,
                "the first expire ends it given up by its mode, assumeFailed: none of its part made");
    }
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
 * A responder applies nothing before its ending, and a giving one
 * journals a held mark before its accept leaves ("Held mark"): a reboot between its accept and its ending brings the
 * part back at boot, nothing applied, and the first `expire` ends it given up by its mode, one ending journaled.
 *
 * - the accept is lost: the charger's give-up, `assumeFailed`, makes none of its part: it keeps the 100 charge and
 *   takes none of the 10 points; the pack's resent offer gets the stored accept, and the pack settles: the points
 *   vanish and the charge doubles;
 * - the accept is lost and they part: the pack gives up too, as if failed, so nothing moved;
 * - the accept arrived and the pack settled: as the first.
 *   Under `assumeSucceeded` (the barter `swap`) the stall's give-up at boot takes the trader's 2 coins and gives its
 *   good, which the trader has: as settled.
 */
void responder_reboot(const Loader& load, const Loader& barter) {
    for (int part = 0; part < 3; ++part) {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [&](const Device& from, std::uint8_t, Kind kind) {
            return part < 2 ? from.type == Charger && kind == Kind::Accept : kind == Kind::Confirm;
        };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 1; }), "the charger accepts");

        if (part == 2)
            require(world.until([&] { return pack.escrows(sale, Role::Initiator) == 0; }), "the pack settles");

        world.restart(charger);
        require(charger.escrows(sale, Role::Responder) == 1 && charger[Till] == 0 && charger[Stock] == 100'000 &&
                    charger.kinds().find('R') == std::string::npos,
                "the held mark brings the charger's part back: nothing applied or ended");

        if (part == 1)
            world.x[10] = 100; // They part.

        world.run(100); // The first expire, before any frame of the sale gets through.
        world.drop = nullptr;
        world.run(give_up_ms + 1000);
        const auto endings = [&](Role role) {
            return world.reported(sale, role, Ending::Settled) + world.reported(sale, role, Ending::GivenUp) +
                   world.reported(sale, role, Ending::Abandoned) + world.reported(sale, role, Ending::Refused);
        };
        const auto counted = world.conserve();
        require(charger[Till] == 0 && charger[Stock] == 100'000 && pack[Points] == (part == 1 ? 30 : 20),
                "the charger's give-up made none of its part; the pack paid once, or not at all once they parted");
        require(endings(Role::Responder) == 1 && world.reported(sale, Role::Responder, Ending::GivenUp) == 1 &&
                    endings(Role::Initiator) == 1 && std::ranges::count(charger.kinds(), 'R') == 1,
                "each side ends once, the charger given up");

        if (part == 1)
            require(world.reported(sale, Role::Initiator, Ending::GivenUp) == 1 && counted.a == counted.a0 &&
                        counted.b == counted.b0,
                    "the pack gave up too: as if failed on both sides, nothing moved");
        else
            require(counted.a == counted.a0 - 10 && counted.b == counted.b0 + 100,
                    "the points vanish, the charge doubles");
    }

    Barter b(barter);
    auto& world = b.world;
    auto& stall = b.stall;
    world.drop = [](const Device&, std::uint8_t, Kind kind) { return kind == Kind::Confirm; };
    b.press(b.trader, "swap");
    require(world.until([&] { return b.trader.escrows(swap, Role::Initiator) == 0; }), "the trader settles");
    world.restart(stall);
    world.run(100);
    world.drop = nullptr;
    world.run(1000);
    require(stall.escrows(swap, Role::Responder) == 0 && stall[StallCoins] == 2 && stall[StallGoods] == 9 &&
                std::ranges::count(stall.kinds(), 'R') == 1,
            "assumeSucceeded: the stall's give-up at boot takes the 2 coins and gives its good");
    const auto counted = world.conserve();
    require(counted.c == counted.c0 && counted.d == counted.d0, "as settled: nothing lost or doubled");
}

/**
 * Transactions are atomic at the root: it sees none started or unfinished. The charger's accepts
 * are lost and the pack reboots, abandoning its part; while the charger's escrow is open neither side has journaled
 * anything of it, under either kind of root. The pack's abandoned answer ends the charger's part, whose one record
 * is journaled once, and under a full root uploaded once.
 */
void atomic(const Loader& load) {
    for (const auto full : {false, true}) {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        pack.full = charger.full = full;
        world.start();
        world.run(2000);
        world.drop = [](const Device& from, std::uint8_t tag, Kind) {
            return from.type == Charger && tag == partial::AnswerFrame::tag;
        };

        const auto ended = [&](Role role) {
            return world.reported(sale, role, Ending::Settled) + world.reported(sale, role, Ending::GivenUp) +
                   world.reported(sale, role, Ending::Abandoned) + world.reported(sale, role, Ending::Refused);
        };
        const auto none = [](const std::string& kinds) { return kinds.find('R') == std::string::npos; };

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 1; }), "the charger accepts");
        world.restart(pack);
        world.run(2000);
        require(ended(Role::Initiator) == 0 && ended(Role::Responder) == 0, "no report of the open transaction");
        require(none(pack.kinds()) && none(charger.kinds()), "neither side journaled anything of it");

        world.drop = nullptr;
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0; }), "the charger's part ends");
        require(ended(Role::Initiator) == 0 && ended(Role::Responder) == 1,
                "the charger journals its ending once; the pack's abandoned part never");

        if (full)
            require(std::ranges::count(charger.uploaded(), 'R') == 1 && none(pack.uploaded()),
                    "under a full root the charger's ending goes once");
    }
}

/// Under a full root nothing acknowledges the outbox, which endings bypass: a settled sale journals both endings, none
/// acknowledged. (A refused sale journals nothing.)
void endings_past_outbox(const Loader& load) {
    World world(load);
    auto& pack = world.add(Pack, 10, 0);
    auto& charger = world.add(Charger, 20, 1);
    pack.full = charger.full = true;
    world.start();
    world.run(2000);

    require(world.press(pack) == Play::Result::Applied, "the pack buys");
    require(world.until([&] {
                return pack.escrows(sale, Role::Initiator) == 0 && charger.escrows(sale, Role::Responder) == 0;
            }),
            "the sale settles");

    require(std::ranges::count(pack.kinds(), 'R') == 1 && std::ranges::count(charger.kinds(), 'R') == 1 &&
                pack.records->acked() == 0,
            "every part ends with no ack");
}

/// A torn ending: the charger's flash fails part way through the record that ends its part. Chronicler drops it and
/// the ending did not happen: the reboot's held mark ends the charger's part given up, after the pack settled
/// (`responder_reboot`).
void torn_records(const Loader& load) {
    for (int writes = 0; writes < 8; ++writes) {
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);

        require(world.press(pack) == Play::Result::Applied, "the pack buys");
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 1; }), "the charger accepts");
        charger.flash.writes_until_failure = writes;
        require(world.until([&] { return !charger.up() || charger.play->full() || charger[Till] == 10; }),
                "the power was cut, the write failed, or it went through first");
        charger.flash.writes_until_failure = -1;
        world.restart(charger);
        world.run(2000);
        require(pack[Points] == 20 && charger.escrows(sale, Role::Responder) == 0, "the pack paid once");
        require((charger[Till] == 10 && charger[Stock] == 99'900) || (charger[Till] == 0 && charger[Stock] == 100'000),
                "the charger's ending applied whole, or not at all: lost, or given up at boot under assumeFailed");
        world.conserve();
    }
}

/// Two packs at one charger are two transactions; a pack has one open sale with a charger, and after it another.
void neighbors(const Loader& load) {
    World world(load);
    auto& a = world.add(Pack, 10, 0);
    auto& b = world.add(Pack, 11, 2);
    auto& charger = world.add(Charger, 20, 1);
    world.start();
    world.run(2000);

    require(world.press(a) == Play::Result::Applied && world.press(b) == Play::Result::Applied, "both buy");
    require(world.press(a) == Play::Result::Refused, "a has a sale open with the charger");
    require(a.escrows(sale, Role::Initiator) == 1 && a[Points] == 30 && a.out(Points) == 10 && a.in(Charge) == 100,
            "which reserves 10 points and room for 100 charge");
    require(world.until([&] { return a.escrows(sale, Role::Initiator) == 0; }), "it settles");
    require(world.press(a) == Play::Result::Applied, "a buys once more");
    require(world.until([&] { return charger[Till] == 30 && charger.escrows(sale, Role::Responder) == 0; }),
            "three sales close");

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

/// A new session drops every escrow and table with the session's state.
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
    require(pack.play->transactions().escrows().empty() && pack[Points] == 30, "a new session starts with nothing open");
}

/// Offers from initiators that are never heard (so nothing is sent again but owed answers), straight to a charger.
struct Offers {
    World& world;
    Device& charger;
    std::uint32_t game = 0;

    Play::Result send(std::uint32_t from, std::uint32_t sequence, std::optional<std::uint32_t> give_up = {}) {
        const partial::OfferFrame offer{.session = 5,
                                        .type = sale,
                                        .sequence = sequence,
                                        .give_up = give_up.value_or(world.game + give_up_ms)};
        return charger.play->offer(from, charger.owner, Pack, offer, world.time());
    }

    /// The answers the charger owes, in the next frame it sends.
    std::vector<partial::AnswerFrame::Answer> owed() {
        Bytes buffer(tet::frame_bytes);
        const auto sent = charger.play->exchange(world.now, buffer);

        if (!sent || buffer[0] != partial::AnswerFrame::tag)
            return {};

        const auto frame = partial::AnswerFrame::read(std::span(buffer).first(sent->bytes), sent->to);
        return {frame->items().begin(), frame->items().end()};
    }
};

/**
 * A card buys from a charger within a visit, the charger's part ending as a responder's. A boot replays that ending but
 * gives it no responder table entry, so a resident's entry in the full table stays: its resent offer gets the stored
 * accept and is not applied again.
 */
void visit_keeps_the_responder_table(const Loader& load) {
    World world(load);
    auto& charger = world.add(Charger, 20, 0);
    auto& pack = world.add(Pack, 10, 100);
    charger.initiators = 1;
    world.start();
    Offers offers{world, charger};
    require(offers.send(10, 4) == Play::Result::Applied, "a resident's offer is accepted");
    world.run(give_up_ms + 100);
    require(charger.escrows(sale, Role::Responder) == 0 && charger.play->transactions().resolved().size() == 1,
            "and ended, its entry filling the table");

    const auto till = charger[Till];
    const auto turn = charger.play->begin(world.time());
    bayou::Host::Held sent;
    sent.start(sale, charger.owner, {}, world.game);
    bayou::CardImage::Slot slot{.state = pack.play->state()};
    bayou::Host::Guest guest{.game = *pack.game,
                             .card = 99,
                             .class_index = Pack,
                             .reads = turn.reads,
                             .slot = slot,
                             .session = 5};
    require(charger.play->take(sent, guest), "the card buys");
    const bayou::Host::Visit visit{
        .class_id = Pack + 1, .card_id = 99, .number = slot.events, .slot = slot, .game = pack.game.get()};
    require(charger.play->journal(visit, world.now) && charger[Till] == till + 10, "the charger sold");

    const auto state = charger.play->state();
    world.restart(charger);
    require(charger.play->state() == state && charger.play->transactions().resolved().size() == 1, "replayed");
    require(offers.send(10, 4) == Play::Result::Ignored && offers.owed().back().kind == Kind::Accept,
            "the resident's resent offer gets the stored accept");
    require(charger.play->state() == state, "and is not applied again");
}

/// The responder table: a duplicate offer gets the stored answer, an older one stale; a full table does not answer
/// until an entry's give-up time has passed; a late offer is refused. The escrow ring: a fifth accept finds no slot and
/// goes unanswered, and every open part stays. A restart replays the state exactly, rebuilds the responder table and
/// brings back the held part, which it gives up.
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
    require(charger[Till] == 0 && charger.in(Till) == 10 && charger.escrows(sale, Role::Responder) == 1,
            "accepted once, applied only at its ending");

    for (std::uint32_t owner = 11; owner < 14; ++owner)
        require(offers.send(owner, 1) == Play::Result::Applied, "more initiators");

    require(charger.escrows(sale, Role::Responder) == 4, "the escrow ring is full");
    require(offers.send(14, 1) == Play::Result::Ignored && offers.owed().empty(), "a fifth accept gets no answer");
    require(charger.escrows(sale, Role::Responder) == 4 &&
                charger.play->transactions().find(Role::Responder, 10, 4) != nullptr && charger[Till] == 0 &&
                charger.kinds().find('R') == std::string::npos,
            "and gives up no open part");
    require(charger.play->transactions().resolved().size() == 4, "it takes no entry of the responder table");

    world.run(give_up_ms + 100);
    require(charger.escrows(sale, Role::Responder) == 0, "every escrow was given up");
    require(world.reported(sale, Role::Responder, Ending::GivenUp) == 4 && charger[Till] == 0,
            "each ending journaled, assumeFailed: taking no points");
    require(offers.send(15, 1) == Play::Result::Applied, "once entries have expired, the sixth initiator is taken");
    require(offers.send(10, 5, world.game) == Play::Result::Applied, "a late offer is journaled");
    owed = offers.owed();
    require(!owed.empty() && owed.back().kind == Kind::Refuse && charger[Till] == 0, "and refused");

    const auto counted = world.count();
    require(counted.a == counted.a0, "the initiators are not playing, and the four endings took no points");
    require(counted.b == counted.b0, "four escrows given up: assumeFailed keeps their charge");

    // The state replays exactly. The tables are RAM, but 15's held mark brings its open part back
    // and the responder's endings rebuild the table, so a duplicate gets the stored accept.
    require(charger.escrows(sale, Role::Responder) == 1 && charger.out(Stock) == 100, "15's sale is open");
    auto state = charger.play->state();
    world.restart(charger);
    require(charger.play->state() == state, "the state replayed");
    require(charger.escrows(sale, Role::Responder) == 1 && charger.out(Stock) == 100 &&
                charger.play->transactions().resolved().size() == 5,
            "the held part is back and the table rebuilt");
    require(offers.send(15, 1) == Play::Result::Ignored && offers.owed().back().kind == Kind::Accept,
            "a duplicate after the restart gets the stored accept");
    world.run(100);
    require(charger.escrows(sale, Role::Responder) == 0 && charger[Till] == 0 &&
                world.reported(sale, Role::Responder, Ending::GivenUp) == 5,
            "the first expire gives the held part up once, taking no points");
    state = charger.play->state();
    world.restart(charger);
    require(charger.play->state() == state && charger.play->transactions().escrows().empty(),
            "which replays too, and opens nothing again");
}

/**
 * A `P` snapshot holds the apparent state and may be written at any time, with transactions open
 * too: their reservations change no field. An ending is self-contained, so a transaction opened before
 * the `P` and ended after it ends on replay as it did live, with no escrow rebuilt, and an initiator's still open at
 * the boot is abandoned with its units in their fields; a giving responder's held marks follow each `P`, so its open
 * parts come back and are given up. A restart replays only what follows the newest snapshot.
 */
void snapshots(const Loader& load) {
    {
        // Each side writes a P while the sale is open, and settles after it.
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        auto& charger = world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [](const Device& from, std::uint8_t tag, Kind kind) {
            return from.type == Pack && tag == partial::AnswerFrame::tag && kind == Kind::Confirm;
        };
        pack.play->snapshot_every = 1;
        charger.play->snapshot_every = 1;

        require(world.press(pack) == Play::Result::Applied && pack.escrows(sale, Role::Initiator) == 1, "the pack buys");
        pack.play->snapshot_every = 256;
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 1; }), "the charger accepts");
        charger.play->snapshot_every = 256;
        require(world.until([&] { return pack.escrows(sale, Role::Initiator) == 0; }), "the pack settles");
        world.drop = nullptr;
        require(world.until([&] { return charger.escrows(sale, Role::Responder) == 0; }), "the charger closes");

        const auto pack_kinds = pack.kinds();
        const auto charger_kinds = charger.kinds();
        require(pack_kinds.find("EP") != std::string::npos && pack_kinds.rfind('P') < pack_kinds.find('R'),
                "the pack's newest P falls between its E and its ending");
        require(std::ranges::count(charger_kinds, 'R') == 1, "the charger's part is its ending alone");
        require(pack[Points] == 20 && charger[Till] == 10 && charger[Stock] == 99'900, "settled");

        world.restart(pack);
        world.restart(charger);
        require(pack[Points] == 20 && charger[Till] == 10 && charger[Stock] == 99'900,
                "replay from the P ends each sale as it ended live");
        require(pack.out(Points) == 0 && pack.in(Charge) == 0 && charger.out(Stock) == 0, "and nothing reserved");
        require(world.reported(sale, Role::Initiator, Ending::Settled) == 1 &&
                    world.reported(sale, Role::Responder, Ending::Settled) == 1,
                "each side reported once");
    }

    {
        // A P while the sale is open, then a reboot before it ends: abandoned, the points intact.
        World world(load);
        auto& pack = world.add(Pack, 10, 0);
        world.add(Charger, 20, 1);
        world.start();
        world.run(2000);
        world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };
        pack.play->snapshot_every = 1;
        const auto points = pack[Points];

        require(world.press(pack) == Play::Result::Applied && pack.out(Points) == 10, "the pack buys");
        require(pack.kinds().ends_with("EP"), "and writes a P with the sale open");
        world.restart(pack);
        require(pack.escrows(sale, Role::Initiator) == 0 && pack.out(Points) == 0 && pack.in(Charge) == 0 &&
                    pack[Points] == points,
                "the boot opens nothing and keeps the points");
        world.drop = nullptr;
        world.run(give_up_ms + 1000);
        require(world.reported(sale, Role::Initiator, Ending::Abandoned) == 0, "and reports nothing");
    }

    {
        // Snapshots at the cadence, with two escrows open throughout.
        World world(load);
        auto& charger = world.add(Charger, 20, 0);
        world.add(Pack, 10, 100);
        world.add(Pack, 11, 100);
        world.start();
        Offers offers{world, charger};

        require(offers.send(10, 1) == Play::Result::Applied && offers.send(11, 1) == Play::Result::Applied,
                "two escrows");

        for (int i = 0; i < 150; ++i) {
            require(charger.play->input("close", world.time()) == Play::Result::Applied, "closes");
            require(charger.play->input("open", world.time()) == Play::Result::Applied, "opens");
        }

        require(charger.kinds().find('P') != std::string::npos, "the charger writes a P with both open");
        world.restart(charger);
        require(charger.play->replayed() < 300, "boot replays from the snapshot, not all 300 inputs");
        require(charger.kinds().rfind('P') < charger.kinds().rfind('H'), "each P is followed by the held marks");
        require(charger.escrows(sale, Role::Responder) == 2 && charger.play->transactions().resolved().size() == 2,
                "both held parts, opened before the P, are back from their marks after it");
        world.run(100);
        require(charger.escrows(sale, Role::Responder) == 0 && charger[Till] == 0 &&
                    charger[Stock] == 100'000 && world.reported(sale, Role::Responder, Ending::GivenUp) == 2,
                "and end given up at the first expire, assumeFailed: none of their parts made");
    }
}

/**
 * Checks that every transaction the root heard of has at most one report from its initiator (none if a reboot
 * abandoned its part) and at most one from its responder, but for one more each time the responder rebooted, which may
 * make it accept a resent offer again after a part that ended at once.
 * Returns how many transactions there were.
 */
std::size_t reports(const World& world) {
    struct Sides {
        int initiator = 0;
        int responder = 0;
        std::uint32_t by = 0;
    };

    std::map<std::pair<std::uint32_t, std::uint32_t>, Sides> sides;

    for (const auto& [key, report] : world.ledger) {
        auto& entry = sides[{World::initiator(key.first, report), report.sequence}];

        if (report.role == Role::Initiator) {
            ++entry.initiator;
        } else {
            ++entry.responder;
            entry.by = key.first;
        }
    }

    for (const auto& [id, entry] : sides) {
        const auto found = world.reboots.find(entry.by);
        const auto reboots = found == world.reboots.end() ? 0 : found->second;
        require(entry.initiator <= 1 && entry.responder <= 1 + reboots,
                "every transaction has at most one initiator report and one responder's for each of its boots");
    }

    return sides.size();
}

/**
 * A randomized run of `world`'s devices, seeded `seed`: they walk a line `width` long, frames are lost, links cut,
 * devices restarted, and `act` plays each device's own inputs at random from its roll. Whenever every device is up and
 * no transaction is open, every unit is where the endings put it (`World::conserve`); after the network heals, every
 * escrow has ended. Returns the final count.
 */
World::Ledger random_play(World& world, unsigned seed, int steps, int width,
                          const std::function<void(Device&, unsigned roll)>& act) {
    world.rng.seed(seed);
    std::mt19937 rng(seed * 7919);
    world.start();
    world.loss = std::uniform_real_distribution<double>(0, 0.4)(rng);
    std::map<std::uint32_t, std::uint64_t> back; // Down devices, when they boot again.

    for (int t = 0; t < steps; ++t) {
        for (auto& device : world.devices) {
            const auto roll = static_cast<unsigned>(rng() % 1000);
            auto& at = world.x[device->owner];

            if (roll < 20)
                at = std::clamp(at + (rng() % 2 ? 1 : -1), 0, width);

            if (!device->up()) {
                if (back[device->owner] <= world.now)
                    device->boot(world.load, world.directory);

                continue;
            }

            if (roll >= 990) {
                world.down(*device);
                back[device->owner] = world.now + 100 * (rng() % 50);
                continue;
            }

            act(*device, roll);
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

    // Heal: everyone up, together, the triggers released; open transactions end by settling or by their give-up time.
    for (auto& device : world.devices) {
        if (!device->up())
            device->boot(world.load, world.directory);

        world.x[device->owner] = 0;
        device->sensors.button = 0;
        ++device->sensors._version;
    }

    world.cut.clear();
    world.loss = 0;
    require(world.until(
                [&] {
                    return std::ranges::all_of(world.devices, [](const auto& device) {
                        return device->play->transactions().escrows().empty() &&
                               device->play->reserved() == Play::Reserve{};
                    });
                },
                3 * give_up_ms),
            "every escrow and its reservation ends once the network heals");
    world.run(2000);

    // A full root's view of each device, from its records (transaction endings included), is the device's once
    // its open run of merged firings is journaled.
    for (const auto& device : world.devices) {
        device->play->control();
        partial::DeviceView view(*device->game, 5, device->owner,
                                 {.mac = {0, 0, 0, 0, 0, static_cast<std::uint8_t>(device->owner)}, .session_seed = 9});

        device->journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            view.admit(bytes);
            return true;
        });

        require(view.actual() == device->play->state() && view.sequence() == device->play->sequence(),
                "the actual view is the device's");
    }

    return world.conserve();
}

/**
 * Seeds of `random_play` on partial-packs: 3 packs, 2 chargers and 2 ghosts; packs buy and fire at random. Then on the
 * barter game: 3 traders and 2 stalls; traders swap, sell, earn and spend, stalls make and use, so the holders' own
 * rules add to and take from the fields their open transactions reserve.
 */
void property(const Loader& load, const Loader& barter, unsigned seeds) {
    long lost_a = 0, lost_b = 0, doubled_c = 0, doubled_d = 0, held_settled = 0, transactions = 0;
    long settled = 0;
    long refused_spends = 0;

    const auto tally = [&](const World& world, const World::Ledger& counted) {
        lost_a += counted.a0 - counted.a;
        lost_b += counted.b0 - counted.b;
        doubled_c += counted.c - counted.c0;
        doubled_d += counted.d - counted.d0;
        held_settled += world.held_settled;
        transactions += static_cast<long>(reports(world));

        for (const auto& [key, report] : world.ledger)
            settled += report.role == Role::Initiator && report.ending == Ending::Settled;
    };

    for (unsigned seed = 1; seed <= seeds; ++seed) {
        World world(load);
        world.add(Pack, 10, 0);
        world.add(Pack, 11, 3);
        world.add(Pack, 12, 6);
        world.add(Charger, 20, 2);
        world.add(Charger, 21, 7);
        world.add(Ghost, 30, 1);
        world.add(Ghost, 31, 5);
        tally(world, random_play(world, seed, 4000, 16, [&](Device& device, unsigned roll) {
                  if (device.type == Pack && roll >= 900 && roll < 915)
                      world.press(device);

                  if (device.type == Pack && roll >= 800 && roll < 810) {
                      device.sensors.button = !device.sensors.button;
                      ++device.sensors._version;
                  }
              }));
    }

    std::cout << "property, partial-packs: " << seeds << " seeds, " << transactions << " transactions, " << settled
              << " settled; net " << -lost_a << " points and " << -lost_b << " charge (sale, assumeFailed), net "
              << doubled_c << " ectoplasm (trap, assumeSucceeded), each where the endings put it; " << held_settled
              << " giving responders rebooted after their initiator settled\n";
    lost_a = lost_b = doubled_c = doubled_d = held_settled = transactions = settled = 0;

    for (unsigned seed = 1; seed <= seeds; ++seed) {
        World world(barter, true);
        world.add(Trader, 10, 0);
        world.add(Trader, 11, 3);
        world.add(Trader, 12, 6);
        world.add(Stall, 20, 2);
        world.add(Stall, 21, 5);
        tally(world, random_play(world, seed, 3000, 8, [&](Device& device, unsigned roll) {
                  const char* event = nullptr;

                  if (device.type == Trader)
                      event = roll >= 900 && roll < 912   ? "swap"
                              : roll >= 912 && roll < 924 ? "sell"
                              : roll >= 924 && roll < 950 ? "earn"
                              : roll >= 950 && roll < 976 ? "spend"
                                                          : nullptr;
                  else
                      event = roll >= 924 && roll < 950 ? "make" : roll >= 950 && roll < 976 ? "use" : nullptr;

                  if (!event)
                      return;

                  // A spend whose guard holds on the whole value, refused only because the units are reserved.
                  const auto reserved =
                      std::string_view(event) == "spend"
                          ? device[Coins] >= 1 && device[Gold] >= 1
                          : std::string_view(event) == "use" && device[StallGoods] >= 1 && device[StallGems] >= 1;
                  const auto result = world.press(device, event);
                  refused_spends += reserved && result == Play::Result::Refused;
              }));
    }

    std::cout << "property, barter: " << seeds << " seeds, " << transactions << " transactions, " << settled
              << " settled, " << refused_spends << " own spends refused for reserved units; net " << doubled_c
              << " coins and " << doubled_d << " goods (swap, assumeSucceeded), net " << -lost_a << " gold and "
              << -lost_b << " gems (sell, assumeFailed), each where the endings put it; " << held_settled
              << " giving responders rebooted after their initiator settled\n";
}

/**
 * The gap reservations close. Units that left a field into escrow came back on a refund only up
 * to the field's maximum, so a transaction whose holder's own rules filled the field meanwhile lost them.
 * Now they never leave: the holder's rule fills only the room there is, and the give-up, `assumeSucceeded`, gives the
 * reserved coins and takes the good as if the swap succeeded.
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
    require(trader.escrows(swap, Role::Initiator) == 0 && trader[Coins] == 18 && trader[Goods] == 1 &&
                trader.out(Coins) == 0,
            "assumeSucceeded: the give-up gives the 2 reserved coins and takes the good");
    require(world.reported(swap, Role::Initiator, Ending::GivenUp) == 1, "reported as a give-up");
    const auto counted = world.conserve();
    require(counted.c == counted.c0 - 2 && counted.d == counted.d0 + 1,
            "the stall never heard it: the coins are lost, the good doubled");
}

/**
 * The holder's own rules cannot spend reserved units: `subtract` fails, and a tick whose `subtractClamped` would clamp
 * into the reserve is refused, the same in replay, which has no
 * reservations. A guard that reads the whole value still holds.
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
    require(trader[Coins] == 2, "the drip takes 3 twice; a third would clamp into the 2 reserved, and is refused");
    b.press(trader, "seal");
    require(trader.kinds().find('C') != std::string::npos, "the drips merged into a C record");

    // Replay has no reservations: the C record holds only the drips that applied, which clamp nowhere. The boot
    // abandons the swap and the 2 coins are free again.
    const auto state = trader.play->state();
    world.restart(trader);
    require(trader.play->state() == state, "replay equals live");
    require(trader.play->reserved() == Play::Reserve{} && trader.escrows(swap, Role::Initiator) == 0,
            "the reboot abandoned the swap");

    world.drop = nullptr;
    world.run(give_up_ms + 1000);
    require(trader[Coins] == 2 && trader[Goods] == 0 && stall[StallCoins] == 0 && stall[StallGoods] == 10 &&
                stall.escrows(swap, Role::Responder) == 0,
            "the stall never heard the swap: the trader keeps its coins");
    const auto counted = world.count();
    require(counted.c == counted.c0 - 6 && counted.d == counted.d0,
            "the drip took 6 coins, which the rules do not count; the swap lost or doubled nothing");
}

/**
 * A transfer moves as many units as its offer says, over the radio: the trader's `tip` takes 3 coins, its escrow
 * reserves those 3, the offer carries the number to the stall, and both sides write 3 at their endings.
 */
void data_word_over_radio(const Loader& load) {
    Barter b(load);
    auto& world = b.world;
    auto& trader = b.trader;
    auto& stall = b.stall;
    world.drop = [](const Device&, std::uint8_t tag, Kind) { return tag == partial::OfferFrame::tag; };

    b.press(trader, "tip");
    require(trader[Coins] == 10 && trader.out(Coins) == 3, "the tip reserves the 3 coins its offer says");

    world.drop = nullptr;
    require(world.until([&] { return trader.escrows(tip, Role::Initiator) == 0 && stall.escrows(tip, Role::Responder) == 0; }),
            "the tip ends");
    require(trader[Coins] == 7 && trader.out(Coins) == 0 && stall[StallCoins] == 3, "3 coins moved");
    require(world.reported(tip, Role::Initiator, Ending::Settled) == 1, "reported settled");
}

/**
 * The holder's own rules cannot fill reserved room: a merged tick's `addClamped` stops at the declared maximum, and
 * with an open swap one whose clamp would fill the room reserved for its good is refused, the same in replay.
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
    require(trader[Goods] == 900, "a fourth pour would clamp at 1000 and fill the room reserved: refused");
    b.press(trader, "untap");
    require(trader.kinds().find('C') != std::string::npos, "the pours merged into a C record");

    // Replay applies the three pours that applied; the boot abandons the swap and its room is free again.
    const auto state = trader.play->state();
    world.restart(trader);
    require(trader.play->state() == state, "replay equals live");
    require(trader.play->reserved() == Play::Reserve{}, "the reboot abandoned the swap and its reserved room");

    world.drop = nullptr;
    world.run(give_up_ms + 1000);
    require(trader[Goods] == 900 && stall[StallGoods] == 10 && stall.escrows(swap, Role::Responder) == 0,
            "the stall never heard the swap");
    const auto counted = world.count();
    require(counted.d == counted.d0 + 900 && counted.c == counted.c0,
            "the pour made 900 goods, which the rules do not count; the swap lost or doubled nothing");
}

/**
 * The confirm is lost in a transaction that writes both ways; the stall's own rules cannot spend its reserved unit
 * meanwhile. `assumeSucceeded` (`swap`): at its give-up the stall gives its good and takes the 2 coins, as the trader
 * settled: nothing lost or doubled. `assumeFailed` (`sell`): the stall keeps its gem and takes no gold, which the
 * trader paid and has: the gold vanishes and the gem doubles.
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
            require(stall[given] == 0 && stall[StallCoins] == 2, "assumeSucceeded: the stall gives its good, takes the coins");
            require(counted.c == counted.c0 && counted.d == counted.d0, "as settled: nothing lost or doubled");
        } else {
            require(stall[given] == 1 && stall[StallGold] == 0,
                    "assumeFailed: the stall keeps its gem and takes no gold");
            require(counted.a == counted.a0 - 2 && counted.b == counted.b0 + 1, "the 2 gold vanish, the gem doubles");
        }
    }
}

/**
 * The crash table of a transaction in two halves (docs/architecture.md): either side
 * leaves or dies at each step. `vend` (assumeFailed) and `ward` (assumeSucceeded) give the stall 2 of the trader's
 * coins for a good.
 * A failure changes no game state: the trader's render is told why (`Device::failure`), in RAM, gone at a reboot.
 */
void crash_table(const Loader& load) {
    for (const auto type : {vend, ward}) {
        const auto loses = type == vend;
        const auto* event = loses ? "vend" : "ward";
        using Why = tet::FailedTrade::Why;
        const auto holds = [](const Device& trader, const Device& stall, int coins, int goods,
                              std::optional<Why> failure, int paid) {
            return trader[Coins] == static_cast<unsigned>(coins) && trader[Goods] == static_cast<unsigned>(goods) &&
                   trader.failure() == failure && stall[StallCoins] == static_cast<unsigned>(paid) &&
                   stall[StallGoods] == 10u - static_cast<unsigned>(paid) / 2;
        };
        const std::optional<Why> none;
        const auto settle = [&](Barter& b) {
            require(b.world.until([&] { return b.trader.escrows(type, Role::Initiator) == 0; }, give_up_ms + 2000),
                    "the trader's part ends");
            b.world.run(1000);
        };

        { // Nothing fails. Until the stall agrees the trader's fields show nothing.
            Barter b(load);
            b.press(b.trader, event);
            require(b.trader[Coins] == 10 && b.trader[Goods] == 0 && b.trader.out(Coins) == 2 && b.trader.in(Goods) == 1,
                    "the request is reserved, not shown");
            settle(b);
            require(holds(b.trader, b.stall, 8, 1, none, 2), "both halves");
        }
        { // The stall refuses: its goods would go below 0.
            Barter b(load);
            b.press(b.stall, "use", 10);
            b.press(b.trader, event);
            settle(b);

            for (const auto again : {false, true}) {
                if (again)
                    b.world.restart(b.trader);

                require(b.trader[Coins] == 10 && b.trader[Goods] == 0 && b.stall[StallCoins] == 0 &&
                            b.stall[StallGoods] == 0 && b.trader.failure() == (again ? none : Why::Refused),
                        "a write past a limit refuses: no half, the render told; replayed alike");
                require(b.trader.kinds().find('R') == std::string::npos && b.stall.kinds().find('R') == std::string::npos,
                        "a refused trade leaves no record on either side");
            }
        }
        { // They part before the stall hears it: no answer.
            Barter b(load);
            b.press(b.trader, event);
            b.world.x[10] = 100;
            settle(b);
            require(holds(b.trader, b.stall, loses ? 10 : 8, loses ? 0 : 1, Why::NoAnswer, 0),
                    "the trader gives up by its mode, told");
        }
        { // The trader dies before the stall hears it.
            Barter b(load);
            b.world.drop = [](const Device&, std::uint8_t, Kind) { return true; };
            b.press(b.trader, event);
            b.world.restart(b.trader);
            b.world.drop = nullptr;
            settle(b);
            require(holds(b.trader, b.stall, 10, 0, none, 0), "as if it never started");
        }
        { // The stall dies before it hears it, and comes back.
            Barter b(load);
            b.world.down(b.stall);
            b.press(b.trader, event);
            b.world.run(3000);
            b.stall.boot(load, b.world.directory);
            settle(b);
            require(holds(b.trader, b.stall, 8, 1, none, 2), "the offer comes again");
        }

        for (const auto part : {0, 1, 2, 3}) { // The stall holds its half, its answer lost.
            Barter b(load);
            b.world.drop = [](const Device& from, std::uint8_t tag, Kind) {
                return from.type == Stall && tag == partial::AnswerFrame::tag;
            };
            b.press(b.trader, event);
            require(b.world.until([&] { return b.stall.escrows(type, Role::Responder) == 1; }), "the stall holds its half");
            require(holds(b.trader, b.stall, 10, 0, none, 0), "neither shows it");

            if (part == 0)
                b.world.x[10] = 100; // They part.
            else if (part == 1)
                b.world.restart(b.trader);
            else if (part == 2)
                b.world.restart(b.stall);

            b.world.drop = nullptr;
            settle(b);
            b.world.run(give_up_ms + 1000);

            // What the trader shows, coins then goods; what the stall shows, coins then goods. A part given up by mode
            // makes none of its half under assumeFailed and all of it under assumeSucceeded. A dead trader forgets its
            // part; a dead stall ends its held part given up at boot, and its record answers the offer again; nothing
            // failing, the accept comes once the drop ends.
            using Shown = std::array<unsigned, 4>;
            const std::array<Shown, 4> outcome = loses
                ? std::array<Shown, 4>{Shown{10, 0, 0, 10}, Shown{10, 0, 0, 10}, Shown{8, 1, 0, 10}, Shown{8, 1, 2, 9}}
                : std::array<Shown, 4>{Shown{8, 1, 2, 9}, Shown{10, 0, 2, 9}, Shown{8, 1, 2, 9}, Shown{8, 1, 2, 9}};
            const auto shown = [&] { return Shown{b.trader[Coins], b.trader[Goods], b.stall[StallCoins], b.stall[StallGoods]}; };
            require(shown() == outcome[part] && b.trader.failure() == (part == 0 ? std::optional(Why::NoAnswer) : none),
                    "a held half ends by its mode unless the accept arrives; the trader told why");
            b.world.restart(b.trader);
            require(shown() == outcome[part] && !b.trader.failure(), "replayed alike; what the render was told is gone");
        }
        { // Either dies once both saved.
            Barter b(load);
            b.press(b.trader, event);
            settle(b);
            b.world.restart(b.trader);
            b.world.restart(b.stall);
            b.world.run(give_up_ms + 1000);
            require(holds(b.trader, b.stall, 8, 1, none, 2), "saved is saved");
        }
    }

    // A request's callback is tried at once.
    Barter b(load);
    require(b.world.press(b.trader, "zap") == Play::Result::Refused, "15 coins on 10 pass the 20");
    b.press(b.trader, "spend", 5);
    b.press(b.trader, "zap");
    require(b.trader[Coins] == 5, "nothing shown");
    require(b.world.until([&] { return b.trader[Coins] == 20; }), "once the stall agrees");
    b.world.restart(b.trader);
    require(b.trader[Coins] == 20, "and after a reboot");
}

/**
 * The `0xc6` frame: an accept carries its answer, whose length its kind byte holds, so that each answer is read without
 * knowing its type; a decline is one more kind. Written and read back alike, at the size `bytes` says; values on any
 * other kind, or past a message's bytes, are refused.
 */
void answer_frames() {
    using Frame = partial::AnswerFrame;
    Frame frame{.session = 5};
    const std::array<std::uint8_t, 3> answer{7, 0, 9};
    require(frame.add({.counterpart = 10, .sequence = 3, .kind = Kind::Accept}, answer), "an accept with its answer");
    require(frame.add({.counterpart = 11, .sequence = 4, .kind = Kind::Decline}), "a decline");
    require(frame.add({.counterpart = 12, .sequence = 200, .kind = Kind::Accept}), "an accept with no answer");
    require(!frame.add({.counterpart = 13, .sequence = 5, .kind = Kind::Refuse}, answer), "only an accept carries values");
    require(!frame.add({.counterpart = 13, .sequence = 5, .kind = Kind::Accept},
                       std::array<std::uint8_t, Frame::max_read_bytes + 1>{}),
            "no more than a message's bytes");

    // The devices answered are the mesh's targets; each answer names its own by its place among them.
    require(frame.add({.counterpart = 10, .sequence = 6, .kind = Kind::Confirm}), "a second answer to one device");
    require(std::ranges::equal(frame.to(), std::array<tet::DeviceId, 3>{10, 11, 12}), "each device once, in order");

    Bytes buffer(tet::frame_bytes);
    const auto written = frame.write(buffer);
    require(written && *written == frame.bytes(), "the size is known before writing");
    require(*written == 1 + 1 + 1 + (1 + 1 + 1 + 3) + (1 + 1 + 1) + (1 + 2 + 1) + (1 + 1 + 1),
            "a byte for the device, not six");
    const auto read = Frame::read(std::span(buffer).first(*written), frame.to());
    require(read && read->count == 4 && read->answers[1].kind == Kind::Decline && read->answers[2].sequence == 200 &&
                read->answers[1].counterpart == 11 && read->answers[3].counterpart == 10,
            "read back, each answer for its device");
    require(std::ranges::equal(read->values_of(0), answer) && read->values_of(1).empty() && read->values_of(2).empty(),
            "each answer's values");
    require(!Frame::read(std::span(buffer).first(*written), std::span(frame.to()).first(2)),
            "an answer naming a place past the targets is malformed");
    require(!Frame::read(std::span(buffer).first(*written), {}), "answers are for named devices");
    buffer[1 + 1 + 1 + 1 + 1] = static_cast<std::uint8_t>(static_cast<std::uint8_t>(Kind::Refuse) | 3 << 3);
    require(!Frame::read(std::span(buffer).first(*written), frame.to()), "a refuse with values is malformed");

    // Fifteen devices at most, and each after the first takes six bytes of the frame's room.
    Frame crowd{.session = 5};
    for (tet::DeviceId device = 1; device <= Frame::max_targets; ++device)
        require(crowd.add({.counterpart = device, .sequence = 1, .kind = Kind::Refuse}), "an answer to each of fifteen");
    require(!crowd.add({.counterpart = 99, .sequence = 1, .kind = Kind::Refuse}), "not to a sixteenth");
    require(crowd.fits({.counterpart = 1, .sequence = 2, .kind = Kind::Refuse}, crowd.bytes() + 3 + 14 * 6) &&
                !crowd.fits({.counterpart = 1, .sequence = 2, .kind = Kind::Refuse}, crowd.bytes() + 2 + 14 * 6),
            "the room left after the targets' bytes");
}

/**
 * Messages (docs/rules.md): the stall's answer of `zquote` names its price, a local field passed on, which the trader
 * pays when the accept comes, in the step that settles; one it cannot pay then declines, also when its own rules spent
 * the coins meanwhile. `zstock`'s answer says whether the stall has stock, which the trader's request tests again at the
 * accept. A declined trade did not happen: neither side changes, the trader journals nothing and its render is told;
 * the stall, which held its part, ends it on the decline, also when the decline comes only for a resent accept; a
 * decline that never comes ends the stall's part given up, as a lost confirm does.
 */
void messages(const Loader& load) {
    using Why = tet::FailedTrade::Why;
    const auto settle = [](Barter& b, std::uint8_t type) {
        require(b.world.until([&] { return b.trader.escrows(type, Role::Initiator) == 0 &&
                                           b.stall.escrows(type, Role::Responder) == 0; },
                              give_up_ms + 2000),
                "both parts end");
    };

    { // The price is paid at the accept; at the offer only the least price is reserved.
        Barter b(load);
        b.world.drop = [](const Device& from, std::uint8_t tag, Kind) {
            return from.type == Stall && tag == partial::AnswerFrame::tag;
        };
        b.press(b.trader, "zquote");
        require(b.trader.out(Coins) == 1 && b.trader[Coins] == 10, "the least price is reserved, nothing shown");
        b.world.drop = nullptr;
        settle(b, quote);
        require(b.trader[Coins] == 6 && b.stall[StallCoins] == 4 && !b.trader.failure(), "the stall's price is paid");
        b.world.restart(b.trader);
        b.world.restart(b.stall);
        require(b.trader[Coins] == 6 && b.stall[StallCoins] == 4, "replayed alike from the recorded answer");
    }
    { // A price above what the trader holds declines: nothing happened.
        Barter b(load);
        b.press(b.stall, "zdear");
        b.press(b.trader, "spend", 5);
        const auto before = b.trader.kinds();
        b.press(b.trader, "zquote");
        settle(b, quote);
        require(b.trader[Coins] == 5 && b.stall[StallCoins] == 0 && b.trader.failure() == Why::Declined,
                "declined: neither side pays, the render is told");
        require(b.trader.kinds() == before + "E", "the trader journals only the event that started it");
        require(b.trader.play->reserved() == Play::Reserve{} && b.stall.play->reserved() == Play::Reserve{},
                "nothing stays reserved");
    }
    { // The trader's own rules spend the coins between the offer and the accept: declined.
        Barter b(load);
        b.world.drop = [](const Device& from, std::uint8_t tag, Kind) {
            return from.type == Stall && tag == partial::AnswerFrame::tag;
        };
        b.press(b.trader, "zquote");
        b.press(b.trader, "spend", 8);
        require(b.trader[Coins] == 2 && b.trader.out(Coins) == 1, "its rules spend all but the least price");
        b.world.drop = nullptr;
        settle(b, quote);
        require(b.trader[Coins] == 2 && b.stall[StallCoins] == 0 && b.trader.failure() == Why::Declined,
                "the price of 4 no longer fits: declined");
    }
    { // A test of the answer: in stock, then out of it.
        Barter b(load);
        b.press(b.trader, "zstock");
        settle(b, stock);
        require(b.trader[Goods] == 1 && b.stall[ZStock] == 0 && !b.trader.failure(), "in stock: settled");
        b.press(b.trader, "zstock");
        settle(b, stock);
        require(b.trader[Goods] == 1 && b.stall[ZStock] == 0 && b.trader.failure() == Why::Declined,
                "out of stock: declined");
        b.world.restart(b.stall);
        require(b.stall[ZStock] == 0 && b.stall.escrows(stock, Role::Responder) == 0,
                "the declined held part stays ended after a reboot");
    }
    { // The decline is lost; the stall resends its accept and the trader's closed ring declines again.
        Barter b(load);
        b.press(b.stall, "zdear");
        b.press(b.trader, "spend", 7);
        auto declines = 0;
        b.world.drop = [&](const Device& from, std::uint8_t, Kind kind) {
            const auto lost = from.type == Trader && kind == Kind::Decline && declines < 2;
            declines += lost;
            return lost;
        };
        b.press(b.trader, "zquote");
        settle(b, quote);
        require(declines == 2, "two declines were lost");
        require(b.trader[Coins] == 3 && b.stall[StallCoins] == 0 && b.stall[ZPrice] == 9, "the resent decline ends it");
    }
    { // The decline never comes: the stall gives its part up by its mode, as for a lost confirm; assumeFailed, it
      // makes none of it and never takes the price.
        Barter b(load);
        b.press(b.stall, "zdear");
        b.press(b.trader, "spend", 7);
        b.world.drop = [](const Device& from, std::uint8_t, Kind kind) {
            return from.type == Trader && kind == Kind::Decline;
        };
        b.press(b.trader, "zquote");
        require(b.world.until([&] { return b.trader.escrows(quote, Role::Initiator) == 0; }), "the trader declines");
        b.world.x[10] = 100;
        settle(b, quote);
        require(b.trader[Coins] == 3 && b.trader.failure() == Why::Declined && b.stall[StallCoins] == 0,
                "the trader paid nothing, and the stall's give-up takes nothing");
    }
}

/// A request changes the trader by what it did at the start, whatever it is made of, and nothing can take that away
/// meanwhile; so does the stall's half, which takes from it.
void held_back(const Loader& load) {
    const auto idle = [](Barter& b) {
        b.world.run(2 * give_up_ms);
        require(b.trader.play->reserved() == Play::Reserve{} && b.stall.play->reserved() == Play::Reserve{},
                "every part ended");
    };
    {
        Barter b(load);
        b.press(b.trader, "pay");
        b.press(b.trader, "clip");
        b.press(b.trader, "coax");
        require(b.trader[Coins] == 10 && b.trader[Wealth] == 10 && b.trader[Goods] == 0, "nothing shown");
        require(b.trader.out(Coins) == 10 && b.trader.out(Wealth) == 5 && b.trader.in(Goods) == 1, "all reserved");
        require(b.world.press(b.trader, "spend") == Play::Result::Refused, "its own rules cannot spend it");
        require(b.world.press(b.trader, "vend") == Play::Result::Refused, "nor another transaction");
        idle(b);

        for (const auto again : {false, true}) {
            if (again)
                b.world.restart(b.trader);

            require(b.trader[Coins] == 0 && b.trader[Wealth] == 5 && b.trader[Goods] == 1 && b.stall[Made] == 15,
                    "each paid once and whole; replayed alike");
        }
    }
    { // A clamped change is what it took at the start, though the field grows meanwhile.
        Barter b(load);
        b.press(b.trader, "spend", 7);
        b.press(b.trader, "clip");
        b.press(b.trader, "earn", 2);
        require(b.trader[Coins] == 5 && b.trader.out(Coins) == 3, "3 of 5 were there to take");
        idle(b);
        require(b.trader[Coins] == 2, "so 3 go");
    }

    { // Both halves read what the rule's other steps left.
        Barter b(load);
        b.press(b.trader, "zbid");
        idle(b);
        require(b.trader[Coins] == 9 && b.stall[StallCoins] == 1, "the stall gets what the trader pays");
    }
    { // Two transactions do not give the same units.
        Barter b(load);
        b.press(b.trader, "spend", 7);
        b.press(b.trader, "swap");
        require(b.trader[Coins] == 3 && b.trader.out(Coins) == 2, "2 of 3 coins are given");
        require(b.world.press(b.trader, "tip") == Play::Result::Refused, "so not all 3 to another");
        idle(b);
        b.press(b.trader, "tap");
        b.world.run(5000);
        require(b.trader[Goods] == 1000 && b.world.press(b.trader, "sell") == Play::Result::Applied, "full of goods");
        b.press(b.trader, "earn", 2);
        require(b.world.press(b.trader, "swap") == Play::Result::Refused, "with no room for one more");
    }
    { // What cannot be held back stops the game.
        Barter b(load);
        auto stopped = false;

        try {
            b.world.press(b.trader, "zhalt");
        } catch (const tet::HardError& error) {
            stopped = error.code() == tet::Error::Logic;
        }

        require(stopped, "a held change of a device id stops the game");
    }
    { // A timeline event's reaction waits for what is held back, and a correction does not.
        Barter b(load);
        b.world.drop = [](const Device&, std::uint8_t, Kind) { return true; };
        b.press(b.trader, "vend");
        require(b.trader.out(Coins) == 2, "2 coins held");
        const auto round = [&] { return b.trader.play->timeline_event(1, 1, {}, b.world.time()); };
        require(round() == Play::Result::Full && b.trader[Coins] == 10, "the round waits");
        require(b.world.press(b.trader, "swap") == Play::Result::Full, "and no transaction starts meanwhile");
        const partial::Correction::Write write{.code = (Trader + 1) << 16 | (Coins + 1), .value = 1};
        partial::Correction correction{.device = b.trader.owner, .number = 1};
        correction.writes = {write};
        require(b.trader.play->correct(correction) == Play::Result::Applied && b.trader[Coins] == 1, "corrected");
        b.press(b.trader, "tap");
        b.world.run(give_up_ms + 1000);
        require(b.trader[Coins] == 1 && b.trader.failure() == tet::FailedTrade::Why::NoAnswer,
                "the transaction, given up as if it failed, takes nothing, and the render is told");
        require(round() == Play::Result::Applied && b.trader[Coins] == 0, "then the round begins");
        require(b.world.press(b.trader, "pay") == Play::Result::Applied, "and transactions start again");
    }
    { // Out of the root's reach, with the outbox full, transactions still start and end: an ending takes no room.
        Barter b(load);
        b.world.acks = false;
        const std::array<std::uint8_t, 1> data{1};

        while (!b.trader.outbox->full())
            b.trader.outbox->push(1, data);

        // 80 trades: a swap and a sale each round, then the coins and gold earned again and the stall's goods and gems
        // made again.
        for (int round = 0; round < 40; ++round) {
            for (const auto* event : {"swap", "sell"}) {
                require(b.world.press(b.trader, event) == Play::Result::Applied, "a transaction starts");
                require(b.world.until([&] {
                    return b.trader.escrows(swap, Role::Initiator) == 0 && b.trader.escrows(sell, Role::Initiator) == 0;
                }),
                        "and ends");
            }

            b.press(b.trader, "earn", 2);
            b.press(b.stall, "make");
        }

        require(b.trader.outbox->full() && b.trader[Goods] == 40 && b.trader[Gems] == 40 &&
                    std::ranges::count(b.trader.kinds(), 'R') >= 80,
                "80 trades ended, none sent");
    }

    for (const auto reboots : {false, true}) {
        Barter b(load);
        b.world.drop = [](const Device&, std::uint8_t tag, Kind kind) {
            return tag == partial::AnswerFrame::tag && kind == Kind::Confirm;
        };
        b.press(b.trader, "mix");
        require(b.world.until([&] { return b.stall.escrows(mix, Role::Responder) == 1; }), "the stall accepts");
        require(b.stall[StallGoods] == 10 && b.stall.out(StallGoods) == 5 && b.stall.out(StallGems) == 1,
                "its half is held back");
        b.press(b.stall, "use", 5);
        require(b.world.press(b.stall, "use") == Play::Result::Refused, "and not its to use");

        if (reboots)
            b.world.restart(b.stall);

        b.world.drop = nullptr;
        idle(b);
        require(b.trader[Goods] == 5 && b.trader[Gems] == 1 && b.stall[StallGoods] == 0 && b.stall[StallGems] == 4,
                "both halves, also from the held mark of a stall that rebooted");
        b.world.restart(b.stall);
        require(b.stall[StallGoods] == 0 && b.stall[StallGems] == 4, "replayed alike");
    }
}

/**
 * A held response writes what is not an amount (barter `zzkeep`, assumeFailed, and `zzkept`, assumeSucceeded): the
 * stall sells its one key, raising `zzsold`, setting the buyer's id, appending to its log and starting its bell, all
 * held back and unshown until the trader confirms, made when the part settles, dropped when it is declined; in doubt
 * (given up, also after a reboot while held) all made under assumeSucceeded and none under assumeFailed
 * (`Replay::lands`). A test of a field a held part writes holds only if it holds on every outcome: a second buyer's response and the stall's own rules are refused
 * meanwhile (docs/rules.md#transactions).
 */
void held_writes(const Loader& load) {
    const auto log = [](const Device& stall) {
        return bayou::container::size(stall.play->state(), stall.game->containers()[0]);
    };
    // The stall's writes, all made or none: the Flag, the buyer, the log, the bell's ring by `rang`.
    const auto written = [&](const Device& stall, bool made, std::uint32_t buyer, unsigned rang) {
        return stall[ZSold] == (made ? 1u : 0u) && stall[ZBuyer] == (made ? buyer : 0u) &&
               log(stall) == (made ? 1u : 0u) && stall[ZRang] == rang &&
               (!made || bayou::container::element(stall.play->state(), stall.game->containers()[0], 0) == 7);
    };
    const auto confirms = [](const Device&, std::uint8_t tag, Kind kind) {
        return tag == partial::AnswerFrame::tag && (kind == Kind::Confirm || kind == Kind::Decline);
    };

    {
        Barter b(load);
        require(b.stall.game->placement(ZBuyer).width == 6 && b.stall.game->field(ZSold).max == 1 &&
                    !b.stall.game->quantity(ZSold) && !b.stall.game->quantity(ZBuyer) && b.stall.game->quantity(ZRang),
                "the barter stall's words");
    }

    for (const auto type : {keep, kept}) {
        const auto* event = type == keep ? "zzkeep" : "zzkept";
        bool doubt = false;

        {
            Barter probe(load);
            doubt = partial::Replay::lands(*probe.stall.game->transaction(type, Role::Responder), Ending::GivenUp);
        }

        { // Made: held and unshown, then made at the settle; the bell, whose time passed while held, rings right after.
            Barter b(load);
            b.world.drop = confirms;
            b.press(b.trader, event);
            require(b.world.until([&] { return b.stall.escrows(type, Role::Responder) == 1; }), "the stall holds its half");
            require(written(b.stall, false, 0, 0), "held back, unshown");
            require(b.world.press(b.stall, "zzfill") == Play::Result::Refused &&
                        b.world.press(b.stall, "zzlook") == Play::Result::Refused,
                    "its own rules that test what the held part writes are refused meanwhile");
            b.world.run(4000);
            require(b.stall[ZRang] == 0, "the bell waits for the settle");
            b.world.drop = nullptr;
            require(b.world.until([&] { return b.stall.escrows(type, Role::Responder) == 0; }), "the part settles");
            b.world.run(1500);
            require(written(b.stall, true, b.trader.owner, 1) && b.trader[Key] == 1, "made, and the bell rang");

            for (const auto again : {false, true}) {
                if (again)
                    b.world.restart(b.stall);

                require(written(b.stall, true, b.trader.owner, 1), "replayed alike from the ending's writes");
            }
        }
        { // Unmade: the trader declines on the stall's price, so the stall drops its writes.
            Barter b(load);
            b.press(b.stall, "zdear");
            b.press(b.trader, "spend", 2);
            b.world.drop = confirms;
            b.press(b.trader, event);
            require(b.world.until([&] { return b.stall.escrows(type, Role::Responder) == 1; }), "the stall holds its half");
            b.world.drop = nullptr;
            require(b.world.until([&] { return b.stall.escrows(type, Role::Responder) == 0; }), "the part ends");
            b.world.run(4000);
            require(written(b.stall, false, 0, 0) && b.trader[Key] == 0, "declined: nothing written, no bell");
            require(b.world.press(b.stall, "zzfill") == Play::Result::Applied, "and its own rules pass again");
            b.world.restart(b.stall);
            require(written(b.stall, false, 0, 0) && b.stall[ZSeen] == 1, "replayed alike");
        }
        for (const auto snapshot : {false, true}) { // A reboot while held ends the part in doubt.
            Barter b(load);
            b.world.drop = confirms;

            if (snapshot)
                b.stall.play->snapshot_every = 1;

            b.press(b.trader, event);
            require(b.world.until([&] { return b.stall.escrows(type, Role::Responder) == 1; }), "the stall holds its half");

            // Past a snapshot the held mark is journaled again with its writes.
            if (snapshot)
                b.press(b.stall, "make");

            // The first expire after the boot gives it up, before a confirm the trader still owes comes.
            b.world.restart(b.stall);
            b.world.run(500);
            b.world.drop = nullptr;
            b.world.run(give_up_ms + 4000);
            require(b.stall.escrows(type, Role::Responder) == 0 && b.trader[Key] == 1, "given up at boot; the trader settled");
            require(written(b.stall, doubt, b.trader.owner, doubt ? 1 : 0), "its writes as its mode assumes");
            b.world.restart(b.stall);
            require(written(b.stall, doubt, b.trader.owner, doubt ? 1 : 0), "replayed alike");
        }
        // The crash table's rows of the held writes: the stall's accept lost, they part (0), the trader dies (1), the
        // stall dies (2), or nothing fails (3). The trader's key comes when the accept does, or at its give-up as its
        // mode assumes: a stall that rebooted does not answer the offer again, as its accept carried an answer, which
        // its ending no longer holds.
        for (const auto part : {0, 1, 2, 3}) {
            Barter b(load);
            b.world.drop = [](const Device& from, std::uint8_t tag, Kind) {
                return from.type == Stall && tag == partial::AnswerFrame::tag;
            };
            b.press(b.trader, event);
            require(b.world.until([&] { return b.stall.escrows(type, Role::Responder) == 1; }), "the stall holds its half");

            if (part == 0)
                b.world.x[10] = 100;
            else if (part == 1)
                b.world.restart(b.trader);
            else if (part == 2)
                b.world.restart(b.stall);

            b.world.drop = nullptr;
            b.world.run(2 * give_up_ms + 2000);
            const auto made = part == 3 || doubt;
            const auto key = part == 3 || (doubt && part != 1);
            require(written(b.stall, made, b.trader.owner, made ? 1 : 0) && b.trader[Key] == (key ? 1u : 0u),
                    "a held part's writes are made when it settles, and in doubt as its mode assumes; the trader's key "
                    "too, unless a reboot made it forget its part");
        }
    }

    { // Two buyers, one key: the second response's test fails on the outcome where the first settles.
        World world(load, true);
        auto& first = world.add(Trader, 10, 0);
        auto& second = world.add(Trader, 11, 0);
        auto& stall = world.add(Stall, 20, 1);
        world.start();
        world.run(2000);
        world.drop = confirms;
        require(world.press(first, "zzkeep") == Play::Result::Applied, "the first buyer asks");
        require(world.until([&] { return stall.escrows(keep, Role::Responder) == 1; }), "the stall holds the key for it");
        require(world.press(second, "zzkeep") == Play::Result::Applied, "the second asks");
        require(world.until([&] { return second.escrows(keep, Role::Initiator) == 0; }), "and is answered");
        require(second.failure() == tet::FailedTrade::Why::Refused && stall.escrows(keep, Role::Responder) == 1,
                "refused while the first is held");
        world.drop = nullptr;
        require(world.until([&] { return stall.escrows(keep, Role::Responder) == 0; }), "the first settles");
        require(stall[ZSold] == 1 && stall[ZBuyer] == first.owner && first[Key] == 1 && second[Key] == 0,
                "only one key leaves");
    }
    { // An answer is the same on every outcome, or the offer is refused: `zzkept`'s answer says whether the stall is
      // shut, which a held `zzkeep` raises.
        World world(load, true);
        auto& first = world.add(Trader, 10, 0);
        auto& second = world.add(Trader, 11, 0);
        auto& stall = world.add(Stall, 20, 1);
        world.start();
        world.run(2000);
        world.drop = confirms;
        require(world.press(first, "zzkeep") == Play::Result::Applied, "the first buyer keeps the key");
        require(world.until([&] { return stall.escrows(keep, Role::Responder) == 1; }), "held");
        require(world.press(second, "zzkept") == Play::Result::Applied, "the second asks");
        require(world.until([&] { return second.escrows(kept, Role::Initiator) == 0; }), "and is answered");
        require(second.failure() == tet::FailedTrade::Why::Refused && stall.escrows(kept, Role::Responder) == 0,
                "refused: its answer's flag of the shut Flag differs on the outcome where the first settles");
        world.drop = nullptr;
        require(world.until([&] { return stall.escrows(keep, Role::Responder) == 0; }), "the first settles");
        require(stall[ZShut] == 1, "the stall is shut");
        require(world.press(second, "zzkept") == Play::Result::Applied, "the second asks again");
        require(world.until([&] { return second.escrows(kept, Role::Initiator) == 0; }) && second[Key] == 1,
                "nothing held: its answer is made, and it settles");
    }
    { // Two held parts that set one field and append to one log (`zzkept` tests nothing): a test of the field holds only
      // if it holds on each of the 4 outcomes; at the settles both appends land and the later set wins.
        World world(load, true);
        auto& first = world.add(Trader, 10, 0);
        auto& second = world.add(Trader, 11, 0);
        auto& stall = world.add(Stall, 20, 1);
        world.start();
        world.run(2000);
        world.drop = confirms;
        require(world.press(first, "zzkept") == Play::Result::Applied, "the first buys");
        require(world.until([&] { return stall.escrows(kept, Role::Responder) == 1; }), "held");
        require(world.press(second, "zzkept") == Play::Result::Applied, "the second buys");
        require(world.until([&] { return stall.escrows(kept, Role::Responder) == 2; }), "both held at once");
        require(stall[ZBuyer] == 0 && world.press(stall, "zzlook") == Play::Result::Refused,
                "a test of the field, true as committed, is refused for the outcomes where a set lands");
        world.drop = nullptr;
        require(world.until([&] { return stall.escrows(kept, Role::Responder) == 0; }), "both settle");
        const auto buyer = stall[ZBuyer];
        require((buyer == first.owner || buyer == second.owner) && first[Key] == 1 && second[Key] == 1 && log(stall) == 2,
                "the later settle's value, and both appends");
        world.restart(stall);
        require(stall[ZBuyer] == buyer && log(stall) == 2, "replayed alike");
    }
}

} // namespace

/**
 * Two devices of one class trade (teammates test game): the one that starts the trade runs the request, the other the
 * response, as the offer says, whatever their ids. Each half names its own device's fields; the gold moves from the one
 * that started it. Both may start one at once, and each settles.
 */
void same_class(const Loader& load) {
    World world(load, false, true);
    auto& ann = world.add(Teammate, 20, 0);
    auto& ben = world.add(Teammate, 10, 1);
    world.start();
    world.run(2000);

    require(world.press(ann, "give") == Play::Result::Applied && ann.out(TeamGold) == 5 &&
                ann.escrows(give, Role::Initiator) == 1,
            "Ann, the higher id, starts a trade with her teammate: her 5 gold are reserved");
    require(world.until([&] { return ann.escrows(give, Role::Initiator) == 0 && ben.escrows(give, Role::Responder) == 0 &&
                                     ben[TeamGold] == 15; }),
            "the trade settles");
    require(ann[TeamGold] == 5 && ann[Given] == 1 && ann[Got] == 0, "Ann ran the request and gave");
    require(ben[Given] == 0 && ben[Got] == 1, "Ben ran the response");

    require(world.press(ben, "give") == Play::Result::Applied, "Ben gives back");
    require(world.until([&] { return ann[TeamGold] == 10 && ben.escrows(give, Role::Responder) == 0 &&
                                     ben.escrows(give, Role::Initiator) == 0; }),
            "and it settles the other way");
    require(ben[TeamGold] == 10 && ben[Given] == 1 && ann[Got] == 1, "each side ran its own half");

    require(world.press(ann, "give") == Play::Result::Applied && world.press(ben, "give") == Play::Result::Applied,
            "both start a trade at once");
    require(world.until([&] {
        return ann.play->transactions().escrows().empty() && ben.play->transactions().escrows().empty();
    }), "both trades end");
    require(ann[TeamGold] == 10 && ben[TeamGold] == 10 && ann[Given] == 2 && ann[Got] == 2 && ben[Given] == 2 &&
                ben[Got] == 2,
            "both settle, and the gold is where it started");
    require(world.reported(give, Role::Initiator, Ending::Settled) == 4 &&
                world.reported(give, Role::Responder, Ending::Settled) == 4,
            "every part reports it settled");
    std::cout << "two devices of one class trade, either one starting\n";
}

int main(int argc, char** argv) {
    require(argc >= 4, "usage: partial_transaction_tests <partial-packs/package.bin> <barter/package.bin> "
                       "<teammates/package.bin> [seeds]");

    bricks::tet::MemoryFileStore library_files(64 * 4096);
    tet::Library library(library_files);
    const auto put = [&](const char* path) {
        std::ifstream input(path, std::ios::binary);
        return library.put(Bytes{std::istreambuf_iterator<char>(input), {}});
    };
    const auto id = put(argv[1]);
    const auto barter_id = put(argv[2]);
    const auto teammates_id = put(argv[3]);
    const auto index = tet::decode_package_index(library.package_source(id));
    const auto barter_index = tet::decode_package_index(library.package_source(barter_id));
    const auto teammates_index = tet::decode_package_index(library.package_source(teammates_id));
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

    const Loader teammates = [&](std::size_t class_index) {
        return bayou::load_class<bayou::SessionGame>(teammates_index, library.package_code(teammates_id), class_index,
                                                     teammates_index.adapter_range(class_index, "generic"),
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
    torn_visit_then_ending(load);
    visit_keeps_the_responder_table(load);
    offer_lost(load);
    accept_lost(load);
    confirm_lost(load);
    refusal(load);
    reboots(load);
    responder_reboot(load, barter);
    atomic(load);
    endings_past_outbox(load);
    torn_records(load);
    neighbors(load);
    pause(load);
    new_run(load);
    tables(load);
    snapshots(load);

    refund_at_maximum(barter);
    reserved_units(barter);
    reserved_room(barter);
    data_word_over_radio(barter);
    confirm_lost_both_ways(barter);
    crash_table(barter);
    held_back(barter);
    held_writes(barter);
    answer_frames();
    messages(barter);

    same_class(teammates);

    const auto seeds = argc > 4 ? static_cast<unsigned>(std::atoi(argv[4])) : 20;
    const auto started = std::chrono::steady_clock::now();
    property(load, barter, seeds);
    std::cout << "property took "
              << std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count()
              << " s\n";
    std::cout << "partial-root transactions passed\n";
}
