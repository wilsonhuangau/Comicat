#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// A small pool of long-lived worker threads that runs the job with the lowest priority number
// first (the page nearest to the one being read). Jobs whose cancel flag is set are skipped.
// libnx cannot detach threads, so the workers are leaked on purpose.
class DecodePool {
public:
    using Cancel = std::shared_ptr<std::atomic<bool>>;
    explicit DecodePool(int threads) {
        for (int i = 0; i < threads; i++) new std::thread([this] { loop(); });
    }
    static Cancel newCancel() { return std::make_shared<std::atomic<bool>>(false); }

    void submit(int priority, Cancel cancel, std::function<void()> run) {
        std::lock_guard<std::mutex> lk(mtx);
        jobs.push_back({priority, std::move(cancel), std::move(run)});
        cv.notify_one();
    }

private:
    struct Job {
        int priority;
        Cancel cancel;
        std::function<void()> run;
    };
    void loop() {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lk(mtx);
                cv.wait(lk, [this] { return !jobs.empty(); });
                size_t best = 0;
                for (size_t i = 1; i < jobs.size(); i++)
                    if (jobs[i].priority < jobs[best].priority) best = i;
                job = std::move(jobs[best]);
                jobs.erase(jobs.begin() + best);
            }
            if (job.cancel && job.cancel->load()) continue;
            job.run();
        }
    }
    std::mutex mtx;
    std::condition_variable cv;
    std::vector<Job> jobs;
};
