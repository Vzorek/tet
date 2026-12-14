#pragma once

#include "bricks/tet/game/js_game.hpp"

#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief What a render read from outside the device's own state, so that a later tick can tell whether any of it changed.
 *
 * It passes each read on to the reads it wraps and keeps the read and its answer. `changed` asks the same reads again
 * of what the device knows now: a value of the game it heard, a neighbor's advertised value, an aggregate over its
 * neighbors, an environment LVar, a neighbor entering or leaving range. A render reads its own state as well, which
 * `Node` compares itself (`Session::view`). Asking again costs as much as the render's reads did, no JS.
 */
class RenderReads final : public bayou::Reads {
  public:
    /// The reads of the next render, through `inner`: what this one read is forgotten.
    void begin(const bayou::Reads& inner) {
        m_inner = &inner;
        m_reads.clear();
    }

    void end() {
        m_inner = nullptr;
    }

    /// Whether any read of the last render answers otherwise from `now`.
    bool changed(const bayou::Reads& now) const {
        try {
            for (const auto& [read, answer] : m_reads) {
                if (read(now) != answer)
                    return true;
            }
        } catch (const std::exception&) {
            return true; // What it read can no longer be read: render, which tells.
        }

        return false;
    }

    std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
        return static_cast<std::uint32_t>(keep([=](const Reads& reads) { return Answer{reads.lvar(code, slot)}; }));
    }

    std::uint32_t neighborhood(bayou::Observation aggregate, std::uint32_t code,
                               const bayou::NeighborQuery& among) const override {
        return static_cast<std::uint32_t>(
            keep([=](const Reads& reads) { return Answer{reads.neighborhood(aggregate, code, among)}; }));
    }

    DeviceId neighbor(const bayou::NeighborQuery& query) const override {
        return keep([=](const Reads& reads) { return Answer{reads.neighbor(query)}; });
    }

    std::uint64_t neighbor_value(DeviceId owner, std::uint32_t code, std::uint32_t absent) const override {
        return keep([=](const Reads& reads) { return Answer{reads.neighbor_value(owner, code, absent)}; });
    }

    std::optional<std::uint32_t> heard(DeviceId owner) const override {
        return unwrap(keep([=](const Reads& reads) { return wrap(reads.heard(owner)); }));
    }

    std::optional<std::uint32_t> heard(bayou::Observation aggregate, std::uint32_t code,
                                       const bayou::NeighborQuery& among) const override {
        return unwrap(keep([=](const Reads& reads) { return wrap(reads.heard(aggregate, code, among)); }));
    }

    std::optional<std::int32_t> shared(std::uint32_t slot) const override {
        const auto answer = keep([=](const Reads& reads) {
            const auto value = reads.shared(slot);
            return value ? Answer{static_cast<std::uint32_t>(*value)} | Answer{1} << 32 : Answer{0};
        });
        return answer >> 32 ? std::optional(static_cast<std::int32_t>(static_cast<std::uint32_t>(answer)))
                            : std::nullopt;
    }

    std::uint32_t physical(std::uint32_t index) const override {
        return static_cast<std::uint32_t>(keep([=](const Reads& reads) { return Answer{reads.physical(index)}; }));
    }

  private:
    /// A read's answer, in 64 bits: a 32-bit value with bit 32 set when present.
    using Answer = std::uint64_t;
    using Read = std::function<Answer(const Reads&)>;

    static Answer wrap(std::optional<std::uint32_t> value) {
        return value ? Answer{*value} | Answer{1} << 32 : 0;
    }

    static std::optional<std::uint32_t> unwrap(Answer answer) {
        return answer >> 32 ? std::optional(static_cast<std::uint32_t>(answer)) : std::nullopt;
    }

    /// Asks `read` of the wrapped reads, and keeps it with its answer.
    Answer keep(Read read) const {
        const auto answer = read(*m_inner);
        m_reads.emplace_back(std::move(read), answer);
        return answer;
    }

    const bayou::Reads* m_inner = nullptr;
    mutable std::vector<std::pair<Read, Answer>> m_reads;
};

} // namespace bricks::tet::partial
