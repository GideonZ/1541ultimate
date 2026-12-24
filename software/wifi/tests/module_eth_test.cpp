#include "module_script.h"

extern "C" {
void cmd_send_eth_packet(command_buf_t *buf);
extern int eth_attempts, eth_free_count, eth_oom_count;
extern esp_err_t eth_result;
extern TickType_t eth_ticks;
}

static void send_packet(int oom_count, esp_err_t result)
{
    eth_attempts = eth_free_count = eth_ticks = 0;
    eth_oom_count = oom_count;
    eth_result = result;
    command_buf_t buf = {};
    rpc_send_eth_req *req = (rpc_send_eth_req *)buf.data;
    req->length = 60;
    buf.size = offsetof(rpc_send_eth_req, data) + req->length;
    cmd_send_eth_packet(&buf);
    EXPECT_EQ(eth_free_count, 1);
}

TEST(Ethernet, retries_only_out_of_memory)
{
    send_packet(2, ESP_OK);
    EXPECT_EQ(eth_attempts, 3);
    EXPECT_EQ(eth_ticks, 2u);
    send_packet(2, 0x3015); // ESP_ERR_WIFI_NOT_ASSOC
    EXPECT_EQ(eth_attempts, 3);
    EXPECT_EQ(eth_ticks, 2u);
    send_packet(0, 0x3015);
    EXPECT_EQ(eth_attempts, 1);
    EXPECT_EQ(eth_ticks, 0u);
    send_packet(0, ESP_OK);
}

TEST(Ethernet, waits_nine_ticks_for_a_buffer)
{
    send_packet(9, ESP_OK);
    EXPECT_EQ(eth_ticks, 9u);
    EXPECT_EQ(eth_attempts, 10);
}

TEST(Ethernet, bounds_continuous_exhaustion)
{
    send_packet(2, 0x3015);
    EXPECT_EQ(eth_ticks, 2u);
    send_packet(1000, ESP_OK);
    EXPECT_EQ(eth_ticks, pdMS_TO_TICKS(90) - 2);
    EXPECT_EQ(eth_attempts, (int)pdMS_TO_TICKS(90) - 1);
    for (int i = 0; i < NUM_RX_BUFFERS; i++) {
        send_packet(1000, ESP_OK);
        EXPECT_EQ(eth_ticks, 0u);
        EXPECT_EQ(eth_attempts, 1);
    }
    send_packet(0, ESP_OK);
    send_packet(9, ESP_OK);
    EXPECT_EQ(eth_attempts, 10);
}
