#include "bricks/admin/computer_root.hpp"
#include "bricks/admin/serial_root.hpp"
#include "../../computer/computer_root.hpp"
#include <cerrno>
#include <poll.h>
#include <unistd.h>
namespace bricks::admin {
namespace {
class SerialPort final : public ComputerRootConsole::Port {
  public:
    explicit SerialPort(std::string path) : path_(std::move(path)) {}
    ~SerialPort() override {
        close();
    }

    bool open() override {
        try {
            fd_ = open_serial(path_);
        } catch (const std::exception&) {
            fd_ = -1;
        }

        return fd_ >= 0;
    }

    int read(char* buffer, std::size_t size) override {
        const auto n = ::read(fd_, buffer, size);
        if (n > 0)
            return static_cast<int>(n);

        // Unplugged, the port reads as ended or failed.
        return n < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
    }

    bool write(std::string_view bytes) override {
        for (std::size_t done = 0; done < bytes.size();) {
            pollfd p{fd_, POLLOUT, 0};
            if (::poll(&p, 1, 200) <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL)))
                return false;

            const auto n = ::write(fd_, bytes.data() + done, bytes.size() - done);
            if (n < 0 && (errno == EAGAIN || errno == EINTR))
                continue;

            if (n <= 0)
                return false;

            done += static_cast<std::size_t>(n);
        }

        return true;
    }

    void close() override {
        close_serial(fd_);
        fd_ = -1;
    }

  private:
    std::string path_;
    int fd_ = -1;
};

class TransferPort final : public ComputerRootConsole::Port {
  public:
    using Transfer = std::function<int(bool, std::uint8_t*, std::size_t, int)>;
    explicit TransferPort(Transfer transfer) : transfer_(std::move(transfer)) {}

    bool open() override {
        return true;
    }

    // A transfer that times out and one that fails look alike: a board that is gone stops answering the heartbeat.
    int read(char* buffer, std::size_t size) override {
        const auto n = transfer_(false, reinterpret_cast<std::uint8_t*>(buffer), size, 1);
        return n > 0 ? n : 0;
    }

    bool write(std::string_view bytes) override {
        std::string out(bytes);
        for (std::size_t done = 0; done < out.size();) {
            const auto n = transfer_(true, reinterpret_cast<std::uint8_t*>(out.data() + done), out.size() - done, 200);
            if (n <= 0)
                return false;

            done += static_cast<std::size_t>(n);
        }

        return true;
    }

    void close() override {}

  private:
    Transfer transfer_;
};
} // namespace

std::unique_ptr<ComputerRootConsole::Port> ComputerRootConsole::serial(std::string path) {
    return std::make_unique<SerialPort>(std::move(path));
}

std::unique_ptr<ComputerRootConsole::Port>
ComputerRootConsole::transfer(std::function<int(bool, std::uint8_t*, std::size_t, int)> transfer) {
    return std::make_unique<TransferPort>(std::move(transfer));
}

ComputerRootConsole::ComputerRootConsole(std::unique_ptr<Port> port, std::filesystem::path directory)
    : port_(std::move(port)) {
    root_ = std::make_unique<tet::computer::ComputerRoot>(
        tet::computer::ComputerRoot::Config{.directory = std::move(directory)},
        [this](std::string_view line) { return write(line); });
    thread_ = std::thread([this] { run(); });
}

ComputerRootConsole::~ComputerRootConsole() {
    stop_ = true;
    thread_.join();
    if (open_)
        port_->close();
}

std::uint64_t ComputerRootConsole::now() const {
    // From 1, as a board's clock after boot.
    return 1 + static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - start_)
                                              .count());
}

std::string ComputerRootConsole::exchange(std::string_view command) {
    std::vector<std::string> lines;
    return listing(command, lines);
}

std::string ComputerRootConsole::listing(std::string_view command, std::vector<std::string>& lines) {
    std::string text;
    {
        std::lock_guard lock(mutex_);
        text = root_->answer(std::string(command), now());
    }

    std::size_t start = 0;
    for (std::size_t end; (end = text.find('\n', start)) != std::string::npos; start = end + 1)
        if (lines.size() < max_listing_lines)
            lines.push_back(text.substr(start, end - start));

    return text.substr(start);
}

bool ComputerRootConsole::write(std::string_view line) {
    if (!open_)
        return false;

    std::string out(line);
    out += '\n';
    if (port_->write(out))
        return true;

    port_->close();
    open_ = false;
    return false;
}

void ComputerRootConsole::run() {
    std::uint64_t next_open = 0;
    while (!stop_) {
        {
            std::lock_guard lock(mutex_);
            if (!open_ && now() >= next_open) {
                next_open = now() + 1000;
                open_ = port_->open();
            }

            while (open_) {
                char buffer[4096];
                const auto n = port_->read(buffer, sizeof buffer);
                if (n > 0) {
                    root_->feed(std::string_view(buffer, static_cast<std::size_t>(n)), now());
                    continue;
                }

                if (n < 0) {
                    port_->close();
                    open_ = false;
                    root_->lost();
                }

                break;
            }

            root_->poll(now());
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}
} // namespace bricks::admin
