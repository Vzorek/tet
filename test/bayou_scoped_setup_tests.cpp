#include "game.hpp"
#include "bricks/tet/bayou/journal.hpp"

#include <array>
#include <cstdlib>
#include <iostream>

namespace generated = tet_generated_game;
namespace player = generated::class_player;
namespace root = generated::class_root;
namespace bayou = bricks::tet::bayou;

static void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::abort();
    }
}

int main() {
    const std::array<bayou::SetupEntry, 1> root_row{{{.key = 1, .value = 2026}}};
    const std::array<bayou::SetupEntry, 1> first_row{{{.key = 2, .value = 0}}};
    const std::array<bayou::SetupEntry, 1> second_row{{{.key = 2, .value = 1}}};
    const bayou::SetupContext root_context{.mac = {0, 0, 0, 0, 0, 1}, .run_seed = 42, .row = root_row};
    const bayou::SetupContext first_context{.mac = {0, 0, 0, 0, 0, 2}, .run_seed = 42, .row = first_row};
    const bayou::SetupContext second_context{.mac = {0, 0, 0, 0, 0, 3}, .run_seed = 42, .row = second_row};
    const auto environment = generated::resolve_environment(root_context);
    const auto root_initial = root::resolve_initial(root_context);
    require(environment && root_initial, "root resolves its own bundle and environment");
    const auto first = player::resolve_initial(first_context, *environment);
    const auto second = player::resolve_initial(second_context, *environment);
    require(first && second, "per-device setup resolves");
    require(first->fields[player::info::field_team - 1] == 0 && second->fields[player::info::field_team - 1] == 1,
            "bundle rows are per device");
    require(first->targets == second->targets && first->targets == root_initial->targets,
            "all devices use the root's environment baseline");
    const bayou::SetupContext missing_row{.mac = {0, 0, 0, 0, 0, 2}, .run_seed = 42, .row = {}};
    require(!player::resolve_initial(missing_row, *environment), "missing rows do not silently initialize to zero");

    const auto game = player::bind_game(*first);
    require(game.valid(), "resolved native table is valid");
    auto first_state = game.initial;
    const auto second_state = player::bind_game(*second).initial;
    require(game.apply(first_state, player::operation_award), "action reads initialized immutable strength");
    require(player::field_value(first_state, player::state::field_score) ==
                first->fields[player::info::field_strength - 1],
            "info operand affects native execution");
    require(player::field_value(second_state, player::state::field_score) == 0,
            "separate player instance is unchanged");
    require(player::field_value(first_state, player::info::field_strength) ==
                first->fields[player::info::field_strength - 1],
            "action preserves info");

    const auto root_game = root::bind_game(*root_initial);
    auto root_state = root_game.initial;
    require(root_game.apply(root_state, root::operation_storm) &&
                root::field_value(root_state, root::state::field_storm) == 100,
            "root-owned global field changes through root action");
    require(player::field_value(first_state, player::state::field_health) == 100,
            "root global update does not alias player storage");
    static_assert(player::target_bindings[0].owner_class == root::class_code);
    static_assert(player::target_bindings[0].scope == 4);
    static_assert(player::field_bindings[player::info::field_team - 1].scope == 2);
    static_assert(player::field_bindings[player::state::field_health - 1].scope == 1);
    static_assert(player::field_bindings[player::state::field_score - 1].scope == 3);

    // An owner history uses the generated runtime adapter and the same Chronicler
    // baseline as recovery. This test does not send private history to a peer.
    using State = player::GameDefinition::State;
    using Replica = bayou::Replica<State, bayou::WordPayload<1>, 1, 8, 1>;
    using Journal = bayou::NativeJournal<1, 1, 2048, player::setup_word_count>;
    const bayou::Epoch<1> epoch{.epoch = 42, .members = {123}, .authority = 0};
    esp_partition_t flash{8 * 4096};
    auto storage = bricks::chronicler::Chronicler::load_or_create(&flash, 1, false);
    State saved{};
    std::uint32_t saved_revision = 0;
    {
        Journal journal(storage, epoch.epoch);
        Replica replica(epoch, 0, player::bootstrap_application(), player::targets, {}, &Journal::persist, &journal);
        require(journal.recover(
                    replica,
                    [&](auto words) { return player::resolve_initial_words(first_context, *environment, words); },
                    [](auto& receiver, auto words) { return player::install_initial_words(receiver, words); }),
                "generated setup is persisted before accepting events");
        require(replica.submit({player::operation_award}, 1) == bayou::Result::Applied,
                "runtime initialized application accepts event");
        saved = replica.view();
        saved_revision = replica.publication_revision();
        require(saved_revision == 2, "setup and one durable event define the publication revision");
        require(journal.checkpoint(replica) == bayou::WriteResult::Accepted,
                "generated initial values survive checkpoint");
    }

    {
        Journal journal(storage, epoch.epoch);
        Replica replica(epoch, 0, player::bootstrap_application(), player::targets, {}, &Journal::persist, &journal);
        bool resolved_again = false;
        require(journal.recover(
                    replica,
                    [&](auto) {
                        resolved_again = true;
                        return false;
                    },
                    [](auto& receiver, auto words) { return player::install_initial_words(receiver, words); }),
                "reboot restores original setup without needing replacement row");
        require(!resolved_again && replica.view() == saved,
                "persisted setup overrides different bootstrap values before replay");
        require(replica.publication_revision() == saved_revision,
                "publication revision is reconstructed rather than reset on reboot");
    }

    std::cout << "scoped setup tests passed\n";
}
