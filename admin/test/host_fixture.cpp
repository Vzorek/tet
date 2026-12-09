#include "bricks/admin/server.hpp"
#include "bricks/admin/journal_store.hpp"
int main(int argc, char** argv) {
    if (argc != 4)
        return 2;

    bricks::admin::FileSlots slots(argv[1]);
    bricks::admin::JournalStore store(slots);
    bricks::admin::HttpServer server(store, argv[2], std::stoul(argv[3]), nullptr, "127.0.0.1",
                                     "Basic YWRtaW46dGVzdC1wYXNzd29yZA==");
    std::atomic_bool stop{false};
    server.run(stop);
}
