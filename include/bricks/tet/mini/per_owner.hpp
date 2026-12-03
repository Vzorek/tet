#pragma once

#include "bricks/tet/mini/frames.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace bricks::tet::mini {

/**
 * @brief A value per owner id (1 to `max_owner`), in fixed blocks of 64 owners allocated as owners first appear.
 *
 * Owner ids are below 16,384, so a block's place is the id divided by 64: lookup is two array reads, a block never
 * moves once allocated, and memory follows the owners actually heard instead of a declared worst case. A default `T`
 * means "none". A failed block allocation throws `std::bad_alloc`, which stops the run with `Error::Memory`. See
 * tet/docs/mini-root-games.md.
 */
template <class T> class PerOwner {
  public:
    static constexpr std::size_t block_owners = 64;

    /// The value of `owner`, or a default `T`.
    T get(std::uint32_t owner) const {
        if (owner > max_owner)
            return T{};

        const auto& block = m_blocks[owner / block_owners];
        return block ? (*block)[owner % block_owners] : T{};
    }

    /// The value of `owner`, allocating its block if needed. @throws std::bad_alloc If the block cannot be allocated.
    T& at(std::uint32_t owner) {
        auto& block = m_blocks.at(owner / block_owners);

        if (!block)
            block = std::make_unique<Block>();

        return (*block)[owner % block_owners];
    }

    /// Forgets every owner and frees every block.
    void clear() {
        for (auto& block : m_blocks)
            block.reset();
    }

    /// Calls `visit(owner, value)` for every owner whose value is not the default, in owner order.
    template <class Visit> void each(Visit&& visit) const {
        for (std::size_t b = 0; b < m_blocks.size(); ++b) {
            if (!m_blocks[b])
                continue;

            for (std::size_t i = 0; i < block_owners; ++i) {
                if ((*m_blocks[b])[i] != T{})
                    visit(static_cast<std::uint32_t>(b * block_owners + i), (*m_blocks[b])[i]);
            }
        }
    }

  private:
    using Block = std::array<T, block_owners>;

    std::array<std::unique_ptr<Block>, (max_owner + block_owners) / block_owners> m_blocks{};
};

} // namespace bricks::tet::mini
