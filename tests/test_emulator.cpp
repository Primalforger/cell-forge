#include "emulator.h"

#include <gtest/gtest.h>

TEST(Emulator, VersionNonEmpty) {
    EXPECT_FALSE(cellforge::version().empty());
}

TEST(Emulator, VersionIsSemver) {
    EXPECT_EQ(cellforge::version(), "0.1.0");
}

TEST(Emulator, LoggingInitializes) {
    EXPECT_NO_THROW(cellforge::init_logging());
}