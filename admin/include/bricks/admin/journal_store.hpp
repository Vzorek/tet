#pragma once
#include "bricks/admin/store.hpp"
#include <optional>
namespace bricks::admin {
class Slots {
  public:
    virtual ~Slots() = default;
    virtual std::optional<std::string> read(unsigned slot) = 0;
    // Return only after flush/sync; throws on an uncertain or failed write.
    virtual void write(unsigned slot, std::string_view bytes) = 0;
};
// Two generation/checksum slots; never overwrites the last valid generation.
// A single serialized owner must hold the mounted volume for the store's lifetime.
class JournalStore final : public Store {
    Slots& slots_;

  public:
    explicit JournalStore(Slots& slots) : slots_(slots) {}
    Result transact(std::string_view command) override;
};
// ESP VFS/FAT-compatible stdio adapter. Directory must already exist on a mounted volume.
class FileSlots final : public Slots {
    std::string directory_;

  public:
    explicit FileSlots(std::string directory) : directory_(std::move(directory)) {}
    std::optional<std::string> read(unsigned slot) override;
    void write(unsigned slot, std::string_view bytes) override;
};
} // namespace bricks::admin
