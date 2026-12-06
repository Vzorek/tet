#include "bricks/tet/bayou/journal.hpp"
#include "game.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <source_location>

namespace {
namespace bayou = bricks::tet::bayou;
namespace generated = tet_generated_game::class_player;
constexpr auto initial =
    generated::resolve_initial(bayou::SetupContext{.mac = {0, 0, 0, 0, 0, 1}, .run_seed = 91}).value();
constexpr auto game = generated::bind_game(initial);
using State = decltype(game.initial);
using Replica = bayou::Replica<State, std::array<std::uint8_t, 1>, 2, 16, 1>;
using Journal = bayou::NativeJournal<2, 1, 2048>;
using Codec = bayou::PacketCodec<2, 1>;
constexpr auto application = bayou::game_application<game>();
constexpr bayou::Epoch<2> epoch{.epoch = 91, .members = {123, 456}, .authority = 0};
constexpr auto explore = generated::operation_explore;
constexpr auto storm = generated::operation_storm;
static_assert(sizeof(Replica) + sizeof(Journal) + Codec::max_packet_bytes < 60 * 1024);

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

std::uint32_t gold(const State& state) {
    return static_cast<std::uint32_t>(generated::field_value(state, generated::state::field_gold));
}

std::uint32_t health(const State& state) {
    return static_cast<std::uint32_t>(generated::field_value(state, generated::state::field_health));
}

bayou::ExecutionContext context(const Replica::OperationType& operation) {
    return {.id = operation.id,
            .timestamp = operation.timestamp,
            .late = false,
            .reason = bayou::Reason::None,
            .epoch = epoch.epoch,
            .origin_identity = epoch.members[operation.id.origin]};
}

std::uint32_t loot(const Replica::OperationType& operation) {
    std::array<std::uint32_t, 3> values{};
    require(game.capture_list(explore, generated::captures_explore::capture_loot, values, context(operation)),
            "whole capture list can be materialized in a caller-owned buffer");
    std::uint32_t sum = 0;
    for (std::uint32_t i = 0; i < values.size(); ++i) {
        require(values[i] >= 1 && values[i] <= 10 &&
                    values[i] ==
                        game.capture(explore, generated::captures_explore::capture_loot, i, context(operation)),
                "whole list and indexed action operands use exactly the same draws");
        sum += values[i];
    }

    return sum;
}

template <class Record> bayou::Result deliver(Replica& receiver, const Record& record, std::uint32_t now) {
    std::array<std::uint8_t, Codec::max_packet_bytes> scratch{};
    const Codec codec(epoch.epoch, application.resolve_stable);
    const auto size = codec.encode(record, scratch);
    require(size.has_value() && *size <= bayou::max_datagram_bytes, "record fits one ordinary binary packet");
    const auto decoded = codec.decode(std::span(scratch).first(*size));
    require(decoded.has_value(), "record decodes without sending random seeds or captured values");
    return std::visit(
        [&](const auto& value) {
            if constexpr (std::is_same_v<std::decay_t<decltype(value)>, bayou::Progress<2>>)
                return bayou::Result::Invalid;

            else
                return receiver.receive(value, now);
        },
        *decoded);
}

void replay_and_recover(bool late, bool reverse) {
    // These are two replicas of ONE player's execution history. They do not
    // represent two players sharing health. Root supplies the environmental
    // event; this low-level test exercises the history and its local recovery.
    esp_partition_t flash{8 * 4096};
    auto storage = bricks::chronicler::Chronicler::load_or_create(&flash, 1, false);
    std::optional<Journal> journal(std::in_place, storage, epoch.epoch);
    std::optional<Replica> player(std::in_place, epoch, 1, application, generated::targets,
                                  bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0},
                                  &Journal::persist, &*journal);
    require(journal->recover(*player), "initial journal recovery succeeds");
    Replica root(epoch, 0, application, generated::targets,
                 {.select = bayou::CommitPolicy::timeout_only, .timeout = 0});
    if (late)
        require(root.seal(8, 0) == bayou::Result::Applied, "advance root frontier for late-arrival case");

    require(root.submit({storm}, 1) == bayou::Result::Applied, "environment event admitted at root");
    bayou::Commit environmental_commit;
    require(root.commit(2, &environmental_commit) == bayou::Result::Applied, "environmental prefix committed");

    require(player->submit({explore}, 3) == bayou::Result::Applied, "offline exploration admitted");
    const auto first = *player->operation({.origin = 1, .sequence = 1});
    const auto first_loot = loot(first);
    const auto first_damage = game.capture(explore, generated::captures_explore::capture_damage, 0, context(first));
    require(first_damage && health(player->view()) == 100 - *first_damage && gold(player->view()) == first_loot,
            "captured damage and all three loot values actually drive generated actions");
    require(journal->checkpoint(*player) == bayou::WriteResult::Accepted, "checkpoint retains first exploration");
    require(player->submit({explore}, 4) == bayou::Result::Applied, "second offline exploration admitted");
    const auto second = *player->operation({.origin = 1, .sequence = 2});
    const auto expected_gold = first_loot + loot(second);
    const auto offline_state = player->view();

    // Restore a checkpoint plus suffix before the missing environment arrives.
    player.reset();
    journal.reset();
    journal.emplace(storage, epoch.epoch);
    player.emplace(epoch, 1, application, generated::targets,
                   bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0}, &Journal::persist,
                   &*journal);
    require(journal->recover(*player) && player->view() == offline_state,
            "checkpoint/suffix replay preserves original draws");

    const auto root_environment = *root.operation({.origin = 0, .sequence = 1});
    if (reverse) {
        require(deliver(root, second, 5) == bayou::Result::Applied,
                "out-of-order event is retained pending its dependency");
        require(gold(root.view()) == 0, "causally unready event produces no loot");
    }

    require(deliver(root, first, 6) == bayou::Result::Applied, "first exploration reaches root");
    require(deliver(root, second, 7) == (reverse ? bayou::Result::Duplicate : bayou::Result::Applied),
            "second exploration delivered once");
    require(deliver(root, first, 8) == bayou::Result::Duplicate, "repeat delivery cannot reroll or duplicate loot");
    require(health(root.view()) == 0 && gold(root.view()) == expected_gold,
            "reconciliation retains captured loot after environmental death");
    require((first.timestamp < root_environment.timestamp) == late, "test covers late and failed-predicate paths");

    // Accept the environment and prefix at the player, then refuse NEW input.
    require(deliver(*player, root_environment, 9) == bayou::Result::Applied,
            "player learns missed environmental event");
    require(deliver(*player, environmental_commit, 10) == bayou::Result::Applied,
            "player receives committed environmental prefix");
    const auto progress = player->progress();
    require(player->submit({explore}, 11) == bayou::Result::Invalid && player->progress() == progress,
            "dead player cannot generate another capture-bearing event or consume a sequence");
    require(gold(player->view()) == expected_gold && health(player->view()) == 0,
            "player replays without changing accepted loot");

    for (std::uint32_t position = 1; position < 3; ++position) {
        bayou::Commit commit;
        require(root.commit(12 + position, &commit) == bayou::Result::Applied && commit.position == position,
                "root commits remaining causally ordered events");
        require(deliver(*player, commit, 12 + position) == bayou::Result::Applied, "committed prefix propagates");
    }

    require(player->committed_view() == root.committed_view() && player->view() == root.view(),
            "both replicas converge after reconciliation");
    require(player->committed_id(0) == environmental_commit.id, "randomness cannot rewrite an existing prefix");

    // Compare a capture-bearing and ordinary operation with identical metadata.
    auto literal = first;
    literal.payload = {storm};
    const Codec codec(epoch.epoch, application.resolve_stable);
    std::array<std::uint8_t, Codec::max_packet_bytes> one{}, two{};
    require(codec.encode(first, one) == codec.encode(literal, two),
            "random captures add zero bytes to operation packets");

    const auto final_progress = player->progress();
    const auto final_state = player->view();
    require(journal->checkpoint(*player) == bayou::WriteResult::Accepted, "checkpoint after reconciliation succeeds");
    player.reset();
    journal.reset();
    journal.emplace(storage, epoch.epoch);
    player.emplace(epoch, 1, application, generated::targets,
                   bayou::CommitPolicy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0}, &Journal::persist,
                   &*journal);
    require(journal->recover(*player) && player->view() == final_state && player->progress() == final_progress &&
                *player->operation(first.id) == first && *player->operation(second.id) == second,
            "restart retains event identities, captures and committed outcome without extra RNG state");
}

} // namespace
int main() {
    for (bool late : {false, true})
        for (bool reverse : {false, true})
            replay_and_recover(late, reverse);
}
