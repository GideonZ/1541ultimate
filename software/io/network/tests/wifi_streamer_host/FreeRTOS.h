// Stand-in for the FreeRTOS calls of io/network/wifi_streamer.cc on the build host. Ticks are
// counted by vTaskDelay, which also lets the register fake advance (wifi_streamer_test.cpp).
#ifndef WIFI_STREAMER_HOST_FREERTOS_H
#define WIFI_STREAMER_HOST_FREERTOS_H
#include <stdint.h>
#include <stddef.h>
typedef long BaseType_t;
typedef uint32_t TickType_t;
#define pdTRUE                  1
#define pdFALSE                 0
#define portMAX_DELAY           ((TickType_t)0xFFFFFFFFu)
#define configTICK_RATE_HZ      200
#define pdMS_TO_TICKS(ms)       ((TickType_t)(((TickType_t)(ms) * configTICK_RATE_HZ) / 1000))
#endif
