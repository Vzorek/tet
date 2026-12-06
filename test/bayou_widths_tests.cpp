#include "game.hpp"

#include "bricks/tet/bayou/js_game.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "support/runtime_packages.hpp"

#include <algorithm>
#include <cstdlib>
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

    /// Event `code` with `inputs` from the device whose id is `self`, on both; whether both took it, and they agree.
    bool event(std::uint32_t code, std::initializer_list<std::uint32_t> inputs,
               bricks::tet::DeviceId self = 0x02'00'00'00'12'34) {
        bayou::SessionGame::Payload payload{code};
        std::copy(inputs.begin(), inputs.end(), payload.begin() + 1);
        const bayou::ExecutionContext context{
            .id = {.origin = 1, .sequence = ++sequence}, .origin_identity = self, .owner_identity = self};
        auto application = runtime->application();
        const auto native_took = native.check(native_state, code, context, payload);
        const auto runtime_took = application.check(runtime_state, payload, context);
        require(native_took == runtime_took);

        if (native_took) {
            require(native.apply(native_state, code, context, payload));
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
    require(both.event(operation_store, {100'000, 60'000, 200}));
    require(both.native_state[18] == 200 && both.native_state[10] == 0x60 && both.native_state[11] == 0xea);
    require(!both.event(operation_store, {1, 1, 201}));
    require(!both.event(operation_store, {1, 60'001, 1}));
    require(!both.event(operation_store, {100'001, 1, 1}));

    // Clamps stop at the declared bounds; an add past the u16 field's maximum fails the whole event.
    require(!both.event(operation_grow, {}));
    require(both.event(operation_store, {90'000, 500, 150}));
    require(both.event(operation_grow, {}));
    require(both.value(field(state::field_small)) == 200 && both.value(field(state::field_medium)) == 1'500 &&
            both.value(field(state::field_large)) == 10'000);

    // Device id guards: absent, is self, isNot an input; set from self and from an input. Ids are 6 bytes: the
    // device's MAC, and an input as two words, its low 32 bits then its high 16.
    require(!both.event(operation_release, {}));
    require(both.event(operation_claim, {}));
    require(!both.event(operation_claim, {}));
    require(both.value(field(state::field_owner)) == 0x02'00'00'00'12'34);
    require(both.native_state[12] == 0x34 && both.native_state[17] == 0x02);
    require(!both.event(operation_visit, {0x03'04'05'06, 0x01'02}, 0x99));
    require(both.event(operation_visit, {0x03'04'05'06, 0x01'02}));
    require(!both.event(operation_visit, {0x03'04'05'06, 0x01'02}));
    require(both.value(field(state::field_host)) == 0x01'02'03'04'05'06);
    require(!both.event(operation_visit, {0, 0x1'00'00}));
    require(both.event(operation_release, {}));
    require(both.value(field(state::field_owner)) == 0 && both.value(field(state::field_large)) == 10'001);
    std::cout << "native and runtime agree on " << both.sequence << " events\n";
}
