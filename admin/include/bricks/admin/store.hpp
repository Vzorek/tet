#pragma once
#include "bricks/admin/core.hpp"
#include <functional>
namespace bricks::admin {
/// Serialized transaction over a whole bounded workspace. Implementations must not publish
/// a successful mutation before commit. No implicit empty state on storage/read corruption.
class Store {
  public:
    virtual ~Store() = default;
    virtual Result transact(std::string_view command) = 0;
};
/// POSIX adapter. Holds an exclusive process lock until destruction, writes a sibling temporary
/// snapshot, fsyncs it, atomically renames it and fsyncs the containing directory.
class FileStore final : public Store {
    std::string directory;
    int lock_fd = -1;

  public:
    explicit FileStore(std::string path);
    ~FileStore() override;
    FileStore(const FileStore&) = delete;
    FileStore& operator=(const FileStore&) = delete;
    Result transact(std::string_view command) override;
};
} // namespace bricks::admin
