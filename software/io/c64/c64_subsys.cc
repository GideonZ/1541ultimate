/*
 * c64_subsys.cc
 *
 *  Created on: Jul 16, 2015
 *      Author: Gideon
 */

#include "c64.h"
#include "x00_wrapper.h"
#include "pattern.h"
#include "c64_crt.h"
#include "c64_subsys.h"
#include <ctype.h>
#include "init_function.h"
#include "userinterface.h"
#include "u64.h"
#include "c1541.h"
#if U64
#include "command_intf.h"
#endif
#include "endianness.h"
#include "monitor_init.h"
#include "launch_path_policy.h"
#if U64 == 2
#include "wifi.h"
#endif

#define C64_BOOTCRT_DOSYNC    0x014F
#define C64_BOOTCRT_RUNCODE   0x0172
#define C64_BOOTCRT_DRIVENUM  0x0173
#define C64_BOOTCRT_NAMELEN   0x0174
#define C64_BOOTCRT_NAME      0x0175
#define C64_BOOTCRT_HANDSHAKE 0x02
#define C64_BOOTCRT_JUMPADDR  0x00AA

/* other external references */
extern uint8_t _bootcrt_65_start;
extern uint8_t _bootcrt_65_end;

static bool contains_path_separator(const char *name)
{
    while (*name) {
        if ((*name == '/') || (*name == '\\')) {
            return true;
        }
        name++;
    }
    return false;
}

// Returns either the name itself, or a trimmed copy in the caller's buffer.
// Plain names are passed on untouched: CbmFileName cuts them to 16 PETSCII
// characters itself, and needs the extension that trimming here would remove.
static const char *format_bootcrt_display_name(const char *name, char *trimmed)
{
    const int kDisplayChars = 16;
    const int kTrimmedTailChars = 13;
    int length = strlen(name);

    if ((length <= kDisplayChars) || !contains_path_separator(name)) {
        return name;
    }

    memcpy(trimmed, "...", 3);
    memcpy(trimmed + 3, name + length - kTrimmedTailChars, kTrimmedTailChars);
    trimmed[kDisplayChars] = 0;
    return trimmed;
}

// The boot cart prints the name out of the x00 header, as the host name does not identify the
// file, rendered as a host name spells a CBM name because CbmFileName reads it back (SI-144b).
static const char *x00_load_name(File *f, const char *host_name, char *rendered, int size)
{
    char cbm_name[17];
    if (!x00_skip_header(f, host_name, NULL, cbm_name) || !x00_shown_name(cbm_name)) {
        return host_name;
    }
    petscii_to_fat(cbm_name, rendered, size);
    return rendered;
}

#ifndef RECOVERYAPP
// A program that loads below the screen memory starts itself: it overwrites the stack or the vectors in
// page 3 while the KERNAL is still loading it. It can't be copied in by DMA, because the boot cart runs
// from the stack page and prints through these vectors. Such a program needs a real LOAD.
#define AUTOSTART_LOAD_LIMIT 0x0400

static bool is_autostart_prg(FileManager *fm, const char *path, const char *filename)
{
    File *f = NULL;
    uint8_t load_address[2];
    uint32_t transferred = 0;

    if (fm->fopen(path, filename, FA_READ, &f) != FR_OK) {
        return false;
    }
    x00_skip_header(f, filename, NULL);
    FRESULT res = f->read(load_address, 2, &transferred);
    fm->fclose(f);
    return (res == FR_OK) && (transferred == 2) &&
           ((load_address[0] | (load_address[1] << 8)) < AUTOSTART_LOAD_LIMIT);
}
#endif

// Leaves the same traces in the zero page as LOAD"NAME",8,1 does. Some programs load their next part
// with only a new name, and rely on the secondary address: when it is 0, the KERNAL ignores the load
// address of the file. Call this before the program is copied, as it may overwrite these locations.
static void set_load_parameters(const char *name, int length)
{
    // BASIC keeps the name at the top of its memory
    uint16_t name_address = (C64_PEEK(0x37) | (C64_PEEK(0x38) << 8)) - length;
    for (int i = 0; i < length; i++) {
        C64_POKE(name_address + i, name[i]);
    }
    C64_POKE(0x00B7, length);             // FNLEN
    C64_POKE(0x00B8, 1);                  // LA, logical file number
    C64_POKE(0x00B9, 0x60);               // SA, as LOAD leaves it
    C64_POKE(0x00BB, name_address);       // FNADR
    C64_POKE(0x00BC, name_address >> 8);
    uint8_t start_lo = C64_PEEK(0x2B);    // MEMUSS: BASIC passes the start of its program
    uint8_t start_hi = C64_PEEK(0x2C);
    C64_POKE(0x00C3, start_lo);
    C64_POKE(0x00C4, start_hi);
}

cart_def boot_cart; // static => initialized with all zeros.

static void initBootCart(void *object, void *param)
{
    int size = (int)&_bootcrt_65_end - (int)&_bootcrt_65_start;
    boot_cart.custom_addr = new uint8_t[8192];
    boot_cart.length = size;
    boot_cart.type = CART_TYPE_8K;

    memcpy(boot_cart.custom_addr, &_bootcrt_65_start, size);
    printf("%d bytes copied into boot_cart.\n", size);
}
InitFunction bootCart_initializer("Boot Cart", initBootCart, NULL, NULL);

C64_Subsys::C64_Subsys(C64 *machine)  : SubSystem(SUBSYSID_C64)
{
	taskHandle = 0;
	c64 = machine;
	fm = FileManager :: getFileManager();
	taskHandle = 0;

	taskCategory = TasksCollection :: getCategory("C64 Machine", SORT_ORDER_C64);
}

C64_Subsys::~C64_Subsys() {
    if (taskHandle) {
    	vTaskDelete(taskHandle);
    }

}

void C64_Subsys :: create_task_items(void)
{
    myActions.reset    = new Action("Reset C64", SUBSYSID_C64, MENU_C64_RESET);
    myActions.reboot   = new Action("Reboot C64", SUBSYSID_C64, MENU_C64_REBOOT);
    myActions.clearmem = new Action("Reboot (Clr Mem)", SUBSYSID_C64, MENU_C64_CLEARMEM);
    myActions.powercyc = new Action("Power Cycle", SUBSYSID_C64, MENU_C64_POWERCYCLE);
    myActions.off      = new Action("Power OFF", SUBSYSID_C64, MENU_C64_POWEROFF);
    myActions.pause    = new Action("Pause",  SUBSYSID_C64, MENU_C64_PAUSE);
    myActions.resume   = new Action("Resume", SUBSYSID_C64, MENU_C64_RESUME);
    myActions.savereu  = new Action("Save REU Memory", SUBSYSID_C64, MENU_C64_SAVEREU);
    myActions.savemem  = new Action("Save C64 Memory", SUBSYSID_C64, MENU_U64_SAVERAM);
    myActions.save_crt = new Action("Save Cartridge", SUBSYSID_C64, MENU_C64_SAVE_CARTRIDGE);
    myActions.savemp3a = new Action("Save MP3 Drv A", SUBSYSID_C64, MENU_C64_SAVE_MP3_DRV_A);
    myActions.savemp3b = new Action("Save MP3 Drv B", SUBSYSID_C64, MENU_C64_SAVE_MP3_DRV_B);
    myActions.savemp3c = new Action("Save MP3 Drv C", SUBSYSID_C64, MENU_C64_SAVE_MP3_DRV_C);
    myActions.savemp3d = new Action("Save MP3 Drv D", SUBSYSID_C64, MENU_C64_SAVE_MP3_DRV_D);
    myActions.measure  = new Action("Measure Cart Bus", SUBSYSID_C64, MENU_MEASURE_TIMING);
#if !U64
    myActions.monitor  = register_c64_machine_monitor_task ? register_c64_machine_monitor_task(MENU_C64_MONITOR) : NULL;
#endif

    taskCategory->append(myActions.reset);
    taskCategory->append(myActions.reboot);
#if U64
    taskCategory->append(myActions.clearmem);
    taskCategory->append(myActions.off);
#endif
#if U64 == 2
    taskCategory->append(myActions.powercyc);
#endif
#if DEVELOPER > 0
    taskCategory->append(myActions.pause);
    taskCategory->append(myActions.resume);
    taskCategory->append(myActions.measure);
#endif
    taskCategory->append(myActions.savemem);
    taskCategory->append(myActions.savereu);
    taskCategory->append(myActions.save_crt);
    taskCategory->append(myActions.savemp3a);
    taskCategory->append(myActions.savemp3b);
    taskCategory->append(myActions.savemp3c);
    taskCategory->append(myActions.savemp3d);
}

void C64_Subsys :: update_task_items(bool writablePath)
{
    if (C64 :: isMP3RamDrive(0) > 0) myActions.savemp3a->show(); else myActions.savemp3a->hide();
    if (C64 :: isMP3RamDrive(1) > 0) myActions.savemp3b->show(); else myActions.savemp3b->hide();
    if (C64 :: isMP3RamDrive(2) > 0) myActions.savemp3c->show(); else myActions.savemp3c->hide();
    if (C64 :: isMP3RamDrive(3) > 0) myActions.savemp3d->show(); else myActions.savemp3d->hide();

    if (C64_CRT :: is_valid()) {
        myActions.save_crt->show();
    } else {
        myActions.save_crt->hide();
    }

    if (writablePath) {
        myActions.savemem  ->enable();
        myActions.savereu  ->enable();
        myActions.save_crt ->enable();
        myActions.savemp3a ->enable();
        myActions.savemp3b ->enable();
        myActions.savemp3c ->enable();
        myActions.savemp3d ->enable();
    } else {
        myActions.savemem  ->disable();
        myActions.savereu  ->disable();
        myActions.save_crt ->disable();
        myActions.savemp3a ->disable();
        myActions.savemp3b ->disable();
        myActions.savemp3c ->disable();
        myActions.savemp3d ->disable();
    }
}


void C64_Subsys :: restoreCart(void)
{
	for (int i=0; (i<500) && (C64_CARTRIDGE_ACTIVE); i++) {
		vTaskDelay(2);
	}
	if (C64_CARTRIDGE_ACTIVE) {
	    printf("Error.. cart did not get disabled.\n");
	    c64->init_cartridge(); // hard reset
	} else {
	    printf("Cart got disabled, now restoring.\n");
	    c64->set_cartridge(NULL);
        C64_CARTRIDGE_KILL = 2; // Force update
        C64_CARTRIDGE_KILL = 2; // Force update
	}
}


// Takes the host back from the user interface and drops it as the machine's client.
// False if the menu task did not let go (logged there): the menu is still up and
// the machine must be left alone.
bool C64_Subsys :: release_client(C64 *c64)
{
    if (!c64->client) {
        return true;
    }
    if (!c64->client->release_host()) {
        return false;
    }
    c64->client = 0;
    return true;
}

SubsysResultCode_e C64_Subsys::executeCommand(SubsysCommand *cmd)
{
    File *f = 0;
    FRESULT res;
    CachedTreeNode *po;
    uint32_t transferred;
    int ram_size;
    char buffer[64] = "memory";
    uint8_t *pb;
    SubsysResultCode_e result = SSRET_OK;

    // COPY_UI_PATH: what this command does to the browser's launch directory. Cleared here,
    // captured at the end, both with the subsystem mutex held, so no other launch can come
    // between a browser launch and its capture.
    launch_path_before_command(cmd->functionID);

    // Everything below that stops, resumes, resets or restarts the machine, or copies to or from
    // its memory by what freeze() recorded, runs with the ownership lock held from before it looks
    // at the client or isFrozen, so none of it can start between freeze()'s stop and its isFrozen.
    // Commands that wait for a person (the save dialogs) are left out: the lock must never be
    // held across a wait for input. What the others wait for is the file system or a bounded
    // poll of the C64, and neither needs the menu task, so the lock cannot be part of a cycle.
    bool owned = false;
    switch (cmd->functionID) {
        case C64_UNFREEZE:
        case MENU_C64_RESET:
        case MENU_C64_PAUSE:
        case MENU_C64_RESUME:
        case MENU_C64_CLEARMEM:
        case MENU_C64_REBOOT:
        case C64_START_CART:
        case MENU_MEASURE_TIMING:
        case MENU_MEASURE_TIMING_API:
        case C64_DMA_LOAD:
        case C64_DMA_LOAD_MNT:
        case C64_DMA_LOAD_RAW:
        case C64_DRIVE_LOAD:
        case C64_DMA_BUFFER:
        case C64_DMA_RAW_WRITE:
        case C64_DMA_RAW_READ:
        case C64_DMA_RAW_READ_STOPPED:
        case C64_STOP_COMMAND:
            if (!c64->lock_ownership(C64::OWNERSHIP_WAIT)) {
                return SSRET_INTERNAL_ERROR;
            }
            owned = true;
            break;
        default:
            break;
    }

    switch (cmd->functionID) {
        case C64_PUSH_BUTTON:
            c64->setButtonPushed();
            break;
        case C64_UNFREEZE:
            if (!release_client(c64)) {
                result = SSRET_INTERNAL_ERROR;
                break;
            }
            c64->unfreeze();
            break;
        case MENU_C64_RESET:
            if (machine_monitor_request_global_reset_cancel) {
                machine_monitor_request_global_reset_cancel();
            }
            if (!release_client(c64)) {
                result = SSRET_INTERNAL_ERROR;
                break;
            }
            // The menu task may be in unfreeze() itself, closing the menu this very moment.
            // Both then run the restore one after the other, not interleaved: the lock is
            // held for the whole command, see below.
            c64->unfreeze();
            // Cold-start if Debug may have left ROM banked out.
            if (machine_monitor_global_reset_sees_debug_session &&
                machine_monitor_global_reset_sees_debug_session()) {
                c64->start_cartridge(NULL);
            } else {
                c64->reset();
            }
            break;

        case MENU_C64_PAUSE:
            // A frozen machine is stopped already, and unfreeze() needs the stop mode freeze() set.
            if (!c64->isFrozen) {
                c64->stop(false);
            }
            break;

        case MENU_C64_RESUME:
            // Only unfreeze() may release a machine the menu holds: its screen and cart are still in.
            if (!c64->isFrozen) {
                c64->resume();
            }
            break;

        case MENU_C64_CLEARMEM:
#if U64
            if (!release_client(c64)) {
                result = SSRET_INTERNAL_ERROR;
                break;
            }
            c64->clear_ram();
            c64->start_cartridge(NULL);
            break;
#endif

        case MENU_C64_POWERCYCLE:
#if U64 == 2
            wifi_machine_reboot();
#else
            result = SSRET_NOT_IMPLEMENTED;
#endif
            break;
        case MENU_C64_POWEROFF:
#if U64 == 2
            wifi_machine_off();
#elif U64 == 1
            U64_POWER_REG = 0x2B;
            U64_POWER_REG = 0xB2;
            U64_POWER_REG = 0x2B;
            U64_POWER_REG = 0xB2;
#else
            result = SSRET_NOT_IMPLEMENTED;
#endif
            break;

        case MENU_C64_REBOOT:
            if (!release_client(c64)) {
                result = SSRET_INTERNAL_ERROR;
                break;
            }
            c64->start_cartridge(NULL);
            break;

        case C64_START_CART:
            if (!release_client(c64)) {
                result = SSRET_INTERNAL_ERROR;
                break;
            }
            c64->start_cartridge((cart_def *)cmd->mode);
            break;

        case MENU_C64_SAVEREU:
            ram_size = 128 * 1024;
            ram_size <<= c64->cfg->get_value(CFG_C64_REU_SIZE);

            if ((cmd->user_interface->string_box("Save REU memory as..", buffer, 22) > 0) && (*buffer)) {
                fix_filename(buffer);
                set_extension(buffer, ".reu", 32);

                res = create_file_ask_if_exists(fm, cmd->user_interface, cmd->path.c_str(), buffer, &f);
                if (res == FR_OK) {
                    printf("Opened file successfully.\n");

                    uint32_t reu_sizes[] =
                            { 0x20000, 0x40000, 0x80000, 0x100000, 0x200000, 0x400000, 0x800000, 0x1000000 };

                    uint32_t current_reu_size = reu_sizes[c64->cfg->get_value(CFG_C64_REU_SIZE)];
                    uint32_t sectors = (current_reu_size >> 9);
                    uint32_t secs_per_step = (sectors + 31) >> 5;
                    uint32_t bytes_per_step = secs_per_step << 9;
                    uint32_t bytes_written;
                    uint32_t remain = current_reu_size;
                    uint8_t *src;
                    transferred = 0;

                    cmd->user_interface->show_progress("Saving REU file..", 32);
                    src = (uint8_t *)REU_MEMORY_BASE;

                    while (remain != 0) {
                        f->write(src, bytes_per_step, &bytes_written);
                        transferred += bytes_written;
                        cmd->user_interface->update_progress(NULL, 1);
                        remain -= bytes_per_step;
                        src += bytes_per_step;
                    }
                    cmd->user_interface->hide_progress();

                    printf("written: %d...", transferred);
                    sprintf(buffer, "Bytes saved: %d ($%8x)", transferred, transferred);
                    cmd->user_interface->popup(buffer, BUTTON_OK);

                    fm->fclose(f);
                } else {
                    printf("Couldn't open file..\n");
                    cmd->user_interface->popup(FileSystem::get_error_string(res), BUTTON_OK);
                }
            }
            break;

        case MENU_U64_SAVERAM:
            ram_size = 64 * 1024;
            if ((cmd->user_interface->string_box("Save RAM as..", buffer, 22) > 0) && (*buffer)) {
                fix_filename(buffer);
                set_extension(buffer, ".bin", 32);

                res = create_file_ask_if_exists(fm, cmd->user_interface, cmd->path.c_str(), buffer, &f);
                if (res == FR_OK) {
                    printf("Opened file successfully.\n");

                    pb = new uint8_t[ram_size];
                    c64->get_all_memory(pb);

                    uint32_t bytes_written;
                    f->write(pb, ram_size, &bytes_written);

                    printf("written: %d...", bytes_written);
                    sprintf(buffer, "bytes saved: %d ($%8x)", bytes_written, bytes_written);
                    cmd->user_interface->popup(buffer, BUTTON_OK);

                    fm->fclose(f);
                    delete[] pb;
                } else {
                    printf("Couldn't open file..\n");
                    cmd->user_interface->popup(FileSystem::get_error_string(res), BUTTON_OK);
                }
            }
            break;

        case MENU_C64_SAVE_CARTRIDGE:
            buffer[0] = 0;
            if ((cmd->user_interface->string_box("Save Cartridge as..", buffer, 28) > 0) && (*buffer)) {
                fix_filename(buffer);
                set_extension(buffer, ".crt", 32);

                // Overwriting the CRT is asked below, and its store files go with it. Store
                // files without that CRT belong to something else, so those are asked here.
                {
                    File *probe = 0;
                    bool crt_exists = (fm->fopen(cmd->path.c_str(), buffer, FA_READ, &probe) == FR_OK);
                    if (crt_exists) {
                        fm->fclose(probe);
                    }
                    if (!crt_exists && C64_CRT::store_exists(cmd->path.c_str(), buffer) &&
                        (cmd->user_interface->popup("Store files exist. Overwrite?", BUTTON_YES | BUTTON_NO) != BUTTON_YES)) {
                        break;
                    }
                }

                res = create_file_ask_if_exists(fm, cmd->user_interface, cmd->path.c_str(), buffer, &f);
                if (res == FR_OK) {
                    // Overlay and REST get here with the C64 running; stopped, the file is one image.
                    c64->lock_ownership();
                    bool stopped = c64->begin_stopped_session();
                    SubsysResultCode_e retval = C64_CRT::save_crt(f);
                    fm->fclose(f);
                    if (retval == SSRET_OK) {
                        retval = C64_CRT::save_store(cmd->path.c_str(), buffer);
                    }
                    c64->end_stopped_session(stopped);
                    c64->unlock_ownership();
                    if (retval != SSRET_OK) {
                        cmd->user_interface->popup(SubsysCommand::error_string(retval), BUTTON_OK);
                    }
                }
            }
            break;

        case MENU_C64_SAVEFLASH: // doesn't belong here, but i need it fast
            res = create_file_ask_if_exists(fm, cmd->user_interface, cmd->path.c_str(), "flash_dump.bin", &f);

            if (res == FR_OK) {
                int pages = c64->flash->get_number_of_pages();
                int page_size = c64->flash->get_page_size();
                uint8_t *page_buf = new uint8_t[page_size];
                for (int i = 0; i < pages; i++) {
                    c64->flash->read_page(i, page_buf);
                    f->write(page_buf, page_size, &transferred);
                }
                delete[] page_buf;
                fm->fclose(f);
            } else {
                printf("Couldn't open file..\n");
            }
            break;

        case MENU_MEASURE_TIMING:
            measure_timing(cmd->path.c_str());
            break;

        case MENU_MEASURE_TIMING_API:
            c64->measure_timing((uint8_t *)cmd->buffer);
            break;

        case C64_DMA_LOAD:
            res = fm->fopen(cmd->path.c_str(), cmd->filename.c_str(), FA_READ, &f);
            if (res == FR_OK) {
                char shown[52];
                const char *name = x00_load_name(f, cmd->filename.c_str(), shown, sizeof(shown));
                if (dma_load(f, NULL, 0, name, cmd->mode, c64->cfg->get_value(CFG_C64_DMA_ID)) < 0) {
                    result = SSRET_INTERNAL_ERROR;
                }
                fm->fclose(f);
            } else {
                result = SSRET_CANNOT_OPEN_FILE;
            }
            break;

#ifndef RECOVERYAPP
        case C64_DMA_LOAD_MNT:
            res = fm->fopen(cmd->path.c_str(), cmd->filename.c_str(), FA_READ, &f);
            if (res == FR_OK) {
                char shown[52];
                const char *name = x00_load_name(f, cmd->filename.c_str(), shown, sizeof(shown));
                int run_code = cmd->mode;
                if (is_autostart_prg(fm, cmd->path.c_str(), cmd->filename.c_str())) {
                    run_code |= RUNCODE_REAL_BIT; // the disk is mounted, let the C64 load it
                }
                if (dma_load(f, NULL, 0, name, run_code, c1541_A->get_current_iec_address()) < 0) {
                    result = SSRET_INTERNAL_ERROR;
                }
                fm->fclose(f);
            } else {
                result = SSRET_CANNOT_OPEN_FILE;
            }
            break;
#endif
        case C64_DMA_LOAD_RAW:
            res = fm->fopen(cmd->path.c_str(), cmd->filename.c_str(), FA_READ, &f);
            if (res == FR_OK) {
                // A raw load has no name to print; the header is still skipped, because
                // the C64 file is what follows it.
                x00_skip_header(f, cmd->filename.c_str(), NULL);
                if (dma_load_raw(f) < 0) {
                    result = SSRET_INTERNAL_ERROR;
                }
                fm->fclose(f);
            } else {
                result = SSRET_CANNOT_OPEN_FILE;
            }
            break;
        case C64_DRIVE_LOAD:
            if (dma_load(0, NULL, 0, cmd->filename.c_str(), cmd->mode, cmd->path.c_str()[0] & 0x1F) < 0) {
                result = SSRET_INTERNAL_ERROR;
            }
            if (cmd->user_interface) {
                cmd->user_interface->menu_response_to_action = MENU_HIDE;
            }
            break;
        case C64_DMA_BUFFER:
            if (dma_load(0, (const uint8_t *)cmd->buffer, cmd->bufferSize, cmd->filename.c_str(), cmd->mode,
                    c64->cfg->get_value(CFG_C64_DMA_ID)) < 0) {
                result = SSRET_INTERNAL_ERROR;
            }
            break;
        case C64_DMA_RAW_WRITE:
            if (dma_load_raw_buffer((uint16_t)cmd->mode, (uint8_t *)cmd->buffer, cmd->bufferSize, 0) < 0) {
                result = SSRET_INTERNAL_ERROR;
            }
            break;
        case C64_DMA_RAW_READ:
        case C64_DMA_RAW_READ_STOPPED:
            if (dma_load_raw_buffer((uint16_t)cmd->mode, (uint8_t *)cmd->buffer, cmd->bufferSize, 1,
                    cmd->functionID == C64_DMA_RAW_READ_STOPPED) < 0) {
                result = SSRET_INTERNAL_ERROR;
            }
            break;
        case C64_STOP_COMMAND:
            c64->stop(false);
            break;
        case MENU_C64_HARD_BOOT:
            c64->flash->reboot(0);
            break;
        case C64_READ_FLASH:
            switch (cmd->mode) {
                case FLASH_CMD_PAGESIZE:
                    *(int*)cmd->buffer = c64->flash->get_page_size();
                    break;
                case FLASH_CMD_NOPAGES:
                    *(int*)cmd->buffer = c64->flash->get_number_of_pages();
                    break;
                default:
                    if (cmd->bufferSize >= c64->flash->get_page_size())
                        c64->flash->read_page(cmd->mode - FLASH_CMD_GETPAGE, cmd->buffer);
            }
            break;
        case C64_SET_KERNAL:
            c64->enable_kernal((uint8_t*)cmd->buffer);
            // c64->reset();
            break;
        case MENU_C64_SAVE_MP3_DRV_A:
            case MENU_C64_SAVE_MP3_DRV_B:
            case MENU_C64_SAVE_MP3_DRV_C:
            case MENU_C64_SAVE_MP3_DRV_D:
            {
            int devNo = cmd->functionID - MENU_C64_SAVE_MP3_DRV_A;
            int ftype = C64::isMP3RamDrive(devNo);
            uint8_t* reu = (uint8_t *)(REU_MEMORY_BASE);
            int expSize = 1;
            const char* extension = 0;

            if (ftype == 1541) {
                expSize = 174848;
                extension = ".D64";
            }
            if (ftype == 1571) {
                expSize = 2 * 174848;
                extension = ".D71";
            }
            if (ftype == 1581) {
                expSize = 819200;
                extension = ".D81";
            }
            if (ftype == DRVTYPE_MP3_DNP) {
                expSize = C64::getSizeOfMP3NativeRamdrive(devNo);
                extension = ".DNP";
            }

            uint8_t ramBase = reu[0x7dc7 + devNo];
            uint8_t* srcAddr = reu + (((uint32_t)ramBase) << 16);

            if ((cmd->user_interface->string_box("Save RAMDISK as..", buffer, 22) > 0) && (*buffer)) {
                fix_filename(buffer);
                set_extension(buffer, extension, 32);

                res = create_file_ask_if_exists(fm, cmd->user_interface, cmd->path.c_str(), buffer, &f);
                if (res == FR_OK) {
                    printf("Opened file successfully.\n");
                    uint32_t bytes_written;

                    if (ftype == 1571) {
                        f->write(srcAddr, expSize / 2, &bytes_written);
                        uint32_t tmp;
                        f->write(srcAddr + 700 * 256, expSize / 2, &tmp);
                        bytes_written += tmp;
                    } else {
                        f->write(srcAddr, expSize, &bytes_written);
                    }
                    printf("written: %d...", bytes_written);
                    sprintf(buffer, "bytes saved: %d ($%8x)", bytes_written, bytes_written);
                    cmd->user_interface->popup(buffer, BUTTON_OK);

                    fm->fclose(f);
                } else {
                    printf("Couldn't open file..\n");
                    cmd->user_interface->popup(FileSystem::get_error_string(res), BUTTON_OK);
                }
            }
        }
            break;

        default:
            break;
    }

    launch_path_after_command(cmd->functionID, cmd->user_interface != NULL,
                              cmd->browser_path.c_str(), result == SSRET_OK);
    if (owned) {
        c64->unlock_ownership();
    }
    return result;
}

int C64_Subsys :: dma_load_raw(File *f)
{
	bool i_stopped_it = false;
	if (c64->client) {
    	if (!c64->client->release_host()) { // disconnect from user interface
    	    return -1;
    	}
    	c64->release_ownership();
	}
	if(!c64->isFrozen) {
		c64->stop(false);
        C64_MODE = MODE_NORMAL;
		i_stopped_it = true;
	}
	int bytes = load_file_dma(f, 0);

	if (i_stopped_it) {
		c64->resume();
	}
	return bytes;
}

#if U64
// A read of a running C64 does not stop the 6510 (#1120). The memory window serves each byte by
// stealing one cycle from it, and nothing longer, as long as the accesses are spaced out. Measured
// with a CIA timer loop on the C64 on a C64 Ultimate and an Ultimate 64 Elite (the cost per byte on
// the C64 Ultimate only):
// - one stolen cycle per byte;
// - with a pause of wait_10us(1) or wait_10us(2) between the bytes (10 to 15 us and 20 to 25 us:
//   wait_10us(n) waits 2n+1 counts of 5 us) no halt of 4 cycles or more; with no pause the steals
//   run together into halts of more than 230 cycles (the meter does not measure longer ones);
// - an IEC LOAD under polling hung once in 4 trials with the shorter pause and never with the longer.
// So the pause is essential, and it is the longer one. A 4 KB read takes about 150 ms with it
// (about 35 us per byte, so 64 KB take about 2.3 s).
// The bytes are not one snapshot: the machine runs all the time.
// While a program reads a UCI reply, such a read can lose a reply byte (measured); presumably
// because the 6510's read of $DF1E or $DF1F is repeated and pops twice. So while a reply is
// pending the machine is stopped instead, also in the middle of a read. Only the UCI Server task
// posts a reply, so it cannot do that between the check and the byte while the scheduler is
// suspended.
// Cost: a reply can wait about 35 us for that suspension, and the stop halts the 6510 for the
// whole range, as mode=stop does, about one cycle per byte (about 4 ms for 4 KB).
// Only the UCI reply registers are protected. Other registers that change when read (interrupt
// and status flags, auto-incrementing data ports) can still be affected by a live read.
#define READ_BYTE_GAP_10US    2
// One tick of sleep every READ_BYTES_PER_YIELD bytes, so that tasks of lower priority still run
// during a 64 KB read: a task of priority 0 gets about one tick per 2048 bytes (about 72 ms).
#define READ_BYTES_PER_YIELD  2048

#endif

int C64_Subsys :: dma_load_raw_buffer(uint16_t offset, uint8_t *buffer, int length, int rw, bool stop_cpu)
{
    // Must not release the host while frozen, or it would tear down the freeze
    // monitor; the frozen path instead routes through dma_transfer_frozen,
    // which honours the freezer's own mode/cart banking.
    bool i_stopped_it = false;
    // freeze() and unfreeze() are not atomic: the bus is in Ultimax from the stop until isFrozen
    // is set, and a copy that sees !isFrozen then reads $FF and loses its writes. Hold the
    // ownership lock, so the machine is either running or completely frozen from here to the end.
    // Bounded: a request that cannot get it fails with an error, it is not left hanging.
    if (!c64->lock_ownership(C64::OWNERSHIP_WAIT)) {
        return -1;
    }
    if (c64->client && !c64->isFrozen) {
        // A client that holds the host without a freeze behind it (freeze() declined, no PHI2).
        if (!c64->client->release_host()) { // disconnect from user interface
            c64->unlock_ownership();
            return -1;
        }
        c64->release_ownership();
    }
#if U64
    // Where the memory window reaches the C64's memory by direct DMA (U64, U64-II, C64U), a read of
    // a running machine needs no stop. A machine that is frozen or was stopped by someone else, a
    // read that asks for the stop, a read while a UCI reply is pending, and every write, take the
    // copy below. The ITU timer that wait_10us uses is shared with other tasks: the scheduler is
    // suspended around each pause and the timer is put back afterwards.
    if (rw && !stop_cpu && !c64->isFrozen && !c64->is_stopped()) {
        volatile uint8_t *src = (volatile uint8_t *)(C64_MEMORY_BASE + offset);
        int i;
        for (i = 0; i < length; i++) {
            vTaskSuspendAll();
            if (uci_reply_pending()) {
                xTaskResumeAll();
                break;
            }
            buffer[i] = src[i];
            if (i + 1 < length) {
                uint8_t timer = ioRead8(ITU_TIMER);
                wait_10us(READ_BYTE_GAP_10US);
                ioWrite8(ITU_TIMER, timer);
            }
            xTaskResumeAll();
            if ((i + 1 < length) && ((i + 1) % READ_BYTES_PER_YIELD == 0)) {
                vTaskDelay(1);
            }
        }
        if (i == length) {
            c64->unlock_ownership();
            return length;
        }
        printf("readmem: UCI reply pending, stopping the C64 for the read.\n");
        // The whole range is read again, stopped, so that it is one copy. A register that changes
        // when read, e.g. $DC0D or $D01E, may already have been read and cleared by the loop.
    }
#endif
    if(!c64->is_stopped()) {
        c64->stop(false);
        i_stopped_it = true;
    }

    if (c64->isFrozen) {
        c64->dma_transfer_frozen(offset, buffer, length, rw);
    } else {
        volatile uint8_t *dest = (volatile uint8_t *)(C64_MEMORY_BASE + offset);

        if (rw) {
            memcpy(buffer, (void *)dest, length);
        } else {
            memcpy((void *)dest, buffer, length);
        }
    }

    if (i_stopped_it) {
        c64->resume();
    }
    c64->unlock_ownership();
	return length;
}

int C64_Subsys :: dma_load(File *f, const uint8_t *buffer, const int bufferSize,
		const char *name, uint8_t run_code, uint8_t drv, uint16_t reloc)
{
	// prepare DMA load
    // Keep the client attached while a debug session owns the machine: a
    // cartridge-target debug step's run comes back through this boot cart, and
    // releasing it here skips the release_ownership() unfreeze, leaving the
    // machine DMA-held after the monitor closes.
    if(c64->client && !(machine_monitor_global_reset_sees_debug_session &&
                        machine_monitor_global_reset_sees_debug_session())) {
    	if (!release_client(c64)) {
    	    return -1;
    	}
	}
    if(!c64->isFrozen) {
    	c64->stop(false);
    }

    C64_POKE(C64_BOOTCRT_RUNCODE, run_code);

    C64_POKE(C64_BOOTCRT_DOSYNC, (c64->cfg->get_value(CFG_C64_DO_SYNC) == 1) ? 1 : 0);

    char trimmed_name[17];
    const char *display_name = format_bootcrt_display_name(name, trimmed_name);

    CbmFileName cbm;
    cbm.init(display_name);
    const char *p = cbm.getName();
    for(int i=0; i<16; i++) {
        C64_POKE(C64_BOOTCRT_NAME+i, p[i]);
    }
    C64_POKE(C64_BOOTCRT_NAMELEN, strlen(p));

    C64_POKE(C64_BOOTCRT_HANDSHAKE, 0x80); // initial boot cart handshake

    boot_cart.custom_addr = (void *)&_bootcrt_65_start;
    c64->start_cartridge(&boot_cart);

	// perform DMA load
    wait_ms(100);

	// handshake with boot cart
    c64->stop(false);

    C64_POKE(C64_BOOTCRT_DRIVENUM, drv);    // drive number for printout

	C64_POKE(C64_BOOTCRT_HANDSHAKE, 0x40);  // signal cart ready for DMA load

	if ( !(run_code & RUNCODE_REAL_BIT) ) {
        int timeout = 0;
        while(C64_PEEK(2) != 0x01) {
        	c64->resume();
            timeout++;
            if(timeout == 60) {
                c64->init_cartridge();
                return -1;
            }
            wait_ms(25);
            printf("_");
            c64->stop(false);
        }
        if (!(run_code & RUNCODE_JUMP_BIT)) {
            set_load_parameters(p, strlen(p));
        }
        if (f) {
        	load_file_dma(f, 0);
        } else {
            // If we need to jump, the first two bytes are the jump address
            if (run_code & RUNCODE_JUMP_BIT) {
            	C64_POKE(C64_BOOTCRT_JUMPADDR, buffer[0]);
            	C64_POKE(C64_BOOTCRT_JUMPADDR+1, buffer[1]);
                if (bufferSize > 2) {
                    load_buffer_dma(buffer+2, bufferSize-2, 0);
                }
            } else {
            	load_buffer_dma(buffer, bufferSize, 0);
            }
        }

        C64_POKE(C64_BOOTCRT_HANDSHAKE, 0); // signal DMA load done
        C64_POKE(C64_BOOTCRT_RUNCODE, run_code);
        C64_POKE(0x00BA, drv);    // fix drive number
	}

	printf("Resuming..\n");
    c64->resume();

    restoreCart();
    return 0;
}

int C64_Subsys :: load_file_dma(File *f, uint16_t reloc)
{
	uint32_t dma_load_buffer[128];
    uint32_t transferred = 0;
    uint16_t load_address = 0;
    uint8_t  *dma_load_buffer_b;
    dma_load_buffer_b = (uint8_t *)dma_load_buffer;

    if (f) {
        f->read(&load_address, 2, &transferred);
        if(transferred != 2) {
            printf("Can't read from file..\n");
            return -1;
        }
        load_address = le2cpu(load_address); // make sure we can interpret the word correctly (endianness)
        printf("Load address: %4x...", load_address);
    }
    if(reloc) {
    	load_address = reloc;
    	printf(" -> %4x ..", load_address);
    }
    int max_length = 65536 - int(load_address); // never exceed $FFFF
    int block = 510;
    printf("Now loading...");
	volatile uint8_t *dest = (volatile uint8_t *)(C64_MEMORY_BASE + load_address);

	/* Now actually load the file */
	int total_trans = 0;
	while (max_length > 0) {
		FRESULT fres = f->read(dma_load_buffer, block, &transferred);
		if (fres != FR_OK) {
			printf("Error reading from file. %s\n", FileSystem :: get_error_string(fres));
			return -1;
		}
		//printf("[%d]", transferred);
		total_trans += transferred;
		volatile uint8_t *d = dest;
		for (int i=0;i<transferred;i++) {
			*(d++) = dma_load_buffer_b[i];
		}
		if (transferred < block) {
			break;
		}
		dest += transferred;
		max_length -= transferred;
		block = (max_length > 512) ? 512 : max_length;
	}
	uint16_t end_address = load_address + total_trans;
	printf("DMA load complete: $%4x-$%4x\n", load_address, end_address);

	// The following pokes are documented in the C64 documentation and are not
	// Ultimate specific.
	C64_POKE(0x002D, end_address);
	C64_POKE(0x002E, end_address >> 8);
	C64_POKE(0x002F, end_address);
	C64_POKE(0x0030, end_address >> 8);
	C64_POKE(0x0031, end_address);
	C64_POKE(0x0032, end_address >> 8);
	C64_POKE(0x00AE, end_address);
	C64_POKE(0x00AF, end_address >> 8);

	C64_POKE(0x0090, 0x40); // Load status
	C64_POKE(0x0035, 0);    // FRESPC
	C64_POKE(0x0036, 0xA0);

	return total_trans;
}

int C64_Subsys :: load_buffer_dma(const uint8_t *buffer, const int bufferSize, uint16_t reloc)
{
    if (!buffer || bufferSize < 2) {
        return 0;
    }
    uint16_t load_address = 0;

    load_address = (uint16_t)buffer[0] | ((uint16_t)buffer[1]) << 8;
	printf("Load address: %4x...", load_address);

	if (reloc) {
    	load_address = reloc;
    	printf(" -> %4x ..", load_address);
    }
	volatile uint8_t *dest = (volatile uint8_t *)(C64_MEMORY_BASE + load_address);

	memcpy((void *)dest, buffer + 2, bufferSize - 2);

	uint16_t end_address = load_address + bufferSize - 2;
	printf("DMA load complete: $%4x-$%4x\n", load_address, end_address);

    // The following pokes are documented in the C64 documentation and are not
    // Ultimate specific.
	C64_POKE(0x002D, end_address);
	C64_POKE(0x002E, end_address >> 8);
	C64_POKE(0x002F, end_address);
	C64_POKE(0x0030, end_address >> 8);
	C64_POKE(0x0031, end_address);
	C64_POKE(0x0032, end_address >> 8);
	C64_POKE(0x00AE, end_address);
	C64_POKE(0x00AF, end_address >> 8);

	C64_POKE(0x0090, 0x40); // Load status
	C64_POKE(0x0035, 0);    // FRESPC
	C64_POKE(0x0036, 0xA0);

	return bufferSize - 2;
}

bool C64_Subsys :: write_vic_state(File *f)
{
    uint32_t transferred;
    uint8_t mode = C64_MODE;
    C64_MODE = 0;

    // find bank
    uint8_t bank = 3 - (c64->cia_backup[1] & 0x03);
    uint32_t addr = C64_MEMORY_BASE + (uint32_t(bank) << 14);
    if(bank == 0) {
        f->write((uint8_t *)C64_MEMORY_BASE, 0x0400, &transferred);
        f->write(c64->screen_backup, 0x0400, &transferred);
        f->write(c64->ram_backup, 0x0800, &transferred);
        f->write((uint8_t *)(C64_MEMORY_BASE + 0x1000), 0x3000, &transferred);
    } else {
        f->write((uint8_t *)addr, 16384, &transferred);
    }
    f->write(c64->color_backup, 0x0400, &transferred);
    f->write(c64->vic_backup, NUM_VICREGS, &transferred);

    C64_MODE = mode;
    return true;
}

void C64_Subsys :: measure_timing(const char *path)
{
    uint8_t *buffer = new uint8_t[64 * 1024];

    c64->measure_timing(buffer);

    // write file
    mstring fn(path);
    fn += "bus_measurement.bin";
    FILE *fo = fopen(fn.c_str(), "wb");
    if (fo) {
        int t = fwrite(buffer, 2048, 32, fo);
        printf("%d blocks written.\n", t);
        fclose(fo);
    } else {
        printf("Couldn't open file %s\n", fn.c_str());
    }

    delete[] buffer;
}
