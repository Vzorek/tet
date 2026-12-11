#include "../devices/rg_box/card_presence.hpp"
#include "../devices/rg_box/card_workflow.hpp"
#include "../devices/rg_box/wav.hpp"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <array>
#include <cstdlib>
#include <source_location>
#include <iostream>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

} // namespace

using namespace bricks::tet::rg_box;

int main(int argc, char** argv) {
    require(argc == 2);
    for (const auto* name : {"accept", "beep", "drop", "error", "points"}) {
        std::ifstream input(std::filesystem::path(argv[1]) / (std::string(name) + ".wav"), std::ios::binary);
        std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
        const auto pcm = wav_pcm(bytes);
        require(!pcm.empty() && pcm.size() <= bytes.size() - 44);
        bytes[24] = 0;
        bool invalid = false;
        try { wav_pcm(bytes); } catch (const std::runtime_error&) { invalid = true; }
        require(invalid);
    }
    CardPresence presence;
    CardPresence::Uid a{4, 1, 2, 3, 4, 5, 6}, b{4, 6, 5, 4, 3, 2, 1};
    require(presence.observe(a) && presence.present());
    require(!presence.observe(a));
    require(!presence.observe(std::nullopt) && presence.present());
    require(!presence.observe(a)); // A transient missed read does not repeat a held card.
    require(presence.observe(b));  // Replacing a card works without an empty sample.
    for (int i = 0; i < 3; ++i)
        require(!presence.observe(std::nullopt));
    require(!presence.present());
    require(presence.observe(b));
    presence.again(); // A session starts: the card that lies there is visited once more, once the screen visits cards.
    require(!presence.observe(b, false) && presence.present());
    require(presence.observe(b) && presence.present() && !presence.observe(b));

    std::array<std::uint8_t, 8> version{0, 4, 4, 2, 1, 0, 0x0f, 3};
    require(ntag_pages(version.data(), version.size()) == 45);
    version[6] = 0x11;
    require(ntag_pages(version.data(), 8) == 135);
    version[6] = 0x13;
    require(ntag_pages(version.data(), 8) == 231);
    version[1] = 0xff;
    require(ntag_pages(version.data(), 8) == 0);
    require(ntag_pages(version.data(), 0) == 0);

    const CardPlan plan{{{"first", "hop", "crash"}, 1}, {{"unload"}, 1}, {{"load"}, 6}};
    std::vector<std::string> seen;
    unsigned loads = 0;
    const auto result = visit_card(plan, [&](const std::string& input) {
        seen.push_back(input);
        if (input == "hop") return CardResult::Applied;
        if (input == "load" && ++loads <= 2) return CardResult::Applied;
        return CardResult::Skipped;
    });
    require(result.applied && !result.stopped);
    require((seen == std::vector<std::string>{"first", "hop", "unload", "load", "load", "load"}));
    seen.clear();
    const auto uncertain = visit_card(plan, [&](const std::string& input) {
        seen.push_back(input);
        return CardResult::Stop;
    });
    require(uncertain.stopped && !uncertain.applied && seen.size() == 1);
    unsigned calls = 0;
    visit_card(CardPlan{{{"load"}, 6}}, [&](const std::string&) { ++calls; return CardResult::Applied; });
    require(calls == 6);
    std::cout << "rg_box hardware policy tests passed\n";
}
