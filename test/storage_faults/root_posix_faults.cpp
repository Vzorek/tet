#include "bricks/tet/bayou/root_archive.hpp"

#include <array>
#include <cassert>
#include <cstdlib>

namespace {

namespace bayou = bricks::tet::bayou;
int pwrite_fault = -1;
int fsync_fault = -1;
int truncate_fault = -1;
std::size_t written_prefix = 0;

} // namespace

extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" int __real_fsync(int);
extern "C" int __real_ftruncate(int, off_t);

extern "C" ssize_t __wrap_pwrite(int fd, const void* input, size_t count, off_t offset) {
    if (pwrite_fault >= 0 && pwrite_fault-- == 0) {
        const auto prefix = std::min(count, written_prefix);
        if (prefix != 0 && __real_pwrite(fd, input, prefix, offset) != static_cast<ssize_t>(prefix))
            std::abort();

        errno = EIO;
        return -1;
    }

    return __real_pwrite(fd, input, count, offset);
}

extern "C" int __wrap_fsync(int fd) {
    if (fsync_fault >= 0 && fsync_fault-- == 0) {
        errno = EIO;
        return -1;
    }

    return __real_fsync(fd);
}

extern "C" int __wrap_ftruncate(int fd, off_t size) {
    if (truncate_fault >= 0 && truncate_fault-- == 0) {
        errno = EIO;
        return -1;
    }

    return __real_ftruncate(fd, size);
}

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;

    auto directory = (std::filesystem::path(argv[1]) / "archive-faults-XXXXXX").string();
    if (::mkdtemp(directory.data()) == nullptr)
        return 2;

    const auto path = std::filesystem::path(directory) / "archive";
    constexpr std::array<std::uint8_t, 4> op{1, 2, 3, 4};
    constexpr std::array<std::uint8_t, 5> next{5, 6, 7, 8, 9};
    fsync_fault = 0;
    try {
        bayou::RootArchiveFile file(path);
        assert(false);
    } catch (const std::system_error&) {
    }

    for (int fault = 0; fault < 5; ++fault) {
        for (written_prefix = 0; written_prefix <= 20; ++written_prefix) {
            std::filesystem::remove(path);
            std::uintmax_t prior_size = 0;
            {
                bayou::RootArchiveFile file(path);
                bayou::RootArchive archive(file, {64, 64});
                archive.recover([](bool, auto) {});
                archive.append(op);
                prior_size = std::filesystem::file_size(path);
                if (fault < 3)
                    pwrite_fault = fault;
                else
                    fsync_fault = fault - 3;

                try {
                    archive.append(next);
                    assert(false);
                } catch (const std::system_error&) {
                }

                try {
                    archive.append(next);
                    assert(false);
                } catch (const std::runtime_error&) {
                }
            }

            if (std::filesystem::file_size(path) > prior_size && written_prefix == 1 && fault < 4) {
                bayou::RootArchiveFile file(path);
                bayou::RootArchive archive(file, {64, 64});
                truncate_fault = 0;
                try {
                    archive.recover([](bool, auto) { assert(false); });
                    assert(false);
                } catch (const std::system_error&) {
                }
            }

            {
                bayou::RootArchiveFile file(path);
                bayou::RootArchive archive(file, {64, 64});
                const unsigned expected = fault == 4 || (fault == 2 && written_prefix >= 8) ? 2 : 1;
                unsigned visited = 0;
                archive.recover([&](bool checkpoint, auto bytes) {
                    assert(!checkpoint);
                    assert(visited == 0 ? std::ranges::equal(bytes, op) : std::ranges::equal(bytes, next));
                    ++visited;
                });
                assert(visited == expected);
                if (expected == 1)
                    archive.append(next);
            }
        }
    }

    std::filesystem::remove_all(directory);
}
