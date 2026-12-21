#pragma once
#include <csignal>
#include <sys/resource.h>

// While it lives, no file this process writes can grow past the limit, as on a full disk.
struct FileSizeLimit {
    explicit FileSizeLimit(rlim_t bytes) : handler(std::signal(SIGXFSZ, SIG_IGN)) {
        rlimit small{};
        if (getrlimit(RLIMIT_FSIZE, &before)) return;
        small = before;
        small.rlim_cur = bytes;
        set = !setrlimit(RLIMIT_FSIZE, &small);
    }
    ~FileSizeLimit() {
        if (set) setrlimit(RLIMIT_FSIZE, &before);
        std::signal(SIGXFSZ, handler);
    }
    rlimit before{};
    void (*handler)(int);
    bool set = false;
};
