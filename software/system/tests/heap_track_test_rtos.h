#ifndef HEAP_TRACK_TEST_RTOS_H
#define HEAP_TRACK_TEST_RTOS_H

#define INC_FREERTOS_H
#define INC_TASK_H

typedef int BaseType_t;
void vTaskSuspendAll(void);
BaseType_t xTaskResumeAll(void);

#endif
