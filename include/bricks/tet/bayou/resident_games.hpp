#pragma once

#include "bricks/tet/bayou/js_game.hpp"

#include <memory>

namespace bricks::tet::bayou {

/** Full-root memory policy. Arena bytes exclude native histories and journals. */
struct ResidentGameLimits {
    std::size_t class_arena_bytes;
    std::size_t total_arena_bytes;
};

/**
 * One resident runtime per class in the selected package, shared by every owner
 * of that class. No per-player JS engine or class eviction. The full root chooses
 * platform limits explicitly; gameplay devices can use JsGame directly.
 *
 * Class callbacks are serialized. This catalog must outlive all its replicas.
 * It owns code only, never per-owner setup, histories, or archive storage.
 */
template <class Game = JsGame<>, std::size_t Classes = 32> class ResidentGames {
  public:
    ResidentGames(const Package& package, std::string_view hardware, ResidentGameLimits limits) {
        if (package.execution != Package::Execution::BayouJs || package.classes.empty() ||
            package.classes.size() > Classes || limits.class_arena_bytes == 0 ||
            package.classes.size() > limits.total_arena_bytes / limits.class_arena_bytes)
            throw std::runtime_error("resident class package exceeds root memory profile or uses an unsupported ABI");

        for (const auto& device_class : package.classes) {
            m_classes[m_size] = std::make_unique<Game>(package, device_class.name, hardware, limits.class_arena_bytes);
            ++m_size;
        }

        m_arena_bytes = m_size * limits.class_arena_bytes;
    }

    Game& at(std::uint32_t class_id) const {
        if (class_id == 0 || class_id > m_size)
            throw std::runtime_error("unknown resident class code");

        return *m_classes[class_id - 1];
    }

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
