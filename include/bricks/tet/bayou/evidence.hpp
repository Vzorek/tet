#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace bricks::tet::bayou {

struct ReceiptReference {
    std::uint32_t owner;
    std::uint32_t sequence;
};

enum class ReceiptStatus : std::uint8_t { Ready, Missing, Invalid };

// Each reference uses two of the owner link's 24 recorded input words.
inline constexpr std::size_t max_receipt_references = 12;

/**
 * Check the bounded references extracted by the application's payload schema.
 * The lookup returns the largest contiguous sequence received for that owner
 * in the current epoch, or nullopt if the owner is currently untracked.
 * Receiving a higher sequence with gaps cannot advance this frontier.
 *
 * The caller validates application constraints such as future self-references.
 * Ready establishes receipt of the referenced prefix. The observed value in
 * the payload remains the submitter's recorded observation.
 */
template <class ContiguousReceived>
constexpr ReceiptStatus check_receipt_evidence(std::span<const ReceiptReference> references,
                                               ContiguousReceived&& contiguous_received) {
    if (references.size() > max_receipt_references)
        return ReceiptStatus::Invalid;

    auto status = ReceiptStatus::Ready;
    for (const auto& reference : references) {
        if (reference.sequence == 0)
            return ReceiptStatus::Invalid;

        const std::optional<std::uint32_t> frontier = contiguous_received(reference.owner);
        if (!frontier || *frontier < reference.sequence)
            status = ReceiptStatus::Missing;
    }

    return status;
}

} // namespace bricks::tet::bayou
