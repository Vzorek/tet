#include "bricks/tet/package.hpp"
#include "button-door/package.hpp"
#include "expedition/package.hpp"

#include <cstdlib>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

using bricks::tet::decode_package;
using bricks::tet::Package;

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "package check failed: " << message << '\n';
        std::abort();
    }
}

bool rejects(std::span<const std::uint8_t> bytes) {
    try {
        decode_package(bytes);
    } catch (const std::runtime_error&) {
        return true;
    }

    return false;
}

void button_door_describes_classes_and_bundles() {
    const auto package = decode_package(button_door_package::package);

    require(package.name == "three-button-door" && package.revision == 1, "name and revision");
    require(package.paused_events == Package::PausedEvents::Discard, "paused events are discarded by default");
    require(package.schema.find("\"pressed\"") != std::string::npos, "schema carries the state definition");
    require(package.classes.size() == 2 && package.bundles.size() == 2, "one bundle per class and hardware type");

    const auto& station = package.classes[0];
    const Package::Choice button{.name = "button", .allowed = {"north", "south", "west"}};

    require(station.name == "station" && station.choices.size() == 1 && station.choices[0] == button,
            "build probe records configured choices");
    require(package.classes[1].name == "door" && package.classes[1].choices.empty(), "door declares no choices");

    const auto& code = package.bundle("station", "example-button").code;

    require(code.find("__tet.") != std::string::npos, "bundles use the firmware runtime");
    require(code.find("tet-native") == std::string::npos, "bundles do not embed the runtime");
    require(code.find("defineDeviceClass(\"door\"") == std::string::npos, "bundles exclude foreign classes");

    bool missing = false;

    try {
        package.bundle("door", "example-button");
    } catch (const std::runtime_error&) {
        missing = true;
    }

    require(missing, "a class without an adapter for the hardware has no bundle");
}

void expedition_shares_hardware_between_classes() {
    const auto package = decode_package(expedition_package::package);

    require(package.classes.size() == 4, "four classes");
    require(package.paused_events == Package::PausedEvents::Keep, "the manifest can keep paused events");
    require(package.bundle("collector", "example-button").class_name == "collector", "collector bundle");
    require(package.bundle("alarm-station", "example-button").class_name == "alarm-station", "alarm bundle");
    require(package.bundle("board", "example-board").hardware == "example-board", "board bundle");
}

void root_requirements_and_legacy_packages() {
    using bricks::tet::RootType;
    using bricks::tet::supports_root;
    const auto offset = 2 + 2 + std::string_view("three-button-door").size() + 4 + 1;
    std::vector<std::uint8_t> bytes(std::begin(button_door_package::package), std::end(button_door_package::package));
    require(bytes[1] == 2 && decode_package(bytes).required_root == RootType::Mini, "new packages default to mini");
    bytes[offset] = 1;
    require(decode_package(bytes).required_root == RootType::Full, "full requirement survives decoding");
    require(!supports_root(RootType::Mini, RootType::Full), "mini cannot host full games");
    require(supports_root(RootType::Full, RootType::Mini) && supports_root(RootType::Full, RootType::Full),
            "full can host both package kinds");
    require(!bricks::tet::root_hard_features(RootType::Mini), "full hardware does not enable mini hard features");
    bytes[offset] = 2;
    require(rejects(bytes), "unknown root requirement rejected");
    bytes.erase(bytes.begin() + offset);
    bytes[1] = 1;
    require(decode_package(bytes).required_root == RootType::Mini, "legacy v1 packages retain mini semantics");
}

void malformed_packages_are_rejected() {
    const std::span<const std::uint8_t> valid(button_door_package::package);

    for (std::size_t size = 0; size < valid.size(); ++size)
        require(rejects(valid.first(size)), "every truncation is rejected");

    std::vector<std::uint8_t> bytes(valid.begin(), valid.end());

    bytes.push_back(0);
    require(rejects(bytes), "trailing bytes are rejected");
    bytes.pop_back();

    bytes[0] = 'T';
    require(rejects(bytes), "wrong magic is rejected");
    bytes[0] = 'G';

    bytes[1] = 99;
    require(rejects(bytes), "unknown version is rejected");
    bytes[1] = 2;

    const auto paused_events = 1 + 1 + 2 + std::string_view("three-button-door").size() + 4;
    bytes[paused_events] = 2;
    require(rejects(bytes), "unknown paused events are rejected");
}

} // namespace

int main() {
    button_door_describes_classes_and_bundles();
    expedition_shares_hardware_between_classes();
    malformed_packages_are_rejected();
    root_requirements_and_legacy_packages();
    std::cout << "Package tests passed\n";
}
