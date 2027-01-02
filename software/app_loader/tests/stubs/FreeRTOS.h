// Heap of the firmware for the host tests, implemented by the test.
#pragma once
#include <stddef.h>

void *pvPortMalloc(size_t size);
void vPortFree(void *ptr);
