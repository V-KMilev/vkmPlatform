// The suite's log hooks. Each test logs into its own folder, and logText() reads that log after a flush. The log is closed after the test, so that Windows lets the folder be deleted.

#include "vkm_log/log_file.h"

#include "vkm_test/hooks.h"
#include "vkm_test/scratch.h"

namespace {

void openLog(const Vkm::Test::Case&) {
    Vkm::Log::open(Vkm::Test::logPath(), "VKM-TESTS", Vkm::Log::Level::Debug);
}

void closeLog(const Vkm::Test::Case&) {
    Vkm::Log::close();
}

const Vkm::Test::Hooks g_hooks(openLog, Vkm::Log::flush, closeLog);

} // namespace
