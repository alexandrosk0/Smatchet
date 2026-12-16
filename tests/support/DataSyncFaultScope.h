#pragma once

#include "FileIo.h"

namespace smatchet_tests {

// Makes every durable file write (smatchet_config.json included) fail until Clear() or scope exit.
struct DataSyncFaultScope {
    DataSyncFaultScope() { smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::IoError); }
    DataSyncFaultScope(const DataSyncFaultScope&) = delete;
    DataSyncFaultScope& operator=(const DataSyncFaultScope&) = delete;
    ~DataSyncFaultScope() { Clear(); }
    void Clear() { smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::None); }
};

} // namespace smatchet_tests
