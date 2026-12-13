#include "bricks/admin/server.hpp"
#include <filesystem>
#include <sys/select.h>
#include "bricks/admin/root.hpp"
#include "bricks/admin/serial_root.hpp"
#include <memory>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <deque>
#include <sstream>
#include <stdexcept>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
namespace {
void send_response(int fd, int status, std::string_view body, std::string_view type = "application/json") {
    std::string data = "HTTP/1.1 " + std::to_string(status) + " Response\r\nContent-Type: " + std::string(type) +
                       "\r\nContent-Length: " + std::to_string(body.size()) +
                       (status == 401 ? "\r\nWWW-Authenticate: Basic realm=\"Tet organizer\"" : "") +
                       "\r\nCross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Embedder-Policy: require-corp"
                       "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n" +
                       std::string(body);
    std::size_t sent = 0;
    while (sent < data.size()) {
        auto n = send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0)
            return;

        sent += n;
    }
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Missing web asset");

    return {std::istreambuf_iterator<char>(in), {}};
}

// Stream large Studio compiler/Wasm assets without buffering them in ESP RAM.
void send_asset(int fd, const std::string& path, const std::string& type) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input || input.tellg() < 0) {
        send_response(fd, 404, "{}");
        return;
    }

    const auto length = input.tellg();
    input.seekg(0);
    const std::string header =
        "HTTP/1.1 200 OK\r\nContent-Type: " + type +
        "\r\nContent-Length: " + std::to_string(static_cast<long long>(length)) +
        "\r\nCross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Embedder-Policy: require-corp"
        "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n";
    const auto write = [fd](const char* bytes, std::size_t count) {
        while (count) {
            const auto sent = send(fd, bytes, count, MSG_NOSIGNAL);
            if (sent <= 0)
                return false;

            bytes += sent;
            count -= sent;
        }

        return true;
    };
    if (!write(header.data(), header.size()))
        return;

    char chunk[4096];
    while (input) {
        input.read(chunk, sizeof(chunk));
        if (!write(chunk, static_cast<std::size_t>(input.gcount())))
            return;
    }
}

// Studio's build lists every file it produced, with its content type, in
// studio/hosted-files.txt (studio/scripts/hosted-files.ts). Serve exactly those.
std::string studio_asset_type(const std::string& web, const std::string& path) {
    const std::string prefix = "/studio/";
    if (!path.starts_with(prefix))
        return {};

    const auto name = path == prefix ? std::string("index.html") : path.substr(prefix.size());
    if (name.find("..") != std::string::npos ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_./") !=
            std::string::npos)
        return {};

    std::ifstream manifest(web + "/studio/hosted-files.txt");
    std::string line;
    while (std::getline(manifest, line)) {
        const auto tab = line.find('\t');
        if (tab == std::string::npos || std::string_view(line).substr(0, tab) != name)
            continue;

        auto type = line.substr(tab + 1);
        if (type.empty() || type.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-+./;= ") != std::string::npos)
            return {};

        return type;
    }

    return {};
}

/// Whether the request on `fd` with these header fields may be answered (`bricks::admin::trusted`): the address it came to is the
/// socket's own, the computer's name the system's.
bool trusted_request(int fd, std::map<std::string, std::string>& fields, const std::string& address, unsigned port) {
    sockaddr_in socket{};
    socklen_t length = sizeof(socket);
    char local[INET_ADDRSTRLEN] = "";
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&socket), &length) == 0)
        inet_ntop(AF_INET, &socket.sin_addr, local, sizeof(local));

    char machine[256] = "";
    if (gethostname(machine, sizeof(machine) - 1) != 0)
        machine[0] = 0;

    const auto origin = fields.find("origin");
    return bricks::admin::trusted(fields["host"],
                                  origin == fields.end() ? std::nullopt : std::optional<std::string_view>(origin->second),
                                  address, local, machine, port);
}

void handle(int fd, bricks::admin::Store& store, const std::string& web, unsigned port, bricks::admin::RootProxy* root,
            const std::string& address, const std::string& authorization) {
    timeval timeout{3, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    // The whole request, however slowly it trickles in.
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    const auto receive = [&](char* bytes, std::size_t size) -> ssize_t {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0)
            return -1;

        timeval wait{};
        wait.tv_sec = left / 1000;
        wait.tv_usec = left % 1000 * 1000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
        return recv(fd, bytes, size, 0);
    };
    std::string input;
    char buffer[2048];
    std::size_t end;
    while ((end = input.find("\r\n\r\n")) == std::string::npos) {
        auto n = receive(buffer, sizeof(buffer));
        if (n <= 0)
            return;

        input.append(buffer, n);
        if (input.size() > 24576) {
            send_response(fd, 413, "{}");
            return;
        }
    }

    if (end > 8192) {
        send_response(fd, 431, "{}");
        return;
    }

    std::istringstream headers(input.substr(0, end));
    std::string method, path, version, line;
    headers >> method >> path >> version;
    std::getline(headers, line);
    std::map<std::string, std::string> fields;
    while (std::getline(headers, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        auto colon = line.find(':');
        if (colon == std::string::npos) {
            send_response(fd, 400, "{}");
            return;
        }

        auto key = line.substr(0, colon);
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });
        auto value = line.substr(colon + 1);
        while (!value.empty() && value.front() == ' ')
            value.erase(0, 1);

        if (!fields.emplace(key, value).second) {
            send_response(fd, 400, "{}");
            return;
        }
    }

    if (!trusted_request(fd, fields, address, port) || fields.contains("transfer-encoding")) {
        send_response(fd, 403, "{}");
        return;
    }

    if (!authorization.empty() && fields["authorization"] != authorization) {
        send_response(fd, 401, "{}");
        return;
    }

    if (path == "/api/workspace" || path == "/api/root") {
        if (method == "GET" && path == "/api/workspace") {
            auto r = store.transact("op=list");
            send_response(fd, r.status, bricks::admin::response(r));
            return;
        }

        if (method != "POST" || fields["x-bricks-admin"] != "1" ||
            fields["content-type"] != "application/x-www-form-urlencoded") {
            send_response(fd, 403, "{}");
            return;
        }

        auto length = fields["content-length"];
        if (length.empty() || length.size() > 6 || length.find_first_not_of("0123456789") != std::string::npos) {
            send_response(fd, 400, "{}");
            return;
        }

        auto size = std::stoul(length);
        if (size > (path == "/api/root" ? bricks::admin::root_request_limit : bricks::admin::command_limit)) {
            send_response(fd, 413, "{}");
            return;
        }

        std::string body = input.substr(end + 4);
        while (body.size() < size) {
            auto n = receive(buffer, std::min<std::size_t>(sizeof(buffer), size - body.size()));
            if (n <= 0)
                return;

            body.append(buffer, n);
        }

        if (body.size() != size) {
            send_response(fd, 400, "{}");
            return;
        }

        if (path == "/api/root") {
            if (!root) {
                bricks::admin::RootProxy offline;
                auto r = offline.execute(body);
                send_response(fd, r.status, r.body);
            } else {
                auto r = root->execute(body);
                send_response(fd, r.status, r.body);
            }

            return;
        }

        auto r = store.transact(body);
        send_response(fd, r.status, bricks::admin::response(r));
        return;
    }

    if (method != "GET") {
        send_response(fd, 405, "{}");
        return;
    }

    path = path.substr(0, path.find('?'));
    if (auto type = studio_asset_type(web, path); !type.empty()) {
        send_asset(fd, web + (path == "/studio/" ? "/studio/index.html" : path), type);
        return;
    }

    const std::map<std::string, std::string> assets{
        {"/", "text/html; charset=utf-8"}, {"/app.js", "text/javascript"},  {"/browser-store.js", "text/javascript"}, {"/live.js", "text/javascript"},
        {"/setups.js", "text/javascript"},
        {"/style.css", "text/css"},        {"/core.js", "text/javascript"}, {"/core.wasm", "application/wasm"}};
    auto asset = assets.find(path);
    if (asset == assets.end()) {
        send_response(fd, 404, "{}");
        return;
    }

    try {
        send_response(fd, 200, read_file(web + (path == "/" ? "/index.html" : path)), asset->second);
    } catch (...) {
        send_response(fd, 404, "{}");
    }
}
} // namespace
namespace bricks::admin {
bool trusted(std::string_view host, std::optional<std::string_view> origin, std::string_view bound, std::string_view local,
             std::string_view machine, unsigned port) {
    const auto lower = [](std::string_view text) {
        std::string out(text);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
        return out;
    };
    auto name = lower(host);
    const auto colon = name.rfind(':');
    unsigned given = 80;
    if (colon != std::string::npos) {
        const auto digits = name.substr(colon + 1);
        if (digits.empty() || digits.size() > 5 || digits.find_first_not_of("0123456789") != std::string::npos)
            return false;

        given = std::stoul(digits);
        name.resize(colon);
    }

    // A name or an IPv4 address alone: no user, path or IPv6 address, as the service listens on IPv4.
    if (given != port || name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != std::string::npos)
        return false;

    const auto computer = lower(machine);
    const bool known = name == bound || name == local || (local.starts_with("127.") && name == "localhost") ||
                       (!computer.empty() && (name == computer || name == computer + ".local"));
    if (!known)
        return false;

    return !origin || lower(*origin) == "http://" + name + (port == 80 ? "" : ":" + std::to_string(port));
}

HttpServer::HttpServer(Store& store, std::string web, unsigned port, RootProxy* root, std::string address,
                       std::string authorization)
    : store_(store), web_(std::move(web)), address_(std::move(address)), authorization_(std::move(authorization)),
      port_(port), root_(root) {
    socket_ = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_ < 0)
        throw std::runtime_error("socket failed");

    int yes = 1;
    setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(port);
    if (inet_pton(AF_INET, address_.c_str(), &local.sin_addr) != 1 ||
        bind(socket_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) || listen(socket_, 8)) {
        close(socket_);
        socket_ = -1;
        throw std::runtime_error("Cannot listen on requested address");
    }
}

HttpServer::~HttpServer() {
    if (socket_ >= 0)
        close(socket_);
}

void HttpServer::run(const std::atomic_bool& stop) {
    // Connections that have sent nothing yet: a browser opens some ahead of need, and they must not hold up the others.
    constexpr std::size_t max_waiting = 4;
    std::deque<int> waiting;
    const auto serve = [this](int client) {
        try {
            handle(client, store_, web_, port_, root_, address_, authorization_);
        } catch (...) {
            send_response(client, 500, "{}");
        }

        close(client);
    };

    while (!stop.load()) {
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(socket_, &ready);
        int highest = socket_;
        for (int client : waiting) {
            FD_SET(client, &ready);
            highest = std::max(highest, client);
        }

        timeval timeout{0, 200000};
        if (select(highest + 1, &ready, nullptr, nullptr, &timeout) <= 0)
            continue;

        for (auto client = waiting.begin(); client != waiting.end();) {
            if (!FD_ISSET(*client, &ready)) {
                ++client;
                continue;
            }

            serve(*client);
            client = waiting.erase(client);
        }

        if (!FD_ISSET(socket_, &ready))
            continue;

        if (const int client = accept(socket_, nullptr, nullptr); client >= 0)
            waiting.push_back(client);

        if (waiting.size() > max_waiting) {
            close(waiting.front());
            waiting.pop_front();
        }
    }

    for (int client : waiting)
        close(client);
}
} // namespace bricks::admin
#ifndef BRICKS_ADMIN_EMBEDDED
#ifdef BRICKS_ADMIN_COMPUTER_ROOT
#include "bricks/admin/computer_root.hpp"
#endif
int main(int argc, char** argv) {
    // With --full-root the service runs the full root itself, the board at the path its radio (docs/full-root.md).
    const bool full_root = argc == 6 && std::string(argv[4]) == "--full-root";
    if (argc != 4 && argc != 5 && !full_root) {
        std::cerr << "Usage: admin-service STORAGE_DIRECTORY WEB_DIRECTORY PORT [ROOT_SERIAL_PATH | --full-root "
                     "GATEWAY_SERIAL_PATH]\n";
        return 2;
    }

    try {
        auto port = std::stoul(argv[3]);
        if (port < 1024 || port > 65535)
            throw std::runtime_error("Invalid port");

        bricks::admin::FileStore store(argv[1]);
        std::unique_ptr<bricks::admin::RootConsole> console;
        std::unique_ptr<bricks::admin::RootProxy> root;
        if (full_root) {
#ifdef BRICKS_ADMIN_COMPUTER_ROOT
            using bricks::admin::ComputerRootConsole;
            console = std::make_unique<ComputerRootConsole>(ComputerRootConsole::serial(argv[5]),
                                                            std::filesystem::path(argv[1]) / "full-root");
#else
            throw std::runtime_error("This service was built without a root of its own (ADMIN_COMPUTER_ROOT)");
#endif
        } else if (argc == 5) {
            console = std::make_unique<bricks::admin::SerialRootConsole>(argv[4]);
        }

        if (console)
            root = std::make_unique<bricks::admin::RootProxy>(*console);

        const char* asked = std::getenv("ADMIN_ADDRESS");
        const std::string address = asked ? asked : "127.0.0.1";
        bricks::admin::HttpServer server(store, argv[2], port, root.get(), address);
        std::atomic_bool stop{false};
        // Bound to every address, it says the one of this computer to itself.
        std::cout << "Admin: http://" << (address == "0.0.0.0" ? "127.0.0.1" : address) << ":" << port << "/\n" << std::flush;
        server.run(stop);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

#endif
