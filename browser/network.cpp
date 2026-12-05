#include "browser/network.h"

#include <dispatch/dispatch.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "net/fetch.h"

namespace browser {

namespace {

struct Job {
    net::Request request;
    const net::BlobStore* blobs;
    std::function<void(ipc::FetchResult)> done;
};

std::mutex g_mutex;
std::condition_variable g_wake;
std::deque<Job> g_jobs;

void run_jobs() {
    for (;;) {
        std::unique_lock lock(g_mutex);
        g_wake.wait(lock, [] { return !g_jobs.empty(); });
        auto* job = new Job(std::move(g_jobs.front()));
        g_jobs.pop_front();
        lock.unlock();
        auto* result = new ipc::FetchResult;
        try {
            *result = net::fetch(job->request, *job->blobs);
        } catch (const net::CorsError& e) {
            *result = ipc::CorsError{e.what()};
        } catch (const std::exception& e) {
            *result = ipc::NetworkError{e.what()};
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          job->done(std::move(*result));
          delete result;
          delete job;
        });
    }
}

}  // namespace

void fetch(net::Request request, const net::BlobStore& blobs, std::function<void(ipc::FetchResult)> done) {
    static std::once_flag started;
    std::call_once(started, [] { std::thread(run_jobs).detach(); });
    {
        std::lock_guard lock(g_mutex);
        g_jobs.push_back({std::move(request), &blobs, std::move(done)});
    }
    g_wake.notify_one();
}

}  // namespace browser
