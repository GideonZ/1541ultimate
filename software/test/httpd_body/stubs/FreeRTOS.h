// Enough of FreeRTOS to compile the headers of the REST routes; there is one thread
#ifndef INC_FREERTOS_H
#define INC_FREERTOS_H
#include <stdint.h>
#include <stddef.h>
typedef void *SemaphoreHandle_t;
typedef void *QueueHandle_t;
typedef void *TaskHandle_t;
typedef uint32_t TickType_t;
typedef int BaseType_t;
#define pdTRUE         1
#define pdFALSE        0
#define portMAX_DELAY  0xFFFFFFFF
#define portTICK_PERIOD_MS 5
#define configTICK_RATE_HZ 200
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (void *)1; }
static inline void vSemaphoreDelete(SemaphoreHandle_t) { }
static inline int xSemaphoreTake(SemaphoreHandle_t, TickType_t) { return pdTRUE; }
static inline int xSemaphoreGive(SemaphoreHandle_t) { return pdTRUE; }
static inline int xSemaphoreTakeRecursive(SemaphoreHandle_t, TickType_t) { return pdTRUE; }
static inline int xSemaphoreGiveRecursive(SemaphoreHandle_t) { return pdTRUE; }
static inline void vTaskDelay(TickType_t) { }
static inline TaskHandle_t xTaskGetCurrentTaskHandle(void) { return 0; }
#endif
