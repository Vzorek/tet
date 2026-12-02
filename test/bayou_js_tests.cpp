#include "bricks/tet/bayou/js_game.hpp"
#include "bricks/tet/bayou/resident_games.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/library.hpp"
#include "support/runtime_packages.hpp"

#include <fstream>
#include <iostream>
#include <source_location>

namespace bayou = bricks::tet::bayou;
using Game = bayou::SessionGame;
using Replica = bayou::SessionReplica;
using Journal = bayou::DeviceJournal;
constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {11, 22}, .authority = 0};

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": JS Bayou check failed\n";
        std::abort();
    }
}

/// A version 4 package in a library, loaded class by class from ranges as a device would.
struct Stored {
    const bricks::tet::Library& library;
    std::uint64_t id;
    bricks::tet::PackageIndex index;

    std::unique_ptr<Game> load(const std::string& class_name, const char* hardware = "generic",
                               std::size_t arena = Game::arena_bytes) const {
        const auto class_index = *index.find_class(class_name);
        const auto adapter = hardware ? index.adapter_range(class_index, hardware) : std::nullopt;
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
        require(player_game.render(player.view(), false) == "100:0:0");
        require(player_game.render(player.view(), true) == "paused 100:0:0");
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
        require(root_game.render(root.view(), false) == "0:0:1");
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
    require(restored_game.render(restored.view(), true) == "paused 0:0:1");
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
    require(first.view()[0] == 1 && first.view()[1] == 1 && first.view()[2] == 0);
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
    const std::array row{bayou::SetupEntry{.key = team_key, .value = 1}};
    const std::array external{bayou::SetupEntry{.key = 131074, .value = 3}};
    Game::State original;
    {
        const auto owned = package.load("player");
        auto& game = *owned;
        const bayou::SetupContext setup{.mac = {1, 2, 3, 4, 5, 6}, .run_seed = 42, .row = row};
        original = game.initial(setup, external);
        require(original[0] >= 1 && original[0] <= 10 && original[1] == 1 && original[2] == 100);
        require(game.initial_targets(setup, external)[0] == 3);
        // The example's generic adapter, bundled from TypeScript with its helper module.
        require(game.render(original, false) == "blue [##########] 0" &&
                game.render(original, true) == "paused blue [##########] 0");
        auto log = bricks::chronicler::Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 1, game.application(), game.targets(), {}, Journal::persist, &journal);
        require(game.recover(journal, replica, 100, 1, setup, external));
        submit(replica, 1, 1);
        submit(replica, 2, 2);
        require(replica.view()[3] == original[0] && replica.stable_value(0) == 4);
    }

    const std::array different_row{bayou::SetupEntry{.key = team_key, .value = 0}};
    const auto owned = package.load("player");
    auto& game = *owned;
    const bayou::SetupContext changed{.mac = {1, 2, 3, 4, 5, 6}, .run_seed = 999, .row = different_row};
    require(game.initial(changed, external)[1] == 0);
    auto log = bricks::chronicler::Chronicler::load(&flash, 1, false);
    require(log.has_value());
    Journal journal(*log, epoch.epoch);
    Replica replica(epoch, 1, game.application(), game.targets(), {}, Journal::persist, &journal);
    require(game.recover(journal, replica, 100, 1));
    require(replica.view()[0] == original[0] && replica.view()[1] == 1 && replica.view()[3] == original[0]);
    require(replica.stable_value(0) == 4);
}

void resident_root(const Stored& package) {
    using Catalog = bayou::ResidentGames<Game>;
    const bayou::ResidentGameLimits limits{.class_arena_bytes = Game::arena_bytes,
                                           .total_arena_bytes = 2 * Game::arena_bytes};
    const bayou::Epoch<2> other_epoch{.epoch = epoch.epoch, .members = {11, 33}, .authority = 0};
    const std::array first_row{bayou::SetupEntry{.key = team_key, .value = 0}};
    const std::array second_row{bayou::SetupEntry{.key = team_key, .value = 1}};
    const std::array external{bayou::SetupEntry{.key = 131074, .value = 3}};
    const bayou::SetupContext first_setup{.mac = {1, 2, 3, 4, 5, 6}, .run_seed = 42, .row = first_row};
    const bayou::SetupContext second_setup{.mac = {6, 5, 4, 3, 2, 1}, .run_seed = 42, .row = second_row};
    esp_partition_t first_flash(8 * 4096), second_flash(8 * 4096);
    Game::State first_final{}, second_final{};
    {
        Catalog resident(package.index, package.library.package_code(package.id), limits);
        require(resident.size() == 2 && resident.arena_bytes() == limits.total_arena_bytes);
        auto& player = resident.at(1);
        // Resident runtimes run logic only: the root never runs an adapter while replaying, though the package has
        // one for the player on generic hardware.
        require(package.index.adapter_range(*package.index.find_class("player"), "generic").has_value());
        require(!player.has_renderer() && !player.input("award", player.initial(first_setup, external)));
        const auto first_initial = player.initial(first_setup, external);
        const auto second_initial = player.initial(second_setup, external);
        require(first_initial[1] == 0 && second_initial[1] == 1);
        const std::array root_row{bayou::SetupEntry{.key = season_key, .value = 77}};
        require(resident.at(2).initial({.mac = {}, .run_seed = 0, .row = root_row})[0] == 77);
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
        require(first.view()[3] == 2 * first_initial[0]);
        require(second.view()[3] == second_initial[0]);
        require(first.view()[1] == 0 && second.view()[1] == 1);
        require(first.stable_value(0) == 3 && second.stable_value(0) == 4);
        require(first.commit(3) == bayou::Result::Applied);
        require(second.commit(3) == bayou::Result::Applied);
        require(second.commit(3) == bayou::Result::Applied);
        require(first.commit(3) == bayou::Result::Applied);
        first_final = first.view();
        second_final = second.view();
        require(first_journal.checkpoint(first) == bayou::WriteResult::Accepted);
        require(second_journal.checkpoint(second) == bayou::WriteResult::Accepted);

        // A bad third owner's setup must not poison either resident class or history.
        const std::array invalid_row{bayou::SetupEntry{.key = team_key, .value = 2}};
        bool failed = false;
        try {
            player.initial({.mac = {}, .run_seed = 0, .row = invalid_row}, external);
        } catch (const std::exception&) {
            failed = true;
        }

        require(failed && first.view() == first_final && second.view() == second_final);
        require(player.initial(second_setup, external) == second_initial);
        require(resident.size() == 2 && resident.arena_bytes() == limits.total_arena_bytes);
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
    require(second.view()[3] == second_final[3] + second_final[0]);
    require(first.view()[3] == first_final[3] + first_final[0]);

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
            n.field([0, 0, 100, 0, 100, 0, 1, 0, 0]);
            n.field([1, 0, 4294967295, 0, 0, 0, 2, 0, 0]);
            n.field([2, 0, 10, 0, 7, 0, 3, 0, 1]);
            n.event(1, false, 0, 255, 0, 255, 0);
            n.event(2, false, 0, 255, 0, 255, 0);
            n.event(3, false, 0, 255, 0, 255, 0);
            n.event(4, false, 0, 255, 0, 255, 0);
            n.captureDefinition(4, 1, 0, 4294967295, 1, 0);
            n.captureDefinition(4, 2, 1, 9, 2, 1);
            n.event(5, false, 0, 255, 0, 255, 0);
            n.event(6, false, 0, 255, 0, 255, 0);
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
                }

                return true;
            });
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
    require(!app.check(state, {2}, context)); // u32 overflow is not repaired by a later set.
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

    require(!app.resolve_stable({4, 0, 2}));    // Captured observation outside its range.
    require(!app.resolve_stable({4, 1, 2, 1})); // Noncanonical padding.
    require(!app.resolve_stable({99}));
    app.apply(state, {4, 1, 2}, context);
    const auto captured = state;
    auto replay = game.initial();
    app.apply(replay, {4, 1, 2}, context);
    require(replay == captured && replay[0] == 2);
    require(replay[1] == bayou::detail::bounded_capture(bayou::detail::capture_word(context, 4, 1, 0), 0, 0xffffffffu));
    auto other_context = context;
    other_context.owner_identity = 33;
    auto other_owner = game.initial();
    app.apply(other_owner, {4, 1, 9}, other_context);
    require(other_owner[0] == 9);
    require(other_owner[1] ==
            bayou::detail::bounded_capture(bayou::detail::capture_word(other_context, 4, 1, 0), 0, 0xffffffffu));
    replay = game.initial();
    app.apply(replay, {4, 1, 2}, context);
    require(replay == captured); // Switching owners must not retain payload or random context.
    bool failed = false;
    try {
        game.render(state, false);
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
    require(replica.view()[0] == 100 && replica.view()[1] == 1);
}

// Pause status is presentation context: the renderer sees it, but neither it nor
// the attempted mutation can reach native state, replay or admission.
void paused_rendering() {
    const std::string source = R"(
        (function(n) {
            n.configure(false, 1);
            n.field([0, 0, 100, 0, 30, 0, 1, 0, 0]);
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
    require(rendered_game.render(rendered.view(), true) == "boolean paused 30 blocked");
    require(rendered_game.render(rendered.view(), false) == "boolean running 30 blocked");
    for (unsigned time = 1; time <= 6; ++time) {
        const bool paused = time % 2 == 0;
        const auto before = rendered.view();
        const auto shown = rendered_game.render(before, paused);
        require(rendered.view() == before);
        require(shown ==
                std::string("boolean ") + (paused ? "paused " : "running ") + std::to_string(before[0]) + " blocked");
        const auto admitted = rendered.submit({1}, time);
        require(admitted == quiet.submit({1}, time));
        require(rendered.view() == quiet.view());
    }

    // Three subtractions apply; later guards reject the same way with or without rendering.
    require(rendered.view()[0] == 0 && rendered.retained_operations() == 3 && quiet.retained_operations() == 3);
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

// Logic registers first and is sealed; the adapter may register only adapter and renderer; nothing registers later.
// An adapter that tampers with the binding module cannot change what replay does.
void registration_phases() {
    const std::string module = "})(__mjaculusModules[\"tet-bayou\"]);";
    const std::string logic_body = R"(
        (function(api) {
            var n = { read: api.read, set: api.set, add: api.add };
            api.configure(false, 1);
            api.field([0, 0, 100, 0, 5, 0, 1, 0, 0]);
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
                       "game logic cannot register an adapter or renderer"));
    require(load_fails(logic_body + "api.adapter(function() { return []; });" + module, std::nullopt,
                       "game logic cannot register an adapter or renderer"));

    for (const auto* call :
         {"n.configure(false, 2);", "n.field([1, 0, 1, 0, 0, 0, 2, 0, 0]);", "n.event(2, false, 0, 255, 0, 255, 0);",
          "n.captureDefinition(1, 1, 0, 1, 1, 0);", "n.target([0, 0, 1, 0, 0, 0, 3, 0, 0], 0);",
          "n.install(function() { n.set(0, 99); return true; });"})
        require(load_fails(logic, adapter(call), "adapters may register only adapter and renderer"));

    require(load_fails(logic, adapter("throw new Error('adapter broke');"), "adapter broke"));

    // Registration from a callback, after loading, is sealed.
    Game late(logic, adapter("n.renderer(function() { n.renderer(function() { return 'x'; }); return 'y'; });"));
    bool sealed = false;

    try {
        late.render(late.initial(), false);
    } catch (const std::exception& error) {
        sealed = std::string(error.what()).find("game registration is sealed") != std::string::npos;
    }

    require(sealed);

    // Replacing the module's exports changes neither the handler nor the native calls it captured.
    Game tampered(logic, adapter("n.add = function() {}; n.set = function() {}; n.read = function() { return 7; };"
                                 "n.adapter(function(e) { return e === 'go' ? [1] : []; });")),
        plain(logic, std::nullopt);
    Replica tampered_replica(epoch, 0, tampered.application(), tampered.targets());
    Replica plain_replica(epoch, 1, plain.application(), plain.targets());
    require(tampered_replica.initialize(tampered.initial(), tampered.initial_targets()));
    require(plain_replica.initialize(plain.initial(), plain.initial_targets()));
    const auto payload = tampered.input("go", tampered_replica.view());
    require(payload && (*payload)[0] == 1 && !plain.input("go", plain_replica.view()));
    require(tampered_replica.submit(*payload, 1) == bayou::Result::Applied);
    require(plain_replica.submit(*payload, 1) == bayou::Result::Applied);
    require(tampered_replica.view() == plain_replica.view() && tampered_replica.view()[0] == 6);
}

int main(int argc, char** argv) {
    require(argc == 2);
    failures_and_captures();
    paused_rendering();
    registration_phases();
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    std::array<std::uint64_t, 3> ids{};
    {
        bricks::tet::Library cache(&cache_a, &cache_b);
        ids = {cache.put(bricks::tet::test::read_package(argv[1], "combat")),
               cache.put(bricks::tet::test::read_package(argv[1], "economy")),
               cache.put(bricks::tet::test::read_package(argv[1], "scoped"))};
        cache.pin({ids[0], ids[1], ids[2]});
    }

    bricks::tet::Library cache(&cache_a, &cache_b);
    const auto stored = [&](std::uint64_t id) {
        return Stored{.library = cache, .id = id, .index = bricks::tet::decode_package_index(cache.package_source(id))};
    };
    combat(stored(ids[0]));
    economy(stored(ids[1]));
    scoped_setup(stored(ids[2]));
    resident_root(stored(ids[2]));
    std::cout << "runtime JS combat/recovery and economy/stable ledger passed; arena=" << Game::arena_bytes
              << " native_game=" << sizeof(Game) << " replica=" << sizeof(Replica) << '\n';
}
