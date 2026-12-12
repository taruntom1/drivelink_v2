#include <errno.h>
#include <sys/stat.h>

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

int _fstat(int file, struct stat* status) {
    if (file >= 0 && file <= 2) {
        status->st_mode = S_IFCHR;
        return 0;
    }
    errno = EBADF;
    return -1;
}

int _isatty(int file) {
    if (file >= 0 && file <= 2) {
        return 1;
    }
    errno = EBADF;
    return 0;
}

int _getpid() { return 1; }

int _kill(int, int) {
    errno = EINVAL;
    return -1;
}

}  // extern "C"
