#include "bricks/admin/core.hpp"
#include "bricks/tet/objects.hpp"
#include <algorithm>
#include <cassert>
#include <iterator>
#include <fstream>
#include <iostream>
using namespace bricks::admin;
using Row = bricks::tet::Setup::Row;

/// The rows of `setup` that match devices, or cards.
std::vector<Row> rows(const bricks::tet::Setup& setup, bool devices) {
    std::vector<Row> result;
    std::copy_if(setup.rows.begin(), setup.rows.end(), std::back_inserter(result),
                 [&](const Row& row) { return row.device() == devices; });
    return result;
}

std::uint32_t key(std::string_view name) {
    std::uint32_t hash = 2166136261u;
    for (unsigned char c : "tet.setup:" + std::string(name))
        hash = (hash ^ c) * 16777619u;

    return hash | 0x80000000u;
}

bricks::tet::Setup decode(const Result& r) {
    assert(r.status == 200 && !r.changed && !r.artifact.empty());
    std::vector<std::uint8_t> bytes;
    for (std::size_t i = 0; i < r.artifact.size(); i += 2)
        bytes.push_back(std::stoul(r.artifact.substr(i, 2), nullptr, 16));

    return bricks::tet::decode_setup(bytes);
}

int main(int argc, char** argv) {
    assert(argc == 6);
    std::ifstream v2_file(argv[2]);
    std::string v2;
    v2_file >> v2;
    // Workspaces before BADMIN04 named a class in each row; a TET setup no longer carries one (a device declares its
    // class itself), so reading them drops it.
    auto v2_export = execute(v2, "op=export-setup&revision=1&id=setup-1");
    assert(decode(v2_export).number == 1 && rows(decode(v2_export), true).size() == 1);
    assert(execute(v2, "op=list").body.find("\"assignments\":\"020000000001\"") != std::string::npos);
    auto migrated = execute(v2, "op=create-session&revision=1&name=FromV2&seed=1&setup=setup-1");
    assert(migrated.status == 200 && migrated.snapshot.starts_with("4241444d494e3130"));
    assert(execute(migrated.snapshot, "op=list").body.find("\"associations\":[]") != std::string::npos);
    std::ifstream file(argv[1]);
    std::string legacy;
    file >> legacy;
    assert(execute(legacy, "op=list").status == 200);
    auto old = execute(legacy, "op=export-setup&revision=1&id=setup-1");
    assert(decode(old).number == 1);
    auto setup = execute(legacy, "op=save-setup&revision=1&id=setup-1&name=Forest&game=demo&assignments=020000000002+"
                                 "team=0%0A020000000001+team=1+score=4294967295");
    assert(setup.status == 200 && setup.snapshot.starts_with("4241444d494e3130"));
    auto object = decode(execute(setup.snapshot, "op=export-setup&revision=2&id=setup-1"));
    // Device rows keep their order, a MAC row naming no class: the device plays the one it declares.
    assert(object.number == 1 && object.rows.size() == 2);
    assert(object.rows[1].match == Row::mac_match && object.rows[1].id == 0x020000000001ULL);
    assert(object.rows[1].class_name.empty());
    const auto team = key("team");
    auto& values = object.rows[1].values;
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
    assert(decode(execute(edit.snapshot, "op=export-setup&revision=4&id=setup-1")).number == 1);
    assert(execute(edit.snapshot, "op=export-setup&revision=3&id=setup-1").status == 409);
    for (auto value : {"team=-1", "team=4294967296", "team=1+team=2", "team=1x", "team=", "=1"}) {
        auto r = execute(
            "", std::string("op=save-setup&revision=0&id=&name=A&game=demo&assignments=020000000001+") + value);
        assert(r.status == 400 && !r.changed);
    }

    auto blank = execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=%0A%20");
    assert(blank.changed);
    // A setup without devices, which join by themselves, can be exported, made ready and exported frozen.
    assert(decode(execute(blank.snapshot, "op=export-setup&revision=1&id=setup-1")).rows.empty());
    auto nobody = execute(blank.snapshot, "op=create-session&revision=1&name=Round&seed=1&setup=setup-1");
    assert(nobody.changed);
    assert(decode(execute(nobody.snapshot, "op=export-session-setup&revision=2&id=session-2")).rows.empty());
    // Card rows: optional, kept in order, and exported through TET's setup codec.
    auto cards =
        execute(blank.snapshot, "op=save-setup&revision=1&id=setup-1&name=A&game=demo&assignments=020000000001&"
                                "cards=uid%3D0a0b0c0d0e0f+courier+load%3D3%0A%0Acolour%3D2+marking%3D7+truck%0A"
                                "marking%3D9+truck+load%3D1+team%3D2");
    assert(cards.changed && cards.snapshot.starts_with("4241444d494e3130"));
    auto listed = execute(cards.snapshot, "op=list");
    assert(listed.body.find("\"cards\":\"uid=0a0b0c0d0e0f courier load=3\\u000a\\u000acolour=2") != std::string::npos);
    auto card_rows = rows(decode(execute(cards.snapshot, "op=export-setup&revision=2&id=setup-1")), false);
    assert(card_rows.size() == 3);
    assert(card_rows[0].match == Row::uid_match && card_rows[0].id == 0x0a0b0c0d0e0fULL);
    assert(card_rows[0].class_name == "courier");
    assert(card_rows[0].values.size() == 1 && card_rows[0].values[0].value == 3);
    assert(card_rows[1].match == (Row::colour_match | Row::marking_match) && card_rows[1].colour == 2);
    assert(card_rows[1].marking == 7 && card_rows[1].class_name == "truck" && card_rows[1].values.empty());
    assert(card_rows[2].match == Row::marking_match && card_rows[2].marking == 9 && card_rows[2].values.size() == 2);
    assert(card_rows[2].values[0].key < card_rows[2].values[1].key);
    // A session draft freezes the card rows with the rest of the setup.
    auto drafted = execute(cards.snapshot, "op=create-session&revision=2&name=Cards&seed=1&setup=setup-1");
    auto frozen_cards = execute(drafted.snapshot, "op=export-session-setup&revision=3&id=session-2");
    auto cleared =
        execute(drafted.snapshot, "op=save-setup&revision=3&id=setup-1&name=A&game=demo&assignments=020000000001");
    assert(cleared.changed &&
           rows(decode(execute(cleared.snapshot, "op=export-setup&revision=4&id=setup-1")), false).empty());
    assert(execute(cleared.snapshot, "op=export-session-setup&revision=4&id=session-2").artifact ==
           frozen_cards.artifact);
    for (auto row : {"truck", "colour%3D1", "uid%3D0a0b0c0d0e0f+colour%3D1+truck", "colour%3D256+truck",
                     "marking%3D65536+truck", "uid%3D0a0b0c0d0e+truck", "colour%3D1+colour%3D2+truck", "team%3D1+truck",
                     "colour%3D1+truck+load", "uid%3D0a0b0c0d0e0f+a%0Auid%3D0a0b0c0d0e0f+b"}) {
        auto r = execute("", std::string("op=save-setup&revision=0&id=&name=A&game=demo&assignments=&cards=") + row);
        assert(r.status == 400 && !r.changed);
    }

    // Device rows by persistent name, with a class, and the game's values (docs/storage.md).
    auto named = execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=name%3DB+source+team%3D1%0A"
                             "020000000001&info=duty%3D2");
    assert(named.changed);
    auto named_setup = decode(execute(named.snapshot, "op=export-setup&revision=1&id=setup-1"));
    assert(named_setup.rows.size() == 2 && named_setup.rows[0].match == Row::name_match);
    assert(named_setup.rows[0].name == "B" && named_setup.rows[0].class_name == "source");
    assert((named_setup.info == std::vector{bricks::tet::Setup::Value{key("duty"), 2}}));
    assert(execute(named.snapshot, "op=list").body.find("\"info\":\"duty=2\"") != std::string::npos);
    // A name TET would refuse is refused here: 1 to 12 ASCII letters, digits, '-' or '_'.
    assert(execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=name%3DAbc-12_xyz9").changed);
    for (auto row : {"name%3D", "name%3DB%0Aname%3DB", "name%3Dabcdefghijklm", "name%3Db.c", "name%3D%C3%A9",
                     "name%3Db%2Bc", "020000000001+a+b", "020000000001+team%3D1+a", "000000000000"}) {
        auto r = execute("", std::string("op=save-setup&revision=0&id=&name=A&game=demo&assignments=") + row);
        assert(r.status == 400 && !r.changed);
    }

    assert(execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=&info=duty").status == 400);

    // A manual row offers its class to the organizer, who links devices to it by hand (docs/setups.md).
    auto manual = execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=name%3DB+source%0Amanual+charger%0A"
                              "manual%3D0-3+sink+team%3D1");
    assert(manual.changed);
    auto manual_setup = decode(execute(manual.snapshot, "op=export-setup&revision=1&id=setup-1"));
    assert(manual_setup.rows.size() == 3 && manual_setup.rows[1].match == Row::manual_match);
    assert(manual_setup.rows[1].class_name == "charger" && manual_setup.rows[1].device());
    assert(manual_setup.manual_row("charger") == 1 && !manual_setup.manual_row("source"));
    assert(manual_setup.rows[2].class_name == "sink" && manual_setup.rows[2].values.size() == 1);
    // Device rows by the device's own colour and/or marking, which name a class (docs/devices.md#colour-and-marking).
    auto marked = execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=colour%3D2+marking%3D9+source+"
                              "team%3D1%0Amarking%3D4+sink");
    assert(marked.changed);
    auto marked_setup = decode(execute(marked.snapshot, "op=export-setup&revision=1&id=setup-1"));
    assert(marked_setup.rows.size() == 2 && marked_setup.rows[0].device() && marked_setup.rows[1].device());
    assert(marked_setup.rows[0].match == (Row::device_marker | Row::colour_match | Row::marking_match));
    assert(marked_setup.rows[0].colour == 2 && marked_setup.rows[0].marking == 9 && marked_setup.rows[0].values.size() == 1);
    assert(marked_setup.rows[1].match == (Row::device_marker | Row::marking_match) && marked_setup.rows[1].class_name == "sink");
    for (auto row : {"colour%3D2", "colour%3D2+team%3D1", "colour%3D256+a", "colour%3D1+colour%3D2+a", "marking%3D65536+a",
                     "colour%3D0+a", "colour%3D2+marking%3D0+a"}) {
        auto r = execute("", std::string("op=save-setup&revision=0&id=&name=A&game=demo&assignments=") + row);
        assert(r.status == 400 && !r.changed);
    }
    for (auto row : {"manual", "manual+a+b", "manual+team%3D1", "manual%3D3-1+a", "manual%3D-1+a", "manual%3D1+a",
                     "manual+a%0Amanual+a"}) {
        auto r = execute("", std::string("op=save-setup&revision=0&id=&name=A&game=demo&assignments=") + row);
        assert(r.status == 400 && !r.changed);
    }

    // A list of names for setup.names: `key=Name,Name`.
    auto teams = execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=&info=duty%3D2+teamNames%3DFoxes%2COwls");
    assert(teams.changed);
    auto teams_setup = decode(execute(teams.snapshot, "op=export-setup&revision=1&id=setup-1"));
    assert((teams_setup.info == std::vector{bricks::tet::Setup::Value{key("duty"), 2}}));
    assert((teams_setup.names == std::vector{bricks::tet::Setup::Names{.key = key("teamNames"), .names = {"Foxes", "Owls"}}}));
    assert(execute("", "op=save-setup&revision=0&id=&name=A&game=demo&assignments=&info=teamNames%3DFoxes%2C").status == 400);

    // The previous formats still load: BADMIN04's setups have no card rows, and neither BADMIN04's nor BADMIN05's
    // have game values.
    std::ifstream v4_file(argv[3]);
    std::string v4;
    v4_file >> v4;
    assert(v4.starts_with("4241444d494e3034"));
    auto v4_list = execute(v4, "op=list");
    assert(v4_list.status == 200 && v4_list.body.find("\"cards\":\"\"") != std::string::npos);
    assert(rows(decode(execute(v4, "op=export-session-setup&revision=2&id=session-2")), true).size() == 1);
    assert(execute(v4, "op=create-session&revision=2&name=Again&seed=1&setup=setup-1")
               .snapshot.starts_with("4241444d494e3130"));
    std::ifstream v5_file(argv[4]);
    std::string v5;
    v5_file >> v5;
    assert(v5.starts_with("4241444d494e3035"));
    auto v5_list = execute(v5, "op=list");
    assert(v5_list.status == 200 && v5_list.body.find("\"info\":\"\"") != std::string::npos);
    auto v5_setup = decode(execute(v5, "op=export-session-setup&revision=2&id=session-2"));
    assert(rows(v5_setup, true).size() == 1 && rows(v5_setup, false).size() == 1 && v5_setup.info.empty());
    assert(execute(v5, "op=create-session&revision=2&name=Again&seed=1&setup=setup-1")
               .snapshot.starts_with("4241444d494e3130"));

    // BADMIN06, which admin 0.8.0 wrote, has every row and the game's values, and loads without loss.
    std::ifstream v6_file(argv[5]);
    std::string v6;
    v6_file >> v6;
    assert(v6.starts_with("4241444d494e3036"));
    auto v6_list = execute(v6, "op=list");
    assert(v6_list.status == 200 && v6_list.body.find("\"info\":\"duty=2\"") != std::string::npos);
    auto v6_frozen = execute(v6, "op=export-session-setup&revision=2&id=session-2");
    auto v6_setup = decode(v6_frozen);
    assert(rows(v6_setup, true).size() == 2 && rows(v6_setup, false).size() == 1);
    assert((v6_setup.info == std::vector{bricks::tet::Setup::Value{key("duty"), 2}}));
    auto v6_saved = execute(v6, "op=create-session&revision=2&name=Again&seed=1&setup=setup-1");
    assert(v6_saved.snapshot.starts_with("4241444d494e3130"));
    assert(execute(v6_saved.snapshot, "op=export-session-setup&revision=3&id=session-2").artifact ==
           v6_frozen.artifact);
    std::cout << "Legacy workspaces, TET setup export, values and frozen revisions passed\n";
}
