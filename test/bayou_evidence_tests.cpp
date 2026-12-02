#include "bricks/tet/bayou/evidence.hpp"

#include <array>

namespace {
namespace bayou = bricks::tet::bayou;
using bayou::check_receipt_evidence;
using bayou::ReceiptReference;
using bayou::ReceiptStatus;

constexpr std::array observations{ReceiptReference{.owner = 12, .sequence = 4},
                                  ReceiptReference{.owner = 23, .sequence = 8}};

constexpr bool ready_requires_each_owner() {
    const auto frontier = [](std::uint32_t owner) -> std::optional<std::uint32_t> {
        if (owner == 0)
            return 1;

        if (owner == 12)
            return 4;

        if (owner == 23)
            return 9;

        return std::nullopt;
    };
    const std::array zero_owner{ReceiptReference{.owner = 0, .sequence = 1}};
    const std::array unknown_owner{ReceiptReference{.owner = 34, .sequence = 1}};
    return check_receipt_evidence({}, frontier) == ReceiptStatus::Ready &&
           check_receipt_evidence(observations, frontier) == ReceiptStatus::Ready &&
           check_receipt_evidence(zero_owner, frontier) == ReceiptStatus::Ready &&
           check_receipt_evidence(unknown_owner, frontier) == ReceiptStatus::Missing;
}

constexpr bool high_sequence_cannot_cover_gap() {
    // Owner 23 has already sent sequence 8, with sequence 7 still missing.
    auto contiguous = 6u;
    const auto frontier = [&](std::uint32_t owner) { return owner == 12 ? 4u : contiguous; };
    if (check_receipt_evidence(observations, frontier) != ReceiptStatus::Missing)
        return false;

    contiguous = 8;
    return check_receipt_evidence(observations, frontier) == ReceiptStatus::Ready;
}

constexpr bool malformed_reference_stays_invalid() {
    const auto frontier = [](std::uint32_t) -> std::optional<std::uint32_t> { return std::nullopt; };
    const std::array zero_sequence{ReceiptReference{.owner = 12, .sequence = 4},
                                   ReceiptReference{.owner = 23, .sequence = 0}};
    std::array<ReceiptReference, bayou::max_receipt_references + 1> oversized{};
    oversized.fill({.owner = 12, .sequence = 1});
    return check_receipt_evidence(oversized, frontier) == ReceiptStatus::Invalid &&
           check_receipt_evidence(zero_sequence, frontier) == ReceiptStatus::Invalid;
}

static_assert(ready_requires_each_owner());
static_assert(high_sequence_cannot_cover_gap());
static_assert(malformed_reference_stays_invalid());
} // namespace

int main() {}
