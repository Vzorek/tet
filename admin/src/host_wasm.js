// For host_wasm.cpp: the full root's files reach the disk at each pass (FilePartition::flush), not only Node's buffers.
addToLibrary({
  __syscall_fdatasync__deps: ['$SYSCALLS'],
  __syscall_fdatasync: (fd) => {
    var stream = SYSCALLS.getStreamFromFD(fd);
    if (stream.nfd !== undefined) require('node:fs').fdatasyncSync(stream.nfd);
    return 0;
  },
});
