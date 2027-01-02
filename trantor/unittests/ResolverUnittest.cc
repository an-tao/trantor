#include <trantor/net/Resolver.h>
#include <gtest/gtest.h>
#include <cstdlib>
#include <future>
#include <memory>

using namespace trantor;

namespace
{
const char *const host = "127.0.0.1";

struct ResolveAtExit
{
    std::shared_ptr<Resolver> resolver;

    ~ResolveAtExit()
    {
        bool resolved = false;
        // A cached address is given before resolve() returns.
        resolver->resolve(host, [&resolved](const InetAddress &address) {
            resolved = address.toIp() == host;
        });
        std::_Exit(resolved ? 0 : 1);
    }
};

void resolveAfterStaticDestruction()
{
    // Made before the DNS cache, so it is destroyed after the cache.
    static ResolveAtExit resolveAtExit;
    resolveAtExit.resolver = Resolver::newResolver();
    std::promise<void> cached;
    resolveAtExit.resolver->resolve(host, [&cached](const InetAddress &) {
        cached.set_value();
    });
    cached.get_future().wait();
    std::exit(2);
}
}  // namespace

TEST(ResolverTest, useCacheDuringProcessExit)
{
    EXPECT_EXIT(resolveAfterStaticDestruction(),
                testing::ExitedWithCode(0),
                "");
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
