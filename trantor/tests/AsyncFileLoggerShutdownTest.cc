#include <trantor/utils/AsyncFileLogger.h>
#include <trantor/utils/Logger.h>
#include <memory>

namespace
{
struct LogAfterCallbacks
{
    ~LogAfterCallbacks()
    {
        LOG_INFO << "default after callback cleanup";
        LOG_RAW_TO(0) << "raw after callback cleanup\n";
        LOG_ERROR_TO(0) << "indexed error after callback cleanup";
    }
};

struct LogBeforeCallbacks
{
    ~LogBeforeCallbacks()
    {
        LOG_INFO_TO(0) << "indexed before callback cleanup";
    }
};
}  // namespace

int main()
{
    static LogAfterCallbacks logAfterCallbacks;
    auto logger = std::make_shared<trantor::AsyncFileLogger>();
    logger->setFileName("shutdown");
    logger->setSwitchOnLimitOnly();
    logger->startLogging();

    const auto output = [logger](const char *message, uint64_t length) {
        logger->output(message, length);
    };
    const auto flush = [logger]() { logger->flush(); };
    trantor::Logger::setOutputFunction(output, flush);
    trantor::Logger::setOutputFunction(output, flush, 0);
    static LogBeforeCallbacks logBeforeCallbacks;

    LOG_INFO << "default before exit";
    LOG_ERROR << "queued before exit";
}
