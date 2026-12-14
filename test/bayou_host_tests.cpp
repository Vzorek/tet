#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/guests/host.hpp"
#include "bricks/tet/node.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/root_views.hpp"
#include "support/fake_card.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>
#include <memory>
#include <new>
#include <numeric>
#include <source_location>

// Guests: cards of the `card-trucks` example visiting two box hosts, each event journaled by its host as its own, under
// a full root (whose views keep every card) and a partial root (where a guest's requests go out through its host's
// outbox). See docs/cards.md.

namespace tet = bricks::tet;
namespace bayou = tet::bayou;

using Outcome = bayou::Host::Visit::Outcome;
using Status = bayou::CardStore::Status;
using Commit = bayou::CardStore::Commit;

// Heap accounting for the host's RAM measurement: bytes held now, and the most held since the last reset.
namespace heap {

std::size_t held = 0;
std::size_t peak = 0;

} // namespace heap

void* operator new(std::size_t size) {
    auto* block = static_cast<std::size_t*>(std::malloc(size + sizeof(std::max_align_t)));

    if (!block)
        throw std::bad_alloc();

    *block = size;
    heap::held += size;
    heap::peak = std::max(heap::peak, heap::held);
    return reinterpret_cast<char*>(block) + sizeof(std::max_align_t);
}

void operator delete(void* pointer) noexcept {
    if (!pointer)
        return;

    auto* block = reinterpret_cast<std::size_t*>(static_cast<char*>(pointer) - sizeof(std::max_align_t));
    heap::held -= *block;
    std::free(block);
}

void* operator new[](std::size_t size) {
    return operator new(size);
}

void operator delete[](void* pointer) noexcept {
    operator delete(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
    operator delete(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
    operator delete(pointer);
}

namespace {

using tet::test::FakeCard;

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << "requirement failed at line " << where.line() << '\n';
        std::abort();
    }
}

struct Flash {
    esp_partition_t journal{16 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};

    tet::test::Node::Storage storage() {
        return {.journal = &journal, .library = &library_files};
    }
};

/// Where the truck's fields are in its state bytes on a card, in name order: u8s but for the u32s delivered,
/// inspections, the rest's due time and visits' own component.
struct Truck {
    static constexpr std::uint16_t cargo = 0, delivered = 1, inspections = 5, last = 9, shifts = 11, visits = 12,
                                   wares = 16, watched = 17, rest_due = 18;
};

std::uint32_t at(const bayou::SessionGame::State& state, std::uint16_t offset, std::uint8_t width = 4) {
    return static_cast<std::uint32_t>(bayou::load_value(state, {.offset = offset, .width = width}));
}

/// Where the box's fields are in its state, in name order.
struct Box {
    static constexpr std::size_t docked = 0, follows = 1, laden = 2, seen = 3, served = 4, undocked = 5, wares = 6;
};

constexpr std::uint64_t root_mac = 11, a_mac = 22, b_mac = 33;

/// Field `index` of a box's own state.
std::uint64_t box(tet::test::Node& host, std::size_t index) {
    return host.partial()->local()->value(index);
}
constexpr std::size_t box_class = 0, truck_class = 1; // Classes in order: box, truck, the game.

/// A host's play that journals nothing, as one that loses power before its journal append.
class Lost final : public bayou::Host::Own {
  public:
    Turn begin(bayou::DeviceTime) override {
        return {.reads = m_unheard, .values = m_values};
    }

    std::uint64_t value(std::uint32_t, std::uint32_t absent) const override {
        return absent;
    }

    bool take(const bayou::Host::Held&, bayou::Host::Guest&) override {
        return true;
    }

    bool enter(bayou::Host::Guest&, bayou::DeviceTime) override {
        return false;
    }

    bool journal(const bayou::Host::Visit&, std::uint64_t) override {
        return false;
    }

    void leave(const bayou::Host::Leaving&, bayou::DeviceTime) override {}

  private:
    struct Unheard final : bayou::Reads {
        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t, const bayou::NeighborQuery&) const override {
            return 0;
        }
    } m_unheard;
    std::array<std::uint8_t, bayou::SessionGame::max_record_bytes> m_values{};
};

/// The guest classes host A would load, outside any session.
std::unique_ptr<bayou::Host> host_a(const std::vector<std::uint8_t>& bytes, const tet::PackageIndex& index,
                                    std::uint32_t session_tag, const tet::Setup* setup = nullptr) {
    const auto code = [&bytes](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    return std::make_unique<bayou::Host>(index, code, box_class, "reader", session_tag, a_mac,
                                         std::make_shared<bayou::JsEngine>(bayou::SessionGame::arena_bytes), setup);
}

/// A root of the office class and two box hosts, A and B, under a full root (`trucks`) or a partial one
/// (`trucks-partial`). Host A can be rebooted.
class Field {
  public:
    std::vector<std::uint8_t> _bytes;
    tet::PackageIndex _index;
    tet::RootType _root_type;
    Flash _root_flash, _a_flash, _b_flash;
    std::unique_ptr<tet::test::Node> _root, _a, _b;
    std::uint64_t _now = 0;
    std::uint16_t _setup = 0;
    std::uint64_t _nonce = 7; ///< Every session differs, so that each gets a session of its own.
    bool _b_deaf = false;     ///< Host B hears nothing from the root.

    Field(const std::string& packages, const std::string& game, tet::RootType root_type)
        : _bytes(tet::test::read_package(packages, game)), _index(tet::decode_package_index(_bytes)),
          _root_type(root_type) {
        _root = std::make_unique<tet::test::Node>(_root_flash.storage(), root_mac, "laptop", "office",
                                                  tet::bayou::link_datagram_bytes, true, [this] { return ++_nonce; },
                                                  root_type);
        tet::test::wire(*_root, [this](const auto& packet) {
            _a->receive(root_mac, packet, _now);

            if (!_b_deaf)
                _b->receive(root_mac, packet, _now);
        });
        boot(_a, _a_flash, a_mac);
        boot(_b, _b_flash, b_mac);
        const tet::Setup setup{.number = 1, .name = "trucks", .game = _index.name};
        _root->library().put(tet::encode(setup));
        _setup = setup.number;
        _root->library().put(_bytes);

        for (auto* host : {_a.get(), _b.get()}) {
            host->library().put(_bytes);
            host->library().put(tet::encode(setup));
        }

        new_session();
        _root->start(_now);
        run(_now + 2000);
    }

    tet::test::Node& root() {
        return *_root;
    }

    tet::test::Node& a() {
        return *_a;
    }

    tet::test::Node& b() {
        return *_b;
    }

    void new_session() {
        const auto session = _root->create_session(_setup, _now);
        require(session != 0);

        run(_now + 3000);
        require(_root->problem().empty() && _a->problem().empty() && _b->problem().empty());
        require(_a->status() == tet::test::Node::Status::Loaded && _b->status() == tet::test::Node::Status::Loaded);
    }

    void run(std::uint64_t until) {
        for (; _now < until; _now += 100) {
            _root->poll(_now);
            _a->poll(_now);
            _b->poll(_now);
        }
    }

    /// Long enough for the root to hear what the hosts journaled, and for them to hear its acks.
    void settle() {
        run(_now + 40'000);
    }

    void reboot_a() {
        boot(_a, _a_flash, a_mac);
        _a->poll(_now);
        require(_a->status() == tet::test::Node::Status::Loaded);
    }

    std::uint32_t session_tag() const {
        const auto& control = _root->device().state();
        return bayou::CardStore::session_tag(control.root, control.session);
    }

    bayou::Host::Visit visit(tet::test::Node& host, bayou::CardSession& card, const std::string& input) {
        return host.visit(card, input, _now);
    }

    /// A full root's view of a device: a host, or a card, null before a host's `V` record of it arrived.
    const tet::partial::RootViews::Device* view(std::uint64_t card) const {
        return _root->partial()->views()->device(card);
    }

  private:
    void boot(std::unique_ptr<tet::test::Node>& host, Flash& flash, std::uint64_t mac) {
        host.reset();
        host = std::make_unique<tet::test::Node>(flash.storage(), mac, "reader", "box", tet::bayou::link_datagram_bytes,
                                                 false, [mac] { return mac; }, _root_type);
        tet::test::wire(*host, [this, mac](const auto& packet) { _root->receive(mac, packet, _now); });
    }
};

/**
 * Provisioning (docs/sessions.md): before the first start a card held to a host gets its class; the organizer's values
 * for it reach the host, which writes them at the card's next visit and tells the root.
 */
void cards_in_provisioning(Field& field) {
    auto& reader = field.a().hardware();
    FakeCard card(720);
    field.new_session();
    field.root().provision(true, field._now);
    field.run(field._now + 2000);
    require(field.a().provisioning() && field.a().started_session() != 0);

    reader._guest = tet::GuestType::Card;
    auto visit = field.visit(field.a(), card, "load");
    require(visit.outcome == Outcome::NoEvent && visit.game != nullptr && visit.slot.events == 0);
    field.run(field._now + 3000);

    const auto revisits = field.a().revisits();
    const tet::partial::Correction::Write cargo{.code = visit.game->field(0).code, .value = 3};
    const auto number = field.root().correct(card.id(), {&cargo, 1}, field._now);
    field.run(field._now + 2000);
    require(field.a().revisits() == revisits + 1);

    visit = field.visit(field.a(), card, "load");
    require(visit.outcome == Outcome::Committed && !visit.journaled && at(visit.slot.state, Truck::cargo) == 3);
    // The box adapter's provisioning screen, with the card on the reader.
    field.a().render(field._now);
    require(field.a().hardware()._shown == "prepare " + std::to_string(card.id()));
    require(field.visit(field.a(), card, "load").outcome == Outcome::NoEvent);
    field.run(field._now + 4000);

    const auto& corrections = field.root().partial()->root()->corrections();
    require(corrections.entries().back().correction.number == number &&
            corrections.status(corrections.entries().back()) == tet::partial::Corrections::Status::Delivered);

    // A device's values the same way, under either root.
    // Its own value again, so that the tests after this one play on as before.
    const auto kept = box(field.a(), 0);
    const tet::partial::Correction::Write same{.code = field.a().game()->field(0).code, .value = kept};
    const auto own = field.root().correct(a_mac, {&same, 1}, field._now);
    field.run(field._now + 3000);
    require(field.a().partial()->local()->corrected() == own && box(field.a(), 0) == kept);

    field.root().provision(false, field._now);
    field.root().start(field._now);
    field.run(field._now + 2000);
    visit = field.visit(field.a(), card, "load");
    require(visit.outcome == Outcome::Committed && visit.slot.events != 0);
    reader._guest.reset();
    field.run(field._now + 3000);
}

/**
 * Under a partial root no device says that a correction arrived (docs/sessions.md#provisioning): the root sends a
 * device's pending corrections of the phase folded into one, so a second correction reaches a device that applied the
 * first, the later value winning, and `corrections` lists them as sent once the phase ends. Folded, they set at most 16
 * values.
 */
void corrections_fold_under_a_partial_root(Field& field) {
    using Write = tet::partial::Correction::Write;
    using CorrectionStatus = tet::partial::Corrections::Status;
    field.root().device().pause(field._now);
    field.run(field._now + 2000);
    field.root().provision(true, field._now);
    field.run(field._now + 2000);
    require(field.a().provisioning());

    const auto& game = *field.a().game();
    const auto served = box(field.a(), 0), wares = box(field.a(), 1);
    const std::vector<Write> first{{.code = game.field(0).code, .value = served + 1},
                                   {.code = game.field(1).code, .value = wares + 1}};
    const auto one = field.root().correct(a_mac, first, field._now);
    field.run(field._now + 3000);
    require(field.a().partial()->local()->corrected() == one && box(field.a(), 0) == served + 1);

    const Write back{.code = game.field(0).code, .value = served};
    const auto two = field.root().correct(a_mac, {&back, 1}, field._now);
    field.run(field._now + 3000);
    require(field.a().partial()->local()->corrected() == two && box(field.a(), 0) == served &&
            box(field.a(), 1) == wares + 1);

    std::vector<Write> many;

    for (std::uint32_t code = 1; code <= 15; ++code)
        many.push_back({.code = code, .value = 1});

    std::string refused;

    try {
        field.root().correct(a_mac, many, field._now);
    } catch (const std::invalid_argument& error) {
        refused = error.what();
    }

    require(refused == "a device takes at most 16 values in one phase under a partial root");

    const Write restore{.code = game.field(1).code, .value = wares};
    const auto three = field.root().correct(a_mac, {&restore, 1}, field._now);
    field.run(field._now + 3000);
    require(field.a().partial()->local()->corrected() == three && box(field.a(), 0) == served &&
            box(field.a(), 1) == wares);

    field.root().provision(false, field._now);
    field.root().start(field._now);
    field.run(field._now + 2000);
    const auto& corrections = field.root().partial()->root()->corrections();

    for (const auto& entry : corrections.entries()) {
        const auto number = entry.correction.number;

        if (number == one || number == two || number == three)
            require(corrections.status(entry) == CorrectionStatus::Sent);
    }
}

/**
 * A device whose records name an older owner number than its latest admission's missed the answer to its latest join:
 * the root answers it again, at most once every 6 s (docs/sessions.md#changing-a-class).
 */
void stale_records_answered_again(Field& field) {
    const auto& control = field.root().device().state();
    const auto* admission = control.admission(a_mac);
    require(admission && admission->owner > 1);

    std::array<std::uint8_t, 32> buffer{};
    bayou::detail::PacketWriter writer(buffer);
    require(writer.byte(tet::UplinkFrame::tag) && writer.number(control.session) &&
            writer.value(a_mac, tet::device_id_bytes) && writer.number(admission->owner - 1) && writer.number(1) &&
            writer.byte(0));
    const std::vector<std::uint8_t> stale(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(writer.size()));
    int answers = 0;
    const auto wire = [&](bool count) {
        tet::test::wire(field.root(), [&field, &answers, count](const auto& packet) {
            if (const auto link = tet::LinkFrame::read(packet); count && link && link->answer(a_mac))
                ++answers;

            field.a().receive(root_mac, packet, field._now);

            if (!field._b_deaf)
                field.b().receive(root_mac, packet, field._now);
        });
    };
    const auto hear = [&] {
        field.root().receive(a_mac, stale, field._now);
        field.run(field._now + 1000);
    };

    wire(true);
    hear();
    require(answers == 1);
    hear();
    require(answers == 1);
    field.run(field._now + 4500);
    hear();
    require(answers == 2);
    wire(false);
}

/// The build's card layout for the example truck, and the reasons a package is refused.
void package_carries_the_card_layout(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto index = tet::decode_package_index(bytes);
    require(index.classes.size() == 3 && index.classes[box_class].name == "box" && !index.classes[box_class].guest);
    require(index.classes[box_class].provisions == truck_class);
    const auto& truck = index.classes[truck_class].guest;
    // A header and two slots of 6 state pages and 4 words: 26 pages, which fit even an NTAG213's 35.
    require(truck && *truck == (tet::PackageIndex::Guest{.hosts = 1u << box_class, .state_pages = 6}));
    require(truck->used_pages() == 6 + 2 * 10 && truck->fits(0));

    // A guest class needs a host class, and cannot be the game; a host provisions a guest class it hosts.
    auto spec = tet::test::decode_spec(bytes);
    require(tet::test::encode_package(spec) == bytes);
    const auto refused = [&](auto change) {
        auto copy = spec;
        change(copy);

        try {
            tet::decode_package_index(tet::test::encode_package(copy));
        } catch (const std::runtime_error&) {
            return true;
        }

        return false;
    };
    require(refused([](auto& s) { s.classes[truck_class].guest->hosts = 1u << truck_class; }));
    require(refused([](auto& s) { s.classes[truck_class].guest->hosts = 8; }));
    require(refused([](auto& s) { s.classes[truck_class].guest->state_pages = 65; }));
    require(refused([](auto& s) { s.classes[truck_class].root = true; }));
    require(refused([](auto& s) { s.classes[box_class].provisions = box_class; }));
    require(!refused([](auto& s) { s.classes[box_class].provisions.reset(); }));

    // A resident cannot join with a guest class.
    const auto problems = tet::join_problems(index, 1, 5, nullptr, "reader", "truck");
    require(problems.size() == 1 && problems[0].code == tet::SetupProblem::Code::GuestClass);
}

/// A setup's card rows travel with it and are checked against the game: a guest class, a match, its keys.
void setup_card_rows(const std::string& packages) {
    using Card = tet::Setup::Row;
    using Code = tet::SetupProblem::Code;
    const auto index = tet::decode_package_index(tet::test::read_package(packages, "trucks"));
    const tet::Setup setup{
        .number = 1,
        .name = "cards",
        .game = index.name,
        .rows = {
            {.match = Card::uid_match, .id = 0x1122'3344'5566, .class_name = "truck"},
            {.match = Card::colour_match | Card::marking_match, .colour = 3, .marking = 700, .class_name = "truck"}}};
    require(tet::decode_setup(tet::encode(setup)) == setup);
    require(tet::validate_setup(index, setup).empty());

    const auto problems = [&](Card row) {
        auto copy = setup;
        copy.rows.push_back(std::move(row));
        std::vector<Code> out;

        for (const auto& problem : tet::validate_setup(index, copy))
            out.push_back(problem.code);

        return out;
    };
    require(problems({.match = 0, .class_name = "truck"}) == std::vector{Code::Row});
    require(problems({.match = Card::uid_match | Card::colour_match, .id = 9, .class_name = "truck"}) ==
            std::vector{Code::Row});
    require(problems({.match = Card::colour_match, .class_name = "ghost"}) == std::vector{Code::UnknownClass});
    require(problems({.match = Card::colour_match, .class_name = "box"}) == std::vector{Code::Row});
    require(problems({.match = Card::mac_match, .id = 7, .class_name = "truck"}) == std::vector{Code::Row});
    require(problems({.match = Card::colour_match, .class_name = "truck", .values = {{.key = 1, .value = 2}}}) ==
            std::vector{Code::ExtraKey});
}

/// Card checks below the visit: models, NXP UIDs, lock bits, layout and UID, slot conflicts and provisioning.
void card_store_checks_cards(const std::string& packages) {
    const auto index = tet::decode_package_index(tet::test::read_package(packages, "trucks"));
    const auto layout = *index.classes[truck_class].guest;
    const bayou::CardImage::Slot state{};
    bayou::CardImage image;
    bayou::CardImage::Header header;

    // Only NXP's 7-byte UIDs and NTAG213, 215 and 216 page counts; a class of 30 state pages does not fit an NTAG213.
    FakeCard other(1);
    other._uid[0] = 0x05;
    FakeCard short_uid(2);
    short_uid._uid.resize(4);
    FakeCard unknown(3, 100);
    FakeCard small(4, 45);

    for (auto* card : {&other, &short_uid, &unknown})
        require(bayou::CardStore::write_label(*card, {}) == Status::Unsupported);

    auto wide = layout;
    wide.state_pages = 30;
    require(bayou::CardStore(small, wide, 2, 9).check() == Status::Undersized);
    require(bayou::CardStore(small, layout, 2, 9).check() == Status::Ok);

    FakeCard locked(5);
    locked._pages[2] = {0, 0, 0x20, 0};
    require(bayou::CardStore(locked, layout, 2, 9).check() == Status::Locked);

    // Every model takes the same layout.
    for (const auto pages : {45u, 135u, 231u}) {
        FakeCard card(6, pages);
        bayou::CardStore store(card, layout, 2, 9);
        require(store.check() == Status::Ok && store.provision(state, header) == Commit::Committed);
        require(header.card == card.id() && header.class_id() == 2 && header.layout >> 8 == 6);
        require(store.load(header, image) == Status::Ok && image.slot.revision == 1 && image.slot.events == 0);
    }

    FakeCard card(7);
    require(bayou::CardStore(card, layout, 2, 9).provision(state, header) == Commit::Committed);
    std::optional<bayou::CardImage::Header> read;
    require(bayou::CardStore::read_header(card, read) && read && read->session == 9 && read->card == card.id());
    require(bayou::CardStore(card, layout, 1, 9).load(header, image) == Status::WrongLayout);

    // A copy of the pages on a card with another UID.
    FakeCard copy(8);
    copy._pages = card._pages;
    require(bayou::CardStore(copy, layout, 2, 9).load(header, image) == Status::WrongCard);

    // Two slots claiming one revision with different contents.
    require(bayou::CardStore(card, layout, 2, 9).load(header, image) == Status::Ok);
    auto twin = image.slot;
    twin.state[0] = 5;
    require(bayou::CardStore(card, layout, 2, 9).commit(image, twin) == Commit::Committed);
    require(bayou::CardStore(card, layout, 2, 9).load(header, image) == Status::Conflict);

    // The persistent page: a marker, a colour and a marking; anything else is unlabelled.
    std::optional<bayou::CardLabel> label;
    require(bayou::CardStore::read_label(card, label) && !label);
    require(bayou::CardStore::write_label(card, {.colour = 3, .marking = 700}) == Status::Ok);
    require(card._pages[4] == bayou::CardSession::Page{0x50, 3, 0xbc, 0x02});
    require(bayou::CardStore::read_label(card, label) && label == bayou::CardLabel{3, 700});

    // A page that holds the label already is not written again.
    const auto writes = card._writes;
    require(bayou::CardStore::write_label(card, {.colour = 3, .marking = 700}) == Status::Ok && card._writes == writes);
}

/**
 * One card moves A, B, A, B under a full root: state travels on the card, each host journals the events it ran as its
 * own `V` records, and the root's view of the card follows the newest.
 */
void card_moves_between_hosts(Field& field) {
    FakeCard card(7);

    // The first visit provisions the card as the box's default, a truck, and runs the event, card event 1.
    auto visit = field.visit(field.a(), card, "load");
    require(visit.outcome == Outcome::Committed && visit.card_id == card.id() && visit.number == 1 && visit.journaled);
    require(visit.slot.state[Truck::cargo] == 2 && field.view(card.id()) == nullptr);

    visit = field.visit(field.b(), card, "unload");
    require(visit.outcome == Outcome::Committed && visit.number == 2 && visit.journaled);
    require(visit.slot.state[Truck::cargo] == 0 && at(visit.slot.state, Truck::delivered) == 2);

    visit = field.visit(field.a(), card, "visit");
    require(visit.outcome == Outcome::Committed && visit.number == 3 && at(visit.slot.state, Truck::visits) == 1);

    // A guard that fails refuses the event, and what applied before it, the box's `onEnter`, commits; so does a visit
    // without an event.
    const auto docked = box(field.b(), Box::docked);
    visit = field.visit(field.b(), card, "unload");
    require(visit.outcome == Outcome::Committed && visit.event_refused && !visit.event_applied && visit.number == 3);
    require(at(visit.slot.state, Truck::delivered) == 2 && box(field.b(), Box::docked) == docked + 1);
    visit = field.visit(field.b(), card, "");
    require(visit.outcome == Outcome::Committed && !visit.event_refused && !visit.event_applied && visit.number == 3);

    // A refused event, then one that applies: the next visit's number is the card's next.
    visit = field.visit(field.b(), card, "unload");
    require(visit.outcome == Outcome::Committed && visit.event_refused && visit.number == 3);
    visit = field.visit(field.b(), card, "inspect");
    require(visit.event_applied && visit.number == 4 && at(visit.slot.state, Truck::inspections) == 1);

    require(box(field.b(), Box::docked) == docked + 4);

    // A's `V` of event 3 may reach the root before B's of event 2, which it then ignores.
    field.settle();
    const auto* view = field.view(card.id());
    require(view && view->class_index == truck_class && view->admitted == 4);
    require(view->view->actual() == visit.slot.state);
    require(field.a().partial()->records().acked() == field.a().partial()->records().made());
}

/// A host commits the card and loses power before journaling: its `V` is lost, and the next visit's heals the root's
/// view, as A's reboot replays the `V` records in its journal.
void host_dies_before_its_record(Field& field) {
    FakeCard card(200);
    require(field.visit(field.a(), card, "load").journaled);

    auto dying = host_a(field._bytes, field._index, field.session_tag());
    Lost lost;
    const auto visit = dying->visit(card, "visit", {.now = field._now, .game = 0}, true, lost, {});
    require(visit.outcome == Outcome::Committed && visit.number == 2 && !visit.journaled);
    field.settle();
    require(field.view(card.id())->admitted == 1);

    field.reboot_a();
    require(field.visit(field.a(), card, "inspect").number == 3);
    field.settle();
    const auto& actual = field.view(card.id())->view->actual();
    require(field.view(card.id())->admitted == 3 && actual[Truck::cargo] == 2 && at(actual, Truck::visits) == 1);
}

/**
 * The card leaves during each write of provisioning: until the header's checksum page lands the card is provisioned
 * again at its next visit, and either way it starts with no event. The torn visit read the card's id.
 */
void provisioning_torn_at_every_write(Field& field) {
    // Two slot checksums invalidated, slot A's 9 words and checksum, the header's 5 words and checksum: 18 writes.
    constexpr std::size_t writes = 2 + 10 + 6;
    std::uint16_t serial = 500;

    for (std::size_t step = 0; step < writes; ++step) {
        for (const auto how : {FakeCard::Leave::Before, FakeCard::Leave::Landed, FakeCard::Leave::Torn}) {
            FakeCard card(serial++);
            card.leave_after(step, how);
            const auto visit = field.visit(field.a(), card, "load");
            require(visit.outcome == (step == writes - 1 ? Outcome::Ambiguous : Outcome::NotCommitted));
            require(visit.id() == card.id());

            card.present();
            const auto next = field.visit(field.b(), card, "load");
            require(next.outcome == Outcome::Committed && next.number == 1 && next.slot.state[Truck::cargo] == 2);
        }
    }
}

/// A card of another session's run of one number, as another root's would be, is provisioned anew under this session's tag.
void card_of_another_session(Field& field) {
    const auto& control = field.root().device().state();
    FakeCard card(800);
    bayou::CardImage::Header header;
    const auto tag = bayou::CardStore::session_tag(control.root, control.session + 1);
    bayou::CardStore other(card, *field._index.classes[truck_class].guest, truck_class + 1, tag);
    require(other.provision({.state = {9}}, header) == Commit::Committed);
    require(field.visit(field.a(), card, "load").slot.state[Truck::cargo] == 2);

    std::optional<bayou::CardImage::Header> read;
    require(bayou::CardStore::read_header(card, read) && read->session == field.session_tag());
}

/**
 * The card leaves during each write of a visit. Before the commit page the previous state stands; on the commit page
 * the visit is ambiguous, and the next host finds out which state stands. Neither host journals the event.
 */
void card_leaves_during_every_write(Field& field) {
    // The revision, event count and timeline count, 6 state words and the checksum page last: 10 writes.
    constexpr std::size_t writes = 10;
    std::uint16_t serial = 100;
    std::vector<std::uint64_t> cards;
    const auto docked = box(field.a(), Box::docked);
    // A host outside the session provisions and reads cards, running nothing.
    const auto reader = host_a(field._bytes, field._index, field.session_tag());
    Lost lost;
    const auto read = [&](FakeCard& card) {
        return reader->visit(card, "", {.now = field._now}, false, lost, field.root().device().state().timeline);
    };

    for (std::size_t step = 0; step < writes; ++step) {
        for (const auto how : {FakeCard::Leave::Before, FakeCard::Leave::Landed, FakeCard::Leave::Torn}) {
            FakeCard card(serial++);
            require(read(card).outcome == Outcome::NoEvent);
            card.leave_after(step, how);
            const auto visit = field.visit(field.a(), card, "load");
            const auto last = step == writes - 1;
            require(visit.outcome == (last ? Outcome::Ambiguous : Outcome::NotCommitted) && !visit.journaled);

            card.present();
            const auto next = read(card);
            const auto on_card = last && how == FakeCard::Leave::Landed;
            require(next.outcome == Outcome::NoEvent && next.slot.events == (on_card ? 1u : 0u));
            require(next.slot.state[Truck::cargo] == (on_card ? 2u : 0u) && box(field.a(), Box::docked) == docked);
            cards.push_back(card.id());
        }
    }

    field.settle();

    for (const auto id : cards)
        require(field.view(id) == nullptr);
}

/**
 * A card's class at its first visit: a row naming its UID, else the first row matching its persistent page, else the
 * host's default; the first match decides, and a class this host does not run leaves the card unhosted. A card keeps
 * its class for the session when it is relabelled.
 */
void precedence(Field& field) {
    using Card = tet::Setup::Row;
    FakeCard named(600), red(601), marked(602), plain(603);
    const tet::Setup setup{.number = 1,
                           .name = "cards",
                           .game = field._index.name,
                           .rows = {{.match = Card::uid_match, .id = named.id(), .class_name = "box"},
                                    {.match = Card::colour_match, .colour = 3, .class_name = "truck"},
                                    {.match = Card::marking_match, .marking = 7, .class_name = "box"}}};
    const auto host = host_a(field._bytes, field._index, field.session_tag(), &setup);
    Lost own;
    const auto visit = [&](bayou::Host& host, FakeCard& card) {
        return host.visit(card, "load", {.now = field._now, .game = 0}, true, own, {});
    };

    for (auto* card : {&named, &red})
        require(bayou::CardStore::write_label(*card, {.colour = 3, .marking = 7}) == Status::Ok);

    require(bayou::CardStore::write_label(marked, {.colour = 1, .marking = 7}) == Status::Ok);

    // The UID row names a class this box does not run: the colour row and the default are not tried.
    require(visit(*host, named).outcome == Outcome::NotHosted && named._writes == 1);
    // Colour 3 comes before marking 7 in the setup.
    require(visit(*host, red).outcome == Outcome::Committed);
    require(visit(*host, marked).outcome == Outcome::NotHosted);
    require(visit(*host, plain).outcome == Outcome::Committed);

    // Relabelled to match the box row, the truck stays a truck for the session.
    require(bayou::CardStore::write_label(red, {.colour = 1, .marking = 7}) == Status::Ok);
    require(visit(*host, red).outcome == Outcome::Committed && visit(*host, red).slot.events == 3);

    // Without the box's default nothing matches an unlabelled card.
    auto index = field._index;
    index.classes[box_class].provisions.reset();
    const auto bare = host_a(field._bytes, index, field.session_tag());
    FakeCard unmatched(604);
    require(visit(*bare, unmatched).outcome == Outcome::NotHosted && unmatched._writes == 0);
}

/// Paused runs no event; an unknown card and a host without guest classes refuse; a new session reprovisions.
void refusals(Field& field) {
    FakeCard card(400);
    require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);

    // The root's office hosts no card.
    require(field.visit(field.root(), card, "load").outcome == Outcome::NotHosted);

    FakeCard unknown(402, 100);
    unknown._uid[0] = 0x05;
    auto visit = field.visit(field.a(), unknown, "load");
    require(visit.outcome == Outcome::Rejected && visit.card == Status::Unsupported);

    // The card game does not allow pausing; Device::pause stands in for the pause a root restart makes. A card is
    // still provisioned while paused.
    FakeCard fresh(403);
    field.root().device().pause(field._now);
    field.run(field._now + 2000);
    require(field.visit(field.a(), card, "load").outcome == Outcome::NoEvent);
    require(field.visit(field.a(), fresh, "load").outcome == Outcome::NoEvent && fresh._writes == 18);

    // The organizer corrects no guest.
    field.settle();
    const tet::partial::Correction::Write cargo{.code = 1, .value = 1};
    std::string refused;

    try {
        field.root().correct(card.id(), {&cargo, 1}, field._now);
    } catch (const std::invalid_argument& error) {
        refused = error.what();
    }

    require(refused == "a guest is not corrected");
    field.root().start(field._now);
    field.run(field._now + 2000);
    require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);

    // A new session: the card belongs to the old one and is provisioned again at its first visit.
    field.new_session();
    field.root().start(field._now);
    field.run(field._now + 2000);
    visit = field.visit(field.b(), card, "load");
    require(visit.outcome == Outcome::Committed && visit.number == 1 && visit.slot.state[Truck::cargo] == 2);
}

/**
 * A visit first applies the timeline events the card missed, in order, each at the game time of its place in the
 * timeline: a shift's rest is due 60 s after the last shift, not after the visit. A card up to date applies none, and
 * one provisioned mid-session starts at the session's count. While paused a visit runs nothing.
 */
void missed_timeline_events(Field& field) {
    FakeCard card(900);
    require(field.visit(field.a(), card, "load").slot.timeline == 0);

    for (int i = 0; i < 3; ++i) {
        require(field.root().input("shift", field._now));
        field.run(field._now + 3000);
    }

    field.run(field._now + 10'000);
    const auto& timeline = field.b().device().state().timeline;
    const auto last = std::ranges::find_if(timeline._entries.rbegin(), timeline._entries.rend(),
                                           [](const auto& entry) { return entry.game(); });
    require(last != timeline._entries.rend());
    const auto shifted = static_cast<std::uint32_t>(timeline.elapsed(last->time));

    // Three reactions, then the event: card events 2 to 5.
    auto visit = field.visit(field.b(), card, "inspect");
    const auto& state = visit.slot.state;
    require(visit.outcome == Outcome::Committed && visit.slot.timeline == 3 && visit.number == 5);
    require(state[Truck::shifts] == 3 && state[Truck::last] == 2 && at(state, Truck::rest_due) == shifted + 60'000);
    require(field.b().device().game_time(field._now) > shifted + 10'000);

    visit = field.visit(field.a(), card, "inspect");
    require(visit.slot.timeline == 3 && visit.slot.state[Truck::shifts] == 3 && visit.number == 6);

    FakeCard late(901);
    visit = field.visit(field.a(), late, "load");
    require(visit.slot.timeline == 3 && visit.slot.state[Truck::shifts] == 0 && visit.number == 1);

    // Paused: the shift waits, and the box does not enter.
    require(field.root().input("shift", field._now));
    field.run(field._now + 3000);
    field.root().device().pause(field._now);
    field.run(field._now + 2000);
    const auto docked = box(field.a(), Box::docked);
    const auto writes = card._writes;
    require(field.visit(field.a(), card, "inspect").outcome == Outcome::NoEvent && card._writes == writes);
    require(box(field.a(), Box::docked) == docked);
    field.root().start(field._now);
    field.run(field._now + 2000);
    visit = field.visit(field.a(), card, "inspect");
    require(visit.slot.timeline == 4 && visit.slot.state[Truck::shifts] == 4);
    require(box(field.a(), Box::docked) == docked + 1);
}

/**
 * The box owns a visit: its `onEnter` reads the truck's cargo before the event, journaled as the box's `E` with what
 * it read, so the root's view of the box and the box's replay after a reboot match its state. The box's `onLeave` runs
 * at the first poll after its reader empties, seeing only the truck's id; before the next visit if the reader never
 * empties; and only once the session resumes if it empties while paused.
 */
void the_host_enters_and_leaves(Field& field) {
    auto& reader = field.a().hardware();
    FakeCard card(950);
    field.run(field._now + 1000);
    const auto docked = box(field.a(), Box::docked);
    const auto undocked = box(field.a(), Box::undocked);

    reader._guest = tet::GuestType::Card;
    require(field.visit(field.a(), card, "load").slot.state[Truck::cargo] == 2);
    require(box(field.a(), Box::docked) == docked + 1 && box(field.a(), Box::seen) == 0);
    field.run(field._now + 1000);
    require(box(field.a(), Box::undocked) == undocked);

    reader._guest.reset();
    field.run(field._now + 100);
    require(box(field.a(), Box::undocked) == undocked + 1 && box(field.a(), Box::seen) == 0);

    // The reader never reports empty: the truck leaves before it enters again.
    reader._guest = tet::GuestType::Card;
    require(field.visit(field.a(), card, "load").slot.state[Truck::cargo] == 4);
    require(field.visit(field.a(), card, "unload").slot.state[Truck::cargo] == 2);
    require(box(field.a(), Box::undocked) == undocked + 2 && box(field.a(), Box::docked) == docked + 3);
    require(box(field.a(), Box::seen) == 4);

    // It leaves while the session is paused: the box's `onLeave` waits for the resume.
    field.root().device().pause(field._now);
    field.run(field._now + 2000);
    reader._guest.reset();
    field.run(field._now + 1000);
    require(box(field.a(), Box::undocked) == undocked + 2);
    field.root().start(field._now);
    field.run(field._now + 2000);
    require(box(field.a(), Box::undocked) == undocked + 3 && box(field.a(), Box::seen) == 4);

    field.settle();
    const auto state = field.a().partial()->local()->state();
    require(field.root().partial()->views()->device(a_mac)->view->actual() == state);
    field.reboot_a();
    require(field.a().partial()->local()->state() == state);
}

/**
 * A truck's `inspect` reads its box's neighborhood field `seen`
 * as the box's `onEnter` left it, which noted the truck's cargo, 4: the value lands on the card, and in
 * the root's view of the card through the box's `V`, as the root replays no guest logic.
 */
void truck_reads_its_box(Field& field) {
    FakeCard card(1300);
    require(field.visit(field.a(), card, "load").journaled);
    require(field.visit(field.b(), card, "load").slot.state[Truck::cargo] == 4);

    const auto visit = field.visit(field.a(), card, "inspect");
    require(visit.outcome == Outcome::Committed && visit.slot.state[Truck::watched] == 4);
    field.settle();
    require(field.view(card.id())->view->actual() == visit.slot.state);
}

/**
 * A visit resolves a transaction between the truck and its box whole: the truck's `buy` takes a ware from the box (host
 * to guest, started by the guest's event), and the box's `onEnter` takes up to two from a truck that docks (guest to
 * host, the least of the truck's wares and 2, which the box answers): it fits down to the 1 ware the truck has; a truck with none refuses. Wares are conserved over a session of visits; the root's views of the boxes and of the card agree with both
 * endings, and so does a box's replay after a reboot.
 */
void transactions_within_a_visit(Field& field) {
    FakeCard card(1200);
    const auto wares = [&] { return box(field.a(), Box::wares) + box(field.b(), Box::wares); };
    const auto total = wares();

    const auto docked = box(field.a(), Box::docked);
    auto visit = field.visit(field.a(), card, "buy");
    require(visit.outcome == Outcome::Committed && !visit.event_refused && visit.slot.state[Truck::wares] == 1);
    require(wares() == total - 1 && box(field.a(), Box::docked) == docked + 1); // A truck without wares refuses the trade.
    visit = field.visit(field.b(), card, "");
    require(visit.slot.state[Truck::wares] == 0 && wares() == total); // The trade fitted its 2 to the truck's 1.

    for (int i = 0; i < 20; ++i) {
        visit = field.visit(i % 2 ? field.a() : field.b(), card, i % 3 ? "buy" : "inspect");
        require(visit.outcome == Outcome::Committed && wares() + visit.slot.state[Truck::wares] == total);
    }

    field.settle();
    const auto& views = *field.root().partial()->views();
    require(views.device(a_mac)->view->actual() == field.a().partial()->local()->state());
    require(views.device(b_mac)->view->actual() == field.b().partial()->local()->state());
    require(field.view(card.id())->view->actual() == visit.slot.state);
    const auto state = field.a().partial()->local()->state();
    field.reboot_a();
    require(field.a().partial()->local()->state() == state);
}

/**
 * The card leaves at each write of a visit that buys a ware. Until the commit page lands neither side changes: the box
 * journals nothing and the card keeps its state. A commit page that landed unseen leaves the ware both on the card and
 * in the box (`Ambiguous`).
 */
void transaction_torn_at_every_write(Field& field) {
    const auto reader = host_a(field._bytes, field._index, field.session_tag());
    Lost lost;
    const auto read = [&](FakeCard& card) {
        return reader->visit(card, "", {.now = field._now}, false, lost, field.root().device().state().timeline);
    };
    std::uint16_t serial = 1300;

    for (std::size_t step = 0; step < 10; ++step) {
        for (const auto how : {FakeCard::Leave::Before, FakeCard::Leave::Landed, FakeCard::Leave::Torn}) {
            FakeCard card(serial++);
            require(read(card).outcome == Outcome::NoEvent);
            const auto wares = box(field.a(), Box::wares);
            card.leave_after(step, how);
            require(!field.visit(field.a(), card, "buy").journaled && box(field.a(), Box::wares) == wares);
            card.present();
            const auto on_card = step == 9 && how == FakeCard::Leave::Landed;
            require(read(card).slot.state[Truck::wares] == (on_card ? 1u : 0u));
        }
    }
}

/// Power fails after the card committed a purchase, before the box journaled its ending: the ware is on the card and
/// still in the box, doubled.
void transaction_cut_after_the_commit(Field& field) {
    FakeCard card(1400);
    const auto wares = [&] { return box(field.a(), Box::wares) + box(field.b(), Box::wares); };
    const auto total = wares();
    field._a_flash.journal.writes_until_failure = 0;
    field.visit(field.a(), card, "buy");
    field._a_flash.journal.writes_until_failure = -1;
    field.reboot_a();
    field.run(field._now + 1000);
    require(wares() == total);

    // The next box takes the ware the card kept.
    const auto visit = field.visit(field.b(), card, "inspect");
    require(visit.slot.state[Truck::wares] == 0 && wares() == total + 1);
}

/// A host in labelling mode writes each card's persistent page, the marking counting up, and runs no game.
void labelling(Field& field) {
    auto& host = field.a();
    FakeCard first(700), second(701);
    host.label(bayou::CardLabel{.colour = 3, .marking = 7});
    auto visit = field.visit(host, first, "load");
    require(visit.outcome == Outcome::NoEvent && visit.id() == first.id() && first._writes == 1);
    require(field.visit(host, second, "load").outcome == Outcome::NoEvent);
    host.label(std::nullopt);

    std::optional<bayou::CardLabel> label;
    require(bayou::CardStore::read_label(second, label) && label == bayou::CardLabel{3, 8});
    require(field.visit(host, first, "load").outcome == Outcome::Committed);
}

/// What the root's console says of the card on box A's reader: its id, class, colour, marking and whether it was heard.
/// The line ends with the box's own colour and marking.
std::string guest_at_a(Field& field) {
    for (int at = 0; at < 4; ++at) {
        std::istringstream line(*tet::linking_command(field.root(), "devices " + std::to_string(at), field._now));
        std::vector<std::string> words{std::istream_iterator<std::string>(line), {}};

        if (words.size() == 23 && words[6] == tet::detail::hex_number(a_mac, 12)) {
            const auto age = words[20] == "-" ? "-" : tet::detail::read_hex_number(words[20]) < 70'000 ? "now" : "old";
            return words[16] + " " + words[17] + " " + words[18] + " " + words[19] + " " + age;
        }
    }

    return "not listed";
}

/// The root hears which card lies on a box's reader, also before the start, when no card is initialized.
void guest_on_a_host(Field& field) {
    auto& reader = field.a().hardware();
    FakeCard card(700);
    const auto id = tet::detail::hex_number(card.id(), 12);
    require(bayou::CardStore::write_label(card, {.colour = 2, .marking = 17}) == Status::Ok);
    const auto labelled = card._writes;
    field.new_session();
    require(guest_at_a(field) == "- - - - -");

    reader._guest = tet::GuestType::Card;
    require(field.visit(field.a(), card, "load").outcome == Outcome::NoEvent && card._writes == labelled);
    field.run(field._now + 3000);
    require(guest_at_a(field) == id + " - 2 11 now");

    // Started, it is.
    field.root().start(field._now);
    field.run(field._now + 2000);
    require(field.a().started_session() == field.root().device().state().session);
    require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);
    field.run(field._now + 3000);
    require(guest_at_a(field) == id + " truck 2 11 now");

    // It stays for minutes; the next card has no label.
    field.run(field._now + 300'000);
    require(guest_at_a(field) == id + " truck 2 11 now");
    FakeCard other(701);
    require(field.visit(field.a(), other, "load").outcome == Outcome::Committed);
    field.run(field._now + 3000);
    require(guest_at_a(field) == tet::detail::hex_number(other.id(), 12) + " truck - - now");

    // In a pause a card of this session reads as before.
    field.root().device().pause(field._now);
    field.run(field._now + 2000);
    require(field.visit(field.a(), card, "load").outcome == Outcome::NoEvent);
    field.run(field._now + 3000);
    require(guest_at_a(field) == id + " truck 2 11 now");
    field.root().start(field._now);

    reader._guest.reset();
    field.run(field._now + 3000);
    require(guest_at_a(field) == "- - - - -");

    // A tap is too short to tell.
    reader._guest = tet::GuestType::Card;
    field.visit(field.a(), card, "load");
    field.run(field._now + 1000);
    require(guest_at_a(field) == "- - - - -");
    reader._guest.reset();

    for (int i = 0; i < 50; ++i) {
        field.run(field._now + 100);
        require(guest_at_a(field) == "- - - - -");
    }

    // Another session's word, and a stranger's, is none.
    for (const auto& [sender, other_run] : {std::pair{a_mac, 1u}, std::pair{a_mac + 100, 0u}}) {
        const auto session = static_cast<std::uint32_t>(field.root().device().state().session) + other_run;
        field.root().receive(sender, tet::GuestFrame{.session = session, .card = card.id()}.encode(), field._now);
        require(guest_at_a(field) == "- - - - -");
    }

    // A box that is off with a card on it: forgotten.
    reader._guest = tet::GuestType::Card;
    field.visit(field.a(), card, "load");
    field.run(field._now + 3000);
    require(guest_at_a(field) == id + " truck 2 11 now");

    for (const auto until = field._now + tet::GuestSender::forgotten_ms + 60'000; field._now < until;
         field._now += 1000)
        field.root().poll(field._now);

    require(guest_at_a(field) == "- - - - -");
    reader._guest.reset();
    field.run(field._now + 5000);
}

/**
 * The render reads the card on the reader as `game.guest`: the type while the hardware reports one, the card id once a
 * visit read it, or why the visit refused it; nothing once the card is gone. The box's render shows them.
 */
void rendering_a_visit(Field& field) {
    auto& host = field.a();
    auto& reader = host.hardware();
    const auto shown = [&] {
        host.render(field._now);
        return reader._shown.value_or("none");
    };
    const auto served = shown();
    require(served.find(' ') == std::string::npos);

    reader._guest = tet::GuestType::Card;
    require(shown() == served + " card reading");

    FakeCard card(31);
    require(field.visit(host, card, "load").outcome == Outcome::Committed);
    require(shown() == served + " card " + std::to_string(card.id()));

    FakeCard other(32);
    other._uid[0] = 0x05;
    require(field.visit(host, other, "load").outcome == Outcome::Rejected);
    require(shown() == served + " card Unsupported");

    // The card leaves: the renderer hears of no guest, and the next card starts unread.
    reader._guest.reset();
    require(shown() == served);
    reader._guest = tet::GuestType::Card;
    require(shown() == served + " card reading");
    reader._guest.reset();

    // The tick hands the same text to the hardware.
    host.tick(field._now);
    require(reader._shown == served);

    // Once a visit finished, the next tick renders it done (`"guestDone"`), the card free to leave. The box's onEnter
    // trade with the empty truck was refused, which the host hears over the radio before that tick: both wait, and
    // each is an event of its own, so the tick after renders the failure (`"tradeFailed"`), which the box counts; the
    // card is then no longer done.
    reader._guest = tet::GuestType::Card;
    require(field.visit(host, card, "").outcome == Outcome::Committed);
    field.run(field._now + 1000);
    host.tick(field._now);
    require(reader._shown == served + " card " + std::to_string(card.id()) + " done");
    host.tick(field._now);
    require(reader._shown == served + " failed 1 card " + std::to_string(card.id()));
    reader._guest.reset();

    // An idle host whose render asks for no frame renders only when what it reads changes, not at every tick: in 10 s
    // of ticks every 20 ms, once at most, for what the field's traffic changed.
    host.tick(field._now);
    const auto renders = host._renders;

    for (int i = 0; i < 500; ++i) {
        if (i % 5 == 0)
            field.run(field._now + 100);

        host.tick(field._now + i % 5 * 20);
    }

    std::cout << "an idle host's render: " << host._renders - renders << " calls in 10 s of 500 ticks\n";
    require(host._renders - renders <= 1);

    // An input renders at the next tick, even one that changes no state: it may change the render's context.
    const auto idle = host._renders;
    host.tick(field._now);
    require(host._renders == idle);
    require(!host.input("nothing", field._now));
    host.tick(field._now);
    require(host._renders == idle + 1);
}

/// A hard error drops a finished visit's "done": the next session's first render is a change.
void done_ends_with_a_hard_error(Field& field) {
    auto& reader = field.a().hardware();
    FakeCard card(36);
    reader._guest = tet::GuestType::Card;
    field._a_flash.journal.writes_until_failure = 0;
    field.visit(field.a(), card, "load"); // The card commits; the host's journal refuses its record.
    field._a_flash.journal.writes_until_failure = -1;
    field.run(field._now + 1000);
    field.a().tick(field._now);
    require(reader._error.has_value());

    field.new_session();
    field.root().start(field._now);
    field.run(field._now + 2000);
    field.a().tick(field._now);
    require(!reader._error && reader._shown && !reader._shown->ends_with(" done"));
    reader._guest.reset();
}

/**
 * A guest class that does not load in its host's arena fails the session's opening on the host, which stops with a hard
 * error and keeps polling: the failed run left no airtime source or journal pointer to itself behind (it crashed the
 * host's next poll; docs/architecture.md). The truck's logic holds a large array as it loads.
 */
void oversized_guest_class(const std::string& packages) {
    auto spec = tet::test::decode_spec(tet::test::read_package(packages, "trucks"));
    spec.name = "trucks-oversized";
    spec.classes[truck_class].logic =
        "var pad = []; for (var i = 0; i < 20000; ++i) pad.push({ i: i });\n" + spec.classes[truck_class].logic;
    const auto bytes = tet::test::encode_package(spec);
    Flash root_flash, a_flash;
    std::uint64_t now = 0, nonce = 7;
    tet::test::Node root(root_flash.storage(), root_mac, "laptop", "office", tet::bayou::link_datagram_bytes, true,
                         [&nonce] { return ++nonce; }, tet::RootType::Full);
    tet::test::Node a(a_flash.storage(), a_mac, "reader", "box", tet::bayou::link_datagram_bytes, false,
                      [] { return a_mac; }, tet::RootType::Full);
    tet::test::wire(root, [&](const auto& packet) { a.receive(root_mac, packet, now); });
    tet::test::wire(a, [&](const auto& packet) { root.receive(a_mac, packet, now); });
    const tet::Setup setup{.number = 1, .name = "oversized", .game = spec.name};
    root.library().put(tet::encode(setup));
    root.library().put(bytes);
    a.library().put(bytes);
    a.library().put(tet::encode(setup));
    const auto session = root.create_session(setup.number, now);
    require(session != 0);

    for (; now < 5000; now += 100) {
        root.poll(now);
        a.poll(now);
    }

    require(a.status() == tet::test::Node::Status::Failed && a.error() == tet::Error::Package &&
            a.problem().find("out of memory") != std::string::npos);

    for (; now < 10'000; now += 100) {
        root.poll(now);
        a.poll(now);
    }

    require(a.status() == tet::test::Node::Status::Failed);
}

/**
 * A full root's view of a card starts at the state its first `V` carries: the root does not resolve a card's setup
 * row, and the routing game's truck, whose `colour` is the colour its row matched, has no initial state without one.
 * Its view was once built from that, which threw and marked the host broken (docs/full-root.md).
 */
void card_view_starts_at_its_first_visit(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "routing");
    const auto index = tet::decode_package_index(bytes);
    const tet::PackageCode code = [&bytes](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    const auto load = [&](std::size_t at) {
        return bayou::load_class<bayou::SessionGame>(index, code, at, index.adapter_range(at, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };
    const auto organizer = *index.find_class("game");
    const auto truck = *index.find_class("truck");
    bool refused = false;

    try {
        load(truck)->initial({});
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused);

    // The host is listed as the organizer, with the game-wide duty and round every class reads: the class of a `V`'s
    // sender does not matter.
    const auto key = [&index](std::string_view name) {
        const auto found = std::ranges::find(index.keys, name, [](const auto& k) { return k.name; });
        require(found != index.keys.end());
        return found->key;
    };
    const std::array entries{bayou::SetupEntry{.key = key("duty"), .value = 1},
                             bayou::SetupEntry{.key = key("round"), .value = 900}};
    tet::partial::RootViews views(1, load, {});
    views.add(a_mac, 1, organizer, entries);
    std::array<std::uint8_t, bayou::SessionGame::State{}.size()> state{};
    state[0] = 2; // A blue truck, its first visit logged.
    const tet::partial::LocalRecords::Visit visit{
        .card = 0x0123'4567'89ab, .class_index = static_cast<std::uint8_t>(truck), .number = 1, .state =
            std::span(state).first(load(truck)->state_bytes())};
    tet::partial::LocalRecords::Bytes buffer{};
    const auto record = tet::partial::LocalRecords::encode(visit, buffer);
    views.admit({.device = a_mac, .record = record});
    require(views.device(a_mac)->broken.empty());
    const auto* card = views.device(visit.card);
    require(card && card->class_index == truck && card->admitted == 1 && card->view->actual() == state);

    // A record that does not apply marks its device broken: the root still counts its later records, and applies none.
    views.add(b_mac, 3, organizer, entries);
    auto torn = visit;
    torn.card = 0x0123'4567'89ac;
    torn.state = torn.state.first(torn.state.size() - 1);
    views.admit({.device = b_mac, .record = tet::partial::LocalRecords::encode(torn, buffer)});
    require(!views.device(b_mac)->broken.empty() && views.device(b_mac)->admitted == 1);
    auto later = visit;
    later.card = 0x0123'4567'89ad;
    views.admit({.device = b_mac, .record = tet::partial::LocalRecords::encode(later, buffer)});
    require(views.device(b_mac)->admitted == 2 && views.device(later.card) == nullptr);
}

/// What a host holds for guest classes besides its own session, measured on the build machine.
void host_memory(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto index = tet::decode_package_index(bytes);
    const tet::PackageCode code = [&bytes](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    const auto engine = std::make_shared<bayou::JsEngine>(bayou::SessionGame::arena_bytes);
    const auto before = heap::held;
    heap::peak = heap::held;
    const bayou::Host host(index, code, box_class, "reader", 1, a_mac, engine);
    const auto loading_peak = heap::peak - before;
    const auto resident = heap::held - before;
    std::cout << "host (build machine, " << sizeof(void*) * 8 << "-bit): Host " << sizeof(bayou::Host)
              << " B, resident with the truck class " << resident << " B, loading peak " << loading_peak
              << " B, in the box's arena of " << bayou::SessionGame::arena_bytes << " B; CardImage on the stack " << sizeof(bayou::CardImage) << " B\n";
    // A hosted class takes no arena of its own (docs/architecture.md).
    require(resident < 24 * 1024);
}

/**
 * Under a partial root a truck's unload sends the office a request, which the visited box's outbox carries as its own
 * and the root acknowledges. Unacknowledged, 64 fill the outbox, and the next unload is refused, the card unchanged.
 */
void guest_requests_under_a_partial_root(Field& field) {
    const auto& box = *field.a().partial();
    const auto& root = *field.root().partial();
    const auto delivered = [&] { return root.game()->value(root.root()->state(), 0); };
    FakeCard card(900);
    require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);
    require(field.visit(field.a(), card, "unload").journaled && box.outbox().requests().size() == 1);
    field.settle();
    require(box.outbox().requests().empty() && delivered() == 2);

    for (std::size_t i = 0; i < tet::partial::Outbox::capacity; ++i) {
        require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);
        require(field.visit(field.a(), card, "unload").outcome == Outcome::Committed);
    }

    require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);
    const auto refused = field.visit(field.a(), card, "unload");
    require(refused.outcome == Outcome::NoEvent && refused.event_refused && refused.slot.state[0] == 2);
    require(refused.slot.events == 131);
    field.settle();
    require(field.visit(field.a(), card, "unload").outcome == Outcome::Committed);
    field.settle();
    require(box.outbox().requests().empty() && delivered() == 2 * 66);
}

/// The kinds of the records of host A's current session, oldest first.
std::vector<std::uint8_t> kinds(Field& field) {
    std::vector<std::uint8_t> out;
    tet::DeviceJournal(&field._a_flash.journal).records([&](const auto&, std::span<const std::uint8_t> bytes, auto) {
        out.push_back(bytes[0]);
        return true;
    });
    return out;
}

/**
 * Power is cut at each journal write after the card committed an unload at a box that has served: the box's `onEnter`
 * sends `docked`, then the truck's event `delivered`. The box journals its `E` with `docked`, then the truck's request,
 * as boot numbers them, so what survives is numbered on from the last; with the `E` and one `R` journaled, that `R` is
 * the box's.
 */
void host_requests_first_after_a_cut(Field& field) {
    using Records = tet::partial::LocalRecords;
    require(field.a().input("serve", field._now));
    auto one = false;

    for (int cut = 0; cut < 8; ++cut) {
        FakeCard card(static_cast<std::uint16_t>(1000 + cut));
        require(field.visit(field.a(), card, "load").journaled);
        field.settle();
        const auto made = field.a().partial()->outbox().made();
        const auto before = kinds(field).size();
        field._a_flash.journal.writes_until_failure = cut;
        field.visit(field.a(), card, "unload"); // A failed write may throw out of the visit, after the card committed.
        field._a_flash.journal.writes_until_failure = -1;
        const auto after = kinds(field);
        one = one || std::vector(after.begin() + static_cast<std::ptrdiff_t>(before), after.end()) ==
                         std::vector<std::uint8_t>{Records::event_kind, Records::request_kind};
        field.reboot_a();

        const auto& outbox = field.a().partial()->outbox();
        require(outbox.made() == made + outbox.requests().size());

        for (std::size_t i = 0; i < outbox.requests().size(); ++i) {
            const auto& request = outbox.requests()[i];
            require(request.sequence == made + i + 1 && request.data.at(0) == std::array{1, 2}.at(i));
            require(request.handle.has_value());
        }
    }

    require(one);
}

/**
 * Under a partial root a truck's purchase is resolved within the visit like any: the box's ending is an `R` record that
 * stays on the box, never in its outbox, and the ware moves from the box to the card.
 */
void guest_buys_under_a_partial_root(Field& field) {
    const auto& outbox = field.a().partial()->outbox();
    const auto wares = [&] { return field.a().partial()->local()->value(1); }; // The box's served, then wares.
    FakeCard card(1500);
    field.settle();
    const auto before = wares();
    const auto endings = std::ranges::count(kinds(field), tet::partial::LocalRecords::request_kind);
    const auto visit = field.visit(field.a(), card, "buy");
    require(visit.outcome == Outcome::Committed && visit.slot.state[13] == 1 && wares() == before - 1); // The truck's wares.
    require(std::ranges::count(kinds(field), tet::partial::LocalRecords::request_kind) == endings + 1 &&
            std::ranges::count(outbox.requests(), std::uint8_t{0}, &tet::partial::Outbox::Request::type) == 0);
}

/// Transactions in two halves within a visit, started by the truck and by the box: both halves, or nothing where the
/// other refuses or the starter's own half cannot apply, the box's render told of its own failed trade; the box's
/// records replay to the same.
void visits_in_halves(Field& field) {
    FakeCard card(1600), empty(1601);
    const auto cargo = [](const auto& visit) { return +visit.slot.state[0]; };
    const auto bought = [](const auto& visit) { return +visit.slot.state[13]; };
    field.settle();
    require(field.visit(field.a(), empty, "load").journaled && field.visit(field.a(), card, "load").journaled);
    const auto wares = box(field.a(), 1);

    auto visit = field.visit(field.a(), card, "haggle");
    require(cargo(visit) == 1 && bought(visit) == 1 && box(field.a(), 1) == wares - 1);

    for (auto served = box(field.a(), 0); served < 3; ++served)
        require(field.a().input("serve", field._now));

    // The box starts now: a truck with no cargo refuses, as its field would pass its limit; nothing changes, and the
    // box's render is told.
    FakeCard bare(1602);
    visit = field.visit(field.a(), bare, "inspect");
    const auto failure = field.a().partial()->local()->last_failure();
    require(cargo(visit) == 0 && box(field.a(), 1) == wares - 1 && box(field.a(), 0) == 3 && failure &&
            failure->why == tet::FailedTrade::Why::Refused);
    visit = field.visit(field.a(), empty, "inspect");
    require(cargo(visit) == 1 && box(field.a(), 1) == wares - 2 && box(field.a(), 0) == 3);

    // Both: the box takes the last cargo, so the truck's request cannot apply and it does nothing.
    visit = field.visit(field.a(), card, "haggle");
    require(visit.event_refused && cargo(visit) == 0 && bought(visit) == 1 && box(field.a(), 1) == wares - 3);

    field.settle();
    field.reboot_a();
    require(box(field.a(), 1) == wares - 3 && box(field.a(), 0) == 3);
}

/// A box with no ware left refuses a truck's purchase: the event still applies, the card gains no ware, and the box
/// journals nothing of the refused trade.
void refused_purchase(Field& field) {
    using tet::partial::Report;
    FakeCard card(1700);
    field.settle();

    for (int i = 0; i < 5 && box(field.a(), 1) > 0; ++i)
        require(field.visit(field.a(), card, "buy").journaled);

    const auto bought = field.visit(field.a(), card, "visit").slot.state[13];
    require(box(field.a(), 1) == 0);
    const auto visit = field.visit(field.a(), card, "buy");
    require(visit.journaled && !visit.event_refused && visit.slot.state[13] == bought && box(field.a(), 1) == 0);
    // A refused trade leaves no ending: the box's newest `R` record is an earlier purchase's.
    std::optional<Report> report;
    tet::DeviceJournal(&field._a_flash.journal).records([&](const auto&, std::span<const std::uint8_t> bytes, auto) {
        if (bytes[0] == tet::partial::LocalRecords::request_kind) {
            const auto request = tet::partial::LocalRecords::request<tet::partial::Outbox::Request>(bytes);
            report = Report::decode(std::span(request.data).first(std::min(request.data.size(), Report::bytes)));
        }

        return true;
    });
    require(report && report->ending == tet::partial::Ending::Settled && report->visit);

    const auto inspections = visit.slot.state[5];
    FakeCard laden(1701);
    require(field.visit(field.a(), laden, "load").journaled);
    const auto haggled = field.visit(field.a(), laden, "haggle");
    require(haggled.slot.state[0] == 2 && haggled.slot.state[5] == inspections && haggled.slot.state[13] == 0);
}

/**
 * A truck carrying more than 10 cargo refuses the box's trade by its rule: the box's `onEnter` still applies with its
 * part refused, the ware stays on the card, and the truck's part takes no card event number. Its departure takes the
 * second arm of the box's `onLeave`, and the next truck's arrival the second arm of its `onEnter`; the root replays
 * both.
 */
void laden_truck_refuses_a_trade(Field& field) {
    auto& host = box(field.a(), Box::wares) > 0 ? field.a() : field.b();
    FakeCard card(1800);

    for (int i = 0; i < 6; ++i)
        require(field.visit(host, card, "load").journaled);

    const auto laden = box(host, Box::laden);
    const auto follows = box(host, Box::follows);
    auto visit = field.visit(host, card, "buy");
    require(visit.slot.state[Truck::wares] == 1 && visit.slot.state[Truck::cargo] == 12);
    require(box(host, Box::seen) == 12 && box(host, Box::laden) == laden && box(host, Box::follows) == follows);
    const auto wares = box(host, Box::wares);
    const auto docked = box(host, Box::docked);
    const auto undocked = box(host, Box::undocked);
    const auto number = visit.number;
    visit = field.visit(host, card, "inspect");
    require(visit.journaled && visit.slot.state[Truck::wares] == 1 && visit.number == number + 1);
    require(box(host, Box::wares) == wares && box(host, Box::docked) == docked + 1);
    require(box(host, Box::undocked) == undocked + 1 && box(host, Box::laden) == laden + 1 &&
            box(host, Box::follows) == follows + 1);

    host.hardware()._guest.reset();
    field.run(field._now + 100);
    require(box(host, Box::undocked) == undocked + 2 && box(host, Box::laden) == laden + 2);
    field.settle();
    const auto mac = &host == &field.a() ? a_mac : b_mac;
    require(field.root().partial()->views()->device(mac)->view->actual() == host.partial()->local()->state());
}

/**
 * Power fails between the box's records of a visit, after the card committed a purchase: the records written stay and
 * the root's view of the box follows them, while the `V`, written last, is lost, so the root's view of the card stays
 * behind until the card's next visit heals it.
 */
void cut_between_host_records(Field& field) {
    using Records = tet::partial::LocalRecords;
    const auto reader = host_a(field._bytes, field._index, field.session_tag());
    Lost lost;
    auto cut_short = false;

    for (int cut = 1; cut < 10; ++cut) {
        FakeCard card(static_cast<std::uint16_t>(1900 + cut));
        require(field.visit(field.a(), card, "load").journaled && kinds(field).back() == Records::visit_kind);
        field.settle();
        const auto before = kinds(field).size();
        field._a_flash.journal.writes_until_failure = cut;
        field.visit(field.a(), card, "buy"); // A failed write may throw out of the visit, after the card committed.
        field._a_flash.journal.writes_until_failure = -1;
        const auto bought = reader->visit(card, "", {.now = field._now}, false, lost, {}).slot;
        const auto after = kinds(field);
        const std::vector written(after.begin() + static_cast<std::ptrdiff_t>(before), after.end());
        field.reboot_a();
        field.settle();
        require(field.root().partial()->views()->device(a_mac)->view->actual() ==
                field.a().partial()->local()->state());

        if (written.empty() || std::ranges::find(written, Records::visit_kind) != written.end())
            continue;

        cut_short = true;
        require(bought.state[Truck::wares] == 1 && field.view(card.id())->view->actual() != bought.state);
        const auto next = field.visit(field.b(), card, "inspect");
        field.settle();
        require(field.view(card.id())->view->actual() == next.slot.state);
    }

    require(cut_short);
}

/// The box's values under "liveCorrections", in name order: docked, seen, served and undocked, then its containers, a
/// ring and a stack of four 5-bit numbers, at their bytes in the state.
struct AlwaysBox {
    static constexpr std::size_t docked = 0, seen = 1, served = 2, undocked = 3;
    static constexpr std::uint8_t docks = 10, leaves = 13;
};

/// Where the truck's fields are on a card under "liveCorrections", in name order.
struct AlwaysTruck {
    static constexpr std::uint16_t cargo = 0, delivered = 1, watched = 13;
};

/// Host `mac`'s own state under "liveCorrections", or, with `root`, the root's actual view of it.
const bayou::SessionGame::State& view(Field& field, std::uint64_t mac, bool root = false) {
    if (!root)
        return (mac == a_mac ? field.a() : field.b()).partial()->local()->state();

    const auto* device = field.view(mac);
    require(device != nullptr && device->broken.empty());
    return device->view->actual();
}

/// Value `index` of host `mac`'s state under "liveCorrections", as `view` reads it.
std::uint64_t box(Field& field, std::uint64_t mac, std::size_t index, bool root = false) {
    const auto& host = mac == a_mac ? field.a() : field.b();
    return host.partial()->game()->value(view(field, mac, root), index);
}

/// The elements of the box's container at `offset` in host `mac`'s state under "liveCorrections", as `view` reads it.
std::vector<std::uint64_t> list(Field& field, std::uint64_t mac, std::uint8_t offset, bool root = false) {
    const bayou::ContainerLayout layout{.capacity = 4, .bits = 5, .offset = offset, .max = 20};
    const auto& state = view(field, mac, root);
    std::vector<std::uint64_t> out;
    for (std::size_t i = 0; i < bayou::container::size(state, layout); ++i)
        out.push_back(bayou::container::element(state, layout, i));

    return out;
}

/**
 * Under "liveCorrections" the card moves A, B, A, A with its state; each box plays its `onEnter` and `onLeave` on its
 * own state, as in the default mode, and sends its records to the root, whose view of the box matches the box's. The
 * truck's `inspect` reads the box's `seen` as its `onEnter` left it. A dock the box refuses, past two, is not made, and
 * the visit still commits. The box's ring and stack note the cargo of each truck that docked and the box's count as
 * each left, reach the root's view with the rest of its state, and a reboot replays them.
 */
void guests_under_always(Field& field) {
    FakeCard card(2000);
    auto visit = field.visit(field.a(), card, "load");
    require(visit.outcome == Outcome::Committed && visit.number == 1 && visit.journaled);
    require(box(field, a_mac, AlwaysBox::docked) == 1 && box(field, a_mac, AlwaysBox::seen) == 0);
    field.run(field._now + 100); // The reader is empty: A's `onLeave` notes how many trucks left before.
    require(box(field, a_mac, AlwaysBox::undocked) == 1 && box(field, a_mac, AlwaysBox::seen) == 0);

    visit = field.visit(field.b(), card, "load");
    require(visit.number == 2 && visit.slot.state[AlwaysTruck::cargo] == 4);
    field.run(field._now + 100);

    visit = field.visit(field.a(), card, "inspect");
    require(visit.number == 3 && visit.slot.state[AlwaysTruck::watched] == 4);
    require(box(field, a_mac, AlwaysBox::docked) == 2);
    field.run(field._now + 100);

    visit = field.visit(field.a(), card, "unload");
    require(visit.outcome == Outcome::Committed && visit.number == 4 && visit.slot.state[AlwaysTruck::cargo] == 2);
    require(at(visit.slot.state, AlwaysTruck::delivered) == 2);
    require(box(field, a_mac, AlwaysBox::docked) == 2);
    field.run(field._now + 100);

    field.settle();
    require(view(field, a_mac) == view(field, a_mac, true) && view(field, b_mac) == view(field, b_mac, true));
    require(box(field, a_mac, AlwaysBox::docked, true) == 2);
    require(box(field, a_mac, AlwaysBox::undocked, true) == 3 && box(field, b_mac, AlwaysBox::docked, true) == 1);
    require(list(field, a_mac, AlwaysBox::docks, true) == std::vector<std::uint64_t>{0, 4});
    require(list(field, a_mac, AlwaysBox::leaves, true) == std::vector<std::uint64_t>{0, 1, 2});
    require(list(field, b_mac, AlwaysBox::docks, true) == std::vector<std::uint64_t>{2});
    require(!field.root().device().state().admission(card.id()));

    // A plain tap whose dock A refuses writes nothing; its end renders `guestDone` at the next tick.
    auto& reader = field.a().hardware();
    field.a().tick(field._now); // The last visit's.
    reader._guest = tet::GuestType::Card;
    require(field.visit(field.a(), card, "").outcome == Outcome::NoEvent);
    field.a().tick(field._now);
    require(reader._shown && reader._shown->ends_with(" card NoEvent done"));
    reader._guest.reset();
    field.run(field._now + 100);

    // A shift reaches each box as a timeline event. A replays its journal at boot to the state it had, containers
    // included.
    require(field.root().input("shift", field._now));
    field.settle();
    require(view(field, a_mac) == view(field, a_mac, true) && field.a().partial()->timeline().applied() == 1);
    require(list(field, a_mac, AlwaysBox::docks) == std::vector<std::uint64_t>{0, 4});
    const auto live = view(field, a_mac);
    field.reboot_a();
    require(view(field, a_mac) == live);
}

/**
 * B misses the root's pause and runs a visit: the card keeps what its truck did, and B, unpaused to itself, plays its
 * `onEnter` and `onLeave`. Nothing is discarded: once B hears the root again, the root's view of B holds the dock.
 */
void unheard_pause_under_always(Field& field) {
    FakeCard card(2001);
    const auto docked = box(field, b_mac, AlwaysBox::docked, true);
    field._b_deaf = true;
    field.root().device().pause(field._now);
    field.run(field._now + 2000);

    const auto visit = field.visit(field.b(), card, "load");
    require(visit.outcome == Outcome::Committed && visit.slot.state[AlwaysTruck::cargo] == 2);
    require(box(field, b_mac, AlwaysBox::docked) == docked + 1);
    require(list(field, b_mac, AlwaysBox::docks) == std::vector<std::uint64_t>{2, 0});
    field.run(field._now + 2000);

    field.root().start(field._now);
    field._b_deaf = false;
    field.settle();
    require(view(field, b_mac) == view(field, b_mac, true) && box(field, b_mac, AlwaysBox::docked, true) == docked + 1);
    require(field.visit(field.a(), card, "load").slot.state[AlwaysTruck::cargo] == 4);
    field.run(field._now + 100);
}

/**
 * A truck held at A is a neighbor of A alone to A's other rules, from its visit until it is taken away: `count` counts
 * it, `weigh` binds it once it is laden, and `empty` holds without one. One refused, or whose write failed, is none.
 * The root's view of A and A's replay match without it. `served` is the box's field of that name.
 */
template <class Served> void held_truck(Field& field, Served&& served) {
    auto& a = field.a();
    auto& reader = a.hardware();
    const auto counts = [&](tet::test::Node& host) {
        require(host.input("count", field._now));
        return served(host);
    };
    const auto none = [&] { return !a.input("weigh", field._now) && a.input("empty", field._now) && counts(a) == 0; };
    FakeCard card(2100);
    field.run(field._now + 1000);
    require(none());

    reader._guest = tet::GuestType::Card;
    require(none());
    require(field.visit(a, card, "visit").outcome == Outcome::Committed);
    require(counts(a) == 1 && counts(field.b()) == 0);
    require(!a.input("weigh", field._now) && !a.input("empty", field._now)); // Not laden.

    field.visit(a, card, "load");
    auto visit = field.visit(a, card, "load");
    field.run(field._now + 60'000);
    require(counts(a) == 1 && a.input("weigh", field._now));
    require(visit.slot.state[Truck::cargo] >= 2 && served(a) == visit.slot.state[Truck::cargo]);

    // Nothing happens, but it is there.
    field.visit(a, card, "nothing");
    require(counts(a) == 1);

    reader._guest.reset(); // Before the next poll.
    require(none());

    // Taken away, or put there, in a pause.
    const auto pause = [&](auto change) {
        field.root().device().pause(field._now);
        field.run(field._now + 2000);
        change();
        field.run(field._now + 1000);
        field.root().start(field._now);
        field.run(field._now + 2000);
    };
    reader._guest = tet::GuestType::Card;
    field.visit(a, card, "visit");
    pause([&] { reader._guest.reset(); });
    require(none());
    pause([&] {
        reader._guest = tet::GuestType::Card;
        require(field.visit(a, card, "visit").outcome == Outcome::NoEvent);
    });
    require(counts(a) == 1);

    // A card refused, and one taken away as it is written.
    FakeCard locked(2101);
    locked._uid[0] = 0x05;
    require(field.visit(a, locked, "visit").outcome == Outcome::Rejected && none());
    require(field.visit(a, card, "visit").outcome == Outcome::Committed && counts(a) == 1);
    card.leave_after(0, FakeCard::Leave::Before);
    require(field.visit(a, card, "visit").outcome == Outcome::NotCommitted && none());

    reader._guest.reset();
    field.run(field._now + 100);
}

/// A box with at least 100 served adds its held truck's cargo to them each second, until it is taken away.
void ticks_by_a_held_truck(Field& field) {
    const auto served = [&] { return box(field.a(), 0); };
    FakeCard card(2102);
    field.run(field._now + 1000);
    require(field.a().input("empty", field._now) && served() == 100);
    field.a().hardware()._guest = tet::GuestType::Card;
    require(field.visit(field.a(), card, "load").slot.state[Truck::cargo] == 2);
    const auto before = served();
    field.run(field._now + 3000);
    const auto after = served();
    require(after >= before + 4);
    field.a().hardware()._guest.reset();
    field.run(field._now + 3000);
    require(served() == after);
}

/// What a host holds, its session with its guest classes, measured on the build machine by dropping it.
void host_node_memory(Field& field, const char* game) {
    const auto before = heap::held;
    field._a.reset();
    std::cout << "a host's node with its session of " << game << " (build machine, " << sizeof(void*) * 8
              << "-bit): " << before - heap::held << " B, its JS arena " << bayou::SessionGame::arena_bytes << " B\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2);
    const std::string packages = argv[1];
    package_carries_the_card_layout(packages);
    setup_card_rows(packages);
    card_store_checks_cards(packages);
    host_memory(packages);
    oversized_guest_class(packages);
    card_view_starts_at_its_first_visit(packages);
    {
        Field field(packages, "trucks", tet::RootType::Full);
        card_moves_between_hosts(field);
        host_dies_before_its_record(field);
        provisioning_torn_at_every_write(field);
        card_of_another_session(field);
        card_leaves_during_every_write(field);
        precedence(field);
        refusals(field);
        labelling(field);
        guest_on_a_host(field);
        cards_in_provisioning(field);
        stale_records_answered_again(field);
        rendering_a_visit(field);
        done_ends_with_a_hard_error(field);
        missed_timeline_events(field);
        the_host_enters_and_leaves(field);
        truck_reads_its_box(field);
        transactions_within_a_visit(field);
        transaction_torn_at_every_write(field);
        transaction_cut_after_the_commit(field);
        laden_truck_refuses_a_trade(field);
        cut_between_host_records(field);
        held_truck(field, [](auto& host) { return box(host, Box::served); });
        field.settle();
        const auto state = field.a().partial()->local()->state();
        require(field.root().partial()->views()->device(a_mac)->view->actual() == state);
        field.reboot_a();
        require(field.a().partial()->local()->state() == state);
        host_node_memory(field, "trucks");
    }
    {
        Field field(packages, "trucks-always", tet::RootType::Full);
        guests_under_always(field);
        unheard_pause_under_always(field);
        held_truck(field, [](auto& host) { return box(host, AlwaysBox::served); });
        field.settle();
        const auto state = view(field, a_mac);
        require(view(field, a_mac, true) == state);
        field.reboot_a();
        require(view(field, a_mac) == state);
        host_node_memory(field, "trucks-always");
    }

    Field field(packages, "trucks-partial", tet::RootType::Partial);
    guest_requests_under_a_partial_root(field);
    cards_in_provisioning(field);
    corrections_fold_under_a_partial_root(field);
    guest_buys_under_a_partial_root(field);
    host_requests_first_after_a_cut(field);
    visits_in_halves(field);
    refused_purchase(field);
    held_truck(field, [](auto& host) { return box(host, 0); });
    ticks_by_a_held_truck(field);
    std::cout << "guest cards, their hosts' records and the root's views passed\n";
}
