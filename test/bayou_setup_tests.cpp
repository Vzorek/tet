#include "bricks/tet/game/setup.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>

namespace {

namespace bayou = bricks::tet::bayou;
using bayou::InitKind;

constexpr auto max_word = std::numeric_limits<std::uint32_t>::max();
constexpr std::array row{bayou::SetupEntry{.key = 99, .value = 2}, bayou::SetupEntry{.key = 11, .value = 25}};
constexpr bayou::SetupContext context{.mac = {1, 2, 3, 4, 5, 6}, .session_seed = 42, .row = row};
constexpr std::array fields{
    bayou::SetupField{
        .code = 12, .bounds = {.min = 5, .max = 15}, .initializer = {.kind = InitKind::Literal, .first = 15}},
    bayou::SetupField{
        .code = 17, .bounds = {}, .initializer = {.kind = InitKind::Random, .first = 0, .last = max_word}},
    bayou::SetupField{.code = 20,
                      .bounds = {.min = 3, .max = 25},
                      .initializer = {.kind = InitKind::Random, .first = 10, .last = 20}},
    bayou::SetupField{
        .code = 24, .bounds = {.min = 11, .max = 25}, .initializer = {.kind = InitKind::Bundle, .first = 11}},
    bayou::SetupField{.code = 29,
                      .bounds = {.min = max_word, .max = max_word},
                      .initializer = {.kind = InitKind::Random, .first = max_word, .last = max_word}},
};
static_assert(bayou::valid_setup(fields));

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

constexpr bool resolves_known_values() {
    std::array<std::uint32_t, fields.size()> values{};
    return bayou::resolve_setup(fields, context, values) &&
           values == decltype(values){15, 0x1120bcbfu, 10, 25, max_word};
}

static_assert(resolves_known_values());

// An event's random draws (docs/compiler.md): fixed vectors, as the key order and the mixing must stay the same for
// a history to replay.
constexpr bayou::ExecutionContext draw{.id = {.origin = 1, .sequence = 1}, .timestamp = 7, .epoch = 42, .origin_identity = 102};
constexpr std::uint32_t drawn(std::uint32_t event, std::uint32_t capture, std::uint32_t element, std::uint32_t min,
                              std::uint32_t max, bayou::ExecutionContext at = draw) {
    return bayou::detail::bounded_capture(bayou::detail::capture_word(at, event, capture, element), min, max);
}
static_assert(drawn(10, 12, 0, 0, max_word) == 0xff3e2d3eu);
static_assert(drawn(11, 12, 0, 0, max_word) == 0x888758f0u);
static_assert(drawn(10, 22, 0, 10, 20) == 10 && drawn(10, 22, 1, 10, 20) == 11 && drawn(10, 22, 2, 10, 20) == 14);
static_assert(drawn(10, 32, 0, 1, 1) == 1);
static_assert(bayou::detail::bounded_capture(0, 0, max_word) == 0);
static_assert(bayou::detail::bounded_capture(max_word, 0, max_word) == max_word);
static_assert(bayou::detail::bounded_capture(max_word, 3, 5) == 5);
// The clock and the replay reason leave a draw unchanged; the sequence, the epoch and the origin change it.
static_assert(drawn(10, 12, 0, 0, max_word, {.id = {.origin = 0, .sequence = 1}, .timestamp = 300, .late = true,
                                             .reason = bayou::Reason::Late, .epoch = 42, .origin_identity = 102}) ==
              drawn(10, 12, 0, 0, max_word));
static_assert(drawn(10, 12, 0, 0, max_word, {.id = {.origin = 1, .sequence = 2}, .epoch = 42, .origin_identity = 102}) !=
              drawn(10, 12, 0, 0, max_word));
static_assert(drawn(10, 12, 0, 0, max_word, {.id = {.origin = 1, .sequence = 1}, .epoch = 43, .origin_identity = 102}) !=
              drawn(10, 12, 0, 0, max_word));
static_assert(drawn(10, 12, 0, 0, max_word, {.id = {.origin = 1, .sequence = 1}, .epoch = 42, .origin_identity = 103}) !=
              drawn(10, 12, 0, 0, max_word));

void stable_random_identity() {
    constexpr std::array reordered{fields[3], fields[1], fields[0], fields[4], fields[2]};
    std::array<std::uint32_t, reordered.size()> values{};
    require(bayou::resolve_setup(reordered, context, values) &&
                values == decltype(values){25, 0x1120bcbfu, 15, max_word, 10},
            "field order does not affect random draws");
    for (std::size_t i = 0; i < context.mac.size(); ++i) {
        auto changed = context;
        changed.mac[i] ^= 0x80;
        require(bayou::resolve_setup(reordered, changed, values) && values[1] != 0x1120bcbfu,
                "every MAC byte affects the random draw");
    }

    auto changed = context;
    changed.session_seed ^= 0x80000000u;
    require(bayou::resolve_setup(reordered, changed, values) && values[1] != 0x1120bcbfu,
            "the session seed affects the random draw");
    std::array other_field{fields[1]};
    other_field[0].code++;
    require(bayou::resolve_setup(other_field, context, std::span{values}.first(1)) && values[0] != 0x1120bcbfu,
            "the field code affects the random draw");
}

void failures_preserve_output() {
    constexpr std::array duplicate_row{row[0], row[0], row[1]};
    constexpr std::array out_of_range_row{bayou::SetupEntry{.key = 11, .value = 26}};
    constexpr std::array<bayou::SetupEntry, bayou::max_setup_entries + 1> too_many_entries{};
    constexpr std::array<bayou::SetupField, bayou::max_setup_fields + 1> too_many_fields{};
    const std::array<std::uint32_t, fields.size()> unchanged{20, 21, 22, 23, 24};
    auto values = unchanged;
    auto wrong_context = context;
    for (const auto invalid_row :
         {std::span<const bayou::SetupEntry>{}, std::span<const bayou::SetupEntry>{duplicate_row},
          std::span<const bayou::SetupEntry>{out_of_range_row}, std::span<const bayou::SetupEntry>{too_many_entries}}) {
        wrong_context.row = invalid_row;
        require(!bayou::resolve_setup(fields, wrong_context, values) && values == unchanged,
                "invalid bundle rows leave output unchanged");
    }

    auto invalid_fields = fields;
    for (const auto invalid_field : {
             fields[0],
             bayou::SetupField{
                 .code = 17, .bounds = {.min = 15, .max = 5}, .initializer = {.kind = InitKind::Literal, .first = 10}},
             bayou::SetupField{
                 .code = 17, .bounds = {.min = 5, .max = 15}, .initializer = {.kind = InitKind::Literal, .first = 16}},
             bayou::SetupField{.code = 17,
                               .bounds = {.min = 5, .max = 15},
                               .initializer = {.kind = InitKind::Random, .first = 15, .last = 14}},
             bayou::SetupField{.code = 17,
                               .bounds = {.min = 5, .max = 15},
                               .initializer = {.kind = InitKind::Random, .first = 4, .last = 15}},
             bayou::SetupField{.code = 17,
                               .bounds = {.min = 5, .max = 15},
                               .initializer = {.kind = InitKind::Random, .first = 5, .last = 16}},
             bayou::SetupField{.code = 17, .bounds = {}, .initializer = {.kind = static_cast<InitKind>(99)}},
         }) {
        invalid_fields[1] = invalid_field;
        require(!bayou::valid_setup(invalid_fields) && !bayou::resolve_setup(invalid_fields, context, values) &&
                    values == unchanged,
                "invalid field descriptors leave output unchanged");
    }

    require(!bayou::valid_setup(too_many_fields), "field count is bounded");
    require(!bayou::resolve_setup(fields, context, std::span{values}.first(fields.size() - 1)) && values == unchanged,
            "the caller supplies exactly one output slot per field");
}

} // namespace

int main() {
    stable_random_identity();
    failures_preserve_output();
}
