#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/loaded_games.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/library.hpp"
#include "support/payloads.hpp"
#include "support/runtime_packages.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <string_view>
#include <random>
#include <source_location>
#include <string>

namespace bayou = bricks::tet::bayou;
using Game = bayou::SessionGame;

/// An event payload of `code` with `values` at their widths.
Game::Payload payload(std::uint8_t code, std::initializer_list<bricks::tet::test::Value> values = {}) {
    return bricks::tet::test::event_payload<Game::Payload>(code, values);
}
using Replica = bayou::SessionReplica;
using Journal = bayou::DeviceJournal;
constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {11, 22}, .authority = 0};

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": JS Bayou check failed\n";
        std::abort();
    }
}

/// A package in a library, loaded class by class from ranges as a device would.
struct Stored {
    const bricks::tet::Library& library;
    std::uint64_t id;
    bricks::tet::PackageIndex index;

    std::unique_ptr<Game> load(const std::string& class_name, const char* device_type = "generic",
                               std::size_t arena = Game::arena_bytes) const {
        const auto class_index = *index.find_class(class_name);
        const auto adapter = device_type ? index.adapter_range(class_index, device_type) : std::nullopt;
        return bayou::load_class<Game>(index, library.package_code(id), class_index, adapter, arena);
    }
};

Replica::OperationType submit(Replica& replica, unsigned code, unsigned time) {
    bayou::OperationId id;
    require(replica.submit({code}, time, {}, &id) == bayou::Result::Applied);
    return *replica.operation(id);
}

void combat(const Stored& package) {
    const auto package_id = package.id;
    const auto root_owned = package.load("game"), player_owned = package.load("game");
    auto &root_game = *root_owned, &player_game = *player_owned;
    esp_partition_t flash(8 * 4096);
    {
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica root(epoch, 0, root_game.application(), root_game.targets());
        Replica player(epoch, 1, player_game.application(), player_game.targets(), {}, Journal::persist, &journal);
        require(root.initialize(root_game.initial(), root_game.initial_targets()));
        require(player_game.recover(journal, player, package_id, 1));
        const auto environment = submit(root, 1, 1);
        submit(player, 3, 2);
        require(player_game.render(player.view(), false, {}) == "100:0:0");
        require(player_game.render(player.view(), true, {}) == "paused 100:0:0");
        bayou::SessionLink root_link(epoch, 0, 1, {.minimum_ms = 1, .heartbeat_ms = 20, .jitter_ms = 0});
        bayou::SessionLink player_link(epoch, 1, 1, {.minimum_ms = 1, .heartbeat_ms = 20, .jitter_ms = 0});
        require(root_link.observe(22) && player_link.observe(11));
        std::array<std::uint8_t, bayou::link_datagram_bytes> packet{};
        auto exchange = [&](unsigned now) {
            if (const auto sent = root_link.poll(root, now, packet)) {
                require(sent->bytes <= bayou::link_datagram_bytes);
                const auto bytes = std::span(packet).first(sent->bytes);
                require(player_link.receive(player, 11, now, bytes));
                require(player_link.receive(player, 11, now, bytes));
            }

            if (const auto sent = player_link.poll(player, now, packet)) {
                require(sent->bytes <= bayou::link_datagram_bytes);
                require(root_link.receive(root, 22, now, std::span(packet).first(sent->bytes)));
            }
        };
        for (unsigned now = 3; now < 100; ++now)
            exchange(now);

        require(player.view() == root.view());
        require(root_game.render(root.view(), false, {}) == "0:0:1");
        require(player.receive(environment, 100) == bayou::Result::Duplicate);
        require(root.seal(101, 101) == bayou::Result::Applied);
        require(player.seal(101, 101) == bayou::Result::Applied);
        for (unsigned now = 102; now < 200; ++now)
            exchange(now);

        require(root.commit(200) == bayou::Result::Applied);
        require(root.commit(200) == bayou::Result::Applied);
        for (unsigned now = 201; now < 300; ++now)
            exchange(now);

        require(player.committed_view() == root.committed_view() && player.progress().committed == 2);
        require(journal.checkpoint(player) == bayou::WriteResult::Accepted);
    }

    // Fresh JS machine and unchanged native executable recover event history.
    const auto restored_owned = package.load("game");
    auto& restored_game = *restored_owned;
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica restored(epoch, 1, restored_game.application(), restored_game.targets(), {}, Journal::persist, &journal);
    require(restored_game.recover(journal, restored, package_id, 1));
    require(restored_game.render(restored.view(), true, {}) == "paused 0:0:1");
    require(restored.progress().committed == 2);
    // The same roster/epoch must not replay history with a different game bundle.
    const auto wrong_owned = package.load("game");
    auto& wrong_game = *wrong_owned;
    auto second_log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(second_log.has_value());
    Journal wrong_journal(*second_log, epoch.epoch);
    Replica wrong(epoch, 1, wrong_game.application(), wrong_game.targets());
    require(!wrong_game.recover(wrong_journal, wrong, package_id + 1, 1));
}

void economy(const Stored& package) {
    const auto first_owned = package.load("game"), second_owned = package.load("game");
    auto &first_game = *first_owned, &second_game = *second_owned;
    Replica first(epoch, 0, first_game.application(), first_game.targets());
    Replica second(epoch, 1, second_game.application(), second_game.targets());
    require(first.initialize(first_game.initial(), first_game.initial_targets()));
    require(second.initialize(second_game.initial(), second_game.initial_targets()));
    const auto a = submit(first, 1, 1);
    const auto b = submit(second, 1, 1);
    require(first.receive(b, 2) == bayou::Result::Applied);
    require(second.receive(a, 2) == bayou::Result::Applied);
    require(first.view() == second.view());
    require(first_game.value(first.view(), 0) == 1 && first_game.value(first.view(), 1) == 1 &&
            first_game.value(first.view(), 2) == 0);
    const auto visit = submit(first, 3, 3);
    require(first.stable_value(1) == 1);
    const auto unlock = submit(first, 2, 4);
    require(first.stable_value(0) == 1);
    require(second.receive(unlock, 5) == bayou::Result::Applied);
    require(second.receive(visit, 5) == bayou::Result::Applied);
    require(second.stable_value(0) == 1 && second.stable_value(1) == 1);
}

// The scoped example's stable setup keys: fnv1a32("tet.setup:" + name) | 0x80000000.
constexpr std::uint32_t team_key = 0xdd0e9ae0, season_key = 0xf568ac3c;

void scoped_setup(const Stored& package) {
    esp_partition_t flash(8 * 4096);
    const std::array row{bayou::SetupEntry{.key = team_key, .value = 1}, bayou::SetupEntry{.key = season_key, .value = 77}};
    const std::array external{bayou::SetupEntry{.key = 131075, .value = 3}};
    Game::State original;
    {
        const auto owned = package.load("player");
        auto& game = *owned;
        const bayou::SetupContext setup{.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 42, .row = row};
        original = game.initial(setup, external);
        require(game.value(original, 1) >= 1 && game.value(original, 1) <= 10 && game.value(original, 2) == 1 &&
                game.value(original, 3) == 100);
        require(game.initial_targets(setup, external)[0] == 3);
        // The example's generic device adapter, bundled from TypeScript with its helper module.
        require(game.render(original, false, {}) == "blue [##########] 0" &&
                game.render(original, true, {}) == "paused blue [##########] 0");
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 1, game.application(), game.targets(), {}, Journal::persist, &journal);
        require(game.recover(journal, replica, 100, 1, setup, external));
        submit(replica, 1, 1);
        submit(replica, 2, 2);
        require(game.value(replica.view(), 4) == game.value(original, 1) && replica.stable_value(0) == 4);
    }

    const std::array different_row{bayou::SetupEntry{.key = team_key, .value = 0}, bayou::SetupEntry{.key = season_key, .value = 77}};
    const auto owned = package.load("player");
    auto& game = *owned;
    const bayou::SetupContext changed{.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 999, .row = different_row};
    require(game.value(game.initial(changed, external), 2) == 0);
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica replica(epoch, 1, game.application(), game.targets(), {}, Journal::persist, &journal);
    require(game.recover(journal, replica, 100, 1));
    require(game.value(replica.view(), 1) == game.value(original, 1) && game.value(replica.view(), 2) == 1 &&
            game.value(replica.view(), 4) == game.value(original, 1));
    require(replica.stable_value(0) == 4);
}

void root_with_loaded_classes(const Stored& package) {
    using Catalog = bayou::LoadedGames<Game>;
    const bayou::LoadedGameLimits limits{.class_arena_bytes = Game::arena_bytes,
                                         .total_arena_bytes = 2 * Game::arena_bytes};
    const bayou::Epoch<2> other_epoch{.epoch = epoch.epoch, .members = {11, 33}, .authority = 0};
    const std::array first_row{bayou::SetupEntry{.key = team_key, .value = 0}, bayou::SetupEntry{.key = season_key, .value = 77}};
    const std::array second_row{bayou::SetupEntry{.key = team_key, .value = 1}, bayou::SetupEntry{.key = season_key, .value = 77}};
    const std::array external{bayou::SetupEntry{.key = 131075, .value = 3}};
    const bayou::SetupContext first_setup{.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 42, .row = first_row};
    const bayou::SetupContext second_setup{.mac = {6, 5, 4, 3, 2, 1}, .session_seed = 42, .row = second_row};
    esp_partition_t first_flash(8 * 4096), second_flash(8 * 4096);
    Game::State first_final{}, second_final{};
    {
        Catalog loaded(package.index, package.library.package_code(package.id), limits);
        require(loaded.size() == 2 && loaded.arena_bytes() == limits.total_arena_bytes);
        auto& player = loaded.at(1);
        // Loaded runtimes run logic only: the root never runs a device adapter while replaying, though the package
        // has one for the player on the `generic` device type.
        require(package.index.adapter_range(*package.index.find_class("player"), "generic").has_value());
        require(!player.has_renderer() && !player.input("award", player.initial(first_setup, external), {}));
        const auto first_initial = player.initial(first_setup, external);
        const auto second_initial = player.initial(second_setup, external);
        require(player.value(first_initial, 2) == 0 && player.value(second_initial, 2) == 1);
        const std::array root_row{bayou::SetupEntry{.key = season_key, .value = 77}};
        require(loaded.at(2).value(loaded.at(2).initial({.mac = {}, .session_seed = 0, .row = root_row}), 0) == 77);
        require(player.initial(first_setup, external) == first_initial);

        auto first_log = bricks::chronicler::Chronicler::create(&first_flash, 1, false);
        auto second_log = bricks::chronicler::Chronicler::create(&second_flash, 1, false);
        Journal first_journal(first_log, epoch.epoch), second_journal(second_log, epoch.epoch);
        const bayou::CommitPolicy immediate{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};
        const auto first_app = player.application();
        const auto second_app = player.application();
        require(first_app.check.game == second_app.check.game);
        Replica first(epoch, 0, first_app, player.targets(), immediate, Journal::persist, &first_journal);
        Replica second(other_epoch, 0, second_app, player.targets(), immediate, Journal::persist, &second_journal);
        require(player.recover(first_journal, first, 123, 1, first_setup, external));
        require(player.recover(second_journal, second, 123, 1, second_setup, external));
        submit(first, 1, 1);
        submit(second, 1, 1);
        submit(first, 1, 2);
        submit(second, 2, 2);
        require(player.value(first.view(), 4) == 2 * player.value(first_initial, 1));
        require(player.value(second.view(), 4) == player.value(second_initial, 1));
        require(player.value(first.view(), 2) == 0 && player.value(second.view(), 2) == 1);
        require(first.stable_value(0) == 3 && second.stable_value(0) == 4);
        require(first.commit(3) == bayou::Result::Applied);
        require(second.commit(3) == bayou::Result::Applied);
        require(second.commit(3) == bayou::Result::Applied);
        require(first.commit(3) == bayou::Result::Applied);
        first_final = first.view();
        second_final = second.view();
        require(first_journal.checkpoint(first) == bayou::WriteResult::Accepted);
        require(second_journal.checkpoint(second) == bayou::WriteResult::Accepted);

        // A bad third owner's setup must not poison either loaded class or history.
        const std::array invalid_row{bayou::SetupEntry{.key = team_key, .value = 2}, bayou::SetupEntry{.key = season_key, .value = 77}};
        bool failed = false;
        try {
            player.initial({.mac = {}, .session_seed = 0, .row = invalid_row}, external);
        } catch (const std::exception&) {
            failed = true;
        }

        require(failed && first.view() == first_final && second.view() == second_final);
        require(player.initial(second_setup, external) == second_initial);
        require(loaded.size() == 2 && loaded.arena_bytes() == limits.total_arena_bytes);
    }

    // Reload code once, then recover owners in reverse order without their setup rows.
    Catalog restored(package.index, package.library.package_code(package.id), limits);
    auto& player = restored.at(1);
    auto first_log = bricks::chronicler::Chronicler::load(&first_flash, 1, false);
    auto second_log = bricks::chronicler::Chronicler::load(&second_flash, 1, false);
    require(first_log.has_value() && second_log.has_value());
    Journal first_journal(*first_log, epoch.epoch), second_journal(*second_log, epoch.epoch);
    Replica first(epoch, 0, player.application(), player.targets(), {}, Journal::persist, &first_journal);
    Replica second(other_epoch, 0, player.application(), player.targets(), {}, Journal::persist, &second_journal);
    require(player.recover(second_journal, second, 123, 1));
    require(player.recover(first_journal, first, 123, 1));
    require(first.committed_view() == first_final && second.committed_view() == second_final);
    require(first.stable_value(0) == 3 && second.stable_value(0) == 4);
    submit(second, 1, 4);
    submit(first, 1, 4);
    require(player.value(second.view(), 4) == player.value(second_final, 4) + player.value(second_final, 1));
    require(player.value(first.view(), 4) == player.value(first_final, 4) + player.value(first_final, 1));

    bool rejected = false;
    try {
        Catalog too_small(package.index, package.library.package_code(package.id),
                          {.class_arena_bytes = Game::arena_bytes, .total_arena_bytes = Game::arena_bytes});
    } catch (const std::exception&) {
        rejected = true;
    }

    require(rejected);
    rejected = false;
    try {
        restored.at(0);
    } catch (const std::exception&) {
        rejected = true;
    }

    require(rejected);
}

void failures_and_captures() {
    const std::string source = R"(
        (function(n) {
            n.configure(false, 1);
            n.field([0, 0, 100, 0, 100, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 0, 4294967295, 0, 0, 0, 2, 0, 0, 1, 4, 1]);
            n.field([2, 0, 10, 0, 7, 0, 3, 0, 1, 1, 1, 5]);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.event(2, false, 0, 255, 0, 255, 0);
            n.event(3, false, 0, 255, 0, 255, 0);
            n.event(4, false, 0, 255, 0, 255, 0);
            n.captureDefinition(4, 1, 0, 4294967295, 1, 0);
            n.captureDefinition(4, 2, 1, 9, 2, 1);
            n.event(5, false, 0, 255, 0, 255, 0);
            n.event(6, false, 0, 255, 0, 255, 0);
            n.event(7, false, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 0) return true;
                if (phase === 2) { n.add(1, 1); return true; }
                switch (event) {
                case 1: n.add(0, 10); n.subtract(0, 10); break;
                case 2: n.add(0, 4294967295); n.set(0, 0); break;
                case 3: n.set(0, 0); throw Error("execution failed");
                case 4: n.set(1, n.capture(1, 0)); n.set(0, n.capture(2, 1)); break;
                case 5: n.set(2, 4); break;
                case 6: n.set(0, 0); while (true) {}
                case 7:
                    n.set(0, 5);
                    var o = n.load(0, 0);
                    if (o.local.gold !== 5 || n.read(0) !== 100) throw Error("a callback reads the staged state");
                    ++o.local.gold;
                    n.store(o, 0, 0);
                    break;
                }

                return true;
            }, "m\tlocal\tgold\t0\nc\tlocal\t-");
        })(__mjaculusModules["tet-bayou"]);
    )";
    const std::string adapter = R"(
        (function(n) {
            n.renderer(function() { n.set(0, 0); return "illegal"; });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(source, adapter);
    auto app = game.application();
    const bayou::ExecutionContext context{
        .id = {.origin = 1, .sequence = 8}, .epoch = 42, .origin_identity = 11, .owner_identity = 22};
    auto state = game.initial();
    require(app.check(state, {1}, context)); // Bounds apply to the transaction's final state.
    app.apply(state, {1}, context);
    require(state == game.initial());
    require(!app.check(state, payload(2), context)); // u32 overflow is not repaired by a later set.
    app.apply(state, {2}, context);
    require(state == game.initial());
    for (const auto code : {3u, 5u, 6u}) {
        bool failed = false;
        try {
            app.apply(state, {code}, context);
        } catch (const std::exception&) {
            failed = true;
        }

        require(failed && state == game.initial());
    }

    // Logic that throws or runs past its time limit is the hard error Error::Logic (docs/screens.md).
    for (const auto code : {3u, 6u}) {
        std::optional<bricks::tet::Error> error;
        try {
            app.apply(state, {code}, context);
        } catch (const bricks::tet::HardError& failure) {
            error = failure.code();
        }

        require(error == bricks::tet::Error::Logic && state == game.initial());
    }

    // A callback reads the state as its event's writes left it; operands read it as before the event.
    auto staged = game.initial();
    app.apply(staged, {7}, context);
    require(game.value(staged, 0) == 6);

    require(!app.resolve_stable(payload(4, {{0, 1}, {2, 1}})));    // Captured observation outside its range.
    require(!app.resolve_stable(payload(4, {{1, 1}, {2, 1}, {1, 1}}))); // Noncanonical padding.
    require(!app.resolve_stable(payload(99)));
    app.apply(state, payload(4, {{1, 1}, {2, 1}}), context);
    const auto captured = state;
    auto replay = game.initial();
    app.apply(replay, payload(4, {{1, 1}, {2, 1}}), context);
    require(replay == captured && game.value(replay, 0) == 2);
    require(game.value(replay, 1) ==
            bayou::detail::bounded_capture(bayou::detail::capture_word(context, 4, 1, 0), 0, 0xffffffffu));
    auto other_context = context;
    other_context.owner_identity = 33;
    auto other_owner = game.initial();
    app.apply(other_owner, payload(4, {{1, 1}, {9, 1}}), other_context);
    require(game.value(other_owner, 0) == 9);
    require(game.value(other_owner, 1) ==
            bayou::detail::bounded_capture(bayou::detail::capture_word(other_context, 4, 1, 0), 0, 0xffffffffu));
    replay = game.initial();
    app.apply(replay, payload(4, {{1, 1}, {2, 1}}), context);
    require(replay == captured); // Switching owners must not retain payload or random context.
    bool failed = false;
    try {
        game.render(state, false, {});
    } catch (const std::exception&) {
        failed = true;
    }

    require(failed && state == captured);
    require(app.check(game.initial(), {1}, context)); // Exception cleanup restores invocation access.

    Replica replica(epoch, 0, game.application(), game.targets());
    require(replica.initialize(game.initial(), game.initial_targets()));
    failed = false;
    try {
        replica.submit({3}, 1);
    } catch (const std::exception&) {
        failed = true;
    }

    require(failed && replica.retained_operations() == 0 && replica.view() == game.initial());
    submit(replica, 1, 2);
    submit(replica, 2, 3);
    require(game.value(replica.view(), 0) == 100 && game.value(replica.view(), 1) == 1);
}

// Pause status is presentation context: the renderer sees it, but neither it nor
// the attempted mutation can reach native state, replay or admission.
void paused_rendering() {
    const std::string source = R"(
        (function(n) {
            n.configure(false, 1);
            n.field([0, 0, 100, 0, 30, 0, 1, 0, 0, 1, 1, 0]);
            n.event(1, true, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 0) return n.read(0) >= 10;
                n.subtract(0, 10);
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const std::string adapter = R"(
        (function(n) {
            n.renderer(function(paused) {
                var blocked = false;
                try { n.set(0, 99); } catch (e) { blocked = true; }
                return (typeof paused) + " " + (paused ? "paused " : "running ") + n.read(0) +
                       (blocked ? " blocked" : "");
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game rendered_game(source, adapter), quiet_game(source, std::nullopt);
    Replica rendered(epoch, 0, rendered_game.application(), rendered_game.targets());
    Replica quiet(epoch, 1, quiet_game.application(), quiet_game.targets());
    require(rendered.initialize(rendered_game.initial(), rendered_game.initial_targets()));
    require(quiet.initialize(quiet_game.initial(), quiet_game.initial_targets()));
    require(rendered_game.render(rendered.view(), true, {}) == "boolean paused 30 blocked");
    require(rendered_game.render(rendered.view(), false, {}) == "boolean running 30 blocked");
    for (unsigned time = 1; time <= 6; ++time) {
        const bool paused = time % 2 == 0;
        const auto before = rendered.view();
        const auto shown = rendered_game.render(before, paused, {});
        require(rendered.view() == before);
        require(shown == std::string("boolean ") + (paused ? "paused " : "running ") +
                             std::to_string(rendered_game.value(before, 0)) + " blocked");
        const auto admitted = rendered.submit({1}, time);
        require(admitted == quiet.submit({1}, time));
        require(rendered.view() == quiet.view());
    }

    // Three subtractions apply; later guards reject the same way with or without rendering.
    require(rendered_game.value(rendered.view(), 0) == 0 && rendered.retained_operations() == 3 &&
            quiet.retained_operations() == 3);
    Replica replayed(epoch, 1, quiet_game.application(), quiet_game.targets());
    require(replayed.initialize(quiet_game.initial(), quiet_game.initial_targets()));
    for (std::uint32_t sequence = 1; sequence <= 3; ++sequence)
        require(replayed.receive(*rendered.operation({.origin = 0, .sequence = sequence}), 20) ==
                bayou::Result::Applied);

    require(replayed.view() == rendered.view());
}

bool load_fails(const std::string& logic, const std::optional<std::string>& adapter, const std::string& expected) {
    try {
        Game game(logic, adapter);
    } catch (const std::exception& error) {
        return std::string(error.what()).find(expected) != std::string::npos;
    }

    return false;
}

// Logic registers first and is sealed; the device adapter may register only `adapter` and `renderer`; nothing
// registers later. A device adapter that tampers with the binding module cannot change what replay does.
void registration_phases() {
    const std::string module = "})(__mjaculusModules[\"tet-bayou\"]);";
    const std::string logic_body = R"(
        (function(api) {
            var n = api;
            api.configure(false, 1);
            api.field([0, 0, 100, 0, 5, 0, 1, 0, 0, 1, 1, 0]);
            api.event(1, false, 0, 255, 0, 255, 0);
            api.install(function(event, phase) {
                if (phase === 0) return true;
                n.add(0, 1);
                return true;
            });
    )";
    const auto logic = logic_body + module;
    const auto adapter = [&](const std::string& body) { return "(function(n) {" + body + module; };

    require(load_fails(logic_body + "api.renderer(function() { return ''; });" + module, std::nullopt,
                       "game logic cannot register `adapter`, `renderer` or `poller`"));
    require(load_fails(logic_body + "api.adapter(function() { return []; });" + module, std::nullopt,
                       "game logic cannot register `adapter`, `renderer` or `poller`"));

    for (const auto* call :
         {"n.configure(false, 2);", "n.field([1, 0, 1, 0, 0, 0, 2, 0, 0, 1, 1, 0]);", "n.event(2, false, 0, 255, 0, 255, 0);",
          "n.captureDefinition(1, 1, 0, 1, 1, 0);", "n.target([0, 0, 1, 0, 0, 0, 3, 0, 0, 1, 0, 0], 0);", "n.recordTime(1);",
          "n.install(function() { n.set(0, 99); return true; });"})
        require(load_fails(logic, adapter(call), "not a function"));

    require(load_fails(logic, adapter("throw new Error('device adapter broke');"), "device adapter broke"));

    // Registration from a callback, after loading, is sealed.
    Game late(logic, adapter("n.renderer(function() { n.renderer(function() { return 'x'; }); return 'y'; });"));
    bool sealed = false;

    try {
        late.render(late.initial(), false, {});
    } catch (const std::exception& error) {
        sealed = std::string(error.what()).find("game registration is sealed") != std::string::npos;
    }

    require(sealed);

    // A device adapter that changes the exports it has changes none that the logic uses.
    Game tampered(logic, adapter("n.add = function() {}; n.set = function() {}; n.read = function() { return 7; };"
                                 "n.adapter(function(e) { return e === 'go' ? [1] : []; });")),
        plain(logic, std::nullopt);
    Replica tampered_replica(epoch, 0, tampered.application(), tampered.targets());
    Replica plain_replica(epoch, 1, plain.application(), plain.targets());
    require(tampered_replica.initialize(tampered.initial(), tampered.initial_targets()));
    require(plain_replica.initialize(plain.initial(), plain.initial_targets()));
    const auto payload = tampered.input("go", tampered_replica.view(), {});
    require(payload && (*payload)[0] == 1 && !plain.input("go", plain_replica.view(), {}));
    require(tampered_replica.submit(*payload, 1) == bayou::Result::Applied);
    require(plain_replica.submit(*payload, 1) == bayou::Result::Applied);
    require(tampered_replica.view() == plain_replica.view() && tampered.value(tampered_replica.view(), 0) == 6);
}

bool throws(const std::function<void()>& call, const std::string& expected) {
    try {
        call();
    } catch (const std::exception& error) {
        return std::string(error.what()).find(expected) != std::string::npos;
    }

    return false;
}

// A timed event's time word follows its recorded inputs and is written natively, never by the event translation
// function (the `adapter` export). Rules read only that recorded time; the device's game time exists only for event
// translation functions and renderers.
void recorded_time_boundaries() {
    const std::string module = "})(__mjaculusModules[\"tet-bayou\"]);";
    const std::string header = R"(
        (function(n) {
            n.configure(false, 1);
            n.field([0, 0, 4294967295, 0, 0, 0, 1, 0, 0, 1, 4, 0]);
    )";
    const auto logic = header + R"(
            n.event(1, true, 0, 255, 0, 255, 0);
            n.captureDefinition(1, 1, 0, 9, 1, 1);
            n.recordTime(1);
            n.event(2, false, 0, 255, 0, 255, 0);
            n.event(3, false, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (event === 1 && phase !== 0) n.set(0, n.eventTime() + n.capture(1, 0));
                if (event === 2) n.set(0, n.gameTime());
                if (event === 3) n.set(0, n.eventTime());
                return true;
            });
    )" + module;
    const std::string adapter = R"(
        (function(n) {
            n.adapter(function(event, now) {
                if (event === "forge") return [1, 2, 77];
                return [1, now];
            });
            n.renderer(function(paused, now) { return n.gameTime() + "/" + now; });
    )" + module;
    Game game(logic, adapter);
    const auto state = game.initial();
    require(game.input("go", state, {.now = 4, .game = 500}) == payload(1, {{4, 1}, {500}}));
    require(game.render(state, false, {.now = 3, .game = 600}) == "600/3");
    require(throws([&] { game.input("forge", state, {.now = 4, .game = 500}); },
                   "invalid event payload from the event translation function"));

    // Every local submission is stamped with this device's game time; other payloads are left alone.
    require(game.record_time(payload(1, {{4, 1}, {77}}), 9) == payload(1, {{4, 1}, {9}}));
    require(game.record_time(payload(2), 9) == payload(2) &&
            game.record_time(payload(1, {{4, 1}, {0}, {1}}), 9) == payload(1, {{4, 1}, {0}, {1}}));

    auto app = game.application();
    const bayou::ExecutionContext context{.id = {.origin = 1, .sequence = 1}, .epoch = 42};
    auto applied = state;
    app.apply(applied, payload(1, {{4, 1}, {500}}), context);
    require(game.value(applied, 0) == 504);
    require(!app.check(state, payload(1, {{4, 1}, {500}, {1}}), context) &&
            !app.resolve_stable(payload(1, {{4, 1}, {500}, {1}})));
    require(throws([&] { app.check(state, payload(2), context); }, "game time outside a device adapter"));
    require(throws([&] { app.check(state, payload(3), context); }, "event does not record its time"));

    const auto registration = [&](const std::string& body) { return header + body + module; };
    require(load_fails(registration("n.event(1, false, 0, 255, 0, 255, 0); n.recordTime(1);"
                                    "n.captureDefinition(1, 1, 0, 9, 1, 1);"),
                       std::nullopt, "captures must be defined before the recorded time"));
    require(load_fails(registration("n.event(1, false, 0, 255, 0, 255, 0); n.captureDefinition(1, 1, 0, 9, 91, 1);"
                                    "n.recordTime(1);"),
                       std::nullopt, "invalid recorded time descriptor"));
    require(load_fails(registration("n.event(1, false, 0, 255, 0, 255, 0); n.recordTime(1); n.recordTime(1);"),
                       std::nullopt, "invalid recorded time descriptor"));
    require(load_fails(registration("n.target([0, 0, 1, 0, 0, 0, 2, 0, 0, 1, 0, 0], 0);"
                                    "n.event(1, false, 1, 0, 1, 255, 0); n.recordTime(1);"),
                       std::nullopt, "invalid recorded time descriptor"));
    require(load_fails(registration("n.event(1, false, 0, 255, 0, 255, 0); n.recordTime(2);"), std::nullopt,
                       "recorded time ordering"));
}

/**
 * The timers example: guards compare the game time each event recorded. Replay, reordering behind a concurrent event
 * and journal recovery all reproduce the recorded word, so the results stay.
 */
void timers(const Stored& package) {
    constexpr std::uint32_t open = 1, score = 2;
    const auto player_owned = package.load("player");
    const auto root_owned = package.load("player", nullptr);
    auto &player_game = *player_owned, &root_game = *root_owned;

    // The event translation function (the `adapter` export) receives the device's clock and reads its game time; its
    // own variables last between calls.
    const auto state = player_game.initial();
    require(player_game.render(state, false, {.now = 5, .game = 0}) == "t=0 now=5 presses=0 since=5 opened=0 score=0");
    const auto early = player_game.input("open", state, {.now = 1000, .game = 9999});
    const auto scored = player_game.input("score", state, {.now = 1500, .game = 60000});
    require(early == payload(open, {{9999}}) && scored == payload(score, {{3, 1}, {60000}}));
    require(player_game.render(state, true, {.now = 1600, .game = 61000}) ==
            "paused t=61000 now=1600 presses=2 since=100 opened=0 score=0");

    esp_partition_t flash(8 * 4096);
    std::array<Replica::OperationType, 3> recorded{};
    Game::State final{};

    {
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica player(epoch, 1, player_game.application(), player_game.targets(), {}, Journal::persist, &journal);
        Replica root(epoch, 0, root_game.application(), root_game.targets());
        require(player_game.recover(journal, player, package.id, 1));
        require(root.initialize(root_game.initial(), root_game.initial_targets()));

        // Each timer holds from its recorded game time on, and not a millisecond earlier.
        bayou::OperationId id;
        require(player.submit(*early, 10) == bayou::Result::Invalid);
        require(player.submit(player_game.record_time({open}, 10000), 11, {}, &id) == bayou::Result::Applied);
        recorded[0] = *player.operation(id);
        require(player.submit(player_game.record_time(payload(score, {{3, 1}}), 59999), 12) == bayou::Result::Invalid);
        require(player.submit(*scored, 13, {}, &id) == bayou::Result::Applied);
        recorded[1] = *player.operation(id);
        require(player_game.value(player.view(), 0) == 1 && player_game.value(player.view(), 1) == 3);

        // A concurrent root event sorts before both; replaying behind it reads the same recorded times.
        require(root.submit(root_game.record_time({open}, 20000), 5, {}, &id) == bayou::Result::Applied);
        recorded[2] = *root.operation(id);
        require(root.receive(recorded[0], 20) == bayou::Result::Applied);
        require(root.receive(recorded[1], 20) == bayou::Result::Applied);
        require(player.receive(recorded[2], 20) == bayou::Result::Applied);
        require(root.view() == player.view() && player_game.value(player.view(), 1) == 3);
        require(player.operation(recorded[1].id)->payload == recorded[1].payload && bayou::load_value(recorded[1].payload, {.offset = 3, .width = 4}) == 60000);
        final = player.view();
    }

    // Recovery replays the journal with the recorded times, so the same timers fire.
    const auto restored_owned = package.load("player");
    auto& restored_game = *restored_owned;
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica restored(epoch, 1, restored_game.application(), restored_game.targets(), {}, Journal::persist, &journal);
    require(restored_game.recover(journal, restored, package.id, 1));
    require(restored.view() == final);

    for (const auto& operation : recorded)
        require(restored.operation(operation.id)->payload == operation.payload);
}

/**
 * A scheduled event's due time lives in a scalar field: the device finds what is due from its view and the game time,
 * the event records a normal game time, and the guard checks it like any. Registration refuses descriptors that the
 * runtime could not submit: an untimed event, recorded inputs, or a field that is not a full-range state word.
 */
void schedule_boundaries() {
    const std::string module = "})(__mjaculusModules[\"tet-bayou\"]);";
    const std::string header = R"(
        (function(n) {
            n.configure(false, 1);
            n.field([0, 0, 4294967295, 0, 0, 0, 1, 0, 0, 1, 4, 0]);
            n.field([1, 0, 4294967295, 0, 0, 0, 2, 0, 0, 1, 4, 4]);
            n.field([2, 0, 9, 0, 0, 0, 3, 0, 0, 1, 1, 8]);
    )";
    const auto registration = [&](const std::string& body) {
        return header + body + "n.install(function() { return true; });" + module;
    };
    Game game(registration("n.event(1, true, 0, 255, 0, 255, 0); n.recordTime(1); n.schedule(1, 0);"
                           "n.event(2, true, 0, 255, 0, 255, 0); n.recordTime(2); n.schedule(2, 1);"),
              std::nullopt);
    Game::State state{};
    require(!game.due(state, UINT32_MAX));

    // The earliest pending time not after the game time is due; 0 means nothing is pending.
    game.assign(state, 0, 5000);
    game.assign(state, 1, 4000);
    require(!game.due(state, 3999));
    require(game.due(state, 4000)->code == 2 && game.due(state, 9000)->code == 2);
    game.assign(state, 1, 0);
    require(!game.due(state, 4999) && game.due(state, 5000)->code == 1);

    require(load_fails(registration("n.event(1, true, 0, 255, 0, 255, 0); n.schedule(1, 0);"), std::nullopt,
                       "invalid schedule descriptor"));
    require(load_fails(registration("n.event(1, true, 0, 255, 0, 255, 0); n.captureDefinition(1, 1, 0, 9, 1, 1);"
                                    "n.recordTime(1); n.schedule(1, 0);"),
                       std::nullopt, "invalid schedule descriptor"));
    require(load_fails(registration("n.event(1, true, 0, 255, 0, 255, 0); n.recordTime(1); n.schedule(1, 2);"),
                       std::nullopt, "invalid schedule descriptor"));
    require(load_fails(registration("n.event(1, true, 0, 255, 0, 255, 0); n.recordTime(1); n.schedule(1, 3);"),
                       std::nullopt, "invalid schedule descriptor"));
    require(load_fails(registration("n.event(1, true, 0, 255, 0, 255, 0); n.recordTime(1); n.schedule(2, 0);"),
                       std::nullopt, "schedule ordering"));
}

/**
 * The schedule example on replicas. A press schedules the ring 30 s of game time after the press's recorded time; it
 * is due then and not a millisecond earlier, consumes its due time, and a later press moves it. A started tick
 * schedules itself three times, then its guard fails and nothing more is admitted. Another replica and journal
 * recovery reproduce the same state, due times included.
 */
void scheduling(const Stored& package) {
    constexpr std::uint32_t press = 1, ring = 2, start = 3, tick = 5;
    constexpr std::size_t presses = 1, rings = 2, ticks = 3, ring_due = 4, tick_due = 5;
    const auto owned = package.load("player");
    const auto root_owned = package.load("player", nullptr);
    auto &game = *owned, &root_game = *root_owned;
    require(!game.records_creation());

    esp_partition_t flash(8 * 4096);
    std::vector<Replica::OperationType> made;
    Game::State final{};

    {
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica player(epoch, 1, game.application(), game.targets(), {}, Journal::persist, &journal);
        require(game.recover(journal, player, package.id, 1));
        bayou::TimePoint now = 0;
        const auto submit = [&](std::uint32_t code, std::uint32_t game_time) {
            bayou::OperationId id;
            ++now;
            const auto result = player.submit(game.record({code}, game_time, now), now, {}, &id);
            if (result == bayou::Result::Applied)
                made.push_back(*player.operation(id));

            return result;
        };

        require(submit(press, 1000) == bayou::Result::Applied && game.value(player.view(), ring_due) == 31'000);
        require(!game.due(player.view(), 30'999) && game.due(player.view(), 31'000)->code == ring);

        // Submitted early, the scheduled event fails its own guard.
        require(submit(ring, 30'999) == bayou::Result::Invalid);
        require(submit(ring, 31'000) == bayou::Result::Applied);
        require(game.value(player.view(), rings) == 1 && game.value(player.view(), ring_due) == 0 &&
                !game.due(player.view(), UINT32_MAX));
        require(made.back().payload == payload(ring, {{31'000}}));

        // Pressing again before the ring moves it.
        require(submit(press, 40'000) == bayou::Result::Applied && submit(press, 50'000) == bayou::Result::Applied);
        require(game.value(player.view(), ring_due) == 80'000 && game.value(player.view(), presses) == 3);
        require(game.due(player.view(), 80'000)->code == ring &&
                submit(ring, 80'000) == bayou::Result::Applied);

        // A periodic flow, bounded by its own guard.
        require(submit(start, 100'000) == bayou::Result::Applied && game.value(player.view(), tick_due) == 110'000);
        for (const std::uint32_t at : {110'000u, 120'000u, 130'000u}) {
            require(game.due(player.view(), at)->code == tick && !game.due(player.view(), at - 1));
            require(submit(tick, at) == bayou::Result::Applied);
        }

        require(game.value(player.view(), ticks) == 3 && game.value(player.view(), tick_due) == 140'000);
        require(game.due(player.view(), 140'000)->code == tick);
        require(submit(tick, 140'000) == bayou::Result::Invalid && game.value(player.view(), ticks) == 3);

        // Another replica replays the same recorded words into the same state.
        Replica root(epoch, 0, root_game.application(), root_game.targets());
        require(root.initialize(root_game.initial(), root_game.initial_targets()));
        for (const auto& operation : made)
            require(root.receive(operation, 200) == bayou::Result::Applied);

        require(root.view() == player.view());
        final = player.view();
    }

    const auto restored_owned = package.load("player");
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica restored(epoch, 1, restored_owned->application(), restored_owned->targets(), {}, Journal::persist,
                     &journal);
    require(restored_owned->recover(journal, restored, package.id, 1));
    require(restored.view() == final && restored_owned->due(restored.view(), 140'000)->code == tick);

    for (const auto& operation : made)
        require(restored.operation(operation.id)->payload == operation.payload);
}

/**
 * The pausable build of the same game: every event also records its creation time on the session clock, after the
 * game time; the device adapter supplies neither. The authority asks for a decision per operation; a skipped one keeps
 * its position and identity, leaves the committed state untouched, travels as a commit flag of no extra size, and
 * survives journal recovery. An undecided operation waits, and so does everything after it.
 */
void discarding(const Stored& package) {
    constexpr std::uint32_t press = 1;
    constexpr std::size_t presses = 1;
    const auto owned = package.load("player");
    const auto root_owned = package.load("player", nullptr);
    auto &game = *owned, &root_game = *root_owned;
    require(game.records_creation() && root_game.records_creation());
    require(game.input("press", game.initial(), {.now = 1, .game = 2}) == payload(press, {{2}}));
    require(game.record(payload(press), 700, 9000) == payload(press, {{700}, {9000}}));
    require(game.created(payload(press, {{700}, {9000}})) == 9000u);

    // The session was paused from 1000 to 1999 of the session clock; nothing is known from 3000 on.
    struct Decision {
        static std::optional<bool> paused(void*, const Replica::OperationType& operation, bayou::TimePoint) {
            const auto created = bayou::load_value(operation.payload, {.offset = 6, .width = 4});
            if (created >= 3000)
                return std::nullopt;

            return created >= 1000 && created < 2000;
        }
    };

    esp_partition_t flash(8 * 4096);
    std::vector<bayou::Commit> commits;
    {
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica player(epoch, 1, game.application(), game.targets(), {}, Journal::persist, &journal);
        require(game.recover(journal, player, package.id, 1));
        Replica root(epoch, 0, root_game.application(), root_game.targets(),
                     {.select = bayou::CommitPolicy::immediate});
        require(root.initialize(root_game.initial(), root_game.initial_targets()));
        root.bind_discard(Decision::paused, nullptr);

        for (const bayou::TimePoint created : {500u, 1500u, 2500u, 3500u}) {
            bayou::OperationId id;
            require(player.submit(game.record({press}, created, created), created, {}, &id) == bayou::Result::Applied);
            require(root.receive(*player.operation(id), created) == bayou::Result::Applied);
        }

        require(game.value(player.view(), presses) == 4 && game.value(root.view(), presses) == 4);

        for (bayou::Commit commit; root.commit(4000, &commit) == bayou::Result::Applied;)
            commits.push_back(commit);

        require(commits.size() == 3 && !commits[0].discarded && commits[1].discarded && !commits[2].discarded);
        require(game.value(root.committed_view(), presses) == 2 && game.value(root.view(), presses) == 3);
        require(root.commit(4000) == bayou::Result::Waiting);

        // The flag costs no byte and survives the wire.
        bayou::PacketCodec<2, bayou::device_limits::payload_bytes> codec(epoch.epoch);
        std::array<std::uint8_t, 64> kept{}, skipped{};
        const auto kept_bytes = codec.encode(commits[0], kept);
        const auto skipped_bytes = codec.encode(commits[1], skipped);
        require(kept_bytes && skipped_bytes && *kept_bytes == *skipped_bytes);
        const auto decoded = codec.decode(std::span(skipped).first(*skipped_bytes));
        require(decoded && std::get<bayou::Commit>(*decoded) == commits[1]);

        for (const auto& commit : commits)
            require(player.receive(commit, 4000) == bayou::Result::Applied);

        require(player.committed_view() == root.committed_view() && player.view() == root.view());
        require(player.discarded(commits[1].id) && !player.discarded(commits[0].id));

        // A commit whose flag disagrees with the history is a conflict.
        auto flipped = commits[0];
        flipped.discarded = true;
        require(player.receive(flipped, 4000) == bayou::Result::Invalid);
    }

    const auto restored_owned = package.load("player");
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica restored(epoch, 1, restored_owned->application(), restored_owned->targets(), {}, Journal::persist,
                     &journal);
    require(restored_owned->recover(journal, restored, package.id, 1));
    require(game.value(restored.committed_view(), presses) == 2 && game.value(restored.view(), presses) == 3);
    require(restored.discarded(commits[1].id) && restored.committed(1) == commits[1]);
}

/**
 * What a device of a full-root session pays for its own history (pausable schedule game) while its root commits
 * nothing: each press executes once however many presses wait, and a press refused by a full journal executes nothing
 * and writes nothing. Before, every admission replayed the whole window.
 */
void budgeted_admission(const Stored& package) {
    constexpr std::uint32_t press = 1;
    const auto owned = package.load("player");
    auto& game = *owned;
    const bayou::OwnerSessionConfig config{
        .epoch = {.epoch = 42, .members = {1, 2}, .authority = 0},
        .local = 1,
        .class_id = static_cast<std::uint32_t>(*package.index.find_class("player") + 1),
        .package_id = package.id,
        .setup = {.mac = {0, 0, 0, 0, 0, 2}, .session_seed = 42},
        .can_forget = [](void*, const Replica::OperationType&) { return true; }};

    esp_partition_t flash(16 * 4096);
    auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
    bayou::DeviceSession session(game, log, config);
    const auto& history = session.replica();
    bayou::TimePoint now = 1000;
    std::uint32_t made = 0;

    for (; made < 40; ++made) {
        const auto executions = history.executions();
        const auto calls = game.logic_calls();
        now += 10;
        require(session.submit({press}, now, now) == bayou::Result::Applied);

        // At most five calls into the logic: the admission guard (guard and action on a copy), then the one execution
        // (the same two to check, and the action again to apply).
        require(history.executions() - executions == 1 && game.logic_calls() - calls <= 5);
    }

    require(history.retained_operations() == 40 && history.progress().committed == 0);

    // Uncommitted, nothing can be freed: once the journal is full, a press is refused before anything executes.
    for (now += 10; session.submit({press}, now, now) == bayou::Result::Applied; now += 10)
        ++made;

    const auto executions = history.executions();
    const auto calls = game.logic_calls();
    now += 10;
    require(session.submit({press}, now, now) == bayou::Result::Full);
    require(history.executions() == executions && game.logic_calls() == calls);

    std::cout << "budgeted admission: " << made << " presses until the journal is full\n";
}

/**
 * Large events replay as they applied: one recorded input of 22 u32 values, 90 payload bytes, sets 22 fields. The
 * device's history crosses the link trimmed, the root replays and commits it, and a fresh JS machine recovers it from
 * the journal, all to the same state. An event whose last values are zero is trimmed on the wire and replays as it
 * applied too.
 */
void full_payloads_replay() {
    std::string source = R"(
        (function(n) {
            n.configure(false, 1);
    )";
    for (int field = 0; field < 22; ++field)
        source += "n.field([" + std::to_string(field) + ", 0, 4294967295, 0, 0, 0, " + std::to_string(field + 1) +
                  ", 0, 0, 1, 4, " + std::to_string(4 * field) + "]);\n";

    source += R"(
            n.event(1, false, 0, 255, 0, 255, 0);
            n.captureDefinition(1, 1, 0, 4294967295, 22, 1);
            n.install(function(event, phase) {
                if (phase === 0) return true;
                var i = 0;
                while (i < 22) { n.set(i, n.capture(1, i)); i = i + 1; }
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    const auto payload = [](std::uint32_t k, std::size_t values) {
        Game::Payload out{1};
        for (std::size_t i = 1; i <= values; ++i)
            bayou::store_value(out, {.offset = static_cast<std::uint16_t>(4 * i - 2), .width = 4},
                               (1u << 28) + k * 97 + static_cast<std::uint32_t>(i));

        return out;
    };

    constexpr std::uint64_t package_id = 7;
    Game root_game(source, std::nullopt), player_game(source, std::nullopt);
    esp_partition_t flash(8 * 4096);
    Game::State applied{};
    {
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica root(epoch, 0, root_game.application(), root_game.targets());
        Replica player(epoch, 1, player_game.application(), player_game.targets(), {}, Journal::persist, &journal);
        require(root.initialize(root_game.initial(), root_game.initial_targets()));
        require(player_game.recover(journal, player, package_id, 1));

        // Ten whole events and one with only its first five values, its other inputs zero.
        for (std::uint32_t k = 1; k <= 10; ++k)
            require(player.submit(payload(k, 22), k) == bayou::Result::Applied);

        require(player_game.value(player.view(), 21) == (1u << 28) + 10 * 97 + 22);
        require(player.submit(payload(11, 5), 11) == bayou::Result::Applied);
        applied = player.view();
        require(player_game.value(applied, 4) == (1u << 28) + 11 * 97 + 5 && player_game.value(applied, 5) == 0);

        bayou::SessionLink root_link(epoch, 0, 1, {.minimum_ms = 1, .heartbeat_ms = 20, .jitter_ms = 0});
        bayou::SessionLink player_link(epoch, 1, 1, {.minimum_ms = 1, .heartbeat_ms = 20, .jitter_ms = 0});
        require(root_link.observe(22) && player_link.observe(11));
        std::array<std::uint8_t, bayou::link_datagram_bytes> packet{};
        const auto exchange = [&](unsigned now) {
            if (const auto sent = root_link.poll(root, now, packet))
                require(player_link.receive(player, 11, now, std::span(packet).first(sent->bytes)));

            if (const auto sent = player_link.poll(player, now, packet))
                require(root_link.receive(root, 22, now, std::span(packet).first(sent->bytes)));
        };

        for (unsigned now = 12; now < 200; ++now)
            exchange(now);

        require(root.view() == applied);
        require(root.seal(201, 201) == bayou::Result::Applied && player.seal(201, 201) == bayou::Result::Applied);
        for (unsigned now = 202; now < 300; ++now)
            exchange(now);

        while (root.commit(300) == bayou::Result::Applied) {
        }

        for (unsigned now = 301; now < 600; ++now)
            exchange(now);

        require(root.committed_view() == applied && player.committed_view() == applied);
        require(player.progress().committed == 11);
    }

    Game restored_game(source, std::nullopt);
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica restored(epoch, 1, restored_game.application(), restored_game.targets(), {}, Journal::persist, &journal);
    require(restored_game.recover(journal, restored, package_id, 1));
    require(restored.view() == applied && restored.committed_view() == applied);
    require(restored.retained_operations() == 11);
    std::cout << "23-word events: 11 replayed equal on the root and after recovery\n";
}

/**
 * Byte state through a checkpoint (docs/storage.md): a u8, a u16, a
 * u32 and a device id field, set from one event's recorded words, committed, compacted into a checkpoint and recovered
 * by a fresh JS machine as the same bytes.
 */
void widths_checkpoint() {
    const std::string source = R"(
        (function(n) {
            n.configure(false, 1);
            n.field([0, 0, 255, 0, 0, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 0, 65535, 0, 0, 0, 2, 0, 0, 1, 2, 1]);
            n.field([2, 0, 4294967295, 0, 0, 0, 3, 0, 0, 1, 4, 3]);
            n.field([3, 0, 4294967295, 0, 0, 0, 4, 0, 0, 1, 6, 7]);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.captureDefinition(1, 1, 0, 4294967295, 4, 1);
            n.install(function(event, phase) {
                if (phase === 0) return true;
                var i = 0;
                while (i < 4) { n.set(i, n.capture(1, i)); i = i + 1; }
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    constexpr std::uint64_t package_id = 9;
    esp_partition_t flash(8 * 4096);
    Game::State committed{};
    {
        Game game(source, std::nullopt);
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        const bayou::CommitPolicy immediate{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};
        Replica replica(epoch, 0, game.application(), game.targets(), immediate, Journal::persist, &journal);
        require(game.recover(journal, replica, package_id, 1));
        require(replica.submit(payload(1, {{200}, {60'000}, {100'000}, {0x89ab'cdef}}), 1) == bayou::Result::Applied);
        require(replica.commit(2) == bayou::Result::Applied);
        committed = replica.committed_view();
        require(game.value(committed, 0) == 200 && game.value(committed, 1) == 60'000 &&
                game.value(committed, 2) == 100'000 && game.value(committed, 3) == 0x89ab'cdef);
        const std::array<std::uint8_t, 14> bytes{200, 0x60, 0xea, 0xa0, 0x86, 0x01, 0, 0xef, 0xcd, 0xab, 0x89, 0, 0, 0};
        require(std::equal(bytes.begin(), bytes.end(), committed.begin()));
        // The compact checkpoint stores the committed state's bytes as they are.
        const auto forget = +[](void*, const Replica::OperationType&) { return true; };
        require(journal.compact(replica, 2, forget) == bayou::WriteResult::Accepted &&
                replica.retained_operations() == 0);
    }

    Game restored_game(source, std::nullopt);
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica restored(epoch, 0, restored_game.application(), restored_game.targets(), {}, Journal::persist, &journal);
    require(restored_game.recover(journal, restored, package_id, 1));
    require(restored.committed_view() == committed && restored.view() == committed && restored.compacted_count() == 1 &&
            restored.retained_operations() == 0);
}

/**
 * Atomic events (docs/storage.md): every operand of an event reads the state before
 * it, writes apply in order. Both global writes compute from the local field's value before the event, and the merge
 * action reads the state it runs on.
 */
void atomic_events() {
    const std::string source = R"(
        (function(n) {
            n.configure(false, 1);
            n.field([0, 0, 100, 0, 3, 0, 1, 0, 0, 1, 1, 0]);
            n.field([1, 0, 100, 0, 0, 0, 2, 0, 0, 3, 1, 1]);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.install(function(event, phase) {
                if (phase === 1) { n.add(0, 5); n.add(1, n.read(0)); n.add(1, n.read(0)); }
                if (phase === 2) n.add(1, n.read(0));
                return true;
            });
        })(__mjaculusModules["tet-bayou"]);
    )";
    Game game(source, std::nullopt);
    auto app = game.application();
    const bayou::ExecutionContext context{.id = {.origin = 1, .sequence = 1}, .epoch = 42};

    // The local field becomes 8; both global writes read its 3, and compose.
    auto device = game.initial();
    require(app.check(device, {1}, context));
    app.apply(device, {1}, context);
    require(game.value(device, 0) == 8 && game.value(device, 1) == 6);

    // The merge action alone reads the local field's 3 of the state it runs on.
    auto merged = game.initial();
    app.reconcile(merged, {1}, context);
    require(game.value(merged, 0) == 3 && game.value(merged, 1) == 3);
}

/// The widths example (ts/games/widths): one class with every width and device id guards, session on the runtime's JS
/// (docs/storage.md).
namespace widths {

// Events and fields in name order, as the build numbers them.
enum Event : std::uint8_t { claim = 1, grow, release, store, visit };
enum Field : std::size_t { host, large, medium, owner, small };

struct Player {
    std::unique_ptr<bayou::SessionGame> game;
    bayou::SessionGame::State state;
    std::uint32_t sequence = 0;

    /// Event `code` with `inputs` from the device whose id is `self`; whether it took it.
    bool event(std::uint8_t code, std::initializer_list<bricks::tet::test::Value> inputs,
               bricks::tet::DeviceId self = 0x02'00'00'00'12'34) {
        const auto payload = bricks::tet::test::event_payload<bayou::SessionGame::Payload>(code, inputs);
        const bayou::ExecutionContext context{
            .id = {.origin = 1, .sequence = ++sequence}, .origin_identity = self, .owner_identity = self};
        auto application = game->application();
        const auto took = application.check(state, payload, context);
        if (took)
            application.apply(state, payload, context);

        return took;
    }

    std::uint64_t value(std::size_t field) const {
        return game->value(state, field);
    }
};

/**
 * A full root's payloads at their widths (docs/storage.md): the code and mark bytes, then each value
 * at its width, in RAM as on the radio; a packet carries them up to the last byte that is not zero. Submitted,
 * committed, checkpointed and recovered through the journal they stay the same.
 */
void payloads(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    using Payload = bayou::SessionGame::Payload;
    using Codec = bayou::PacketCodec<bayou::device_limits::members, bayou::device_limits::payload_bytes>;
    using bricks::tet::test::event_payload;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {11, 22}, .authority = 0};
    const auto game = load();
    const Codec codec(epoch.epoch);
    const auto stored = event_payload<Payload>(store, {{100'000}, {60'000, 2}, {200, 1}});
    const auto visited = event_payload<Payload>(visit, {{0x01'02'03'04'05'06, 6}});
    std::array<std::uint8_t, 256> packet{};

    for (const auto& payload : {stored, visited}) {
        const Codec::Record record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9, .payload = payload};
        const auto size = codec.encode(record, packet);
        require(size.has_value());
        const auto back = codec.decode(std::span(packet).first(*size));
        require(back && std::get<Codec::Record>(*back) == record);
    }

    const auto empty = *codec.encode(Codec::Record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9}, packet);
    const Codec::Record stored_record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9, .payload = stored};
    require(*codec.encode(stored_record, packet) ==
            empty + 2 + 4 + 2 + 1); // The code and mark bytes, a u32, a u16 and a u8.

    // Through a journal: submitted, committed, checkpointed, then recovered by a fresh game from the same records.
    using Journal = bayou::DeviceJournal;
    esp_partition_t flash(8 * 4096);
    const bayou::CommitPolicy policy{.select = bayou::CommitPolicy::watermark_then_timeout, .timeout = 10};
    bayou::SessionGame::State view{}, committed{};
    {
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        bayou::SessionReplica root(epoch, 0, game->application(), game->targets(), policy, Journal::persist, &journal);
        require(game->recover(journal, root, 7, game->class_id()));
        require(root.submit(stored, 1) == bayou::Result::Applied);
        require(root.submit(Payload{claim}, 2) == bayou::Result::Applied);
        require(root.submit(visited, 3) == bayou::Result::Applied);
        require(root.commit(100) == bayou::Result::Applied);
        require(journal.checkpoint(root) == bayou::WriteResult::Accepted);
        const auto more = event_payload<Payload>(store, {{90'000}, {500, 2}, {150, 1}});
        require(root.submit(more, 101) == bayou::Result::Applied);
        view = root.view();
        committed = root.committed_view();
    }

    const auto fresh = load();
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    bayou::SessionReplica root(epoch, 0, fresh->application(), fresh->targets(), policy, Journal::persist, &journal);
    require(fresh->recover(journal, root, 7, fresh->class_id()));
    require(root.view() == view && root.committed_view() == committed && root.progress().committed == 1);
    require(fresh->value(root.view(), host) == 0x01'02'03'04'05'06 &&
            fresh->value(root.view(), small) == 150);

    std::cout << "payloads at their widths: store " << *codec.encode(
                     Codec::Record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9, .payload = stored}, packet)
              << " B a packet\n";
}

void run(const char* directory) {
    const auto bytes = bricks::tet::test::read_package(directory, "widths");
    const auto index = bricks::tet::decode_package_index(bytes);
    const auto code = [&](bricks::tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    const auto class_index = *index.find_class("player");
    auto runtime =
        bayou::load_class<bayou::SessionGame>(index, code, class_index, std::nullopt, bayou::SessionGame::arena_bytes);
    require(runtime != nullptr);

    // In name order: the id host at 0, the u32 large at 6, the u16 medium at 10, the id owner at 12, the u8 small
    // at 18; nothing after them.
    Player player{.game = std::move(runtime)};
    player.state = player.game->initial();
    require(player.value(small) == 5 && player.value(medium) == 300 && player.value(large) == 70'000);
    require(player.state[18] == 5 && player.state[10] == 0x2c && player.state[11] == 0x01);
    require(std::all_of(player.state.begin() + 19, player.state.end(), [](std::uint8_t byte) { return byte == 0; }));

    // Inputs in name order (large, medium, small). Values at each width's edges; one past its declared range fails
    // the event.
    require(player.event(store, {{100'000}, {60'000, 2}, {200, 1}}));
    require(player.state[18] == 200 && player.state[10] == 0x60 && player.state[11] == 0xea);
    require(!player.event(store, {{1}, {1, 2}, {201, 1}}));
    require(!player.event(store, {{1}, {60'001, 2}, {1, 1}}));
    require(!player.event(store, {{100'001}, {1, 2}, {1, 1}}));

    // Clamps stop at the declared bounds; an add past the u16 field's maximum fails the whole event.
    require(!player.event(grow, {}));
    require(player.event(store, {{90'000}, {500, 2}, {150, 1}}));
    require(player.event(grow, {}));
    require(player.value(small) == 200 && player.value(medium) == 1'500 && player.value(large) == 10'000);

    // Device id guards: absent, is self, isNot an input; set from self and from an input. Ids are 6 bytes, the
    // device's MAC as an input.
    require(!player.event(release, {}));
    require(player.event(claim, {}));
    require(!player.event(claim, {}));
    require(player.value(owner) == 0x02'00'00'00'12'34);
    require(player.state[12] == 0x34 && player.state[17] == 0x02);
    require(!player.event(visit, {{0x01'02'03'04'05'06, 6}}, 0x99));
    require(player.event(visit, {{0x01'02'03'04'05'06, 6}}));
    require(!player.event(visit, {{0x01'02'03'04'05'06, 6}}));
    require(player.value(host) == 0x01'02'03'04'05'06);
    require(player.event(release, {}));
    require(player.value(owner) == 0 && player.value(large) == 10'001);
    std::cout << "widths hold on " << player.sequence << " events\n";

    payloads([&] {
        return bayou::load_class<bayou::SessionGame>(index, code, class_index, std::nullopt,
                                                     bayou::SessionGame::arena_bytes);
    });
}

} // namespace widths

/// The callbacks example (ts/games/callbacks): JS callbacks as actions and guards, with library code, on the runtime's
/// mQuickJS (docs/screens.md).
namespace callbacks {

// Events and fields in name order, as the build numbers them.
enum Event : std::uint8_t { bonus = 1, broken, buy };
enum Field : std::size_t { gold, items, spent };

/**
 * Devices on one history: each submits events as it plays and hears the other's late, so each replays the callbacks
 * over another order than it first ran; after every exchange they agree, and a restart replays the same. An event
 * whose callback throws as the journal replays is Error::Logic, not a journal that cannot be read.
 */
void devices(const std::function<std::unique_ptr<bayou::SessionGame>(bool throws)>& load) {
    using Payload = bayou::SessionGame::Payload;
    using Journal = bayou::DeviceJournal;
    using bricks::tet::test::event_payload;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {11, 22}, .authority = 0};
    std::size_t rewritten = 0;

    for (std::uint32_t seed = 1; seed <= 10; ++seed) {
        const auto first_game = load(true), second_game = load(true);
        bayou::SessionReplica first(epoch, 0, first_game->application(), first_game->targets());
        bayou::SessionReplica second(epoch, 1, second_game->application(), second_game->targets());
        require(first.initialize(first_game->initial(), first_game->initial_targets()));
        require(second.initialize(second_game->initial(), second_game->initial_targets()));
        std::vector<bayou::SessionReplica::OperationType> sent[2];
        std::mt19937 random(seed);

        const auto exchange = [&](std::uint32_t now) {
            for (const auto& operation : sent[0])
                require(second.receive(operation, now) == bayou::Result::Applied);
            for (const auto& operation : sent[1])
                require(first.receive(operation, now) == bayou::Result::Applied);

            sent[0].clear();
            sent[1].clear();
            require(first.view() == second.view());
        };

        for (std::uint32_t now = 1; now <= 40; ++now) {
            const auto who = random() % 2;
            auto& replica = who ? second : first;
            const auto payload = random() % 2 ? Payload{bonus}
                                              : event_payload<Payload>(buy, {{1 + random() % 5, 1}, {random() % 4, 1}});
            bayou::OperationId id;

            if (replica.submit(payload, now, {}, &id) == bayou::Result::Applied)
                sent[who].push_back(*replica.operation(id));

            if (now % 8 == 0) {
                const auto before = first.view();
                const auto local = sent[1].empty();
                exchange(now);
                rewritten += !local && first.view() != before;
            }
        }
    }

    require(rewritten > 10);

    esp_partition_t flash(8 * 4096);
    {
        const auto game = load(false);
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        bayou::SessionReplica player(epoch, 1, game->application(), game->targets(), {}, Journal::persist, &journal);
        require(game->recover(journal, player, 7, game->class_id()));
        require(player.submit(event_payload<Payload>(buy, {{2, 1}, {1, 1}}), 1) == bayou::Result::Applied);
        require(player.submit(Payload{broken}, 2) == bayou::Result::Applied);
    }

    for (const bool throws : {false, true}) {
        const auto game = load(throws);
        auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
        require(log.has_value());
        Journal journal(*log, epoch.epoch);
        bayou::SessionReplica player(epoch, 1, game->application(), game->targets(), {}, Journal::persist, &journal);
        std::optional<bricks::tet::Error> error;

        try {
            require(game->recover(journal, player, 7, game->class_id()) && game->value(player.view(), gold) == 82);
        } catch (const bricks::tet::HardError& failure) {
            error = failure.code();
        }

        require(error == (throws ? std::optional(bricks::tet::Error::Logic) : std::nullopt));
    }
}

void run(const char* directory) {
    const auto bytes = bricks::tet::test::read_package(directory, "callbacks");
    const auto index = bricks::tet::decode_package_index(bytes);
    const auto code = [&](bricks::tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    const auto class_index = *index.find_class("player");
    widths::Player player{.game = bayou::load_class<bayou::SessionGame>(index, code, class_index, std::nullopt,
                                                                       bayou::SessionGame::arena_bytes)};
    require(player.game != nullptr);
    player.state = player.game->initial();
    const auto holds = [&](std::uint64_t g, std::uint64_t i, std::uint64_t s) {
        return player.value(gold) == g && player.value(items) == i && player.value(spent) == s;
    };
    require(holds(100, 0, 0));

    // buy: the callback guard and action share library code; one item costs its price and a tenth of it, rounded up.
    // Inputs in name order (count, item).
    require(!player.event(bonus, {}));
    require(player.event(buy, {{2, 1}, {1, 1}}) && holds(82, 2, 18));
    require(player.event(buy, {{5, 1}, {2, 1}}) && holds(7, 7, 93));
    require(player.event(buy, {{1, 1}, {0, 1}}) && holds(1, 8, 99));
    require(!player.event(buy, {{1, 1}, {2, 1}}) && holds(1, 8, 99));

    // A callback that reads its own writes, with a loop; then a write past a field's bounds clamps.
    require(player.event(bonus, {}) && holds(101, 7, 99));
    require(player.event(buy, {{5, 1}, {0, 1}}) && holds(71, 10, 129));

    // A callback that throws is the hard error Logic, and the state is unchanged.
    std::optional<bricks::tet::Error> error;
    try {
        player.event(broken, {});
    } catch (const bricks::tet::HardError& failure) {
        error = failure.code();
    }

    require(error == bricks::tet::Error::Logic && holds(71, 10, 129));

    devices([&](bool throws) {
        // The class as it is, or with an event that does not throw.
        const auto mended = [&](bricks::tet::PackageIndex::Range range) {
            auto text = code(range);
            const std::string_view guard = "local.gold >= 0)";
            const auto at = text.find(guard);
            require(at != std::string::npos && text.find(guard, at + 1) == std::string::npos);
            return text.replace(at, guard.size(), "local.gold < 0)");
        };
        const auto load = [&](const auto& read) {
            return bayou::load_class<bayou::SessionGame>(index, read, class_index, std::nullopt,
                                                         bayou::SessionGame::arena_bytes);
        };
        return throws ? load(code) : load(mended);
    });
    std::cout << "callbacks hold on " << player.sequence << " events\n";
}

} // namespace callbacks

int main(int argc, char** argv) {
    require(argc == 2);
    failures_and_captures();
    paused_rendering();
    registration_phases();
    recorded_time_boundaries();
    schedule_boundaries();
    full_payloads_replay();
    widths_checkpoint();
    atomic_events();
    widths::run(argv[1]);
    callbacks::run(argv[1]);
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    std::array<std::uint64_t, 6> ids{};
    {
        bricks::tet::Library cache(&cache_a, &cache_b);
        ids = {cache.put(bricks::tet::test::read_package(argv[1], "combat")),
               cache.put(bricks::tet::test::read_package(argv[1], "economy")),
               cache.put(bricks::tet::test::read_package(argv[1], "scoped")),
               cache.put(bricks::tet::test::read_package(argv[1], "timers")),
               cache.put(bricks::tet::test::read_package(argv[1], "schedule")),
               cache.put(bricks::tet::test::read_package(argv[1], "schedule-pausable"))};
        cache.pin({ids.begin(), ids.end()});
    }

    bricks::tet::Library cache(&cache_a, &cache_b);
    const auto stored = [&](std::uint64_t id) {
        return Stored{.library = cache, .id = id, .index = bricks::tet::decode_package_index(cache.package_source(id))};
    };
    combat(stored(ids[0]));
    economy(stored(ids[1]));
    scoped_setup(stored(ids[2]));
    root_with_loaded_classes(stored(ids[2]));
    timers(stored(ids[3]));
    scheduling(stored(ids[4]));
    discarding(stored(ids[5]));
    budgeted_admission(stored(ids[5]));
    std::cout << "runtime JS combat/recovery and economy/stable ledger passed; arena=" << Game::arena_bytes
              << " native_game=" << sizeof(Game) << " replica=" << sizeof(Replica) << '\n';
}
