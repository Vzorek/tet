// Packages, setups and sessions, setup validation and environment start values. No JS engine:
// node_loading_tests and bayou_node_tests run these packages.
#include "bricks/tet/linking.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/session_control.hpp"
#include "bricks/tet/setup_validation.hpp"
#include "support/runtime_packages.hpp"

#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <source_location>
#include <string>
#include <vector>

namespace {

using namespace bricks::tet;
using test::PackageSpec;
using Code = SetupProblem::Code;
using Init = PackageIndex::InitKind;

/// The row of the device with MAC `mac`, or none.
const Setup::Row* row_of(const Setup& setup, std::uint64_t mac) {
    const auto index = setup.device_row(mac, "");
    return index ? setup.row(*index) : nullptr;
}

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

/// The message of the exception that an action throws, or empty.
std::string refusal(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }

    return {};
}

std::vector<std::uint8_t> from_hex(std::string_view text) {
    std::vector<std::uint8_t> out;
    std::string digits;

    for (const auto c : text) {
        if (std::isxdigit(static_cast<unsigned char>(c)))
            digits += c;
    }

    for (std::size_t i = 0; i + 1 < digits.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(digits.substr(i, 2), nullptr, 16)));

    return out;
}

/**
 * Hand-assembled from the accepted packaging spec, not produced by any encoder, before the TypeScript golden package
 * existed. It still checks byte offsets and the test encoder independently; its schema hash is arbitrary.
 */
constexpr std::string_view golden_hex = R"(
    47  0a00  0600 676f6c64656e  07000000  0c 01  44332211
    0200
      01000080 04 7465616d 00 00000000 01000000 02  03 726564 00000000  04 626c7565 01000000
      02000080 05 61726d6564 01 00000000 01000000 00
    02
      02000200 01 01000000 0a000000
      03000200 02 02000080 00000000
    0200
      0600 706c61796572 02 01 0000 02000000 4c31
      0400 726f6f74     03 01 0100 03000000 4c3221
    0200
      0000 06 627574746f6e 01000000 41
      0000 06 73637265656e 02000000 4242
    00
    00
    08
    c0d40100
    01000000 49
    02
      01 00 01 84030000
      04 01 02 02000080
    01
      01 02
)";

PackageSpec golden_spec() {
    return {.name = "golden",
            .revision = 7,
            .reconciliation = Reconciliation::Always,
            .late_pause = Late::AtItsTimeIfAlone,
            .required_root = RootType::Full,
            .setup_schema_hash = 0x11223344,
            .keys = {{.key = 0x80000001,
                      .name = "team",
                      .kind = PackageIndex::KeyKind::Number,
                      .min = 0,
                      .max = 1,
                      .labels = {{.name = "red", .value = 0}, {.name = "blue", .value = 1}}},
                     {.key = 0x80000002,
                      .name = "armed",
                      .kind = PackageIndex::KeyKind::Flag,
                      .min = 0,
                      .max = 1,
                      .labels = {}}},
            .environment = {{.code = 131074, .kind = Init::Random, .a = 1, .b = 10},
                            {.code = 131075, .kind = Init::Setup, .a = 0x80000002, .b = 0}},
            .classes = {{.name = "player", .owner_scoped = true, .required = {0}, .logic = "L1"},
                        {.name = "root", .root = true, .owner_scoped = true, .required = {1}, .logic = "L2!"}},
            .adapters = {{.class_index = 0, .device_type = "screen", .code = "BB"},
                         {.class_index = 0, .device_type = "button", .code = "A"}},
            .invariants = "I",
            .schedule = {{.action = 1, .clock = 0, .prepared = true, .time = 900},
                         {.action = 4, .clock = 1, .keyed = true, .time = 0x80000002}},
            .late_events = {{1, Late::AtItsTime}}};
}

std::string text(std::span<const std::uint8_t> bytes, PackageIndex::Range range) {
    return {reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size};
}

void golden_package() {
    const auto bytes = from_hex(golden_hex);
    require(bytes.size() == 204, "the golden package is 204 bytes");
    require(test::encode_package(golden_spec()) == bytes, "the test encoder agrees with the hand-assembled bytes");

    const auto index = decode_package_index(bytes);
    require(index.name == "golden" && index.revision == 7 && index.required_root == RootType::Full &&
                index.setup_schema_hash == 0x11223344,
            "header");
    require(index.keys == golden_spec().keys && index.environment == golden_spec().environment, "keys and environment");
    require(index.classes.size() == 2 && index.classes[1].root && !index.classes[0].root &&
                index.classes[0].owner_scoped && index.classes[1].required == std::vector<std::uint16_t>{1},
            "classes");
    require(index.logic_range(0) == PackageIndex::Range{.offset = 124, .size = 2} &&
                index.logic_range(1) == PackageIndex::Range{.offset = 140, .size = 3},
            "logic ranges");
    require(index.adapter_range(0, "button") == PackageIndex::Range{.offset = 158, .size = 1} &&
                index.adapter_range(0, "screen") == PackageIndex::Range{.offset = 172, .size = 2},
            "device adapter ranges, in sorted order");
    require(text(bytes, index.logic_range(1)) == "L2!" && text(bytes, *index.adapter_range(0, "screen")) == "BB",
            "ranges point at the code");
    require(!index.adapter_range(1, "button") && !index.adapter_range(0, "laptop"), "no device adapter");
    require(text(bytes, index.invariants) == "I", "the invariants' code");
    require(index.schedule == golden_spec().schedule, "the schedule, last: a prepared pause, a step on a setup value");
    require(index.late_pause == Late::AtItsTimeIfAlone && index.late_event(1) == Late::AtItsTime &&
                index.late_event(2) == Late::Now,
            "late entries: the pause's in the pause byte, the timeline events' last");
    require(index.find_class("root") == 1 && !index.find_class("ghost"), "class lookup");
    require(test::encode_package(test::decode_spec(bytes)) == bytes, "round trip");
}

void malformed_packages() {
    const auto bytes = from_hex(golden_hex);

    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!refusal([&] { decode_package_index(std::span(bytes).first(size)); }).empty(),
                "every truncation is rejected");

    auto longer = bytes;
    longer.push_back(0);
    require(refusal([&] { decode_package_index(longer); }) == "trailing bytes in Tet package", "trailing bytes");

    // The pause byte follows the format version, the name and revision: b1–b2 corrections (0 "pausedCorrectionsOnly", 2
    // "liveCorrections"), b3–b4 a late pause (0 to 2), b0 0; other values are invalid. Every game may be paused.
    auto pause = bytes;
    pause[1 + 2 + 2 + 6 + 4] = 0;
    require(decode_package_index(pause).reconciliation == Reconciliation::Never, "paused corrections only");
    for (const std::uint8_t invalid : {1, 3, 5, 6, 0x18, 0x20}) {
        pause[1 + 2 + 2 + 6 + 4] = invalid;
        require(refusal([&] { decode_package_index(pause); }) == "invalid package pause flag", "pause byte");
    }
    pause[1 + 2 + 2 + 6 + 4] = 4;
    require(decode_package_index(pause).reconciliation == Reconciliation::Always, "live corrections");
    pause[1 + 2 + 2 + 6 + 4] = 4 | 2 << 3;
    require(decode_package_index(pause).late_pause == Late::AtItsTime, "a late pause at its time");

    const auto rejects = [&](const std::function<void(PackageSpec&)>& change, const std::string& message) {
        auto spec = golden_spec();
        change(spec);
        return refusal([&] { decode_package_index(test::encode_package(spec)); }) == message;
    };
    require(rejects([](PackageSpec& spec) { spec.required_root = RootType::Partial; },
                    "live corrections need a full root"),
            "a game with a partial root has paused corrections only");
    require(rejects([](PackageSpec& spec) { spec.schedule[1] = {.action = 2, .clock = 1, .prepared = true, .time = 1}; },
                    "invalid schedule step"),
            "provisioning is not prepared");
    require(!rejects([](PackageSpec& spec) { spec.schedule[1].prepared = true; }, "invalid schedule step"),
            "a send is prepared: the event takes effect by each device's clock");
    require(rejects([](PackageSpec& spec) { spec.schedule[0].clock = 3; }, "invalid schedule step"), "three clocks");
    require(rejects([](PackageSpec& spec) { spec.late_events[0].second = Late::Now; }, "invalid late timeline event"),
            "a timeline event listed late is not taken now");
    require(rejects([](PackageSpec& spec) { spec.late_events[0].second = static_cast<Late>(3); },
                    "invalid late timeline event"),
            "three ways to take a late entry");
    require(rejects([](PackageSpec& spec) { spec.schedule.resize(PackageIndex::Step::max + 1); }, "too many schedule steps"),
            "at most 64 steps");

    require(rejects([](auto& s) { s.expected_hours = 0; }, "invalid package expected hours"), "a session of no hours");
    require(decode_package_index(from_hex(golden_hex)).expected_hours == 8, "the golden game expects 8 hours");
    require(decode_package_index(from_hex(golden_hex)).auto_merge_ms == 120'000, "auto merges after two minutes");
    for (const std::uint32_t delay : {0u, 999u, 1500u, 86'401'000u, 0xffff'ffffu})
        require(rejects([&](auto& s) { s.auto_merge_ms = delay; }, "invalid package auto merge delay"),
                "an auto merge delay outside whole seconds from 1 s to 24 h");
    require(decode_package_index(test::encode_package([] {
                auto spec = golden_spec();
                spec.auto_merge_ms = 86'400'000;
                return spec;
            }())).auto_merge_ms == 86'400'000,
            "24 h is allowed");
    require(rejects([](auto& s) { s.adapters[0].class_index = 2; }, "package device adapter for unknown class"),
            "a device adapter for a class index past the classes");
    require(rejects([](auto& s) { s.adapters[0].device_type = "button"; },
                    "package device adapters are duplicate or unsorted"),
            "two device adapters for one class and device type");
    require(rejects([](auto& s) { s.adapters[0].device_type = ""; }, "package device adapter without device type"),
            "no device type");
    require(rejects([](auto& s) { s.classes[0].required = {2}; }, "invalid package class key index"),
            "a required key past the keys");
    require(rejects([](auto& s) { s.classes[0].required = {0, 0}; }, "invalid package class key index"),
            "a key required twice");
    require(rejects([](auto& s) { s.classes[0].root = true; }, "package has more than one game class"),
            "two games");
    require(rejects([](auto& s) { s.classes[1].name = "player"; }, "duplicate package class"), "duplicate class");
    require(rejects(
                [](auto& s) {
                    s.classes.clear();
                    s.adapters.clear();
                },
                "package class count out of range"),
            "no classes");
    require(rejects([](auto& s) { s.keys[1].key = s.keys[0].key; }, "package setup keys are duplicate or unsorted"),
            "duplicate key");
    require(rejects([](auto& s) { std::swap(s.keys[0], s.keys[1]); }, "package setup keys are duplicate or unsorted"),
            "keys out of order");
    require(
        rejects([](auto& s) { std::swap(s.keys[0].labels[0], s.keys[0].labels[1]); }, "invalid package setup label"),
        "labels out of order");
    require(rejects([](auto& s) { s.classes[1].required = {1, 0}; }, "invalid package class key index"),
            "required keys out of order");
    require(rejects([](auto& s) { std::swap(s.environment[0], s.environment[1]); },
                    "package environment codes are duplicate or unsorted"),
            "environment out of order");
    require(rejects([](auto& s) { s.keys[1].max = 2; }, "invalid package setup key"), "a flag is 0..1");
    require(rejects([](auto& s) { s.keys[0].labels[1].value = 2; }, "invalid package setup label"),
            "a label outside its key's range");
    require(rejects([](auto& s) { s.environment[0].a = 11; }, "invalid package environment initializer"),
            "an empty random range");
    require(rejects([](auto& s) { s.environment[1].a = 5; }, "invalid package environment initializer"),
            "a root-row initializer for an unknown key");
    require(
        rejects([](auto& s) { s.environment[1].code = 131074; }, "package environment codes are duplicate or unsorted"),
        "an environment code twice");

    // Neighborhood: a class is heard only if it advertises; periods, leave times and thresholds are checked.
    const PackageIndex::Advertising advertises{.period_ms = 2000,
                                               .values = {{.code = 0x20001, .width = 2, .min = 3}}};
    require(rejects([](auto& s) { s.classes[0].hears = {{.class_index = 1, .leave_ms = 8000}}; },
                    "package class hears a class that does not advertise"),
            "hearing a class that does not advertise");
    require(rejects(
                [&](auto& s) {
                    s.classes[1].advertises = advertises;
                    s.classes[0].hears = {{.class_index = 1, .leave_ms = 0}};
                },
                "invalid package leave time"),
            "a leave time of 0");
    require(rejects([](auto& s) { s.classes[0].advertises = PackageIndex::Advertising{.period_ms = 0, .values = {}}; },
                    "invalid package advertisement period"),
            "an advertisement period of 0");
    require(rejects([](auto& s) { s.device_types = {{.device_type = "badge", .touch = -70, .near = -70}}; },
                    "invalid package device type"),
            "touch not above near");
    require(rejects(
                [](auto& s) {
                    s.device_types = {{.device_type = "watch"}, {.device_type = "badge"}};
                },
                "package device types are duplicate or unsorted"),
            "unsorted device types");
    require(rejects([](auto& s) { s.published = {{.code = 0x20001, .width = 3}}; }, "invalid package published value"),
            "a width a value does not have");
    require(rejects([](auto& s) { s.published = {{.code = 0x20002, .width = 4}, {.code = 0x20001, .width = 4}}; },
                    "invalid package published value"),
            "unsorted published values");
    auto heard = golden_spec();
    heard.classes[1].advertises = advertises;
    heard.classes[0].hears = {{.class_index = 1, .leave_ms = 8000}};
    heard.device_types = {{.device_type = "badge", .touch = -45, .near = -65, .neighborhood_bytes = 4096}};
    const auto heard_index = decode_package_index(test::encode_package(heard));
    require(heard_index.classes[1].advertises == advertises && heard_index.classes[0].hears == heard.classes[0].hears &&
                heard_index.device_type("badge") == heard.device_types[0] &&
                heard_index.device_type("watch") == PackageIndex::DeviceType{.device_type = "watch"},
            "who advertises, who hears, and device types with their defaults");

    // Flag b5: a responder's initiators, resident classes.
    auto responds = heard;
    responds.classes[0].initiators = 1u << 1;
    require(decode_package_index(test::encode_package(responds)).classes[0].initiators == 2u,
            "the classes whose transactions a class answers");
    responds.classes[0].initiators = 1u << 2;
    require(refusal([&] { decode_package_index(test::encode_package(responds)); }) ==
                "package class responds to a class that is no resident",
            "a responder answers resident classes");

    // The format version, right after the magic: another is refused before the rest is read, saying what to do.
    for (const std::uint16_t other : {0, format_version - 1, format_version + 1, 0xffff}) {
        auto version = bytes;
        version[1] = static_cast<std::uint8_t>(other);
        version[2] = static_cast<std::uint8_t>(other >> 8);
        const auto what = "this game needs Tet format " + std::to_string(other) + "; this device has format " +
                          std::to_string(format_version) + ": " +
                          (other > format_version ? "reflash this device with a newer Tet" : "rebuild it with this Tet");
        require(refusal([&] { decode_package_index(version); }) == what, "another format version");
        require(package_format(version) == other, "which can be read without decoding the rest");
    }

    require(package_format(bytes) == format_version, "the golden package is of this version");

    auto flags = bytes;
    flags[116] = 128;
    require(refusal([&] { decode_package_index(flags); }) == "invalid package class flags", "unknown class flags");
}

std::uint32_t fnv1a32(std::span<const std::uint8_t> bytes) {
    std::uint32_t hash = 0x811c9dc5u;

    for (const auto byte : bytes)
        hash = (hash ^ byte) * 0x01000193u;

    return hash;
}

/// The golden package of the TypeScript build: both sides must agree on every byte.
void shared_golden_package(const std::string& path) {
    std::ifstream input(path);
    const std::string hex{std::istreambuf_iterator<char>(input), {}};
    const auto bytes = from_hex(hex);
    require(!bytes.empty(), "the shared golden package is readable");

    const auto index = decode_package_index(bytes);
    constexpr std::uint32_t armed = 0xaba6ad38, team = 0xdd0e9ae0; // fnv1a32("tet.setup:" + name) | 0x80000000
    require(index.name == "golden" && index.revision == 7 && index.required_root == RootType::Full,
            "header");
    require(index.keys.size() == 2 && index.keys[0].key == armed && index.keys[0].name == "armed" &&
                index.keys[0].kind == PackageIndex::KeyKind::Flag && index.keys[1].key == team &&
                index.keys[1].max == 3 &&
                index.keys[1].labels ==
                    std::vector<PackageIndex::Label>{{.name = "red", .value = 0}, {.name = "blue", .value = 1}},
            "keys, sorted by key");
    require(index.environment ==
                std::vector<PackageIndex::Environment>{{.code = 0x20001, .kind = Init::Literal, .a = 5, .b = 0},
                                                       {.code = 0x20002, .kind = Init::Random, .a = 1, .b = 6},
                                                       {.code = 0x20003, .kind = Init::Setup, .a = armed, .b = 0}},
            "environment, sorted by code");
    require(index.classes.size() == 2 && index.classes[0].name == "player" && !index.classes[0].root &&
                index.classes[0].owner_scoped && index.classes[0].required == std::vector<std::uint16_t>{1} &&
                index.classes[1].root && index.classes[1].required == std::vector<std::uint16_t>{0, 1},
            "classes with ascending key indexes");
    require(text(bytes, index.logic_range(0)) == "P" && text(bytes, index.logic_range(1)) == "R", "logic");
    require(index.adapters.size() == 3 && text(bytes, *index.adapter_range(0, "badge")) == "b" &&
                text(bytes, *index.adapter_range(0, "generic")) == "g" &&
                text(bytes, *index.adapter_range(1, "generic")) == "r",
            "device adapters");
    require(index.classes[0].advertises ==
                    PackageIndex::Advertising{.period_ms = 2000,
                                              .values = {{.code = 0x10001, .width = 2, .min = 3}}} &&
                index.classes[0].hears == std::vector<PackageIndex::Hearing>{{.class_index = 0, .leave_ms = 8000}} &&
                !index.classes[1].advertises && index.classes[1].hears.empty(),
            "players advertise every 2 s and hear each other for 8 s");
    require(index.device_types ==
                std::vector<PackageIndex::DeviceType>{
                    {.device_type = "badge", .touch = -45, .near = -65, .neighborhood_bytes = 4096}},
            "distance thresholds and budgets per device type");
    require(index.published == std::vector<PackageIndex::Published>{{.code = 0x10002, .width = 1},
                                                                    {.code = 0x20001, .width = 4},
                                                                    {.code = 0x20002, .width = 4}},
            "publications' layout, by code");

    // The key table runs from its count, right after the hash, to the environment count.
    const auto table = std::span(bytes).subspan(15 + index.name.size());
    const auto table_size = 2 + 2 * (4 + 1 + 1 + 4 + 4 + 1) + std::string("armed").size() + std::string("team").size() +
                            (1 + 3 + 4) + (1 + 4 + 4);
    require(fnv1a32(table.first(table_size)) == index.setup_schema_hash, "the schema hash covers the key table");
    require(test::encode_package(test::decode_spec(bytes)) == bytes, "the test encoder reproduces it");
}

/// A device decodes the index with a few small reads, however large the code it passes over.
void index_read_cost() {
    auto spec = golden_spec();
    spec.classes[0].logic = std::string(30'000, 'L');
    spec.adapters[1].code = std::string(20'000, 'A');
    const auto bytes = test::encode_package(spec);
    std::size_t requested = 0, largest = 0, reads = 0;
    const auto inner = detail::span_source(bytes);
    const PackageSource counted{.size = inner.size, .read = [&](std::size_t offset, std::size_t size) {
                                    requested += size;
                                    largest = std::max(largest, size);
                                    return inner.read(offset, size);
                                }};
    const auto index = decode_package_index(counted, &reads);
    require(index == decode_package_index(bytes), "the same index");
    require(reads <= 2 + index.classes.size() + index.adapters.size(), "one read per record after a skipped blob");
    require(largest <= detail::RangedReader::window_bytes && requested < 600, "small reads only");
    std::cout << "index of a " << bytes.size() << "-byte package: " << reads << " reads, " << requested
              << " bytes requested\n";
}

void library_ranges() {
    MemoryFileStore files(64 * 4096);
    Library library(files);
    auto spec = golden_spec();
    spec.classes[0].logic = std::string(2500, 'L');
    const auto bytes = test::encode_package(spec);
    const auto id = library.put(bytes);
    spec.revision = 9;
    const auto newer = library.put(test::encode_package(spec));
    library.put(test::package_variant(bytes, {.name = "other", .revision = 99}));

    const auto index = decode_package_index(library.package_source(id));
    require(index == decode_package_index(bytes), "the index decodes from storage");
    require(library.package_code(id)(index.logic_range(0)) == spec.classes[0].logic, "logic across storage parts");
    require(library.package_code(id)(*index.adapter_range(0, "button")) == "A", "a device adapter");
    require(library.newest_game("golden") == newer, "the newest revision, by header only");
}

/// A setup whose devices section breaks a rule, and link frames that do not read.
void check_linking_formats() {
    const auto refused = [](const Notes& notes) {
        try {
            return encode(notes).empty();
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    Notes notes{.setup = 1, .devices = {{.id = 1, .link = "player"}}};
    require(!refused(notes), "a link");
    notes.devices[0].place = Notes::Place{.map = std::string(300, 'm')};
    require(refused(notes), "a map's name is at most 255 bytes");

    const auto bytes = LinkFrame{.session = 1, .id = 2, .what = LinkFrame::What::Link, .class_name = "player"}.encode();
    require(LinkFrame::read(bytes).has_value(), "a frame");

    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!LinkFrame::read(std::span(bytes).first(size)), "cut short");

    auto wrong = bytes;
    wrong.push_back(0);
    require(!LinkFrame::read(wrong), "longer");
    wrong = bytes;
    wrong[1 + 4] = 4;
    require(!LinkFrame::read(wrong), "of an unknown kind");

    const auto answer = LinkFrame{.session = 1,
                                  .what = LinkFrame::What::Joined,
                                  .joined = {{.id = 2, .class_index = 3, .owner = 9}, {.id = 5, .class_index = 1}}};
    const auto answers = answer.encode();
    require(answers.size() == 1 + 4 + 1 + 1 + 2 * (device_id_bytes + 1 + 4), "an answer to two devices: 29 bytes");
    const auto back = LinkFrame::read(answers);
    require(back && back->answer(2) && back->answer(2)->class_index == 3 && back->answer(2)->owner == 9 &&
                back->concerns(5) && !back->concerns(4) && !back->nearby() && LinkFrame::read(bytes)->nearby(),
            "an answer names each device, flooded; a link goes to neighbours");

    auto none = answers;
    none.resize(1 + 4 + 1);
    none.push_back(0);
    require(!LinkFrame::read(none), "an answer names at least one device");

    // Answers wait half a second and go out together.
    LinkSender sender;
    std::array<std::uint8_t, 1447> output{};
    for (DeviceId id = 1; id <= 140; ++id)
        sender.send({.session = 4, .what = LinkFrame::What::Joined, .joined = {{.id = id}}});

    require(!sender.poll(0, output) && !sender.poll(499, output), "answers are held for 500 ms");
    const auto first = sender.poll(500, output);
    const auto batch = LinkFrame::read(std::span(output).first(first ? first->bytes : 0));
    require(first && !first->nearby && batch && batch->joined.size() == 130 && batch->session == 4,
            "then as many as one frame holds go together");
    const auto rest = sender.poll(500, output);
    require(rest && LinkFrame::read(std::span(output).first(rest->bytes))->joined.size() == 10 && !sender.poll(600, output),
            "the rest at the next turn, each once");

    // A device admitted again, with another class, before its answer went: only the latest answer goes.
    sender.send({.session = 4, .what = LinkFrame::What::Joined, .joined = {{.id = 7, .class_index = 1}}});
    sender.send({.session = 4, .what = LinkFrame::What::Joined, .joined = {{.id = 7, .class_index = 2}}});
    require(!sender.poll(1200, output), "held");
    const auto latest = sender.poll(1700, output);
    const auto only = LinkFrame::read(std::span(output).first(latest ? latest->bytes : 0));
    require(only && only->joined.size() == 1 && only->answer(7)->class_index == 2, "the latest answer to a device wins");

    const JoinFrame join{.session = 1, .class_index = 0, .type = "generic", .name = "box-3"};
    const auto joins = join.encode();
    require(JoinFrame::read(joins).has_value(), "a join");

    for (std::size_t size = 0; size < joins.size(); ++size)
        require(!JoinFrame::read(std::span(joins).first(size)), "cut short");

    auto longer = joins;
    longer.push_back(0);
    require(!JoinFrame::read(longer), "longer");

    for (const auto& name : {"a b", "a\n", "thirteen-long"}) {
        auto bad = join;
        bad.name = name;
        require(!JoinFrame::read(bad.encode()), "no name");
    }

    for (const auto& type : {std::string("a b"), std::string("\x7f"), std::string(65, 'x')}) {
        auto bad = join;
        bad.type = type;
        require(!JoinFrame::read(bad.encode()), "no type");
    }


    const GuestFrame guest{.session = 1, .card = 2, .class_index = 3, .label = bayou::CardLabel{.colour = 4, .marking = 5}};
    const auto guests = guest.encode();
    require(GuestFrame::read(guests) == guest, "a guest");

    for (std::size_t size = 0; size < guests.size(); ++size)
        require(!GuestFrame::read(std::span(guests).first(size)), "cut short");
}

/// The organizer's notes and setups replace those of their number: storing them many times never fills the library.
void links_never_fill_the_library() {
    MemoryFileStore files(16 * 4096);
    Library library(files);
    const auto game = library.put(test::encode_package(golden_spec()));
    const auto setup = library.put(encode(Setup{.number = 1, .name = "s", .game = "golden"}));
    Notes notes{.setup = 1};
    library.pin({game, setup});

    for (std::uint16_t x = 0; x < 1000; ++x) {
        notes.at(1).place = Notes::Place{.map = "yard", .x = x, .y = 0};
        library.put(encode(notes));
    }

    require(library.contains(game) && library.contains(setup) && library.contains(notes_id(1)) &&
                decode_notes(library.read(notes_id(1))) == notes,
            "the newest notes, the setup and its game");
}

void setups() {
    const Setup setup{
        .number = 1,
        .name = "evening",
        .game = "golden",
        .rows = {{.match = Setup::Row::mac_match, .id = 0x10, .values = {{.key = 0x80000002, .value = 1}}},
                 {.match = Setup::Row::mac_match, .id = 0x20, .values = {{.key = 0x80000001, .value = 0}}}}};
    const auto bytes = encode(setup);
    require(decode_setup(bytes) == setup, "setup round trip");

    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!refusal([&] { decode_setup(std::span(bytes).first(size)); }).empty(), "truncations");

    auto crowded = setup;
    crowded.rows[0].values.clear();

    for (std::uint32_t key = 0; key <= Setup::max_values; ++key)
        crowded.rows[0].values.push_back({.key = key, .value = 0});

    require(!refusal([&] { encode(crowded); }).empty(), "a row has at most 64 values");
}

/// `bytes` with the u16 format version at `at` set to `version`.
std::vector<std::uint8_t> of_format(std::vector<std::uint8_t> bytes, std::size_t at, std::uint16_t version) {
    bytes[at] = static_cast<std::uint8_t>(version);
    bytes[at + 1] = static_cast<std::uint8_t>(version >> 8);
    return bytes;
}

/// What a device says of `what` of format version `found`, with `older` its remedy for an older one.
std::string format_refusal(std::string_view what, std::uint16_t found, std::string_view older) {
    return std::string(what) + " needs Tet format " + std::to_string(found) + "; this device has format " +
           std::to_string(format_version) + ": " +
           (found > format_version ? "reflash this device with a newer Tet" : std::string(older));
}

/// Setups, notes and the register carry the format version after their kind: one of another version is refused whole,
/// with what to do, and a library refuses to store such a setup.
void format_versions() {
    const auto setup = encode(Setup{.number = 1, .name = "s", .game = "golden"});
    const auto notes = encode(Notes{.setup = 1, .devices = {{.id = 1, .link = "player"}}});
    Register state{.seq = 1, .session = 1, .root = 2, .game = 3, .setup = 1};
    const auto packet = encode(RegisterPacket{.state = state, .time = 4, .latest = 4});

    require(decode_setup(setup).number == 1 && decode_notes(notes).setup == 1 &&
                decode_register_packet(packet).state.seq == 1,
            "the current version is read");

    for (const std::uint16_t other : {format_version - 1, format_version + 1}) {
        require(refusal([&] { decode_setup(of_format(setup, 1, other)); }) ==
                    format_refusal("this setup", other, "save it again on the admin page"),
                "a setup of another version");
        require(refusal([&] { decode_notes(of_format(notes, 1, other)); }) ==
                    format_refusal("these notes", other, "erase them with wipe"),
                "notes of another version");
        require(refusal([&] { decode_register_packet(of_format(packet, 1, other)); }) ==
                    format_refusal("the root's session", other, "reflash the root with the Tet of this device"),
                "a register of another version");

        MemoryFileStore files(16 * 4096);
        Library library(files);
        require(!refusal([&] { library.put(of_format(setup, 1, other)); }).empty() &&
                    !library.contains(setup_id(1)),
                "a library refuses to store a setup of another version");
    }
}

/// A device's join: its device type, the class it declares and its setup values.
struct Case {
    const char* name;
    std::uint64_t mac;
    const char* device_type;
    const char* class_name;
    std::vector<Setup::Value> values;
    std::vector<std::pair<Code, std::uint64_t>> expected;
};

void expect(const char* name, const std::vector<SetupProblem>& problems,
            const std::vector<std::pair<Code, std::uint64_t>>& expected) {
    std::vector<std::pair<Code, std::uint64_t>> found;

    for (const auto& problem : problems)
        found.emplace_back(problem.code, problem.mac);

    if (found != expected) {
        std::cerr << name << ":";

        for (const auto& problem : problems)
            std::cerr << " [" << problem.describe() << "]";

        std::cerr << '\n';
    }

    require(found == expected, name);
}

void setup_validation() {
    auto spec = golden_spec();
    spec.keys[0].max = 3; // Labels allow 0 and 1 of 0..3.
    const auto index = decode_package_index(test::encode_package(spec));
    constexpr std::uint64_t root = 0x10, button = 0x20, lamp = 0x30;
    const auto team = [](std::uint32_t value) { return Setup::Value{.key = 0x80000001, .value = value}; };
    const auto armed = [](std::uint32_t value) { return Setup::Value{.key = 0x80000002, .value = value}; };
    const Setup::Row root_entry{.match = Setup::Row::mac_match, .id = root, .values = {armed(1)}};

    const std::vector<Case> joins{
        {"valid", button, "button", "player", {team(1)}, {}},
        {"unknown class", button, "button", "ghost", {}, {{Code::UnknownClass, button}}},
        {"missing key", button, "button", "player", {}, {{Code::MissingKey, button}}},
        {"extra key", button, "button", "player", {team(0), armed(0)}, {{Code::ExtraKey, button}}},
        {"out of range", button, "button", "player", {team(4)}, {{Code::OutOfRange, button}}},
        {"label not allowed", button, "button", "player", {team(2)}, {{Code::LabelNotAllowed, button}}},
        {"the game elsewhere", button, "button", "root", {armed(0)}, {{Code::UnknownClass, button}}},
        {"no device adapter", lamp, "lamp", "player", {team(0)}, {{Code::NoAdapter, lamp}}},
    };

    for (const auto& c : joins) {
        Setup setup{.number = 1, .name = "s", .game = "golden", .rows = {root_entry}};

        if (!c.values.empty())
            setup.rows.push_back({.match = Setup::Row::mac_match, .id = c.mac, .values = c.values});

        expect(c.name, join_problems(index, root, c.mac, row_of(setup, c.mac), c.device_type, c.class_name),
               c.expected);
    }

    const Setup with_root{.number = 1, .name = "s", .game = "golden", .rows = {root_entry}};
    const Setup empty{.number = 1, .name = "s", .game = "golden"};
    expect("valid setup", validate_setup(index, with_root), {});
    // The root's own class is its own join's to check, as any device's.
    expect("no rows", validate_setup(index, empty), {});

    auto plays_game = with_root;
    plays_game.rows.push_back({.match = Setup::Row::mac_match, .id = button, .class_name = "root"});
    expect("a row that names the game's class", validate_setup(index, plays_game), {{Code::UnknownClass, button}});

    // The root may play a class without a device adapter for its device type: it runs headless.
    auto headless = golden_spec();
    headless.classes[1].root = false;
    headless.environment.pop_back();
    const Setup root_plays{.number = 1,
                           .name = "s",
                           .game = "golden",
                           .rows = {{.match = Setup::Row::mac_match, .id = root, .values = {team(0)}}}};
    require(join_problems(decode_package_index(test::encode_package(headless)), root, root, row_of(root_plays, root),
                          "lamp", "player")
                .empty(),
            "a headless root");

    const SetupProblem problem{
        .code = Code::NoAdapter, .mac = lamp, .text = "class player has no device adapter for lamp"};
    require(problem.describe() == "device 000000000030: class player has no device adapter for lamp",
            "problems name their device");
}

/// A list of names the setup gives (`setup.names`), and a key that picks one of them (`setup.key`).
void setup_names() {
    auto spec = golden_spec();
    spec.keys[0].labels.clear();
    spec.keys[0].max = 7;
    spec.keys[0].names = 0x80000003;
    spec.keys.push_back({.key = 0x80000003,
                         .name = "teamNames",
                         .kind = PackageIndex::KeyKind::Names,
                         .min = 2,
                         .max = 8,
                         .labels = {},
                         .source = PackageIndex::KeySource::Game});
    const auto bytes = test::encode_package(spec);
    const auto index = decode_package_index(bytes);
    require(index.keys == spec.keys, "a list of names and a key of it round-trip");

    constexpr std::uint64_t root = 0x10, button = 0x20;
    const auto team = [](std::uint32_t value) { return Setup::Value{.key = 0x80000001, .value = value}; };
    const auto setup = [&](std::vector<std::string> names, std::uint32_t value) {
        return Setup{.number = 1,
                     .name = "s",
                     .game = "golden",
                     .names = {{.key = 0x80000003, .names = std::move(names)}},
                     .rows = {{.match = Setup::Row::mac_match, .id = root, .values = {{.key = 0x80000002, .value = 1}}},
                              {.match = Setup::Row::mac_match, .id = button, .values = {team(value)}}}};
    };

    expect("two names", validate_setup(index, setup({"Foxes", "Owls"}, 1)), {});
    expect("too few names", validate_setup(index, setup({"Foxes"}, 0)), {{Code::OutOfRange, 0}});
    expect("a name twice", validate_setup(index, setup({"Foxes", "Owls", "Foxes"}, 0)), {{Code::OutOfRange, 0}});
    expect("a name too long", validate_setup(index, setup({"Foxes", std::string(33, 'x')}, 0)), {{Code::OutOfRange, 0}});
    expect("none of the names", validate_setup(index, setup({"Foxes", "Owls"}, 2)), {{Code::OutOfRange, button}});

    auto unnamed = setup({"Foxes", "Owls"}, 0);
    unnamed.names.clear();
    expect("no names", validate_setup(index, unnamed), {{Code::MissingKey, 0}});

    auto stray = setup({"Foxes", "Owls"}, 0);
    stray.names.push_back({.key = 0x80000001, .names = {"a"}});
    expect("names of a key that takes none", validate_setup(index, stray), {{Code::ExtraKey, 0}});

    // A player without a name: its row lacks the key.
    const Setup::Row nameless{.match = Setup::Row::mac_match, .id = button};
    expect("a player without a name", join_problems(index, root, button, &nameless, "button", "player"),
           {{Code::MissingKey, button}});

    const auto encoded = encode(setup({"Foxes", "Owls"}, 1));
    require(decode_setup(encoded) == setup({"Foxes", "Owls"}, 1), "the setup's names round-trip");
}

void environment_start_values() {
    const auto index = decode_package_index(from_hex(golden_hex));
    const Setup setup{
        .number = 1,
        .name = "s",
        .game = "golden",
        .info = {{.key = 0x80000002, .value = 1}}};
    const auto values = resolve_environment(index, setup, 0x0123456789abcdefull);
    require(values.size() == 2 && values[0].code == 131074 && values[1].code == 131075, "one value per initializer");
    require(values[0].value >= 1 && values[0].value <= 10, "a random value in its range");
    require(values[1].value == 1, "a game-wide value");
    require(resolve_environment(index, setup, 0x0123456789abcdefull) == values, "deterministic");

    // The derivation the TypeScript reference must reproduce; see docs/state.md.
    const auto word = environment_word(0x0123456789abcdefull, 131074);
    std::cout << "environment_word(0x0123456789abcdef, 131074) = " << word << ", in 1..10: " << values[0].value << '\n';
    require(word == bayou::detail::setup_word({.mac = {0, 0, 0x01, 0x23, 0x45, 0x67}, .session_seed = 0x89abcdef}, 131074),
            "the setup randomness with the nonce in place of MAC and run seed");
    require(values[0].value == bayou::detail::bounded_capture(word, 1, 10), "bounded as setup randomness is");

    std::set<std::uint32_t> drawn;

    for (std::uint64_t nonce = 1; nonce <= 64; ++nonce)
        drawn.insert(resolve_environment(index, setup, nonce << 32 | nonce)[0].value);

    require(drawn.size() > 5, "the nonce changes the draw");
    require(!refusal([&] { resolve_environment(index, Setup{}, 1); }).empty(),
            "a game-wide value needs the setup's");
}

} // namespace

/// A guest class's card layout after its flags, as the TypeScript build encodes it (`guest.test.ts`).
void shared_guest_golden_package(const std::string& path) {
    std::ifstream input(path);
    const std::string hex{std::istreambuf_iterator<char>(input), {}};
    const auto bytes = from_hex(hex);
    require(!bytes.empty(), "the shared guest golden package is readable");

    const auto index = decode_package_index(bytes);
    require(index.classes.size() == 2 && !index.classes[0].guest && index.classes[1].guest,
            "the truck is a guest class");
    require(*index.classes[1].guest == PackageIndex::Guest{.hosts = 1, .state_pages = 4}, "card layout");
    require(index.classes[0].provisions == 1, "the box provisions trucks");
    require(test::encode_package(test::decode_spec(bytes)) == bytes, "the test encoder writes the same bytes");

    // A guest class cannot be the game: it runs on no resident of its own.
    const std::string_view name{"\x05\x00truck", 7}; // The class name, not the package name "trucks".
    auto flags = bytes;
    const auto at = std::search(flags.begin(), flags.end(), name.begin(), name.end()) + name.size();
    require(*at == 6, "flags follow the name");
    *at = 7;
    bool refused = false;

    try {
        decode_package_index(flags);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "a guest game is refused");
}

/// A header of paused corrections only round-trips; there is no device limit, so any number of devices may join.
void partial_header() {
    auto spec = golden_spec();
    spec.reconciliation = Reconciliation::Never;
    const auto bytes = test::encode_package(spec);
    const auto index = decode_package_index(bytes);
    require(index.reconciliation == Reconciliation::Never && test::encode_package(test::decode_spec(bytes)) == bytes &&
                bytes.size() == test::encode_package(golden_spec()).size(),
            "a header of paused corrections only round-trips");

    constexpr std::uint64_t root = 0x10;
    const auto team = Setup::Value{.key = 0x80000001, .value = 1};
    Setup setup{.number = 1,
                .name = "s",
                .game = "golden",
                .rows = {{.match = Setup::Row::mac_match, .id = root, .values = {{.key = 0x80000002, .value = 1}}}}};

    for (std::uint64_t mac = 0x100; mac < 0x100 + 254; ++mac)
        setup.rows.push_back({.match = Setup::Row::mac_match, .id = mac, .values = {team}});

    require(validate_setup(index, setup).empty() &&
                join_problems(index, root, 0x100 + 253, row_of(setup, 0x100 + 253), "button", "player").empty(),
            "a setup of 255 rows, the most, each of whose devices may join");
}

int main(int argc, char** argv) {
    require(argc == 3, "usage: package_tests <package-golden.hex> <package-guest-golden.hex>");
    partial_header();
    shared_golden_package(argv[1]);
    shared_guest_golden_package(argv[2]);
    golden_package();
    malformed_packages();
    index_read_cost();
    library_ranges();
    links_never_fill_the_library();
    check_linking_formats();
    setups();
    format_versions();
    setup_validation();
    setup_names();
    environment_start_values();
    std::cout << "package, setup, session, validation and environment tests passed\n";
}
