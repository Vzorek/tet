#pragma once
#include "bricks/admin/store.hpp"
#include "bricks/admin/root.hpp"
#include <atomic>
#include <optional>
#include <string_view>
namespace bricks::admin {
/// Whether a request is for this server and from a page of its own, against other sites and DNS rebinding
/// (docs/admin-internals.md#the-hosts): its `host` names `port` at the address the server is bound to, at the address of this
/// computer that the request came to (`local`), at `localhost` if that is a loopback one, or at this computer's name (`machine`,
/// also with `.local`); an `origin`, if it says one, is that host's. The rule of `tet root` (`trusted` in tooling/src/server.mjs).
bool trusted(std::string_view host, std::optional<std::string_view> origin, std::string_view bound, std::string_view local,
             std::string_view machine, unsigned port);

// Constructor binds synchronously. One run loop serializes storage and root operations.
class HttpServer {
    Store& store_;
    std::string web_, address_, authorization_;
    unsigned port_;
    RootProxy* root_;
    int socket_ = -1;

  public:
    HttpServer(Store&, std::string web, unsigned port, RootProxy* root = nullptr, std::string address = "127.0.0.1",
               std::string authorization = "");
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;
    void run(const std::atomic_bool& stop);
};
} // namespace bricks::admin
