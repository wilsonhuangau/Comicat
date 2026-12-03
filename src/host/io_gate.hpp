#pragma once
// File gate for quitting. libnx unmounts the SD card on exit; a worker thread still inside a
// file call then crashes (Data Abort in _read_r; seen in VidFox 2026-12-02, where a thread
// whose HTTP request had just been refused fell back to an offline copy on the SD card).
//
// Every file access that can run off the main thread holds an iogate::Op for its duration and
// gives up when the Op is false. At the end of main(), iogate::shutdown() closes the gate and
// waits for the calls in progress; from then on no file call touches the filesystem.
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace iogate {

struct State {
    std::mutex m;
    std::condition_variable idle;
    int busy = 0;
    bool closed = false;
};

inline State& state() {
    static State s;
    return s;
}

class Op {
public:
    Op() {
        State& s = state();
        std::lock_guard<std::mutex> l(s.m);
        ok_ = !s.closed;
        if (ok_) ++s.busy;
    }
    ~Op() {
        if (!ok_) return;
        State& s = state();
        std::lock_guard<std::mutex> l(s.m);
        if (--s.busy == 0) s.idle.notify_all();
    }
    Op(const Op&) = delete;
    Op& operator=(const Op&) = delete;
    explicit operator bool() const { return ok_; }

private:
    bool ok_;
};

// Closes the gate; false when calls were still running after timeoutMs.
inline bool shutdown(uint32_t timeoutMs) {
    State& s = state();
    std::unique_lock<std::mutex> l(s.m);
    s.closed = true;
    return s.idle.wait_for(l, std::chrono::milliseconds(timeoutMs), [&s] { return s.busy == 0; });
}

}  // namespace iogate
