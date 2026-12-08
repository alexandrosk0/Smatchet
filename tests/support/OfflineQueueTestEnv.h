#ifndef SMATCHET_TESTS_OFFLINE_QUEUE_TEST_ENV_H
#define SMATCHET_TESTS_OFFLINE_QUEUE_TEST_ENV_H

// OfflineQueueTestEnvGuard — the name the OfflineQueueService test TUs use for the shared per-test environment
// guard. It was a near-copy of TestEnvGuard (unique temp dir, ConfigManager redirected, `read_only_mode=false`
// config); TestEnvGuard now does the same drain-then-remove cleanup, so this is an alias and the two cannot drift.

#include "TestEnvGuard.h"

namespace smatchet_tests {

using OfflineQueueTestEnvGuard = TestEnvGuard;

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_OFFLINE_QUEUE_TEST_ENV_H
