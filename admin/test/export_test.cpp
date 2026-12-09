#include "bricks/admin/core.hpp"
#include "bricks/tet/objects.hpp"
#include <cassert>
#include <fstream>
#include <iostream>
using namespace bricks::admin;
bricks::tet::Setup decode(const Result& r) {
    assert(r.status == 200 && !r.changed && !r.artifact.empty());
    std::vector<std::uint8_t> bytes;
    for (std::size_t i = 0; i < r.artifact.size(); i += 2)
        bytes.push_back(std::stoul(r.artifact.substr(i, 2), nullptr, 16));

    return bricks::tet::decode_setup(bytes);
}

int main(int argc, char** argv) {
    assert(argc == 4);
    std::ifstream v2_file(argv[2]);
    std::string v2;
    v2_file >> v2;
    // Workspaces before BADMIN04 named a class in each row; a TET setup no longer carries one (a device declares its
    // class itself), so reading them drops it.
    auto v2_export = execute(v2, "op=export-setup&revision=1&id=setup-1");
    assert(decode(v2_export).revision == 7 && decode(v2_export).entries.size() == 1);
    assert(execute(v2, "op=list").body.find("\"assignments\":\"020000000001\"") != std::string::npos);
    auto migrated = execute(v2, "op=create-session&revision=1&name=FromV2&seed=1&setup=setup-1");
    assert(migrated.status == 200 && migrated.snapshot.starts_with("4241444d494e3035"));
    assert(execute(migrated.snapshot, "op=list").body.find("\"associations\":[]") != std::string::npos);
    std::ifstream file(argv[1]);
    std::string legacy;
    file >> legacy;
    assert(execute(legacy, "op=list").status == 200);
    auto old = execute(legacy, "op=export-setup&revision=1&id=setup-1");
    assert(decode(old).revision == 0);
    auto setup = execute(legacy, "op=save-setup&revision=1&id=setup-1&name=Forest&game=demo&assignments=020000000002+"
                                 "team=0%0A020000000001+team=1+score=4294967295");
    assert(setup.status == 200 && setup.snapshot.starts_with("4241444d494e3035"));
    auto object = decode(execute(setup.snapshot, "op=export-setup&revision=2&id=setup-1"));
    assert(object.revision == 1 && object.entries.size() == 2);
    assert(object.entries[0].mac == 0x020000000001ULL);
    std::uint32_t team = 2166136261u;
    for (unsigned char c : std::string("tet.setup:team"))
        team = (team ^ c) * 16777619u;

    team |= 0x80000000u;
    auto& values = object.entries[0].values;
    assert(values.size() == 2);
    assert(std::any_of(values.begin(), values.end(), [&](auto v) { return v.key == team && v.value == 1; }));
    auto session = execute(setup.snapshot, "op=create-session&revision=2&name=Round&seed=7&setup=setup-1");
    assert(session.changed);
    auto frozen = execute(session.snapshot, "op=export-session-setup&revision=3&id=session-2");
    auto edit =
        execute(session.snapshot,
                "op=save-setup&revision=3&id=setup-1&name=Changed&game=demo&assignments=020000000001+team=2");
    assert(edit.changed);
    assert(execute(edit.snapshot, "op=export-session-setup&revision=4&id=session-2").artifact == frozen.artifact);
    assert(decode(execute(edit.snapshot, "op=export-setup&revision=4&id=setup-1")).revision == 2);
    assert(execute(edit.snapshot, "op=export-setup&revision=3&id=setup-1").status == 409);
    for (auto value : {"team=-1", "team=4294967296", "team=1+team=2", "team=1x", "team=", "=1"}) {
        auto r = execute(
            "", std::string("op=save-setup&revision=0&id=&name=A&game=demo&assignments=020000000001+") + value);
        assert(r.status == 400 && !r.changed);
    }

    auto blank = execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=%0A%20");
    assert(blank.changed);
    assert(execute(blank.snapshot, "op=export-setup&revision=1&id=setup-1").status == 400);
    // Card rows: optional, kept in order, and exported through TET's setup codec.
    auto cards =
        execute(blank.snapshot, "op=save-setup&revision=1&id=setup-1&name=A&game=demo&assignments=020000000001&"
                                "cards=uid%3D0a0b0c0d0e0f+courier+load%3D3%0A%0Acolour%3D2+marking%3D7+truck%0A"
                                "marking%3D9+truck+load%3D1+team%3D2");
    assert(cards.changed && cards.snapshot.starts_with("4241444d494e3035"));
    auto listed = execute(cards.snapshot, "op=list");
    assert(listed.body.find("\"cards\":\"uid=0a0b0c0d0e0f courier load=3\\u000a\\u000acolour=2") != std::string::npos);
    auto rows = decode(execute(cards.snapshot, "op=export-setup&revision=2&id=setup-1")).cards;
    using Card = bricks::tet::Setup::Card;
    assert(rows.size() == 3);
    assert(rows[0].match == Card::uid_match && rows[0].uid == 0x0a0b0c0d0e0fULL && rows[0].class_name == "courier");
    assert(rows[0].values.size() == 1 && rows[0].values[0].value == 3);
    assert(rows[1].match == (Card::colour_match | Card::marking_match) && rows[1].colour == 2 && rows[1].marking == 7);
    assert(rows[1].class_name == "truck" && rows[1].values.empty());
    assert(rows[2].match == Card::marking_match && rows[2].marking == 9 && rows[2].values.size() == 2);
    assert(rows[2].values[0].key < rows[2].values[1].key);
    // A session draft freezes the card rows with the rest of the setup.
    auto drafted = execute(cards.snapshot, "op=create-session&revision=2&name=Cards&seed=1&setup=setup-1");
    auto frozen_cards = execute(drafted.snapshot, "op=export-session-setup&revision=3&id=session-2");
    auto cleared =
        execute(drafted.snapshot, "op=save-setup&revision=3&id=setup-1&name=A&game=demo&assignments=020000000001");
    assert(cleared.changed && decode(execute(cleared.snapshot, "op=export-setup&revision=4&id=setup-1")).cards.empty());
    assert(execute(cleared.snapshot, "op=export-session-setup&revision=4&id=session-2").artifact ==
           frozen_cards.artifact);
    for (auto row : {"truck", "colour%3D1", "uid%3D0a0b0c0d0e0f+colour%3D1+truck", "colour%3D256+truck",
                     "marking%3D65536+truck", "uid%3D0a0b0c0d0e+truck", "colour%3D1+colour%3D2+truck", "team%3D1+truck",
                     "colour%3D1+truck+load", "uid%3D0a0b0c0d0e0f+a%0Auid%3D0a0b0c0d0e0f+b"}) {
        auto r = execute("", std::string("op=save-setup&revision=0&id=&name=A&game=demo&assignments=&cards=") + row);
        assert(r.status == 400 && !r.changed);
    }

    // The previous format, BADMIN04, still loads; its setups have no card rows.
    std::ifstream v4_file(argv[3]);
    std::string v4;
    v4_file >> v4;
    assert(v4.starts_with("4241444d494e3034"));
    auto v4_list = execute(v4, "op=list");
    assert(v4_list.status == 200 && v4_list.body.find("\"cards\":\"\"") != std::string::npos);
    assert(decode(execute(v4, "op=export-session-setup&revision=2&id=session-2")).entries.size() == 1);
    assert(execute(v4, "op=create-session&revision=2&name=Again&seed=1&setup=setup-1")
               .snapshot.starts_with("4241444d494e3035"));
    std::cout << "Legacy workspaces, TET setup export, values and frozen revisions passed\n";
}
