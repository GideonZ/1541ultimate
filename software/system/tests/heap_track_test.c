#include "heap_track.h"
#include "heap_track_test_rtos.h"

#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static pthread_mutex_t scheduler = PTHREAD_MUTEX_INITIALIZER;
static unsigned lock_count;

void vTaskSuspendAll(void)
{
    assert(pthread_mutex_lock(&scheduler) == 0);
    lock_count++;
}

BaseType_t xTaskResumeAll(void)
{
    assert(pthread_mutex_unlock(&scheduler) == 0);
    return 0;
}

static void *block(unsigned n)
{
    return (void *)(uintptr_t)(0x1000 + n * 0x80);
}

static void *churn(void *arg)
{
    unsigned n = (unsigned)(uintptr_t)arg;
    for (int i = 0; i < 100000; i++) {
        heap_track_record(block(n), n + 1, block(n));
        heap_track_forget(block(n));
    }
    heap_track_record(block(n), n + 1, block(n));
    return NULL;
}

int main(void)
{
    HeapTrackCaller_t callers[4];
    HeapTrackTotals_t totals;
    pthread_t threads[2];

    heap_track_reset();
    heap_track_record(block(0), 10, block(0));
    heap_track_record(block(1), 20, block(1));
    assert(heap_track_report(callers, 4, &totals) == 2);
    assert(totals.live_blocks == 2 && totals.live_bytes == 30 && totals.evicted == 0);
    assert(callers[0].caller == block(1) && callers[0].bytes == 20);

    heap_track_forget(block(0));
    assert(heap_track_report(callers, 4, &totals) == 1);
    assert(totals.live_blocks == 1 && totals.live_bytes == 20);

    heap_track_reset();
    assert(heap_track_report(callers, 4, &totals) == 0);
    assert(totals.live_blocks == 0 && totals.evicted == 0);

    assert(pthread_create(&threads[0], NULL, churn, (void *)(uintptr_t)0) == 0);
    assert(pthread_create(&threads[1], NULL, churn, (void *)(uintptr_t)1) == 0);
    for (int i = 0; i < 100; i++) {
        int used = heap_track_report(callers, 4, &totals);
        assert(used == (int)totals.live_blocks && totals.evicted == 0);
    }
    assert(pthread_join(threads[0], NULL) == 0);
    assert(pthread_join(threads[1], NULL) == 0);
    assert(heap_track_report(callers, 4, &totals) == 2);
    assert(totals.live_blocks == 2 && totals.live_bytes == 3 && totals.evicted == 0);

    heap_track_record(block(2), 3, block(2));
    heap_track_record(block(3), 4, block(3));
    heap_track_record(block(4), 5, block(4));
    assert(heap_track_report(callers, 4, &totals) == 4);
    assert(totals.live_blocks == 4 && totals.evicted == 1);
    assert(lock_count > 400000);

    puts("heap_track_test: PASS");
    return 0;
}
