#include "bricks/admin/store.hpp"
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <stdexcept>
namespace bricks::admin {
FileStore::FileStore(std::string path) : directory(std::move(path)) {
    std::filesystem::create_directories(directory);
    lock_fd = open((directory + "/workspace.lock").c_str(), O_CREAT | O_RDWR, 0600);
    if (lock_fd < 0)
        throw std::runtime_error("Cannot open workspace lock");

    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        close(lock_fd);
        lock_fd = -1;
        throw std::runtime_error("Workspace is already open by another service");
    }
}

FileStore::~FileStore() {
    if (lock_fd >= 0)
        close(lock_fd);
}

Result FileStore::transact(std::string_view command) {
    try {
        std::string snapshot;
        auto path = directory + "/workspace.bin";
        if (std::filesystem::exists(path)) {
            if (std::filesystem::file_size(path) > snapshot_limit)
                throw std::runtime_error("Workspace too large");

            std::ifstream in(path, std::ios::binary);
            if (!in)
                throw std::runtime_error("Cannot read workspace");

            snapshot.assign(std::istreambuf_iterator<char>(in), {});
            if (in.bad() || snapshot.empty())
                throw std::runtime_error("Unreadable or empty persisted workspace");
        }

        auto result = execute(snapshot, command);
        if (result.status != 200 || !result.changed)
            return result;

        auto temporary = path + ".tmp";
        int fd = open(temporary.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW, 0600);
        if (fd < 0)
            throw std::runtime_error("Cannot stage workspace");

        bool ok = true;
        std::size_t offset = 0;
        while (offset < result.snapshot.size()) {
            auto n = write(fd, result.snapshot.data() + offset, result.snapshot.size() - offset);
            if (n <= 0) {
                ok = false;
                break;
            }

            offset += n;
        }

        if (fsync(fd) != 0)
            ok = false;

        if (close(fd) != 0)
            ok = false;

        if (!ok || rename(temporary.c_str(), path.c_str()) != 0) {
            unlink(temporary.c_str());
            throw std::runtime_error("Workspace commit failed");
        }

        int dir = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
        if (dir < 0)
            throw std::runtime_error("Commit durability uncertain; reload before retrying");

        auto sync = fsync(dir);
        close(dir);
        if (sync != 0)
            throw std::runtime_error("Commit durability uncertain; reload before retrying");

        result.snapshot.clear();
        return result;
    } catch (const std::exception& e) {
        Result r;
        r.status = 503;
        r.error = e.what();
        return r;
    }
}
} // namespace bricks::admin
