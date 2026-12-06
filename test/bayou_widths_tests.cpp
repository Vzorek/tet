#include "support/payloads.hpp"
#include "game.hpp"

#include "bricks/tet/bayou/js_game.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "support/runtime_packages.hpp"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <source_location>
#include <string>

// The widths example (ts/native/widths) built by both backends: the native reference backend's tables and the
// runtime's JS run the same events with the same contexts and must leave the same state bytes
// (tet/docs/state-layout.md#native-reference-backend).
namespace generated = tet_generated_game;
namespace player = generated::class_player;
namespace bayou = bricks::tet::bayou;

namespace {

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": widths check failed\n";
        std::abort();
    }
}

struct Both {
    player::GameDefinition native;
    player::GameDefinition::State native_state;
    std::unique_ptr<bayou::SessionGame> runtime;
    bayou::SessionGame::State runtime_state;
    std::uint32_t sequence = 0;

    /**
     * Event `code` with `inputs` from the device whose id is `self`, on both; whether both took it, and they agree.
     * The native payload is the code and the inputs, the runtime's the code, the event mark and the inputs.
     */
    bool event(std::uint8_t code, std::initializer_list<bricks::tet::test::Value> inputs,
               bricks::tet::DeviceId self = 0x02'00'00'00'12'34) {
        const auto native_payload = bricks::tet::test::pack<player::event_payload_bytes>({code}, inputs);
        const auto payload = bricks::tet::test::event_payload<bayou::SessionGame::Payload>(code, inputs);
        const bayou::ExecutionContext context{
            .id = {.origin = 1, .sequence = ++sequence}, .origin_identity = self, .owner_identity = self};
        auto application = runtime->application();
        const auto native_took = native.check(native_state, code, context, native_payload);
        const auto runtime_took = application.check(runtime_state, payload, context);
        require(native_took == runtime_took);

        if (native_took) {
            require(native.apply(native_state, code, context, native_payload));
            application.apply(runtime_state, payload, context);
        }

        require(same());
        return native_took;
    }

    /// The runtime's state starts with the native one's bytes, and holds nothing after them.
    bool same() const {
        return std::equal(native_state.begin(), native_state.end(), runtime_state.begin()) &&
               std::all_of(runtime_state.begin() + native_state.size(), runtime_state.end(),
                           [](std::uint8_t byte) { return byte == 0; });
    }

    std::uint64_t value(std::size_t field) const {
        return native.value(native_state, field);
    }
};

/**
 * A full root's payloads at their widths (tet/docs/state-layout.md#payloads): the code and mark bytes, then each value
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
    const auto store = event_payload<Payload>(player::operation_store, {{100'000}, {60'000, 2}, {200, 1}});
    const auto visit = event_payload<Payload>(player::operation_visit, {{0x01'02'03'04'05'06, 6}});
    std::array<std::uint8_t, 256> packet{};

    for (const auto& payload : {store, visit}) {
        const Codec::Record record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9, .payload = payload};
        const auto size = codec.encode(record, packet);
        require(size.has_value());
        const auto back = codec.decode(std::span(packet).first(*size));
        require(back && std::get<Codec::Record>(*back) == record);
    }

    const auto empty = *codec.encode(Codec::Record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9}, packet);
    require(*codec.encode(Codec::Record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9, .payload = store}, packet) ==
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
        require(root.submit(store, 1) == bayou::Result::Applied);
        require(root.submit(Payload{player::operation_claim}, 2) == bayou::Result::Applied);
        require(root.submit(visit, 3) == bayou::Result::Applied);
        require(root.commit(100) == bayou::Result::Applied);
        require(journal.checkpoint(root) == bayou::WriteResult::Accepted);
        require(root.submit(event_payload<Payload>(player::operation_store, {{90'000}, {500, 2}, {150, 1}}), 101) == bayou::Result::Applied);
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
    require(fresh->value(root.view(), player::state::field_host - 1) == 0x01'02'03'04'05'06 &&
            fresh->value(root.view(), player::state::field_small - 1) == 150);

    std::cout << "payloads at their widths: store " << *codec.encode(
                     Codec::Record{.id = {.origin = 1, .sequence = 3}, .timestamp = 9, .payload = store}, packet)
              << " B a packet\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2);
    const auto bytes = bricks::tet::test::read_package(argv[1], "widths");
    const auto index = bricks::tet::decode_package_index(bytes);
    const auto code = [&](bricks::tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    const auto class_index = *index.find_class("player");
    auto runtime =
        bayou::load_class<bayou::SessionGame>(index, code, class_index, std::nullopt, bayou::SessionGame::arena_bytes);
    require(runtime != nullptr);

    // In name order: the id host at 0, the u32 large at 6, the u16 medium at 10, the id owner at 12, the u8 small
    // at 18.
    static_assert(player::state_bytes == 19);
    static_assert(player::layout[2].offset == 10 && player::layout[2].width == 2);
    static_assert(player::layout[3].offset == 12 && player::layout[3].width == 6);
    const auto initial = player::resolve_initial({});
    require(initial.has_value() && player::valid_initial(*initial));
    const auto native = player::bind_game(*initial);
    Both both{.native = native, .native_state = native.initial, .runtime = std::move(runtime)};
    both.runtime_state = both.runtime->initial();

    using namespace player;
    const auto field = [](std::uint32_t symbol) { return symbol - 1; };
    require(both.same() && both.value(field(state::field_small)) == 5 &&
            both.value(field(state::field_medium)) == 300 && both.value(field(state::field_large)) == 70'000);

    // Inputs in name order (large, medium, small). Values at each width's edges; one past its declared range fails
    // the event on both.
    require(both.event(operation_store, {{100'000}, {60'000, 2}, {200, 1}}));
    require(both.native_state[18] == 200 && both.native_state[10] == 0x60 && both.native_state[11] == 0xea);
    require(!both.event(operation_store, {{1}, {1, 2}, {201, 1}}));
    require(!both.event(operation_store, {{1}, {60'001, 2}, {1, 1}}));
    require(!both.event(operation_store, {{100'001}, {1, 2}, {1, 1}}));

    // Clamps stop at the declared bounds; an add past the u16 field's maximum fails the whole event.
    require(!both.event(operation_grow, {}));
    require(both.event(operation_store, {{90'000}, {500, 2}, {150, 1}}));
    require(both.event(operation_grow, {}));
    require(both.value(field(state::field_small)) == 200 && both.value(field(state::field_medium)) == 1'500 &&
            both.value(field(state::field_large)) == 10'000);

    // Device id guards: absent, is self, isNot an input; set from self and from an input. Ids are 6 bytes, the
    // device's MAC as an input.
    require(!both.event(operation_release, {}));
    require(both.event(operation_claim, {}));
    require(!both.event(operation_claim, {}));
    require(both.value(field(state::field_owner)) == 0x02'00'00'00'12'34);
    require(both.native_state[12] == 0x34 && both.native_state[17] == 0x02);
    require(!both.event(operation_visit, {{0x01'02'03'04'05'06, 6}}, 0x99));
    require(both.event(operation_visit, {{0x01'02'03'04'05'06, 6}}));
    require(!both.event(operation_visit, {{0x01'02'03'04'05'06, 6}}));
    require(both.value(field(state::field_host)) == 0x01'02'03'04'05'06);
    require(both.event(operation_release, {}));
    require(both.value(field(state::field_owner)) == 0 && both.value(field(state::field_large)) == 10'001);
    std::cout << "native and runtime agree on " << both.sequence << " events\n";

    payloads([&] {
        return bayou::load_class<bayou::SessionGame>(index, code, class_index, std::nullopt,
                                                     bayou::SessionGame::arena_bytes);
    });
}
