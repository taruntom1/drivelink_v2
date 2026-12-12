#include <errno.h>

extern "C" {

// Minimal newlib syscall stubs replacing libnosys warning-emitting placeholders.
// With -ffunction-sections and --gc-sections, unused stubs are stripped at link time.

int _close(int /*file*/) {
    errno = ENOSYS;
    return -1;
}

int _lseek(int /*file*/, int /*ptr*/, int /*dir*/) {
    errno = ENOSYS;
    return -1;
}

int _read(int /*file*/, char* /*ptr*/, int /*len*/) {
    errno = ENOSYS;
    return -1;
}

int _write(int /*file*/, const char* /*ptr*/, int /*len*/) {
    errno = ENOSYS;
    return -1;
}

}  // extern "C"
