// Force the common transaction implementation into the Wasm export.
extern "C" const char* admin_execute(const char*, const char*);
auto* exported_admin_execute = &admin_execute;
