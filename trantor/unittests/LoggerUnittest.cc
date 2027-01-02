#include <trantor/utils/Logger.h>
#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace
{
constexpr std::chrono::seconds callbackTimeout{2};
constexpr std::chrono::seconds threadTimeout{5};

class BoundedThread
{
  public:
    explicit BoundedThread(std::function<void()> function)
        : state_(std::make_shared<State>()),
          worker_([state = state_, function = std::move(function)] {
              function();
              {
                  std::lock_guard<std::mutex> lock(state->mutex);
                  state->finished = true;
              }
              state->condition.notify_all();
          })
    {
    }

    ~BoundedThread()
    {
        if (worker_.joinable())
            worker_.detach();
    }

    bool waitFor(std::chrono::seconds timeout)
    {
        bool finished = false;
        {
            std::unique_lock<std::mutex> lock(state_->mutex);
            finished = state_->condition.wait_for(lock, timeout, [&] {
                return state_->finished;
            });
        }
        if (finished)
            worker_.join();
        else
            worker_.detach();
        return finished;
    }

  private:
    struct State
    {
        std::mutex mutex;
        std::condition_variable condition;
        bool finished{false};
    };

    std::shared_ptr<State> state_;
    std::thread worker_;
};

bool runWithTimeout(std::function<void()> function)
{
    BoundedThread worker(std::move(function));
    return worker.waitFor(threadTimeout);
}

void restoreStdoutCallbacks(int channel)
{
    trantor::Logger::setOutputFunction(
        [](const char *message, uint64_t length) {
            std::fwrite(message, 1, static_cast<size_t>(length), stdout);
        },
        [] { std::fflush(stdout); },
        channel);
}

void writeErrorLog(int channel, const char *message)
{
    trantor::Logger logger(__FILE__, __LINE__, trantor::Logger::kError);
    logger.setIndex(channel).stream() << message;
}
}  // namespace

TEST(Logger, mutableCallbackStatePersistsAcrossLogWrites)
{
    constexpr int channel = 21;
    struct State
    {
        std::mutex mutex;
        std::vector<int> counts;
    };
    auto state = std::make_shared<State>();

    const auto output = [state, count = 0](const char *, uint64_t) mutable {
        ++count;
        std::lock_guard<std::mutex> lock(state->mutex);
        state->counts.push_back(count);
    };
    ASSERT_TRUE(runWithTimeout([output, channel] {
        trantor::Logger::setOutputFunction(output, [] {}, channel);
    }));

    ASSERT_TRUE(runWithTimeout([channel] {
        writeErrorLog(channel, "first stateful callback write");
        writeErrorLog(channel, "second stateful callback write");
    }));

    {
        std::lock_guard<std::mutex> lock(state->mutex);
        ASSERT_EQ(state->counts.size(), 2U);
        EXPECT_EQ(state->counts[0], 1);
        EXPECT_EQ(state->counts[1], 2);
    }
    EXPECT_TRUE(runWithTimeout([channel] { restoreStdoutCallbacks(channel); }));
}

TEST(Logger, outputAndFlushRemainConsistentWhenReconfigured)
{
    constexpr int channel = 22;
    struct State
    {
        std::mutex mutex;
        std::condition_variable condition;
        bool outputEntered{false};
        bool reconfigured{false};
        bool outputSawReconfiguration{false};
        bool reconfigurationSawOutput{false};
        std::atomic<int> firstFlushCount{0};
        std::atomic<int> secondFlushCount{0};
    };
    auto state = std::make_shared<State>();

    const auto firstOutput = [state](const char *, uint64_t) {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->outputEntered = true;
        state->condition.notify_all();
        const bool finished =
            state->condition.wait_for(lock, callbackTimeout, [&] {
                return state->reconfigured;
            });
        state->outputSawReconfiguration = finished;
    };
    const auto firstFlush = [state] { ++state->firstFlushCount; };

    ASSERT_TRUE(runWithTimeout([firstOutput, firstFlush, channel] {
        trantor::Logger::setOutputFunction(firstOutput, firstFlush, channel);
    }));

    BoundedThread reconfigure([state, channel] {
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->reconfigurationSawOutput =
                state->condition.wait_for(lock, callbackTimeout, [&] {
                    return state->outputEntered;
                });
        }
        if (!state->reconfigurationSawOutput)
            return;
        trantor::Logger::setOutputFunction([](const char *, uint64_t) {},
                                           [state] {
                                               ++state->secondFlushCount;
                                           },
                                           channel);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->reconfigured = true;
        }
        state->condition.notify_all();
    });
    BoundedThread logging(
        [channel] { writeErrorLog(channel, "callback consistency test"); });

    const bool loggingCompleted = logging.waitFor(threadTimeout);
    const bool reconfigureCompleted = reconfigure.waitFor(threadTimeout);
    EXPECT_TRUE(loggingCompleted);
    EXPECT_TRUE(reconfigureCompleted);
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        EXPECT_TRUE(state->outputSawReconfiguration);
        EXPECT_TRUE(state->reconfigurationSawOutput);
    }
    EXPECT_EQ(state->firstFlushCount.load(), 1);
    EXPECT_EQ(state->secondFlushCount.load(), 0);
    EXPECT_TRUE(runWithTimeout([channel] { restoreStdoutCallbacks(channel); }));
}

namespace
{
struct ReplacementState
{
    std::atomic<int> destructorCount{0};
    std::atomic<int> replacementOutputCount{0};
    std::atomic<bool> destructionLoggingEnabled{true};
};

class LogOnDestroy
{
  public:
    LogOnDestroy(std::shared_ptr<ReplacementState> state, int channel)
        : state_(std::move(state)), channel_(channel)
    {
    }

    ~LogOnDestroy()
    {
        ++state_->destructorCount;
        if (state_->destructionLoggingEnabled.load())
            writeErrorLog(channel_, "replaced callback destruction");
    }

  private:
    std::shared_ptr<ReplacementState> state_;
    int channel_;
};

class CallbackWithToken
{
  public:
    explicit CallbackWithToken(std::shared_ptr<LogOnDestroy> token)
        : token_(std::move(token))
    {
    }

    void operator()(const char *, uint64_t) const
    {
    }

  private:
    std::shared_ptr<LogOnDestroy> token_;
};
}  // namespace

TEST(Logger, replacedCallbackDestructionMayLog)
{
    constexpr int channel = 23;
    auto state = std::make_shared<ReplacementState>();
    auto token = std::make_shared<LogOnDestroy>(state, channel);

    const bool installationCompleted = runWithTimeout([token, channel] {
        trantor::Logger::setOutputFunction(
            CallbackWithToken{token}, [] {}, channel);
    });
    if (!installationCompleted)
    {
        state->destructionLoggingEnabled = false;
        token.reset();
        EXPECT_TRUE(installationCompleted);
        return;
    }
    token.reset();

    const bool replacementCompleted = runWithTimeout([state, channel] {
        trantor::Logger::setOutputFunction(
            [state](const char *, uint64_t) {
                ++state->replacementOutputCount;
            },
            [] {},
            channel);
    });

    EXPECT_TRUE(replacementCompleted);
    EXPECT_EQ(state->destructorCount.load(), 1);
    EXPECT_EQ(state->replacementOutputCount.load(), 1);
    state->destructionLoggingEnabled = false;
    if (replacementCompleted)
    {
        EXPECT_TRUE(
            runWithTimeout([channel] { restoreStdoutCallbacks(channel); }));
    }
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
