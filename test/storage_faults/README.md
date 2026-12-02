# Bayou storage fault matrices

From the repository root, compile and run both harnesses on a Linux host with a
C++20 compiler and a linker supporting `--wrap`.

```sh
bash tet/test/storage_faults/run.sh
```

Set `CXX` to choose another compiler. The runner builds both test binaries in a
temporary directory and removes it when the run finishes.

- The flash harness runs the device wrap regression with a test-only NOR shim.
  Each of 25 prefix lengths is combined with 24 write and 24 erase cut points.
  A selected mutation changes only the prefix before returning an I/O failure.
  The regression reopens the flash, checks the durable prefix and retries the
  checkpoint when needed.
- The POSIX harness combines 21 write prefix lengths with failures at the
  header, body, marker, body sync or marker sync. It uses real temporary files
  and checks recovery and retries after injected failures. It also checks
  directory sync during open and truncation of incomplete tails.

Enable AddressSanitizer and UndefinedBehaviorSanitizer on a host with sanitizer
runtimes installed.

```sh
SANITIZE=1 bash tet/test/storage_faults/run.sh
```

In a ptrace-based sandbox, LeakSanitizer may terminate even when the tests pass.
Disable leak detection there while retaining address and undefined behavior checks.

```sh
ASAN_OPTIONS=detect_leaks=0 SANITIZE=1 bash tet/test/storage_faults/run.sh
```
