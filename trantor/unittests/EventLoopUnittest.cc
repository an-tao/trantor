#include <trantor/net/EventLoop.h>
#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using namespace trantor;
using namespace std::chrono_literals;

TEST(EventLoopTest, DrainsCrossThreadPostsDuringCallback)
{
    EventLoop loop;
    std::vector<int> order;
    loop.queueInLoop([&]() {
        // Keep the loop in this callback until both overloads have queued work.
        std::thread producer([&]() {
            const Func first = [&]() { order.push_back(1); };
            loop.queueInLoop(first);
            loop.queueInLoop([&]() { order.push_back(2); });
        });
        producer.join();
        loop.queueInLoop([&]() {
            order.push_back(3);
            loop.quit();
        });
    });

    loop.loop();
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

TEST(EventLoopTest, WakesForSuccessiveCrossThreadPosts)
{
    EventLoop loop;
    std::promise<void> started;
    auto ready = started.get_future();
    loop.queueInLoop([&]() { started.set_value(); });

    // Keep only one post outstanding. A later post must not rescue a missed
    // notification as the loop switches from draining callbacks to polling.
    constexpr int rounds = 256;
    int completed = 0;
    std::thread producer([&]() {
        ready.wait();
        for (; completed < rounds; ++completed)
        {
            auto done = std::make_shared<std::promise<void>>();
            auto result = done->get_future();
            Func cb = [done]() { done->set_value(); };
            if (completed % 2 == 0)
                loop.queueInLoop(cb);
            else
                loop.queueInLoop(std::move(cb));
            if (result.wait_for(3s) != std::future_status::ready)
                break;
        }
        loop.quit();
    });

    loop.loop();
    producer.join();
    EXPECT_EQ(completed, rounds);
}

TEST(EventLoopTest, ChecksQueuedWorkBeforePollingAfterException)
{
    EventLoop loop;
    bool ran = false;
    loop.queueInLoop([&]() {
        // A same-thread post has no wakeup of its own. Interrupt the drain
        // so that this callback is still queued when loop() resumes.
        loop.queueInLoop([&]() {
            ran = true;
            loop.quit();
        });
        throw std::runtime_error("interrupt drain");
    });
    EXPECT_THROW(loop.loop(), std::runtime_error);

    loop.runAfter(3s, [&]() {
        ADD_FAILURE() << "Blocked in poll with a queued callback";
        loop.quit();
    });
    loop.loop();
    EXPECT_TRUE(ran);
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
