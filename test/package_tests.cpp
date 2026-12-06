// Version 4 packages, version 3 setups and sessions, setup validation and environment start values. No JS engine:
// node_loading_tests and bayou_node_tests run these packages.
#include "bricks/tet/library.hpp"
#include "bricks/tet/setup_validation.hpp"
#include "support/runtime_packages.hpp"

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
    47 04  0600 676f6c64656e  07000000  00 01 01  44332211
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
)";

PackageSpec golden_spec() {
    return {.name = "golden",
            .revision = 7,
            .allow_pause = false,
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
                            {.code = 131075, .kind = Init::RootRow, .a = 0x80000002, .b = 0}},
            .classes = {{.name = "player", .owner_scoped = true, .required = {0}, .logic = "L1"},
                        {.name = "root", .singleton = true, .owner_scoped = true, .required = {1}, .logic = "L2!"}},
            .adapters = {{.class_index = 0, .device_type = "screen", .code = "BB"},
                         {.class_index = 0, .device_type = "button", .code = "A"}}};
}

std::string text(std::span<const std::uint8_t> bytes, PackageIndex::Range range) {
    return {reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size};
}

void golden_package() {
    const auto bytes = from_hex(golden_hex);
    require(bytes.size() == 175, "the golden package is 175 bytes");
    require(test::encode_package(golden_spec()) == bytes, "the test encoder agrees with the hand-assembled bytes");

    const auto index = decode_package_index(bytes);
    require(index.name == "golden" && index.revision == 7 && index.required_root == RootType::Full &&
                !index.allow_pause && index.setup_schema_hash == 0x11223344,
            "header");
    require(index.keys == golden_spec().keys && index.environment == golden_spec().environment, "keys and environment");
    require(index.classes.size() == 2 && index.classes[1].singleton && !index.classes[0].singleton &&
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

    auto old = bytes;
    old[1] = 3;
    require(refusal([&] { decode_package_index(old); }) == "rebuild this game: package version 3 is no longer playable",
            "superseded versions must be rebuilt");

    // The pause byte follows the name and revision: b0 pausable, b1–b2 remote reconciliation (0 never, 1 during a
    // pause, 2 always); other values are invalid.
    auto pausable = bytes;
    pausable[2 + 2 + 6 + 4] = 1;
    require(decode_package_index(pausable).allow_pause, "a pausable package");
    require(decode_package_index(pausable).reconciliation == Reconciliation::Never, "never by default");
    pausable[2 + 2 + 6 + 4] = 3;
    require(decode_package_index(pausable).allow_pause &&
                decode_package_index(pausable).reconciliation == Reconciliation::DuringPause,
            "reconciled during a pause");
    pausable[2 + 2 + 6 + 4] = 4;
    require(!decode_package_index(pausable).allow_pause &&
                decode_package_index(pausable).reconciliation == Reconciliation::Always,
            "always reconciled");
    pausable[2 + 2 + 6 + 4] = 6;
    require(refusal([&] { decode_package_index(pausable); }) == "invalid package pause flag", "pause byte");

    const auto rejects = [&](const std::function<void(PackageSpec&)>& change, const std::string& message) {
        auto spec = golden_spec();
        change(spec);
        return refusal([&] { decode_package_index(test::encode_package(spec)); }) == message;
    };
    require(rejects([](PackageSpec& spec) {
                spec.execution = Package::Execution::Partial;
                spec.reconciliation = Reconciliation::Always;
            }, "a game with a partial root reconciles nothing"),
            "only a game with a full root may relax remote reconciliation");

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
    require(rejects([](auto& s) { s.classes[0].singleton = true; }, "package has more than one singleton class"),
            "two singletons");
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
    const PackageIndex::Advertising advertises{.period_ms = 2000, .values = 1};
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
    require(rejects([](auto& s) { s.classes[0].advertises = PackageIndex::Advertising{.period_ms = 0, .values = 1}; },
                    "invalid package advertisement period"),
            "an advertisement period of 0");
    require(rejects([](auto& s) { s.distances = {{.device_type = "badge", .touch = -70, .near = -70}}; },
                    "invalid package distance thresholds"),
            "touch not above near");
    require(rejects(
                [](auto& s) {
                    s.distances = {{.device_type = "watch", .touch = -40, .near = -60},
                                   {.device_type = "badge", .touch = -40, .near = -60}};
                },
                "package distance thresholds are duplicate or unsorted"),
            "unsorted distances");
    auto heard = golden_spec();
    heard.classes[1].advertises = advertises;
    heard.classes[0].hears = {{.class_index = 1, .leave_ms = 8000}};
    heard.distances = {{.device_type = "badge", .touch = -45, .near = -65}};
    const auto heard_index = decode_package_index(test::encode_package(heard));
    require(heard_index.classes[1].advertises == advertises && heard_index.classes[0].hears == heard.classes[0].hears &&
                heard_index.distance("badge").touch == -45 && heard_index.distance("watch").near == -70,
            "who advertises, who hears, and thresholds with their defaults");

    // Flag b5: a responder's initiators, each a class it hears.
    auto responds = heard;
    responds.classes[0].initiators = 1u << 1;
    require(decode_package_index(test::encode_package(responds)).classes[0].initiators == 2u,
            "the classes whose transactions a class answers");
    responds.classes[0].hears.clear();
    require(refusal([&] { decode_package_index(test::encode_package(responds)); }) ==
                "package class responds to a class it does not hear",
            "a responder hears its initiators");

    auto abi = bytes;
    abi[16] = 0;
    require(refusal([&] { decode_package_index(abi); }) == "unsupported package execution ABI", "execution ABI");

    auto flags = bytes;
    flags[116] = 64;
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
    require(index.name == "golden" && index.revision == 7 && index.allow_pause && index.required_root == RootType::Full,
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
                                                       {.code = 0x20003, .kind = Init::RootRow, .a = armed, .b = 0}},
            "environment, sorted by code");
    require(index.classes.size() == 2 && index.classes[0].name == "player" && !index.classes[0].singleton &&
                index.classes[0].owner_scoped && index.classes[0].required == std::vector<std::uint16_t>{1} &&
                index.classes[1].singleton && index.classes[1].required == std::vector<std::uint16_t>{0, 1},
            "classes with ascending key indexes");
    require(text(bytes, index.logic_range(0)) == "P" && text(bytes, index.logic_range(1)) == "R", "logic");
    require(index.adapters.size() == 3 && text(bytes, *index.adapter_range(0, "badge")) == "b" &&
                text(bytes, *index.adapter_range(0, "generic")) == "g" &&
                text(bytes, *index.adapter_range(1, "generic")) == "r",
            "device adapters");
    require(index.classes[0].advertises == PackageIndex::Advertising{.period_ms = 2000, .values = 1} &&
                index.classes[0].hears == std::vector<PackageIndex::Hearing>{{.class_index = 0, .leave_ms = 8000}} &&
                !index.classes[1].advertises && index.classes[1].hears.empty(),
            "players advertise every 2 s and hear each other for 8 s");
    require(index.distances == std::vector<PackageIndex::Distance>{{.device_type = "badge", .touch = -45, .near = -65}},
            "distance thresholds per device type");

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
    esp_partition_t first(32 * 4096), second(32 * 4096);
    Library library(&first, &second);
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

void setups_and_sessions() {
    const Setup setup{.name = "evening",
                      .revision = 2,
                      .game = "golden",
                      .entries = {{.mac = 0x10, .class_name = "root", .values = {{.key = 0x80000002, .value = 1}}},
                                  {.mac = 0x20, .class_name = "player", .values = {{.key = 0x80000001, .value = 0}}}}};
    const auto bytes = encode(setup);
    require(bytes[1] == 3 && decode_setup(bytes) == setup, "setup v3 round trip");

    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!refusal([&] { decode_setup(std::span(bytes).first(size)); }).empty(), "truncations");

    auto crowded = setup;
    crowded.entries[0].values.clear();

    for (std::uint32_t key = 0; key <= Setup::max_values; ++key)
        crowded.entries[0].values.push_back({.key = key, .value = 0});

    require(!refusal([&] { encode(crowded); }).empty(), "a row has at most 64 values");

    // A version 2 setup: one entry with a string choice, a value and an environment value.
    std::vector<std::uint8_t> v2{'S', 2};
    detail::put_string(v2, "evening", 2);
    detail::put(v2, 1, 4);
    detail::put_string(v2, "golden", 2);
    detail::put_count(v2, 1);
    detail::put(v2, 0x20, 8);
    detail::put_string(v2, "player", 2);
    detail::put_count(v2, 1);
    detail::put_string(v2, "team", 2);
    detail::put_string(v2, "red", 2);
    detail::put_count(v2, 1);
    detail::put(v2, 2, 4);
    detail::put(v2, 1, 4);
    detail::put_count(v2, 1);
    detail::put(v2, 65537, 4);
    detail::put(v2, 5, 4);
    const auto legacy = decode_setup(v2);
    require(legacy.version == 2 && legacy.entries[0].values == std::vector<Setup::Value>{{.key = 2, .value = 1}},
            "a v2 setup keeps its numeric values only");
    require(decode_setup(encode(legacy)).version == 3, "and is saved again as v3");
}

struct Case {
    const char* name;
    std::vector<Setup::Entry> entries;
    std::vector<std::pair<Code, std::uint64_t>> expected;
    std::uint8_t version = Setup::current_version;
};

void setup_validation() {
    auto spec = golden_spec();
    spec.keys[0].max = 3; // Labels allow 0 and 1 of 0..3.
    const auto index = decode_package_index(test::encode_package(spec));
    constexpr std::uint64_t root = 0x10, button = 0x20, lamp = 0x30, unheard = 0x40;
    const SeenDeviceTypes seen{{root, "laptop"}, {button, "button"}, {lamp, "lamp"}};
    const auto team = [](std::uint32_t value) { return Setup::Value{.key = 0x80000001, .value = value}; };
    const auto armed = [](std::uint32_t value) { return Setup::Value{.key = 0x80000002, .value = value}; };
    const Setup::Entry root_entry{.mac = root, .class_name = "root", .values = {armed(1)}};

    const std::vector<Case> cases{
        {"valid", {root_entry, {.mac = button, .class_name = "player", .values = {team(1)}}}, {}},
        {"legacy", {root_entry}, {{Code::LegacySetup, 0}}, 2},
        {"unknown class", {root_entry, {.mac = button, .class_name = "ghost"}}, {{Code::UnknownClass, button}}},
        {"missing key", {root_entry, {.mac = button, .class_name = "player"}}, {{Code::MissingKey, button}}},
        {"extra key",
         {root_entry, {.mac = button, .class_name = "player", .values = {team(0), armed(0)}}},
         {{Code::ExtraKey, button}}},
        {"out of range",
         {root_entry, {.mac = button, .class_name = "player", .values = {team(4)}}},
         {{Code::OutOfRange, button}}},
        {"label not allowed",
         {root_entry, {.mac = button, .class_name = "player", .values = {team(2)}}},
         {{Code::LabelNotAllowed, button}}},
        {"no singleton",
         {{.mac = button, .class_name = "player", .values = {team(0)}}},
         {{Code::SingletonCount, 0}, {Code::MissingKey, root}}},
        {"singleton elsewhere",
         {{.mac = button, .class_name = "root", .values = {armed(0)}}},
         {{Code::NoAdapter, button}, {Code::SingletonPlacement, button}, {Code::MissingKey, root}}},
        {"singleton twice",
         {root_entry, {.mac = unheard, .class_name = "root", .values = {armed(0)}}},
         {{Code::UnseenDeviceType, unheard}, {Code::SingletonPlacement, unheard}, {Code::SingletonCount, 0}}},
        {"duplicate device",
         {root_entry,
          {.mac = button, .class_name = "player", .values = {team(0)}},
          {.mac = button, .class_name = "player", .values = {team(1)}}},
         {{Code::DuplicateMac, button}}},
        {"no device adapter",
         {root_entry, {.mac = lamp, .class_name = "player", .values = {team(0)}}},
         {{Code::NoAdapter, lamp}}},
        {"never heard",
         {root_entry, {.mac = unheard, .class_name = "player", .values = {team(0)}}},
         {{Code::UnseenDeviceType, unheard}}},
        // Reported once: the singleton requires the key its environment reads.
        {"environment key missing", {{.mac = root, .class_name = "root"}}, {{Code::MissingKey, root}}},
    };

    for (const auto& c : cases) {
        const Setup setup{.name = "s", .revision = 1, .game = "golden", .entries = c.entries, .version = c.version};
        const auto problems = validate_setup(index, setup, root, seen);
        std::vector<std::pair<Code, std::uint64_t>> found;

        for (const auto& problem : problems)
            found.emplace_back(problem.code, problem.mac);

        if (found != c.expected) {
            std::cerr << c.name << ":";

            for (const auto& problem : problems)
                std::cerr << " [" << problem.describe() << "]";

            std::cerr << '\n';
        }

        require(found == c.expected, c.name);
    }

    // The root may play a class without a device adapter for its device type: it runs headless.
    auto headless = golden_spec();
    headless.classes[1].singleton = false;
    headless.environment.pop_back();
    const Setup root_plays{.name = "s",
                           .revision = 1,
                           .game = "golden",
                           .entries = {{.mac = root, .class_name = "player", .values = {team(0)}}}};
    require(validate_setup(decode_package_index(test::encode_package(headless)), root_plays, root, seen).empty(),
            "a headless root");

    const SetupProblem problem{
        .code = Code::NoAdapter, .mac = lamp, .text = "class player has no device adapter for lamp"};
    require(problem.describe() == "device 000000000030: class player has no device adapter for lamp" &&
                !problem.warning(),
            "problems name their device");
    require(SetupProblem{.code = Code::UnseenDeviceType, .mac = unheard, .text = ""}.warning(), "unheard is a warning");
}

void environment_start_values() {
    const auto index = decode_package_index(from_hex(golden_hex));
    const Setup setup{.name = "s",
                      .revision = 1,
                      .game = "golden",
                      .entries = {{.mac = 0x10, .class_name = "root", .values = {{.key = 0x80000002, .value = 1}}}}};
    const auto values = resolve_environment(index, setup, 0x10, 0x0123456789abcdefull);
    require(values.size() == 2 && values[0].code == 131074 && values[1].code == 131075, "one value per initializer");
    require(values[0].value >= 1 && values[0].value <= 10, "a random value in its range");
    require(values[1].value == 1, "a value from the root's row");
    require(resolve_environment(index, setup, 0x10, 0x0123456789abcdefull) == values, "deterministic");

    // The derivation the TypeScript reference must reproduce; see tet/docs/scoped-setup.md.
    const auto word = environment_word(0x0123456789abcdefull, 131074);
    std::cout << "environment_word(0x0123456789abcdef, 131074) = " << word << ", in 1..10: " << values[0].value << '\n';
    require(word == bayou::detail::setup_word({.mac = {0, 0, 0x01, 0x23, 0x45, 0x67}, .run_seed = 0x89abcdef}, 131074),
            "the setup randomness with the nonce in place of MAC and run seed");
    require(values[0].value == bayou::detail::bounded_capture(word, 1, 10), "bounded as setup randomness is");

    std::set<std::uint32_t> drawn;

    for (std::uint64_t nonce = 1; nonce <= 64; ++nonce)
        drawn.insert(resolve_environment(index, setup, 0x10, nonce << 32 | nonce)[0].value);

    require(drawn.size() > 5, "the nonce changes the draw");
    require(!refusal([&] {
                 resolve_environment(index, {.name = "s", .revision = 1, .game = "golden", .entries = {}}, 0x10, 1);
             }).empty(),
            "a root-row value needs the root's entry");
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
    require(*index.classes[1].guest == PackageIndex::Guest{.hosts = 1,
                                                           .first_page = 4,
                                                           .pages = 97,
                                                           .ring = 12,
                                                           .state_pages = 3,
                                                           .targets = 1,
                                                           .entry_words = 3,
                                                           .recorded = 0b1110},
            "card layout");
    require(test::encode_package(test::decode_spec(bytes)) == bytes, "the test encoder writes the same bytes");

    // A guest class cannot be the singleton: it runs on no resident of its own.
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

    require(refused, "a guest singleton is refused");
}

/// An ABI 2 header is an ABI 1 header with another ABI byte: no device limit, so a setup may list any number of
/// devices.
void partial_header() {
    auto spec = golden_spec();
    spec.execution = Package::Execution::Partial;
    const auto bytes = test::encode_package(spec);
    const auto index = decode_package_index(bytes);
    require(index.execution == Package::Execution::Partial && test::encode_package(test::decode_spec(bytes)) == bytes &&
                bytes.size() == test::encode_package(golden_spec()).size(),
            "an ABI 2 header round-trips, as long as ABI 1's");

    constexpr std::uint64_t root = 0x10;
    const auto team = Setup::Value{.key = 0x80000001, .value = 1};
    const Setup::Entry root_entry{.mac = root, .class_name = "root", .values = {{.key = 0x80000002, .value = 1}}};
    SeenDeviceTypes seen{{root, "laptop"}};
    Setup setup{.name = "s", .revision = 1, .game = "golden", .entries = {root_entry}};

    for (std::uint64_t mac = 0x100; mac < 0x100 + 300; ++mac) {
        seen.emplace(mac, "button");
        setup.entries.push_back({.mac = mac, .class_name = "player", .values = {team}});
    }

    require(validate_setup(index, setup, root, seen).empty(), "301 devices are a valid setup");

    // Players that answer each other's transactions: 60 fit a device's transaction tables, 61 do not (99 and 100 before
    // 6-byte ids: an escrow names two, a resolved entry one).
    spec.classes[0].advertises = PackageIndex::Advertising{.period_ms = 1000, .values = 1};
    spec.classes[0].hears = {{.class_index = 0, .leave_ms = 4000}};
    spec.classes[0].initiators = 1;
    const auto responding = decode_package_index(test::encode_package(spec));
    setup.entries.resize(1 + 61);
    const auto problems = validate_setup(responding, setup, root, seen);
    require(problems.size() == 1 && problems[0].code == Code::TransactionTable, "61 initiators do not");
    setup.entries.resize(1 + 60);
    require(validate_setup(responding, setup, root, seen).empty(), "60 initiators fit");
}

int main(int argc, char** argv) {
    require(argc == 3, "usage: package_tests <package-v4-golden.hex> <package-v4-guest-golden.hex>");
    partial_header();
    shared_golden_package(argv[1]);
    shared_guest_golden_package(argv[2]);
    golden_package();
    malformed_packages();
    index_read_cost();
    library_ranges();
    setups_and_sessions();
    setup_validation();
    environment_start_values();
    std::cout << "package v4, setup v3, session v3, validation and environment tests passed\n";
}
