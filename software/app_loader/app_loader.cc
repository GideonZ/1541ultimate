/*
 * app_loader.cc
 *
 * App loader: loads an app from a .u2a file and runs it in a task of its own.
 */

#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "app_c64.h"
#include "app_format.h"
#include "app_image.h"
#include "app_loader.h"
#include "app_menu.h"
#include "app_resources.h"
#include "app_tables.h"
#include "c64.h"
#include "pattern.h"
#include "userinterface.h"

#define APP_STACK_SIZE (16 * configMINIMAL_STACK_SIZE)

#ifdef RISCV
#define NATIVE_ARCH U2A_ARCH_RISCV32

// The instruction cache may still hold code of the app that was loaded before. The core has no fence.i, but the cache
// is direct mapped and 2 KB in size (neorv32_wrapper.vhd), so running through 2 KB of other code replaces all of it.
extern "C" void app_icache_sweep(void);
__asm__(".pushsection .text.app_icache_sweep, \"ax\", @progbits\n"
        ".balign 4\n"
        ".global app_icache_sweep\n"
        "app_icache_sweep:\n"
        ".rept 512\n"
        "nop\n"
        ".endr\n"
        "ret\n"
        ".popsection\n");
#else
#define NATIVE_ARCH U2A_ARCH_NIOS2

static void app_icache_sweep(void) {} // the Nios II of the U64 has no cache
#endif

typedef int (*app_entry_t)(const u2p_api_t *api, const u2p_app_context_t *ctx);

struct AppTaskParams
{
    app_entry_t entry;
    u2p_app_context_t context;
    SemaphoreHandle_t done;
    int exit_code;
};

static void app_task(void *arg)
{
    AppTaskParams *params = (AppTaskParams *)arg;
    params->exit_code = params->entry(&app_api, &params->context);
    xSemaphoreGive(params->done);
    vTaskDelete(NULL);
}

// Runs the loaded app and waits for it. Returns false when there is no memory for its task.
static bool run_task(AppTaskParams &params)
{
    params.done = xSemaphoreCreateBinary();
    if (!params.done) {
        return false;
    }
    bool started = xTaskCreate(app_task, "App", APP_STACK_SIZE, &params, tskIDLE_PRIORITY + 2, NULL) == pdPASS;
    if (started) {
        xSemaphoreTake(params.done, portMAX_DELAY);
    }
    vSemaphoreDelete(params.done);
    return started;
}

static const char *load_and_run(UserInterface *ui, const char *path, const char *action, const char *selected_file)
{
    C64 *machine = C64::getMachine();
    if (machine && machine->exists() && !machine->is_stopped()) {
        return "Freeze the C64 first.";
    }

    FileManager *fm = FileManager::getFileManager();
    File *file = NULL;
    if ((fm->fopen(path, FA_READ, &file) != FR_OK) || !file) {
        return "Cannot open the app file.";
    }
    AppManifest *manifest = new AppManifest;
    uint32_t entry_offset = 0;
    const char *error = app_image_load(file, NATIVE_ARCH, (uint8_t *)U2A_LOAD_ADDR, *manifest, entry_offset);
    fm->fclose(file);
    if (!error && !action && manifest->id[0]) { // "Run App"
        app_menu_register(ui, path, *manifest);
    }
    delete manifest;
    if (error) {
        return error;
    }
    app_icache_sweep();

    AppTaskParams params;
    memset(&params, 0, sizeof(params));
    params.entry = (app_entry_t)(U2A_LOAD_ADDR + entry_offset);
    params.context.size = sizeof(params.context);
    params.context.app_path = path;
    params.context.action = action;
    params.context.selected_file = selected_file;

    printf("App loader: starting %s\n", path);
    app_tables_set_ui(ui);
    bool started = run_task(params);
    int released = app_resources_release();
    app_c64_release();
    app_tables_set_ui(NULL);
    if (!started) {
        return "Not enough memory to start the app.";
    }
    printf("App loader: exit code %d, %d resource(s) released\n", params.exit_code, released);
    ui->appear(); // the app may have used the whole screen
    return NULL;
}

SubsysResultCode_e app_loader_run(UserInterface *ui, const char *path, const char *action, const char *selected_file)
{
    // There is one app area, and the menu can be open on more than one screen.
    static bool running = false;

    if (!ui) {
        return SSRET_NO_USER_INTERFACE;
    }
    taskENTER_CRITICAL();
    bool busy = running;
    running = true;
    taskEXIT_CRITICAL();

    const char *error = "Another app is running.";
    if (!busy) {
        error = load_and_run(ui, path, action, selected_file);
        running = false;
    }
    if (error) {
        char msg[100];
        snprintf(msg, sizeof(msg), "%.36s\n%s", get_filename(path), error);
        ui->popup(msg, BUTTON_OK);
        return SSRET_GENERIC_ERROR;
    }
    return SSRET_OK;
}
