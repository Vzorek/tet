#pragma once

#include "bricks/tet/bayou/js_game.hpp"

#include <bitset>
#include <memory>

namespace bricks::tet::bayou {

/** Full-root memory policy. Arena bytes exclude native histories and journals. */
struct LoadedGameLimits {
    std::size_t class_arena_bytes;
    std::size_t total_arena_bytes;
};

/**
 * One loaded runtime per class in the selected package, shared by every owner
 * of that class. No per-device JS engine or class eviction. The full root chooses
 * platform limits explicitly; gameplay devices can use JsGame directly.
 *
 * Loaded runtimes hold class logic only, never a device adapter: the root replays
 * other owners' recorded events and runs only generated code. A root that plays
 * a part itself loads that class again with its device adapter (see tet/docs/runtime.md).
 *
 * Class callbacks are serialized. This catalog must outlive all its replicas.
 * It owns code only, never per-owner setup, histories, or archive storage.
 */
template <class Game = JsGame<>, std::size_t Classes = 32> class LoadedGames {
  public:
    using Selection = std::bitset<Classes>;

    /**
     * @param selected Classes to load, by index; all of them by default. Others are not loaded.
     * @throws std::runtime_error If the selected classes exceed the limits, or their logic fails to load.
     */
    LoadedGames(const PackageIndex& package, const PackageCode& code, LoadedGameLimits limits,
                Selection selected = Selection().set()) {
        if (package.classes.empty() || package.classes.size() > Classes || limits.class_arena_bytes == 0)
            throw std::runtime_error("loaded class package exceeds root memory profile");

        std::size_t count = 0;

        for (std::size_t i = 0; i < package.classes.size(); ++i)
            count += selected[i];

        if (count > limits.total_arena_bytes / limits.class_arena_bytes)
            throw std::runtime_error("loaded class package exceeds root memory profile");

        for (std::size_t i = 0; i < package.classes.size(); ++i) {
            if (!selected[i])
                continue;

            m_classes[i] = load_class<Game>(package, code, i, std::nullopt, limits.class_arena_bytes);
            ++m_size;
        }

        m_arena_bytes = m_size * limits.class_arena_bytes;
    }

    Game& at(std::uint32_t class_id) const {
        if (class_id == 0 || class_id > Classes || !m_classes[class_id - 1])
            throw std::runtime_error("unknown loaded class code");

        return *m_classes[class_id - 1];
    }

    bool contains(std::uint32_t class_id) const {
        return class_id != 0 && class_id <= Classes && m_classes[class_id - 1];
    }

    /// Loaded classes.
    std::size_t size() const {
        return m_size;
    }

    std::size_t arena_bytes() const {
        return m_arena_bytes;
    }

  private:
    std::array<std::unique_ptr<Game>, Classes> m_classes{};
    std::size_t m_size = 0;
    std::size_t m_arena_bytes = 0;
};

} // namespace bricks::tet::bayou
