#include "game.hpp"
#include "bricks/tet/bayou/publication.hpp"
#include "bricks/tet/bayou/owner_link.hpp"
#include "bricks/tet/bayou/replica.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <span>

namespace bayou = bricks::tet::bayou;
namespace generated = tet_generated_game;
namespace player = generated::class_player;
namespace root = generated::class_root;

using bayou::Publication;
using bayou::PublicationKind;
using bayou::PublicationResult;
using bayou::PublicationSource;

static constexpr std::uint32_t epoch = 42;
static constexpr PublicationSource root_source{.owner = 10, .class_id = root::class_code};
static constexpr PublicationSource player_source{.owner = 20, .class_id = player::class_code};
static constexpr auto team = player::field_bindings[player::info::field_team - 1];
static constexpr auto health = player::field_bindings[player::state::field_health - 1];
static constexpr auto storm = root::field_bindings[root::state::field_storm - 1];
static constexpr auto discoveries = player::target_bindings[player::environment::target_discoveries - 1];

static void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::abort();
    }
}

static void owner_snapshots() {
    const bayou::PublicationCodec player_codec(epoch, player::field_bindings, root_source);
    auto info = Publication{.kind = PublicationKind::Neighborhood,
                            .epoch = epoch,
                            .owner = player_source.owner,
                            .class_id = player_source.class_id,
                            .revision = 1,
                            .field_code = team.field_code,
                            .value = 1};
    std::array<std::uint8_t, 32> bytes{};
    const auto size = player_codec.encode(info, player_source, bytes);
    require(size.has_value(), "encode generated neighborhood info");
    auto wire = std::span(bytes).first(*size);
    require(player_codec.decode(wire, player_source) == info, "decode generated neighborhood info");
    require(!player_codec.decode(wire, {.owner = 30, .class_id = player_source.class_id}),
            "reject cross-owner advertisement");
    require(!player_codec.decode(wire, {.owner = player_source.owner, .class_id = root_source.class_id}),
            "reject cross-class advertisement");
    const bayou::PublicationCodec other_epoch(epoch + 1, player::field_bindings);
    require(!other_epoch.decode(wire, player_source), "reject another epoch");
    require(!player_codec.decode(wire.first(wire.size() - 1), player_source), "reject truncated datagram");
    require(!player_codec.decode(std::span(bytes).first(*size + 1), player_source), "reject trailing bytes");
    std::array<std::uint8_t, 1> short_output{};
    require(!player_codec.encode(info, player_source, short_output), "reject short output buffer");

    bayou::ProjectionSlot team_view(epoch, player_source.owner, team);
    require(!team_view.value(), "info unknown before first publication");
    require(team_view.merge(info) == PublicationResult::Applied, "install immutable info");
    require(team_view.merge(info) == PublicationResult::Ignored, "accept duplicate info idempotently");
    info.value = 0;
    require(team_view.merge(info) == PublicationResult::Conflict, "reject changed info at the same revision");
    info.revision++;
    require(team_view.merge(info) == PublicationResult::Invalid && team_view.value() == 1,
            "a later revision cannot change immutable info");

    info.revision = 1;
    info.field_code = health.field_code;
    require(!player_codec.encode(info, player_source, bytes), "reject export of a local field");
    bayou::ProjectionSlot local_view(epoch, player_source.owner, health);
    require(local_view.merge(info) == PublicationResult::Invalid && !local_view.value(),
            "a projection cannot subscribe to a local field");
    // All values here encode to one byte. Modify the existing field or scope
    // directly to check that the decoder enforces the same schema.
    wire[5] = static_cast<std::uint8_t>(health.field_code);
    require(!player_codec.decode(wire, player_source), "reject incoming local field");
    wire[5] = static_cast<std::uint8_t>(team.field_code);
    wire[0] = static_cast<std::uint8_t>(PublicationKind::Global);
    require(!player_codec.decode(wire, player_source), "reject incoming scope substitution");

    const bayou::PublicationCodec root_codec(epoch, root::field_bindings, root_source);
    auto state = Publication{.kind = PublicationKind::Global,
                             .epoch = epoch,
                             .owner = root_source.owner,
                             .class_id = root_source.class_id,
                             .revision = 2,
                             .field_code = storm.field_code,
                             .value = 100};
    const auto state_size = root_codec.encode(state, root_source, bytes);
    require(state_size.has_value(), "encode generated root global state");
    require(root_codec.decode(std::span(bytes).first(*state_size), root_source) == state,
            "decode generated root global state");
    auto too_large = state;
    too_large.value = 101;
    require(!root_codec.encode(too_large, root_source, bytes), "reject root global state above its declared bound");
    const auto state_wire = std::span(bytes).first(*state_size);
    state_wire.back() = 101; // Both 100 and 101 encode as one byte.
    require(!root_codec.decode(state_wire, root_source), "reject incoming root global state above its declared bound");
    bayou::ProjectionSlot storm_view(epoch, root_source.owner, storm);
    require(storm_view.merge(too_large) == PublicationResult::Invalid && !storm_view.value(),
            "a projection rejects values above the schema bound");
    require(storm_view.merge(state) == PublicationResult::Applied, "apply root global state");
    auto previous = state;
    previous.revision--;
    previous.value = 0;
    require(storm_view.merge(previous) == PublicationResult::Ignored && storm_view.value() == 100,
            "out-of-order state cannot undo a later value");
    state.revision++;
    state.value = 0;
    require(storm_view.merge(state) == PublicationResult::Applied && storm_view.value() == 0,
            "apply a lower value from a newer owner revision");
    require(storm_view.merge(state) == PublicationResult::Ignored, "ignore a duplicate state publication");
    state.value = 1;
    require(storm_view.merge(state) == PublicationResult::Conflict && storm_view.value() == 0,
            "reject conflicting state at the same revision");

    auto nearby = storm;
    nearby.scope = team.scope;
    auto neighborhood_state = Publication{.kind = PublicationKind::Neighborhood,
                                          .epoch = epoch,
                                          .owner = root_source.owner,
                                          .class_id = root_source.class_id,
                                          .revision = 4,
                                          .field_code = nearby.field_code,
                                          .value = 99};
    const std::array bindings{nearby};
    const bayou::PublicationCodec nearby_codec(epoch, bindings);
    require(nearby_codec.encode(neighborhood_state, root_source, bytes).has_value(), "encode neighborhood state");
    bayou::ProjectionSlot nearby_view(epoch, root_source.owner, nearby);
    require(nearby_view.merge(neighborhood_state) == PublicationResult::Applied && nearby_view.value() == 99,
            "apply neighborhood state to its separate view");
}

static void environment_join() {
    const bayou::PublicationCodec codec(epoch, player::target_bindings, root_source);
    const auto root_baseline = Publication{.kind = PublicationKind::EnvironmentBaseline,
                                           .epoch = epoch,
                                           .owner = root_source.owner,
                                           .class_id = root_source.class_id,
                                           .revision = 0,
                                           .field_code = discoveries.field_code,
                                           .value = 2};
    auto component = Publication{.kind = PublicationKind::EnvironmentComponent,
                                 .epoch = epoch,
                                 .owner = player_source.owner,
                                 .class_id = root_source.class_id,
                                 .revision = 0,
                                 .field_code = discoveries.field_code,
                                 .value = 3};
    const PublicationSource writer{.owner = player_source.owner, .class_id = root_source.class_id};
    std::array<std::uint8_t, 32> bytes{};
    const auto size = codec.encode(component, writer, bytes);
    require(size.has_value(), "encode writer component with generated environment binding");
    require(codec.decode(std::span(bytes).first(*size), writer) == component, "decode writer component");
    require(!codec.decode(std::span(bytes).first(*size), player_source), "reject writer class as field schema");
    auto invalid_baseline = root_baseline;
    invalid_baseline.owner = writer.owner;
    require(!codec.encode(invalid_baseline, writer, bytes), "reject a writer posing as the baseline owner");

    bayou::EnvironmentProjection<2> view(epoch, root_source.owner, discoveries);
    require(view.merge(component) == PublicationResult::MissingBaseline && !view.value(), "component waits for setup");
    require(view.merge(invalid_baseline) == PublicationResult::Invalid, "reject foreign baseline");
    require(view.merge(root_baseline) == PublicationResult::Applied && view.value() == 2, "install root setup");
    require(view.merge(component) == PublicationResult::Applied && view.value() == 5, "add first component");
    require(view.merge(component) == PublicationResult::Ignored && view.value() == 5, "ignore duplicate component");
    component.value = 2;
    require(view.merge(component) == PublicationResult::Ignored && view.value() == 5, "ignore stale component");
    component.value = 4;
    require(view.merge(component) == PublicationResult::Applied && view.value() == 6, "take per-writer maximum");

    auto second = component;
    second.owner = 30;
    second.value = std::numeric_limits<std::uint32_t>::max();
    require(view.merge(second) == PublicationResult::Overflow && view.value() == 6,
            "overflow leaves the counter unchanged");
    second.owner = 40;
    second.value = 5;
    require(view.merge(second) == PublicationResult::Applied && view.value() == 11,
            "overflow leaves room for a different writer");
    second.owner = 30;
    require(view.merge(second) == PublicationResult::Capacity && view.value() == 11,
            "refuse excess writer without eviction");
    require(view.merge(root_baseline) == PublicationResult::Ignored && view.value() == 11,
            "baseline retransmission preserves writer progress");
    invalid_baseline = root_baseline;
    invalid_baseline.value++;
    require(view.merge(invalid_baseline) == PublicationResult::Conflict && view.value() == 11,
            "root setup is immutable");

    bayou::EnvironmentProjection<2> reordered(epoch, root_source.owner, discoveries);
    second.owner = 40;
    require(reordered.merge(root_baseline) == PublicationResult::Applied &&
                reordered.merge(second) == PublicationResult::Applied &&
                reordered.merge(component) == PublicationResult::Applied && reordered.value() == view.value(),
            "independent writer components converge in either order");

    auto zero_writer = component;
    zero_writer.owner = 0;
    bayou::EnvironmentProjection<1> zero_id_view(epoch, root_source.owner, discoveries);
    require(zero_id_view.merge(root_baseline) == PublicationResult::Applied &&
                zero_id_view.merge(zero_writer) == PublicationResult::Applied &&
                zero_id_view.merge(zero_writer) == PublicationResult::Ignored &&
                zero_id_view.merge(component) == PublicationResult::Capacity && zero_id_view.value() == 6,
            "a zero writer identity uses its own slot");

    auto bounded_binding = discoveries;
    bounded_binding.min = 2;
    bounded_binding.max = 6;
    bayou::EnvironmentProjection<2> bounded(epoch, root_source.owner, bounded_binding);
    auto bounded_baseline = root_baseline;
    bounded_baseline.value = 1;
    require(bounded.merge(bounded_baseline) == PublicationResult::Invalid,
            "a baseline must satisfy the declared minimum");
    bounded_baseline.value = 3;
    auto small_component = component;
    small_component.value = 1;
    require(bounded.merge(bounded_baseline) == PublicationResult::Applied &&
                bounded.merge(small_component) == PublicationResult::Applied && bounded.value() == 4,
            "a cumulative component starts at zero independently of the field minimum");
    small_component.owner++;
    small_component.value = 3;
    require(bounded.merge(small_component) == PublicationResult::Overflow && bounded.value() == 4,
            "the declared maximum applies to the combined counter value");
    small_component.value = 2;
    require(bounded.merge(small_component) == PublicationResult::Applied && bounded.value() == 6,
            "a refused contribution does not consume any counter value");

    auto flag_binding = discoveries;
    flag_binding.codec = 2;
    bayou::EnvironmentProjection<0> flag_view(epoch, root_source.owner, flag_binding);
    auto flag_baseline = root_baseline;
    flag_baseline.value = 1;
    require(flag_view.merge(flag_baseline) == PublicationResult::Applied, "install true root flag");
    component.value = 2;
    require(flag_view.merge(component) == PublicationResult::Invalid, "reject a non-Boolean flag component");
    component.value = 0;
    require(flag_view.merge(component) == PublicationResult::Ignored && flag_view.value() == 1,
            "component cannot retract the baseline flag");
    component.value = 1;
    require(flag_view.merge(component) == PublicationResult::Ignored && flag_view.value() == 1,
            "a true flag joins without tracking writers");
    component.value = 0;
    require(flag_view.merge(component) == PublicationResult::Ignored && flag_view.value() == 1,
            "stale false component cannot retract flag");

    bayou::EnvironmentProjection<0> raised_flag(epoch, root_source.owner, flag_binding);
    flag_baseline.value = 0;
    component.value = 1;
    require(raised_flag.merge(flag_baseline) == PublicationResult::Applied &&
                raised_flag.merge(component) == PublicationResult::Applied && raised_flag.value() == 1,
            "a writer can raise a false flag without using a slot");
    component.owner++;
    require(raised_flag.merge(component) == PublicationResult::Ignored && raised_flag.value() == 1,
            "another writer does not consume any capacity for the already-raised flag");
}

static void publication_queue() {
    const bayou::PublicationCodec player_codec(epoch, player::field_bindings, root_source);
    const bayou::PublicationCodec root_codec(epoch, root::field_bindings, root_source);
    const bayou::PublicationCodec environment_codec(epoch, player::target_bindings, root_source);
    auto global = Publication{.kind = PublicationKind::Global,
                              .epoch = epoch,
                              .owner = root_source.owner,
                              .class_id = root_source.class_id,
                              .revision = 1,
                              .field_code = storm.field_code,
                              .value = 100};
    const auto info = Publication{.kind = PublicationKind::Neighborhood,
                                  .epoch = epoch,
                                  .owner = player_source.owner,
                                  .class_id = player_source.class_id,
                                  .revision = 1,
                                  .field_code = team.field_code,
                                  .value = 1};
    const auto baseline = Publication{.kind = PublicationKind::EnvironmentBaseline,
                                      .epoch = epoch,
                                      .owner = root_source.owner,
                                      .class_id = root_source.class_id,
                                      .revision = 0,
                                      .field_code = discoveries.field_code,
                                      .value = 2};
    const PublicationSource writer{.owner = player_source.owner, .class_id = root_source.class_id};
    auto component = Publication{.kind = PublicationKind::EnvironmentComponent,
                                 .epoch = epoch,
                                 .owner = writer.owner,
                                 .class_id = writer.class_id,
                                 .revision = 0,
                                 .field_code = discoveries.field_code,
                                 .value = 4};
    bayou::PublicationQueue<4> queue(epoch, 10);
    std::array<std::uint8_t, 32> output{};
    require(!queue.poll(0, output), "empty queue has no datagrams");
    require(queue.update(global, root_codec, player_source) == PublicationResult::Invalid,
            "reject foreign owner at publication admission");
    require(queue.update(global, root_codec, root_source) == PublicationResult::Applied,
            "schedule global state immediately");
    const auto stale_global = global;
    global.revision++;
    global.value = 25;
    require(queue.update(global, root_codec, root_source) == PublicationResult::Applied &&
                queue.update(stale_global, root_codec, root_source) == PublicationResult::Ignored,
            "coalesce new state and ignore stale state");
    auto conflict = global;
    conflict.value = 15;
    require(queue.update(conflict, root_codec, root_source) == PublicationResult::Conflict,
            "reject conflicting state at the same revision");
    require(queue.update(info, player_codec, player_source) == PublicationResult::Applied &&
                queue.update(baseline, environment_codec, root_source) == PublicationResult::Applied &&
                queue.update(component, environment_codec, writer) == PublicationResult::Applied,
            "schedule other publication kinds in the same queue");
    auto another_info = info;
    another_info.owner++;
    require(
        queue.update(another_info, player_codec, {.owner = another_info.owner, .class_id = another_info.class_id}) ==
            PublicationResult::Capacity,
        "refuse excess field without evicting current values");
    conflict = info;
    conflict.value = 0;
    require(queue.update(conflict, player_codec, player_source) == PublicationResult::Conflict,
            "reject changes to immutable info");
    conflict = baseline;
    conflict.value++;
    require(queue.update(conflict, environment_codec, root_source) == PublicationResult::Conflict,
            "reject changes to the root baseline");
    conflict = component;
    conflict.value--;
    require(queue.update(conflict, environment_codec, writer) == PublicationResult::Ignored,
            "ignore stale cumulative component");
    component.value++;
    require(queue.update(component, environment_codec, writer) == PublicationResult::Applied,
            "retain latest cumulative component");

    std::array<std::uint8_t, 1> short_output{};
    require(!queue.poll(0, short_output), "small buffer leaves queued datagrams pending");
    auto sent = queue.poll(0, output);
    require(sent && sent->kind == PublicationKind::Global && sent->source == root_source &&
                root_codec.decode(std::span(output).first(sent->bytes), sent->source) == global,
            "send only latest global snapshot");
    sent = queue.poll(1, output);
    require(sent && sent->kind == PublicationKind::Neighborhood && sent->source == player_source &&
                player_codec.decode(std::span(output).first(sent->bytes), sent->source) == info,
            "poll advances to the neighborhood field");
    sent = queue.poll(2, output);
    require(sent && environment_codec.decode(std::span(output).first(sent->bytes), sent->source) == baseline,
            "send one root baseline field");
    sent = queue.poll(3, output);
    require(sent && environment_codec.decode(std::span(output).first(sent->bytes), sent->source) == component,
            "send one latest cumulative component");

    global.revision++;
    require(queue.update(global, root_codec, root_source) == PublicationResult::Applied,
            "advance revision when the visible value is unchanged");
    require(!queue.poll(9, output), "unchanged value waits for periodic refresh");
    sent = queue.poll(10, output);
    require(sent && root_codec.decode(std::span(output).first(sent->bytes), sent->source) == global,
            "periodic refresh repairs a lost advertisement using the latest revision");
    require(!queue.poll(9, output), "reject backwards session time");
    global.revision++;
    global.value = 0;
    require(queue.update(global, root_codec, root_source) == PublicationResult::Applied,
            "a newly changed value is eligible immediately");
    sent = queue.poll(10, output);
    require(sent && root_codec.decode(std::span(output).first(sent->bytes), sent->source) == global,
            "changed value is sent before its next refresh deadline");
}

static void packet_bound() {
    constexpr auto max = std::numeric_limits<std::uint32_t>::max();
    struct LegacyBinding {
        std::uint32_t owner_class;
        std::uint32_t field_code;
        std::uint32_t scope;
        std::uint32_t section;
        std::uint32_t codec;
    };
    constexpr std::array bindings{
        LegacyBinding{.owner_class = max, .field_code = max, .scope = 3, .section = 2, .codec = 1}};
    const bayou::PublicationCodec codec(max, bindings);
    static_assert(decltype(codec)::max_packet_bytes <= 32);
    constexpr Publication snapshot{.kind = PublicationKind::Global,
                                   .epoch = max,
                                   .owner = max,
                                   .class_id = max,
                                   .revision = max,
                                   .field_code = max,
                                   .value = max};
    std::array<std::uint8_t, 32> bytes{};
    const auto size = codec.encode(snapshot, {.owner = max, .class_id = max}, bytes);
    require(size == decltype(codec)::max_packet_bytes, "maximum width snapshot fits in 32 bytes");
    require(codec.decode(std::span(bytes).first(*size), {.owner = max, .class_id = max}) == snapshot,
            "decode maximum width snapshot");
}

static void publications_share_root_airtime() {
    using Payload = std::array<std::uint8_t, 1>;
    const bayou::Application<std::uint32_t, Payload> app{
        .initial = 0, .check = nullptr, .apply = [](auto& value, const auto& payload, const auto&) {
            value += payload[0];
        }};
    const bayou::Epoch<2> roster{.epoch = epoch, .members = {root_source.owner, player_source.owner}, .authority = 0};
    bayou::Replica<std::uint32_t, Payload, 2, 8> replica(roster, 0, app);
    bayou::OwnerLink<1> link(roster, 0, player::class_code, {.minimum_ms = 1, .heartbeat_ms = 100, .jitter_ms = 0});
    require(link.observe(player_source.owner), "observe root's owner link");
    require(replica.submit({1}, 0) == bayou::Result::Applied, "retain an unacknowledged event for retries");
    const bayou::PublicationCodec codec(epoch, root::field_bindings);
    bayou::PublicationQueue<1> publications(epoch, 10);
    const Publication storm_update{.kind = PublicationKind::Global,
                                   .epoch = epoch,
                                   .owner = root_source.owner,
                                   .class_id = root_source.class_id,
                                   .revision = 2,
                                   .field_code = storm.field_code,
                                   .value = 100};
    require(publications.update(storm_update, codec, root_source) == PublicationResult::Applied,
            "root update queues a push immediately");
    bayou::LinkAirtime<2> airtime(5);
    std::array<std::uint8_t, bayou::link_datagram_bytes> scratch{};
    unsigned history_packets = 0, public_packets = 0;
    std::optional<std::uint32_t> last_send;
    bayou::ProjectionSlot remote(epoch, root_source.owner, storm);
    for (std::uint32_t now = 0; now < 50; ++now) {
        auto packet = airtime.poll(now, scratch,
                                   [&](std::size_t slot, auto time, auto output) -> std::optional<bayou::LinkDatagram> {
                                       if (slot == 0)
                                           return link.poll(replica, time, output);

                                       const auto sent = publications.poll(time, output);
                                       if (!sent)
                                           return std::nullopt;

                                       return bayou::LinkDatagram{player_source.owner, sent->bytes};
                                   });
        if (!packet)
            continue;

        require(!last_send || now - *last_send >= 5, "all root traffic obeys one shared budget");
        last_send = now;
        const auto bytes = std::span(scratch).first(packet->bytes);
        if (bayou::LinkEnvelope<>::decode(bytes)) {
            ++history_packets;
            continue;
        }

        ++public_packets;
        // Lose the first push. The retained latest value repairs it without
        // building a queue of intermediate state snapshots.
        if (public_packets == 1)
            continue;

        const auto value = codec.decode(bytes, root_source);
        require(value.has_value(), "publication remains a complete independently decodable packet");
        (void)remote.merge(*value);
    }

    require(history_packets > 0 && public_packets > 1 && remote.value() == 100,
            "unacknowledged history cannot starve root push refresh after loss");
}

int main() {
    owner_snapshots();
    environment_join();
    publication_queue();
    packet_bound();
    publications_share_root_airtime();
    std::cout << "Bayou publication tests passed\n";
}
