// The TapePlayer task runs poll() under the subsystem lock. The holder can keep that lock for
// longer than the lock timeout (Stop closes the file under it, and the close can block in the
// FileManager). The task must then neither poll nor give the mutex: on the target a give by a
// task that does not hold it stops the CPU in configASSERT.
#include <stdio.h>
#include "host_test/host_test.h"
#include "tape_controller.h"
#include "c64.h"

// ------------------------------------------------------------------ the mutex
enum Owner { FREE, TAPE_TASK, OTHER_TASK };
static Owner owner;
static int foreign_gives;

SemaphoreHandle_t xSemaphoreCreateMutex(void) { static int m; return &m; }
void vSemaphoreDelete(SemaphoreHandle_t) { }
BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t)
{
    if (owner != FREE) return pdFALSE; // the wait runs out
    owner = TAPE_TASK;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t)
{
    if (owner != TAPE_TASK) { foreign_gives++; return pdFALSE; }
    owner = FREE;
    return pdTRUE;
}

// ------------------------------------------------------------------ the task
static TaskFunction_t task_body;
static void *task_arg;
static int delays, max_delays;
static Owner owner_after_first_delay;
struct TaskEnd { };

BaseType_t xTaskCreate(TaskFunction_t fn, const char *, uint16_t, void *arg, int, TaskHandle_t *handle)
{
    task_body = fn;
    task_arg = arg;
    *handle = 0;
    return pdPASS;
}
void vTaskDelete(TaskHandle_t) { }
void vTaskDelay(TickType_t)
{
    if (++delays >= max_delays) throw TaskEnd();
    owner = owner_after_first_delay;
}

// ------------------------------------------------------------------ the rest of the outside world
uint8_t c2n_play_regs[0x1000];
uint32_t getFpgaCapabilities(void) { return CAPAB_C2N_STREAMER; }

static int closes;
FileManager *FileManager::getFileManager() { static FileManager fm; return &fm; }
void FileManager::fclose(File *) { closes++; }

// Starts the task with a tape file whose medium has gone, so that one poll() closes it.
static void run_task(Owner first, Owner later, int polls)
{
    static TapeController tc;
    static File file((FileSystem *)&closes);
    owner = FREE;
    tc.close();
    tc.set_file(&file, 0, 0, 0);
    file.invalidate(); // the medium goes away, so the next poll() closes the file
    owner = first;
    owner_after_first_delay = later;
    foreign_gives = closes = delays = 0;
    max_delays = polls;
    try {
        task_body(task_arg);
    } catch (const TaskEnd &) {
    }
}

TEST(TapePlayer, polls_under_the_lock_and_releases_it)
{
    run_task(FREE, FREE, 1);
    EXPECT_EQ(closes, 1);
    EXPECT_EQ(foreign_gives, 0);
    EXPECT_EQ((int)owner, (int)FREE);
}

TEST(TapePlayer, leaves_a_lock_it_did_not_get_alone)
{
    run_task(OTHER_TASK, OTHER_TASK, 1);
    EXPECT_EQ(closes, 0);
    EXPECT_EQ(foreign_gives, 0);
    EXPECT_EQ((int)owner, (int)OTHER_TASK);
}

TEST(TapePlayer, polls_again_once_the_lock_is_free)
{
    run_task(OTHER_TASK, FREE, 2);
    EXPECT_EQ(closes, 1);
    EXPECT_EQ(foreign_gives, 0);
    EXPECT_EQ((int)owner, (int)FREE);
}
