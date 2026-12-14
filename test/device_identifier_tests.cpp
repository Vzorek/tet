// A device's persistent name (docs/sessions.md) and its own colour and marking (docs/devices.md): its advertisement, its
// join, and the setup rows that match it.
#include "bricks/tet/setup_validation.hpp"
#include "support/recording_hardware.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>

namespace tet = bricks::tet;

namespace {

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

struct Flash {
    esp_partition_t journal{16 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};

    tet::test::Node::Storage storage() { return {.journal = &journal, .library = &library_files}; }
};

/// The name's alphabet and length.
void names() {
    require(tet::valid_device_identifier("A-01_blue") && tet::valid_device_identifier(""), "valid names");

    for (const auto* invalid : {"A B", "1234567890123", "A\n", "é", "a/b"})
        require(!tet::valid_device_identifier(invalid), "invalid name refused");
}

/// One advertisement format, whose identifier is always present and empty for none; a malformed one changes nothing.
void advertisements() {
    Flash root_flash, a_flash;
    tet::test::Node root(root_flash.storage(), 1, "root", "", 1470, true, [] { return 1; });
    tet::test::Node a(a_flash.storage(), 2, "rg_box", "router", 1470, false, [] { return 2; });
    const auto advertise = [&](const auto& source, std::uint64_t now) {
        // Real encoded discovery through Node::receive, its airtime demultiplexer included.
        auto& replicator = const_cast<tet::Replicator&>(source.replicator());
        std::array<std::uint8_t, 1470> buffer{};
        const auto frame = replicator.poll(now, buffer);
        require(frame && buffer[0] == tet::Replicator::advertise_magic, "an advertisement");
        const std::vector<std::uint8_t> bytes(buffer.begin(), buffer.begin() + frame->bytes);
        root.receive(2, bytes, now); // From a's MAC, the mesh's origin: the advert does not name it.
        return bytes;
    };

    const auto none = advertise(a, 1000);
    require(root.replicator()._peers.at(2).identifier.empty(), "no name advertised");

    a.set_identifier("A");
    const auto named = advertise(a, 2000);
    require(none[1] == named[1] && named.size() == none.size() + 1, "one version, the name a str8 in both");
    require(root.replicator()._peers.at(2).identifier == "A", "the name heard");

    root.receive(2, std::span(none).first(none.size() - 1), 3000);
    require(root.replicator()._peers.at(2).identifier == "A" && root.replicator()._peers.at(2).heard_ms == 2000,
            "a truncated advertisement is ignored");

    bool refused = false;

    try {
        a.set_identifier("no spaces");
    } catch (const std::invalid_argument&) {
        refused = true;
    }

    require(refused, "an invalid name is refused");

    require(root.replicator()._peers.at(2).marker == tet::Marker{}, "colour 0 and marking 0 unless given");
    a.set_marker(tet::Marker{.colour = 2, .marking = 0x1234});
    const auto marked = advertise(a, 4000);
    require(marked.size() == named.size(), "a colour and marking always take their three bytes");
    require(root.replicator()._peers.at(2).marker == tet::Marker{.colour = 2, .marking = 0x1234} &&
                root.replicator()._peers.at(2).identifier == "A",
            "the colour and marking heard, beside the name");
}

/// A join says the device's colour and marking, 0 and 0 unless given.
void joins() {
    tet::JoinFrame frame{.session = 7, .class_index = 1, .row = 2, .type = "semaphore", .name = "A"};
    const auto plain = frame.encode();
    require(tet::JoinFrame::read(plain)->marker == tet::Marker{}, "the defaults");
    frame.marker = tet::Marker{.colour = 255, .marking = 65535};
    const auto marked = frame.encode();
    require(marked.size() == plain.size() && tet::JoinFrame::read(marked)->marker == frame.marker, "given ones");
    require(!tet::JoinFrame::read(std::span(marked).first(marked.size() - 1)), "a truncated join is refused");
}

/// A device's row: one naming its MAC, else one naming its persistent name; the rows round-trip and are checked.
void rows() {
    using Row = tet::Setup::Row;
    using Code = tet::SetupProblem::Code;
    tet::Setup setup{
        .number = 1,
        .name = "round",
        .game = "routing",
        .info = {{.key = 9, .value = 2}},
        .rows = {{.match = Row::name_match, .name = "B", .class_name = "factory"},
                 {.match = Row::mac_match, .id = 3, .values = {{.key = 7, .value = 1}}},
                 {.match = Row::uid_match, .id = 0x0411'2233'4455, .class_name = "truck"},
                 {.match = Row::colour_match | Row::marking_match, .colour = 2, .marking = 9, .class_name = "truck"}}};
    require(tet::decode_setup(tet::encode(setup)) == setup, "rows and game info round-trip");

    tet::Notes notes{.setup = 1,
                     .devices = {{.id = 2, .link = "truck"},
                                 {.id = 3, .link = "", .place = tet::Notes::Place{.map = "home", .x = 1, .y = 10'000}},
                                 {.id = 9, .nickname = "Gate"}}};
    require(tet::decode_notes(tet::encode(notes)) == notes, "the root's notes of devices round-trip");
    require(notes.device(9)->nickname == "Gate" && !notes.device(4), "and are found by MAC");

    const auto refused_devices = [&](const std::vector<tet::Notes::Device>& devices) {
        auto bad = notes;
        bad.devices = devices;

        try {
            tet::decode_notes(tet::encode(bad));
        } catch (const std::runtime_error&) {
            return true;
        }

        return false;
    };
    require(refused_devices({{.id = 2}, {.id = 2}}) && refused_devices({{.id = 3}, {.id = 2}}), "once and in order");
    require(refused_devices({{.id = 2, .place = tet::Notes::Place{.x = 10'001}}}) &&
                refused_devices({{.id = 2, .nickname = std::string(33, 'x')}}),
            "a place on the map and a short nickname");

    require(setup.device_row(3, "B") == 1, "a MAC row before a name row");
    require(setup.device_row(4, "B") == 0 && !setup.device_row(4, "") && !setup.device_row(4, "C"), "by name");

    // Rows by a device's own colour and marking: after its MAC and its name, the first that fits; a card's never.
    auto marked = setup;
    marked.rows.push_back({.match = Row::device_marker | Row::marking_match, .marking = 9, .class_name = "sink"});
    marked.rows.push_back({.match = Row::device_marker | Row::colour_match, .colour = 2, .class_name = "factory"});
    require(tet::decode_setup(tet::encode(marked)) == marked && marked.rows[4].device() && !marked.rows[3].device(),
            "device rows by colour and marking round-trip");
    const tet::Marker two_nine{.colour = 2, .marking = 9}, two_one{.colour = 2, .marking = 1}, five{.colour = 5, .marking = 5};
    require(marked.device_row(4, "", two_nine) == 4 && marked.device_row(4, "", two_one) == 5 &&
                !marked.device_row(4, "", five) && !marked.device_row(4, ""),
            "by colour or marking, the first that fits, not a card's, not by the defaults");
    require(marked.device_row(4, "B", two_nine) == 0 && marked.device_row(3, "", two_nine) == 1, "after name and MAC");

    const auto codes = [](const tet::Setup& setup) {
        std::vector<Code> out;

        for (const auto& problem : tet::validate_setup(tet::PackageIndex{}, setup))
            out.push_back(problem.code);

        return out;
    };
    auto twice = setup;
    twice.info.clear();
    twice.rows.resize(2);
    twice.rows[0].class_name.clear();
    twice.rows[1] = {.match = Row::name_match, .name = "B"};
    bool refused = false;

    try {
        tet::decode_setup(tet::encode(twice));
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "a name listed twice is never decoded");

    twice.rows[1] = {.match = Row::name_match | Row::mac_match, .id = 4, .name = "C"};
    require(codes(twice) == std::vector{Code::Row}, "a row matches by one device identifier");

    twice.rows[1] = {.match = Row::name_match, .name = "no spaces"};
    require(codes(twice) == std::vector{Code::Row}, "a name in the name alphabet");

    twice.rows[1] = {.match = Row::device_marker | Row::colour_match, .colour = 1};
    require(codes(twice) == std::vector{Code::Row}, "a row of devices by colour names their class");
    twice.rows[1] = {.match = Row::device_marker, .class_name = "factory"};
    require(std::ranges::count(codes(twice), Code::Row) == 1, "and has a colour or a marking");
    twice.rows[1] = {.match = Row::device_marker | Row::marking_match, .marking = 0, .class_name = "factory"};
    require(std::ranges::count(codes(twice), Code::Row) == 1, "not the default marking 0");
    twice.rows[1] = {.match = Row::device_marker | Row::colour_match, .colour = 0, .class_name = "factory"};
    require(std::ranges::count(codes(twice), Code::Row) == 1, "nor the default colour 0");

    // A row's values and the game's are each at most 64, but a device resolves at most 64 of them together.
    auto many = setup;
    many.rows.resize(1);
    many.rows[0] = {.match = Row::mac_match, .id = 3};
    many.info.clear();

    for (std::uint32_t key = 1; key <= 40; ++key)
        many.rows[0].values.push_back({.key = key, .value = 0});

    for (std::uint32_t key = 41; key <= 64; ++key)
        many.info.push_back({.key = key, .value = 0});

    const auto counted = [&](const tet::Setup& setup) {
        return std::ranges::count(codes(setup), Code::Row);
    };
    require(counted(many) == 0, "64 setup values together resolve");
    many.info.push_back({.key = 65, .value = 0});
    require(counted(many) == 1, "65 setup values together are refused");
}

/// Manual rows: a class that expects devices linked by hand, which take its values; linking offers every class alike.
void manual() {
    using Row = tet::Setup::Row;
    using Code = tet::SetupProblem::Code;
    tet::PackageIndex index;
    index.classes = {{.name = "game", .root = true, .owner_scoped = false},
                     {.name = "player", .root = false, .owner_scoped = false},
                     {.name = "charger", .root = false, .owner_scoped = false}};
    index.adapters = {{.class_index = 1, .device_type = "generic"}, {.class_index = 2, .device_type = "generic"}};
    tet::Setup setup{.number = 1, .name = "round", .game = "g"};
    setup.rows = {{.match = Row::name_match, .name = "A", .class_name = "player"},
                  {.match = Row::manual_match, .class_name = "charger", .values = {{.key = 1, .value = 2}}}};
    require(tet::decode_setup(tet::encode(setup)) == setup, "a manual row round-trips, with its values");
    require(setup.rows[1].device() && !setup.device_row(1, "") && setup.device_row(1, "A") == 0, "and matches no device");
    require(tet::linkable(index, "player", "generic") && tet::linkable(index, "charger", "generic") &&
                !tet::linkable(index, "charger", "door"),
            "every class a type runs can be linked");
    require(tet::validate_setup(index, setup).empty(), "a valid manual row");

    // A device linked by hand takes the manual row of its class, unless its own row is of that class.
    require(setup.linked_row(1, "", tet::Marker{}, "charger") == 1 && setup.linked_row(1, "A", tet::Marker{}, "charger") == 1,
            "linked to charger: its manual row");
    require(setup.linked_row(1, "A", tet::Marker{}, "player") == 0 && setup.linked_row(1, "A", tet::Marker{}, "") == 0 &&
                !setup.linked_row(1, "", tet::Marker{}, "player"),
            "its own row otherwise, or none");

    auto bad = setup;
    bad.rows[1].class_name = "game";
    require(tet::validate_setup(index, bad).size() == 1 && tet::validate_setup(index, bad)[0].code == Code::Row,
            "the game's class is not linked by hand");

    bad.rows[1] = {.match = Row::manual_match, .class_name = "charger"};
    bad.rows.push_back(bad.rows[1]);
    bool refused = false;

    try {
        tet::decode_setup(tet::encode(bad));
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "a class is linked by hand once");
}

} // namespace

int main() {
    names();
    advertisements();
    joins();
    rows();
    manual();
    std::cout << "device identifier tests passed\n";
}
