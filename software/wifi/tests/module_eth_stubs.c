int eth_attempts, eth_free_count, eth_oom_count;
esp_err_t eth_result;
TickType_t eth_ticks;

esp_err_t esp_netif_transmit(esp_netif_t *netif, void *data, size_t len)
{
    eth_attempts++;
    return eth_attempts <= eth_oom_count ? ESP_ERR_NO_MEM : eth_result;
}

BaseType_t my_uart_free_buffer(uint8_t uart_num, command_buf_t *buf)
{
    eth_free_count++;
    return pdTRUE;
}

void vTaskDelay(TickType_t ticks) { eth_ticks += ticks; }
