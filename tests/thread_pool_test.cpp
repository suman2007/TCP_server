#include "tcp/thread_pool.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <latch>
#include <set>
#include <thread>

using namespace std::chrono_literals;
using tcp::ThreadPool;

TEST(ThreadPool, RejectsZeroThreads) {
    EXPECT_THROW(ThreadPool(0), std::invalid_argument);
}

TEST(ThreadPool, ReportsThreadCount) {
    ThreadPool pool(3);
    EXPECT_EQ(pool.thread_count(), 3u);
}

TEST(ThreadPool, SubmitReturnsValue) {
    ThreadPool pool(2);
    auto f = pool.submit([](int a, int b) { return a * b; }, 6, 7);
    EXPECT_EQ(f.get(), 42);
}

TEST(ThreadPool, SubmitPropagatesException) {
    ThreadPool pool(1);
    auto f = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    EXPECT_THROW(f.get(), std::runtime_error);
}

TEST(ThreadPool, RunsEveryTask) {
    std::atomic<int> count{0};
    {
        ThreadPool pool(4);
        for (int i = 0; i < 10000; i++) ASSERT_TRUE(pool.try_post([&] { count++; }));
    }
    EXPECT_EQ(count, 10000);
}

TEST(ThreadPool, ThrowingTaskDoesNotKillWorker) {
    ThreadPool pool(1);
    pool.try_post([] { throw std::runtime_error("ignored"); });
    auto f = pool.submit([] { return 1; });
    ASSERT_EQ(f.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(f.get(), 1);
}

TEST(ThreadPool, RunsTasksInParallel) {
    // Each task waits until all 4 are running. With fewer than 4 threads
    // running at once, this would never finish.
    ThreadPool pool(4);
    std::latch all_running(4);
    std::vector<std::future<std::thread::id>> results;
    for (int i = 0; i < 4; i++) {
        results.push_back(pool.submit([&] {
            all_running.arrive_and_wait();
            return std::this_thread::get_id();
        }));
    }
    std::set<std::thread::id> ids;
    for (auto& f : results) {
        ASSERT_EQ(f.wait_for(5s), std::future_status::ready);
        ids.insert(f.get());
    }
    EXPECT_EQ(ids.size(), 4u);
}

TEST(ThreadPool, BoundedQueueRejectsWhenFull) {
    ThreadPool pool(1, 2);
    std::latch started(1), release(1);
    pool.try_post([&] {
        started.count_down();
        release.wait();
    });
    started.wait();  // the only worker is busy now

    EXPECT_TRUE(pool.try_post([] {}));
    EXPECT_TRUE(pool.try_post([] {}));
    EXPECT_EQ(pool.pending(), 2u);
    EXPECT_FALSE(pool.try_post([] {}));
    EXPECT_THROW(pool.submit([] { return 0; }), std::runtime_error);

    release.count_down();
}

TEST(ThreadPool, ShutdownDrainsQueuedTasks) {
    std::atomic<int> done{0};
    ThreadPool pool(1);
    std::latch release(1);
    pool.try_post([&] {
        release.wait();
        done++;
    });
    for (int i = 0; i < 5; i++) pool.try_post([&] { done++; });

    std::thread t([&] {
        std::this_thread::sleep_for(20ms);
        release.count_down();
    });
    pool.shutdown();
    t.join();
    EXPECT_EQ(done, 6);
}

TEST(ThreadPool, RejectsWorkAfterShutdown) {
    ThreadPool pool(2);
    pool.shutdown();
    pool.shutdown();
    EXPECT_FALSE(pool.try_post([] {}));
    EXPECT_THROW(pool.submit([] { return 0; }), std::runtime_error);
}
