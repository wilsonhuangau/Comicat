// The OS layer under the Rust core. Everything here is plain C ABI with only primitive
// arguments, so no libc struct layout ever has to match between C and Rust.
#include "host/host.hpp"
#include "host/io_gate.hpp"

#include <libxml/xmlmemory.h>
#include <pthread.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utime.h>

#if defined(__SWITCH__) || defined(__PSV__)
#include <malloc.h>
#endif

namespace yomi {
namespace {
void stderrSink(int level, const char* msg) {
    static const char* names[] = {"ERROR", "WARN", "INFO", "DEBUG"};
    fprintf(stderr, "[core %s] %s\n", names[level < 0 || level > 3 ? 2 : level], msg);
}
LogSink gSink = stderrSink;
}  // namespace

void setLogSink(LogSink sink) { gSink = sink ? sink : stderrSink; }
}  // namespace yomi

extern "C" {

void* yomi_host_aligned_alloc(size_t align, size_t size) {
#if defined(__SWITCH__) || defined(__PSV__)
    return memalign(align, size);
#else
    void* p = nullptr;
    return posix_memalign(&p, align, size) == 0 ? p : nullptr;
#endif
}

void* yomi_host_mutex_new() { return new std::mutex(); }
void yomi_host_mutex_free(void* m) { delete static_cast<std::mutex*>(m); }
void yomi_host_mutex_lock(void* m) { static_cast<std::mutex*>(m)->lock(); }
void yomi_host_mutex_unlock(void* m) { static_cast<std::mutex*>(m)->unlock(); }

void* yomi_host_cond_new() { return new std::condition_variable(); }
void yomi_host_cond_free(void* c) { delete static_cast<std::condition_variable*>(c); }
void yomi_host_cond_wait(void* c, void* m, uint32_t timeoutMs) {
    // The caller holds m; hand it to a unique_lock for the wait and take it back after.
    std::unique_lock<std::mutex> lk(*static_cast<std::mutex*>(m), std::adopt_lock);
    static_cast<std::condition_variable*>(c)->wait_for(lk, std::chrono::milliseconds(timeoutMs));
    lk.release();
}
void yomi_host_cond_notify_all(void* c) { static_cast<std::condition_variable*>(c)->notify_all(); }

struct HostThread {
    pthread_t t;
    void (*fn)(void*);
    void* arg;
};

static void* threadMain(void* p) {
    auto* h = static_cast<HostThread*>(p);
    h->fn(h->arg);
    return nullptr;
}

// Joinable thread with an explicit stack size (libnx cannot detach threads, and its default
// stack is only 128 KB). Returns NULL if the thread could not start.
void* yomi_host_spawn(void (*fn)(void*), void* arg, size_t stack) {
    auto* h = new HostThread{{}, fn, arg};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (stack) pthread_attr_setstacksize(&attr, stack);
    int rc = pthread_create(&h->t, &attr, threadMain, h);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        delete h;
        return nullptr;
    }
    return h;
}

void yomi_host_join(void* t) {
    if (!t) return;
    auto* h = static_cast<HostThread*>(t);
    pthread_join(h->t, nullptr);
    delete h;
}

void yomi_host_sleep_ms(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

uint64_t yomi_host_now_ms() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int64_t yomi_host_unix_secs() {
    return (int64_t)std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void* yomi_host_fopen(const char* path, const char* mode) {
    iogate::Op io;
    if (!io) return nullptr;
    FILE* f = fopen(path, mode);
    // The SD card is slow with small writes: buffer writes in larger blocks.
    if (f && std::strpbrk(mode, "wa+")) setvbuf(f, nullptr, _IOFBF, 256 * 1024);
    return f;
}
int yomi_host_fflush(void* f) {
    iogate::Op io;
    if (!io) return EOF;
    return fflush(static_cast<FILE*>(f));
}
int yomi_host_fseek(void* f, int64_t off) {
    iogate::Op io;
    if (!io) return -1;
    return fseeko(static_cast<FILE*>(f), (off_t)off, SEEK_SET);
}
int yomi_host_truncate(const char* path, int64_t len) {
    iogate::Op io;
    if (!io) return -1;
    FILE* f = fopen(path, "r+b");
    if (!f) return -1;
    int rc = ftruncate(fileno(f), (off_t)len);
    fclose(f);
    return rc;
}
size_t yomi_host_fread(void* f, void* buf, size_t n) {
    iogate::Op io;
    if (!io) return 0;
    return fread(buf, 1, n, static_cast<FILE*>(f));
}
size_t yomi_host_fwrite(void* f, const void* buf, size_t n) {
    iogate::Op io;
    if (!io) return 0;
    return fwrite(buf, 1, n, static_cast<FILE*>(f));
}
// After shutdown the FILE is leaked on purpose (the process is ending).
int yomi_host_fclose(void* f) {
    iogate::Op io;
    if (!io) return EOF;
    return fclose(static_cast<FILE*>(f));
}

int yomi_host_stat(const char* path, int64_t* size, int* isDir, int64_t* mtime) {
    iogate::Op io;
    if (!io) return -1;
    struct stat st {};
    if (stat(path, &st) != 0) return -1;
    *size = (int64_t)st.st_size;
    *isDir = S_ISDIR(st.st_mode) ? 1 : 0;
    *mtime = (int64_t)st.st_mtime;
    return 0;
}

// Marks a file as used now (the image cache evicts by mtime). Best effort.
int yomi_host_utime(const char* path, int64_t secs) {
    iogate::Op io;
    if (!io) return -1;
    struct utimbuf t;
    t.actime = t.modtime = (time_t)secs;
    return utime(path, &t);
}

int yomi_host_mkdir(const char* path) {
    iogate::Op io;
    if (!io) return EIO;
    return mkdir(path, 0755) == 0 ? 0 : errno;
}
int yomi_host_rmdir(const char* path) {
    iogate::Op io;
    if (!io) return -1;
    return rmdir(path);
}
int yomi_host_unlink(const char* path) {
    iogate::Op io;
    if (!io) return -1;
    return remove(path);
}
int yomi_host_rename(const char* from, const char* to) {
    iogate::Op io;
    if (!io) return -1;
    return rename(from, to);
}

int yomi_host_list_dir(const char* path, void (*cb)(void*, const char*, int), void* ctx) {
    iogate::Op io;
    if (!io) return -1;
    DIR* d = opendir(path);
    if (!d) return -1;
    while (dirent* e = readdir(d)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
#ifdef __PSV__
        cb(ctx, e->d_name, SCE_S_ISDIR(e->d_stat.st_mode) ? 1 : 0);  // vitasdk's dirent has no d_type
#else
        cb(ctx, e->d_name, e->d_type == DT_DIR ? 1 : 0);
#endif
    }
    closedir(d);
    return 0;
}

int yomi_host_errno() { return errno; }

void yomi_host_strerror(int err, char* buf, size_t n) {
    snprintf(buf, n, "%s", strerror(err));
}

const char* yomi_host_getenv(const char* name) { return getenv(name); }

void yomi_host_log(int level, const char* msg) { yomi::gSink(level, msg); }

void yomi_host_xml_free(void* p) { xmlFree(p); }

}  // extern "C"
