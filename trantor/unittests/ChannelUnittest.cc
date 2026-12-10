#include <trantor/net/Channel.h>
#include <trantor/net/EventLoop.h>
#include <trantor/net/EventLoopThread.h>
#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <memory>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace trantor;
using namespace std::chrono_literals;

namespace
{
void closeSocket(int fd)
{
    if (fd < 0)
        return;
#ifdef _WIN32
    closesocket(fd);
#else
    ::close(fd);
#endif
}

void setNonBlocking(int fd)
{
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(fd, FIONBIO, &mode);
#else
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
    {
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
#endif
}

bool createLoopbackSocketPair(int fds[2])
{
    fds[0] = -1;
    fds[1] = -1;

    int listener = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    if (listener < 0)
        return false;

    sockaddr_in addr;
    std::memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (::bind(listener, reinterpret_cast<sockaddr *>(&addr), sizeof addr) !=
            0 ||
        ::listen(listener, 1) != 0)
    {
        closeSocket(listener);
        return false;
    }

    socklen_t len = sizeof addr;
    if (::getsockname(listener, reinterpret_cast<sockaddr *>(&addr), &len) != 0)
    {
        closeSocket(listener);
        return false;
    }

    int client = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    if (client < 0)
    {
        closeSocket(listener);
        return false;
    }

    if (::connect(client, reinterpret_cast<sockaddr *>(&addr), sizeof addr) !=
        0)
    {
        closeSocket(client);
        closeSocket(listener);
        return false;
    }

    int server = static_cast<int>(::accept(listener, nullptr, nullptr));
    closeSocket(listener);
    if (server < 0)
    {
        closeSocket(client);
        return false;
    }

    setNonBlocking(server);
    setNonBlocking(client);
    fds[0] = server;
    fds[1] = client;
    return true;
}

bool waitReadable(int fd)
{
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    timeval tv;
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    return ::select(fd + 1, &rfds, nullptr, nullptr, &tv) > 0;
}

class ChannelTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        loopThread_.run();
        loop_ = loopThread_.getLoop();
        ASSERT_TRUE(createLoopbackSocketPair(fds_));
    }

    void TearDown() override
    {
        if (channel_)
        {
            std::promise<void> removed;
            loop_->runInLoop([this, &removed]() {
                channel_->disableAll();
                channel_->remove();
                channel_.reset();
                removed.set_value();
            });
            removed.get_future().wait();
        }
        closeSocket(fds_[0]);
        closeSocket(fds_[1]);
    }

    void syncLoop()
    {
        std::promise<void> synced;
        loop_->queueInLoop([&synced]() { synced.set_value(); });
        ASSERT_EQ(synced.get_future().wait_for(3s), std::future_status::ready);
    }

    EventLoopThread loopThread_;
    EventLoop *loop_{nullptr};
    int fds_[2]{-1, -1};
    std::unique_ptr<Channel> channel_;
};

#if defined(__linux__) || defined(_WIN32)
TEST_F(ChannelTest, DisableAllInReadCallbackSkipsWriteCallback)
{
    // Make fds_[0] readable before enabling events so the first poll returns
    // POLLIN | POLLOUT in the same event turn.
    const char byte = 'x';
    ASSERT_EQ(::send(fds_[1], &byte, 1, 0), 1);
    ASSERT_TRUE(waitReadable(fds_[0]));

    std::promise<void> readDone;
    std::atomic<int> readCalls{0};
    std::atomic<int> writeCalls{0};

    loop_->runInLoop([this, &readDone, &readCalls, &writeCalls]() {
        channel_ = std::make_unique<Channel>(loop_, fds_[0]);
        channel_->setReadCallback([this, &readDone, &readCalls]() {
            if (readCalls.fetch_add(1) == 0)
            {
                channel_->disableAll();
                readDone.set_value();
            }
        });
        channel_->setWriteCallback([&writeCalls]() { ++writeCalls; });
        channel_->enableReading();
        channel_->enableWriting();
    });

    ASSERT_EQ(readDone.get_future().wait_for(3s), std::future_status::ready);
    syncLoop();

    EXPECT_EQ(readCalls.load(), 1);
    EXPECT_EQ(writeCalls.load(), 0);
}

TEST_F(ChannelTest, DisableWritingInReadCallbackSkipsWriteCallback)
{
    const char byte = 'y';
    ASSERT_EQ(::send(fds_[1], &byte, 1, 0), 1);
    ASSERT_TRUE(waitReadable(fds_[0]));

    std::promise<void> readDone;
    std::atomic<int> readCalls{0};
    std::atomic<int> writeCalls{0};

    loop_->runInLoop([this, &readDone, &readCalls, &writeCalls]() {
        channel_ = std::make_unique<Channel>(loop_, fds_[0]);
        channel_->setReadCallback([this, &readDone, &readCalls]() {
            char buf[8];
            (void)::recv(fds_[0], buf, sizeof buf, 0);
            if (readCalls.fetch_add(1) == 0)
            {
                channel_->disableWriting();
                readDone.set_value();
            }
        });
        channel_->setWriteCallback([&writeCalls]() { ++writeCalls; });
        channel_->enableReading();
        channel_->enableWriting();
    });

    ASSERT_EQ(readDone.get_future().wait_for(3s), std::future_status::ready);
    syncLoop();

    EXPECT_EQ(readCalls.load(), 1);
    EXPECT_EQ(writeCalls.load(), 0);
}

TEST_F(ChannelTest, PeerCloseInReadCallbackSkipsWriteCallback)
{
    // Close the peer so fds_[0] receives EOF together with writability
    // (POLLIN | POLLOUT, or POLLHUP | POLLOUT), mirroring TcpConnectionImpl
    // closing a connection while EPOLLOUT is armed.
    closeSocket(fds_[1]);
    fds_[1] = -1;
    ASSERT_TRUE(waitReadable(fds_[0]));

    std::promise<void> closedDone;
    std::atomic<int> closeOrReadCalls{0};
    std::atomic<int> writeCalls{0};

    loop_->runInLoop([this, &closedDone, &closeOrReadCalls, &writeCalls]() {
        channel_ = std::make_unique<Channel>(loop_, fds_[0]);
        auto onClose = [this, &closedDone, &closeOrReadCalls]() {
            if (closeOrReadCalls.fetch_add(1) == 0)
            {
                channel_->disableAll();
                closedDone.set_value();
            }
        };
        channel_->setReadCallback(onClose);
        channel_->setCloseCallback(onClose);
        channel_->setWriteCallback([&writeCalls]() { ++writeCalls; });
        channel_->enableReading();
        channel_->enableWriting();
    });

    ASSERT_EQ(closedDone.get_future().wait_for(3s), std::future_status::ready);
    syncLoop();

    EXPECT_EQ(closeOrReadCalls.load(), 1);
    EXPECT_EQ(writeCalls.load(), 0);
}
#endif

TEST_F(ChannelTest, DisableWritingInWriteCallbackNotCalledTwiceInSameTurn)
{
    // Make both read and write ready before polling. On kqueue, a single
    // kevent() call can enqueue the channel twice in activeChannels_;
    // disabling writing on the first callback must prevent a second
    // writeCallback_ invocation even while reading remains enabled.
    const char byte = 'z';
    ASSERT_EQ(::send(fds_[1], &byte, 1, 0), 1);
    ASSERT_TRUE(waitReadable(fds_[0]));

    std::promise<void> writeDone;
    std::atomic<int> writeCalls{0};

    loop_->runInLoop([this, &writeDone, &writeCalls]() {
        channel_ = std::make_unique<Channel>(loop_, fds_[0]);
        channel_->setReadCallback([this]() {
            char buf[8];
            (void)::recv(fds_[0], buf, sizeof buf, 0);
        });
        channel_->setWriteCallback([this, &writeDone, &writeCalls]() {
            if (writeCalls.fetch_add(1) == 0)
            {
                channel_->disableWriting();
                writeDone.set_value();
            }
        });
        channel_->enableReading();
        channel_->enableWriting();
    });

    ASSERT_EQ(writeDone.get_future().wait_for(3s), std::future_status::ready);
    syncLoop();

    EXPECT_EQ(writeCalls.load(), 1);
}

}  // namespace

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
