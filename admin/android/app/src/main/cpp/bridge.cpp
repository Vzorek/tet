#include <jni.h>
#include "bricks/admin/server.hpp"
#include "bricks/admin/computer_root.hpp"
#include "bricks/admin/stream_console.hpp"
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
using namespace bricks::admin;
namespace {
std::mutex mutex;
std::unique_ptr<FileStore> store;
std::unique_ptr<HttpServer> server;
std::unique_ptr<RootConsole> console;
std::unique_ptr<RootProxy> root;
std::thread thread;
std::atomic_bool stop{false};
JavaVM* vm = nullptr;
jobject usb = nullptr;
std::string string(JNIEnv* env, jstring value) {
    const char* text = env->GetStringUTFChars(value, nullptr);
    std::string out(text);
    env->ReleaseStringUTFChars(value, text);
    return out;
}

void close(JNIEnv* env) {
    stop = true;
    if (thread.joinable())
        thread.join();

    server.reset();
    root.reset();
    console.reset();
    store.reset();
    if (usb)
        env->DeleteGlobalRef(usb);

    usb = nullptr;
}
} // namespace
extern "C" JNIEXPORT void JNICALL Java_org_bricks_admin_OrganizerService_nativeStop(JNIEnv* env, jclass) {
    std::lock_guard lock(mutex);
    close(env);
}

/// With `fullRoot` the service runs the full root itself, the board at `transport` its radio (docs/full-root.md).
extern "C" JNIEXPORT void JNICALL Java_org_bricks_admin_OrganizerService_nativeStart(JNIEnv* env, jclass, jstring data,
                                                                                     jstring web, jint port,
                                                                                     jobject transport,
                                                                                     jboolean fullRoot) {
    std::lock_guard lock(mutex);
    try {
        close(env);
        // Before the console, whose transfers it ends: a root on the phone transfers from its own thread at once.
        stop = false;
        env->GetJavaVM(&vm);
        if (transport) {
            usb = env->NewGlobalRef(transport);
            const auto method = env->GetMethodID(env->GetObjectClass(usb), "transfer", "(Z[BI)I");
            StreamConsole::Transfer transfer = [method](bool write, std::uint8_t* bytes, std::size_t size, int timeout) {
                if (stop.load())
                    return -1;

                JNIEnv* e = nullptr;
                if (vm->AttachCurrentThread(&e, nullptr) != JNI_OK)
                    return -1;

                auto array = e->NewByteArray(size);
                if (write)
                    e->SetByteArrayRegion(array, 0, size, reinterpret_cast<jbyte*>(bytes));

                int result = e->CallIntMethod(usb, method, write, array, timeout);
                if (e->ExceptionCheck()) {
                    e->ExceptionClear();
                    result = -1;
                }

                if (!write && result > 0 && result <= int(size))
                    e->GetByteArrayRegion(array, 0, result, reinterpret_cast<jbyte*>(bytes));

                e->DeleteLocalRef(array);
                vm->DetachCurrentThread();
                return result;
            };
            if (fullRoot)
                console = std::make_unique<ComputerRootConsole>(ComputerRootConsole::transfer(std::move(transfer)),
                                                                std::filesystem::path(string(env, data)) / "full-root");
            else
                console = std::make_unique<StreamConsole>(std::move(transfer));
            root = std::make_unique<RootProxy>(*console);
        }

        store = std::make_unique<FileStore>(string(env, data));
        server = std::make_unique<HttpServer>(*store, string(env, web), port, root.get());
        thread = std::thread([] { server->run(stop); });
    } catch (const std::exception& e) {
        close(env);
        env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), e.what());
    }
}
