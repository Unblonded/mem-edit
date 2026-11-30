#pragma once
// Runs fn over [0, count) on a small thread pool, handing out indices one at a time.
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

// fn(i, state): each worker owns one default-constructed State (scratch buffers, ...).
template <class State, class Fn>
void ParallelForWith(size_t count, unsigned maxThreads, Fn&& fn)
{
    unsigned n = std::max(1u, std::min<unsigned>(std::thread::hardware_concurrency(), maxThreads));
    if (count < n) n = (unsigned)std::max<size_t>(1, count);
    std::atomic<size_t> next{ 0 };
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < n; t++)
        pool.emplace_back([&]() {
            State state;
            for (size_t i; (i = next.fetch_add(1)) < count;) fn(i, state);
        });
    for (auto& th : pool) th.join();
}

// fn(i)
template <class Fn>
void ParallelFor(size_t count, unsigned maxThreads, Fn&& fn)
{
    struct None {};
    ParallelForWith<None>(count, maxThreads, [&](size_t i, None&) { fn(i); });
}
