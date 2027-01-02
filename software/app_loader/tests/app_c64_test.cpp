// Host test of the 'c64' table: calls reach the bus, and the registers are as before when the app is done.

#include "app_c64.h"
#include "c64.h"
#include "host_test/host_test.h"
#include "u64.h"

#include <string.h>

uint8_t c64_bus[0x10000];
uint8_t c64_regs[8];

static const u2p_c64_api_t &c64 = app_c64_table;

static void reset()
{
    for (unsigned int i = 0; i < sizeof(c64_regs); i++) {
        c64_regs[i] = 0x10 * (i + 1);
    }
    for (int i = 0; i < 0x10000; i++) {
        c64_bus[i] = (uint8_t)(i ^ (i >> 8));
    }
}

TEST(AppC64, ReadsAndWritesTheBus)
{
    uint8_t buf[16];
    reset();
    EXPECT_EQ(0x80, (int)c64.peek(0x8000));
    c64.poke(0xDE00, 5);
    EXPECT_EQ(5, (int)c64_bus[0xDE00]);
    EXPECT_EQ(16, c64.read(0xFFF0, buf, 16));
    EXPECT_TRUE(!memcmp(buf, c64_bus + 0xFFF0, 16));
    EXPECT_EQ(U2P_ERR_ARG, c64.read(0xFFF1, buf, 16));
    EXPECT_EQ(U2P_ERR_ARG, c64.read(0, NULL, 1));
    EXPECT_EQ(U2P_ERR_ARG, c64.read(0, buf, -1));
}

TEST(AppC64, ReportsTheCartridge)
{
    reset();
    U64_CART_DETECT = 0xFD;
    EXPECT_EQ(1, (int)c64.cart_detect());
    EXPECT_EQ(2, c64.cart_preference());
}

TEST(AppC64, RestoresTheBus)
{
    for (int by_app = 0; by_app < 2; by_app++) {
        uint8_t regs[sizeof(c64_regs)];
        reset();
        memcpy(regs, c64_regs, sizeof(regs));
        uint8_t ddr = c64_bus[0];
        uint8_t port = c64_bus[1];

        c64.cart_setup_bus();
        EXPECT_EQ(0, (int)C64_DMA_MEMONLY);
        EXPECT_EQ(0, (int)C64_BUS_INTERNAL);
        EXPECT_EQ(0x0F, (int)C64_BUS_EXTERNAL);
        EXPECT_EQ(0x37, (int)c64_bus[1]);
        EXPECT_TRUE(C64_SERVE_CONTROL & SERVE_WHILE_STOPPED);
        c64.cart_mode(0);
        c64.cart_setup_bus(); // a second call must not save the changed values
        if (by_app) {
            c64.cart_restore_bus();
        }
        app_c64_release();

        EXPECT_TRUE(!memcmp(regs, c64_regs, sizeof(regs)));
        EXPECT_EQ((int)ddr, (int)c64_bus[0]);
        EXPECT_EQ((int)port, (int)c64_bus[1]);
    }
}

TEST(AppC64, ReleaseWithoutSetupChangesNothing)
{
    uint8_t regs[sizeof(c64_regs)];
    reset();
    memcpy(regs, c64_regs, sizeof(regs));
    app_c64_release();
    EXPECT_TRUE(!memcmp(regs, c64_regs, sizeof(regs)));
}
