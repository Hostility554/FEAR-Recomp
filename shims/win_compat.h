// POSIX functions MinGW doesn't provide, needed only by the native headless
// debug harness (platform/headless) -- every real target (Switch, Apple) is
// POSIX already. Included, not relied on implicitly, so callers stay
// obviously portable.
#pragma once
#if defined(_WIN32)
#include <direct.h>
#include <ctime>

inline std::tm* localtime_r(const std::time_t* t, std::tm* r) {
    localtime_s(r, t);
    return r;
}
inline std::tm* gmtime_r(const std::time_t* t, std::tm* r) {
    gmtime_s(r, t);
    return r;
}
inline int mkdir(const char* path, int) { return ::_mkdir(path); }
inline char* ctime_r(const std::time_t* t, char* buf) {
    ctime_s(buf, 26, t);
    return buf;
}
#include <io.h>
#include <cctype>
#include <sys/types.h>
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
inline long long pread(int fd, void* buf, size_t n, long long off) {
    if (_lseeki64(fd, off, SEEK_SET) < 0) return -1;
    return _read(fd, buf, unsigned(n));
}
inline long long pwrite(int fd, const void* buf, size_t n, long long off) {
    if (_lseeki64(fd, off, SEEK_SET) < 0) return -1;
    return _write(fd, buf, unsigned(n));
}
inline int ftruncate_compat(int fd, long long n) { return _chsize_s(fd, n); }
#define ftruncate ftruncate_compat
// Minimal fnmatch (* and ?), case-insensitive with FNM_CASEFOLD.
#define FNM_CASEFOLD 16
#define FNM_NOMATCH 1
inline int fnmatch(const char* p, const char* s, int flags) {
    auto eq = [&](char a, char b) {
        return (flags & FNM_CASEFOLD) ? std::tolower((unsigned char)a) == std::tolower((unsigned char)b) : a == b;
    };
    const char *star = nullptr, *ss = s;
    while (*s) {
        if (*p == '?' || (*p && *p != '*' && eq(*p, *s))) { ++p; ++s; }
        else if (*p == '*') { star = p++; ss = s; }
        else if (star) { p = star + 1; s = ++ss; }
        else return FNM_NOMATCH;
    }
    while (*p == '*') ++p;
    return *p ? FNM_NOMATCH : 0;
}

#define ST_CTIME(st) timespec{(st).st_ctime, 0}
#define ST_ATIME(st) timespec{(st).st_atime, 0}
#define ST_MTIME(st) timespec{(st).st_mtime, 0}
#endif
