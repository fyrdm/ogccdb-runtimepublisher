#include <gtest/gtest.h>

#include <cpl_conv.h>

#include "ogccdb/runtime/ogccdb_runtime.h"

extern "C" int ogccdb_rt_c_smoke(void);

TEST(CApi, CompilesAsCAndWorks) { EXPECT_EQ(ogccdb_rt_c_smoke(), 0); }

TEST(CApi, OpenMissingStoreFails) {
    EXPECT_EQ(ogccdb_rt_open("/nonexistent/cdb", nullptr), nullptr);
    EXPECT_NE(std::string(ogccdb_rt_last_error()), "");
}

TEST(CApi, SetsRasterLibraryOptions) {
    ogccdb_rt_set_option("OGCCDB_RT_TEST_OPTION", "on");
    EXPECT_STREQ(CPLGetConfigOption("OGCCDB_RT_TEST_OPTION", nullptr), "on");
    ogccdb_rt_set_option("OGCCDB_RT_TEST_OPTION", nullptr);
    EXPECT_EQ(CPLGetConfigOption("OGCCDB_RT_TEST_OPTION", nullptr), nullptr);
    ogccdb_rt_set_option(nullptr, "ignored");
}
