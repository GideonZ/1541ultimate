#include <string.h>
#include "host_test/host_test.h"
#include "isr_test_api.h"
#include "cmd_buffer.h"

// No case raises an interrupt to end the wait for a buffer: whoever returns one has to go on with reception
static void exhaust_rx(void)
{
    isr_reset();
    const uint8_t f[] = { 0xC0, 0x55, 0xC0 };
    for (int i = 0; i < NUM_RX_BUFFERS; i++) {
        isr_interrupt(f, sizeof(f), 0);
    }
}

static const uint8_t frame[] = { 0xC0, 0x11, 0xDB, 0xDC, 0xDB, 0xDD, 0x22, 0xC0 };

static void check_frame(void)
{
    int size, dropped;
    for (int i = 1; i < NUM_RX_BUFFERS; i++) {
        ASSERT_TRUE(isr_received(&size, &dropped, 0));
        EXPECT_EQ(size, 1);
    }
    uint8_t data[4];
    const uint8_t expected[] = { 0x11, 0xC0, 0xDB, 0x22 };
    ASSERT_EQ(isr_read_received(data, sizeof(data)), 4);
    EXPECT_EQ(memcmp(data, expected, sizeof(data)), 0);
    EXPECT_FALSE(isr_received(&size, &dropped, 0));
}

TEST(IsrBackpressure, a_returned_buffer_resumes_the_frame)
{
    exhaust_rx();
    isr_interrupt(frame, 3, 0);
    EXPECT_FALSE(isr_rx_enabled());
    EXPECT_EQ(isr_rx_left(), 2);
    isr_interrupt(frame + 3, sizeof(frame) - 3, 0);
    isr_clear_rx_status();
    EXPECT_EQ(isr_rx_left(), (int)sizeof(frame) - 1);
    int size, dropped;
    ASSERT_TRUE(isr_received(&size, &dropped, 0));
    EXPECT_TRUE(isr_rx_enabled());
    check_frame();
}

TEST(IsrBackpressure, transmitting_a_reply_returns_an_rx_buffer)
{
    exhaust_rx();
    isr_interrupt(frame, sizeof(frame), 0);
    isr_clear_rx_status();
    EXPECT_FALSE(isr_rx_enabled());
    ASSERT_TRUE(isr_reply_received());
    EXPECT_EQ(isr_tx_pending(), 1);
    isr_tx_interrupt();
    EXPECT_EQ(isr_tx_pending(), 0);
    EXPECT_TRUE(isr_rx_enabled());
    check_frame();
}

TEST(IsrBackpressure, a_reply_sent_from_the_task_resumes_receive)
{
    exhaust_rx();
    isr_interrupt(frame, sizeof(frame), 0);
    isr_clear_rx_status();
    EXPECT_FALSE(isr_rx_enabled());
    isr_txm(1);
    ASSERT_TRUE(isr_reply_received());
    EXPECT_EQ(isr_tx_pending(), 0);
    EXPECT_TRUE(isr_rx_enabled());
    check_frame();
}

TEST(IsrBackpressure, a_failed_reply_enqueue_returns_the_rx_buffer)
{
    exhaust_rx();
    for (int i = 0; i < NUM_TX_BUFFERS; i++) {
        ASSERT_TRUE(isr_reply(4));
    }
    isr_interrupt(frame, sizeof(frame), 0);
    isr_clear_rx_status();
    EXPECT_FALSE(isr_rx_enabled());
    EXPECT_FALSE(isr_reply_received());
    EXPECT_TRUE(isr_rx_enabled());
    check_frame();
}

TEST(IsrBackpressure, overflow_discards_the_waiting_start)
{
    exhaust_rx();
    isr_interrupt(frame, 3, 0);
    EXPECT_FALSE(isr_rx_enabled());
    isr_overflow();
    int size, dropped;
    ASSERT_TRUE(isr_received(&size, &dropped, 0));
    EXPECT_EQ(isr_rx_left(), 0);
    const uint8_t tail[] = { 0x33, 0x44, 0xC0 };
    isr_interrupt(tail, sizeof(tail), 0);
    isr_interrupt(frame, sizeof(frame), 0);
    check_frame();
}
