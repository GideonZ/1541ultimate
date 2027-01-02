/*
 * ide64.cc
 *
 * IDE64 ATA device emulation. The FPGA (ide64_ata.vhd) handles the C64 bus,
 * the task file, BSY/DRQ and the 512-byte sector buffer; this driver executes
 * the ATA commands against a disk image file (.hdd / .cfa / .img).
 *
 * Behaviour follows VICE (src/core/ata.c, src/c64/cart/ide64.c).
 */

#include <stdio.h>
#include <string.h>
#include "ide64.h"
#include "pclink_reply.h"
#include "c64.h"
#include "itu.h"
#include "filemanager.h"
#include "init_function.h"
#include "rtc.h"
#include "socket.h"

#define CFG_IDE64_IMAGE  0x01
#define CFG_IDE64_MOUNT  0x02
#define CFG_IDE64_PCLINK 0x03
#define CFG_IDE64_PCPORT 0x04

static struct t_cfg_definition ide64_config[] = {
    { CFG_IDE64_MOUNT,  CFG_TYPE_ENUM,   "Mount Image at Startup", "%s", en_dis, 0,   1, 0 },
    { CFG_IDE64_IMAGE,  CFG_TYPE_STRING, "Drive 0 Image",          "%s", NULL,   0, 127, (long)"" },
    { CFG_IDE64_PCLINK, CFG_TYPE_ENUM,   "PCLink TCP Server",      "%s", en_dis, 0,   1, 1 },
    { CFG_IDE64_PCPORT, CFG_TYPE_STRING, "PCLink TCP Port",        "%s", NULL,   2,   8, (long)"64245" },
    { CFG_TYPE_END,     CFG_TYPE_END,    "",                       "",   NULL,   0,   0, 0 } };

static Ide64 *ide64_instance = NULL;

Ide64 *Ide64 :: getIde64()
{
    return ide64_instance;
}

InitFunction ide64_init("IDE64", [](void *_obj, void *_param) {
    if (C64::has_ide64()) {
        ide64_instance = new Ide64();
        ide64_instance->init();
    }
}, NULL, NULL, 99);

/*********************************************************************/
/* Geometry                                                          */
/*********************************************************************/
static uint16_t be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

bool Ide64Drive :: is_formatted(const uint8_t *header)
{
    return (memcmp(header, "C64-IDE V", 9) == 0) || (memcmp(header + 8, "C64 CFS V", 9) == 0);
}

// detect_ide64_image() and the CHS calculation of ata_poweron() in VICE
void Ide64Drive :: detect_geometry(void)
{
    uint8_t header[24];
    uint32_t transferred = 0;

    size = file->get_size64() >> 9;
    cylinders = heads = sectors = 0;

    file->seek(0);
    if ((file->read(header, 24, &transferred) != FR_OK) || (transferred < 24)) {
        memset(header, 0, sizeof(header));
    }

    if (memcmp(header, "C64-IDE V", 9) == 0) { // old filesystem, always CHS
        cylinders = be16(&header[0x10]) + 1;
        heads = (header[0x12] & 0x0f) + 1;
        sectors = header[0x13];
        size = (uint32_t)cylinders * heads * sectors;
    } else if (memcmp(header + 8, "C64 CFS V", 9) == 0) {
        if (header[0x04] & 0x40) { // LBA
            size = be32(&header[0x04]) & 0x0fffffff;
        } else { // CHS
            cylinders = be16(&header[0x05]) + 1;
            heads = (header[0x04] & 0x0f) + 1;
            sectors = header[0x07];
            size = (uint32_t)cylinders * heads * sectors;
        }
    }

    if ((sectors < 1) || (sectors > 63) || (cylinders > 65535) ||
        ((uint32_t)sectors * heads * cylinders > 16514064)) {
        uint32_t sz = (size > 16514064) ? 16514064 : size;
        uint32_t h = 1, s = 1, i = 63, c = sz;
        while ((i > 1) && (c > 1)) {
            if ((c % i) == 0) {
                if (s * i <= 63) {
                    s *= i; c /= i;
                    continue;
                }
                if (h * i <= 16) {
                    h *= i; c /= i;
                    continue;
                }
            }
            i--;
        }
        for (;;) {
            if (sz <= 1032192) {
                if (c <= 1024) {
                    break;
                }
            } else {
                if ((h < 5) && (c < 65536)) {
                    break;
                }
                if ((h < 9) && (c < 32768)) {
                    break;
                }
                if (c < 16384) {
                    break;
                }
            }
            if ((s == 63) && (h < 16)) {
                h++;
            }
            if (s < 63) {
                s++;
            }
            c = sz / (h * s);
        }
        cylinders = c;
        heads = h;
        sectors = s;
    }
    reset_translation();
}

/*********************************************************************/
/* Driver                                                            */
/*********************************************************************/
Ide64 :: Ide64()
{
    regs = (volatile ide64_regs_t *)IDE64_BASE;
    buffer = (volatile uint8_t *)(IDE64_BASE + IDE64_BUFFER_OFFSET);
    rtc_regs = (volatile uint8_t *)(IDE64_BASE + IDE64_RTC_OFFSET);
    usb_regs = (volatile uint8_t *)(IDE64_BASE + IDE64_USB_OFFSET);
    usb_rx = (volatile uint8_t *)(IDE64_BASE + IDE64_USB_RX_OFFSET);
    usb_tx = (volatile uint8_t *)(IDE64_BASE + IDE64_USB_TX_OFFSET);
    memset(rtc_ram, 0, sizeof(rtc_ram));
    rtc_file = IDE64_RTC_FLASH_FILE;
    rtc_dirty = false;
    rtc_changed = 0;
    taskHandle = NULL;
    irq_calls = 0;
    irq_line_stuck = false;
    present_mask = 0;
    startup_pending = false;
    abort_request = false;
    available = true;
    cache = new uint8_t[IDE64_CACHE_SECTORS * 512];
    cache_lba = 0;
    cache_count = 0;
    read_next = 0xFFFFFFFF;
    sync_pending = false;
    last_write = 0;
    last_access = 0;
    mutex = xSemaphoreCreateMutex();

    register_store(0x49444536, "IDE64 Settings", ide64_config);
}

void Ide64 :: init(void)
{
    regs->present = 0;
    regs->events = IDE64_EV_CMD | IDE64_EV_BUF | IDE64_EV_RESET | IDE64_EV_RTC;
    for (int i = 0; i < 64; i++) {
        rtc_regs[i] = 0;
    }
    // Trickle charger off. A DS1302 that lost its power has no $A in the upper half of
    // this register, and IDEDOS then warns that the battery was low.
    rtc_regs[8] = 0xA0;
    rtc_load(IDE64_RTC_FLASH_FILE);

    // With a startup image, drive 0 is there from power-on, like a disk that is
    // still spinning up: IDEDOS probes the drives long before USB storage is up.
    // Its first command stays busy until the image is mounted (wait_startup_image).
    if ((cfg->get_value(CFG_IDE64_MOUNT) != 0) && (cfg->get_string(CFG_IDE64_IMAGE)[0] != 0)) {
        startup_pending = true;
        present_mask |= 0x01;
    }
    // The handler notifies the task, so the task has to exist before the interrupt is enabled
    if (xTaskCreate(Ide64 :: task, "IDE64", configMINIMAL_STACK_SIZE, this, PRIO_DRIVER, &taskHandle) != pdPASS) {
        printf("IDE64: can't create the task\n");
        taskHandle = NULL;
        startup_pending = false;
        present_mask = 0;
        available = false;
        return;
    }
    install_high_irq(ITU_IRQHIGH_IDE64, Ide64 :: irq, this);
    usb_regs[4] = IDE64_USB_FLUSH; // not connected
    if (cfg->get_value(CFG_IDE64_PCLINK)) {
        xTaskCreate(Ide64 :: pclink_task, "IDE64 PCLink", configMINIMAL_STACK_SIZE, this, PRIO_DRIVER, NULL);
    }
}

uint8_t Ide64 :: irq(void *context)
{
    Ide64 *ide = (Ide64 *)context;
    BaseType_t woken = pdFALSE;

    ide->regs->present = ide->present_mask; // IRQ off until the task has handled the events
    if (++(ide->irq_calls) > IDE64_IRQ_CALLS_MAX) {
        // The IDE64 is off, so it is the other source on this line, which can't be acknowledged here.
        // Switch the line off, or this handler would be called without end. The task polls from now on.
        ioWrite8(ITU_IRQ_HIGH_EN, ioRead8(ITU_IRQ_HIGH_EN) & ~(1 << ITU_IRQHIGH_IDE64));
        ide->irq_line_stuck = true;
    }
    vTaskNotifyGiveFromISR(ide->taskHandle, &woken);
    return (uint8_t)woken;
}

void Ide64 :: write_present(void)
{
    irq_calls = 0;
    regs->present = present_mask | IDE64_PRESENT_IRQ;
}

// Until the interrupt handler calls, or somebody who wants the drive
void Ide64 :: wait_event(TickType_t timeout)
{
    ulTaskNotifyTake(pdTRUE, irq_line_stuck ? 1 : timeout);
}

void Ide64 :: task(void *a)
{
    ((Ide64 *)a)->run();
}

void Ide64 :: run(void)
{
    int tries = 0;

    for (;;) {
        // Mount the startup image once the medium shows up (USB takes a while)
        if (startup_pending && !is_mounted()) {
            if (++tries > 60) {
                xSemaphoreTake(mutex, portMAX_DELAY);
                startup_pending = false;
                present_mask &= ~0x01;
                xSemaphoreGive(mutex);
                printf("IDE64: startup image %s not found\n", cfg->get_string(CFG_IDE64_IMAGE));
            } else {
                mount(cfg->get_string(CFG_IDE64_IMAGE), NULL);
            }
        }

        write_present();
        wait_event(configTICK_RATE_HZ / 2);

        uint8_t ev = regs->events;

        // DS1302: clock, RAM changes, and saving the RAM 2 s after the last change (or on reset)
        xSemaphoreTake(mutex, portMAX_DELAY);
        handle_rtc_events(ev);
        update_clock();
        if (rtc_dirty && ((ev & IDE64_EV_RESET) || ((xTaskGetTickCount() - rtc_changed) > 2 * configTICK_RATE_HZ))) {
            rtc_save();
        }
        if (!(ev & IDE64_EV_CMD) && ((xTaskGetTickCount() - last_access) > configTICK_RATE_HZ / 4)) {
            cache_count = 0; // idle: the image file may be changed from outside
        }
        if (sync_pending && ((ev & IDE64_EV_RESET) || ((xTaskGetTickCount() - last_write) > configTICK_RATE_HZ / 2))) {
            sync_image();
        }
        xSemaphoreGive(mutex);

        if (ev & IDE64_EV_RESET) {
            regs->events = IDE64_EV_RESET;
            drive.reset_translation();
            if (regs->events & IDE64_EV_RESET) {
                // Still pending right after the acknowledge: don't let a reset that
                // keeps firing starve the lower priority tasks.
                vTaskDelay(10);
            }
        }
        if (ev & IDE64_EV_BUF) { // stray, nothing waits for it here
            regs->events = IDE64_EV_BUF;
        }
        if (ev & IDE64_EV_CMD) {
            regs->events = IDE64_EV_CMD;
            xSemaphoreTake(mutex, portMAX_DELAY);
            execute(regs->command);
            last_access = xTaskGetTickCount();
            xSemaphoreGive(mutex);
        }
    }
}

// Wait until the C64 has drained or filled the buffer. Returns false if the command
// must stop: on a reset (left pending for the main loop) or when mount/unmount asks
// for the drive (the command then ends with ABRT). The C64 may be frozen by the menu,
// so this wait can't be allowed to block a mount.
bool Ide64 :: wait_buffer(void)
{
    for (;;) {
        uint8_t ev = regs->events;
        if (ev & IDE64_EV_RESET) {
            return false;
        }
        if (ev & IDE64_EV_BUF) {
            regs->events = IDE64_EV_BUF;
            return true;
        }
        if (abort_request) {
            complete(ATA_ERR_ABRT);
            return false;
        }
        handle_rtc_events(ev); // otherwise they would keep the IRQ asserted
        write_present();
        wait_event(1000);
    }
}

// Get the drive from the task, ending a command that waits for the C64
void Ide64 :: lock_drive(void)
{
    abort_request = true;
    if (taskHandle) {
        xTaskNotifyGive(taskHandle);
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    abort_request = false;
}

void Ide64 :: copy_to_fpga(const uint8_t *src)
{
    for (int i = 0; i < 512; i++) {
        buffer[i] = src[i];
    }
}

void Ide64 :: copy_from_fpga(uint8_t *dest)
{
    for (int i = 0; i < 512; i++) {
        dest[i] = buffer[i];
    }
}

// Finish a command without a data phase (drops BSY)
void Ide64 :: complete(uint8_t error)
{
    regs->error = error;
    regs->status = ATA_STAT_DRDY | ((error & 0xFE) ? ATA_STAT_ERR : 0);
    regs->control = 0;
}

// Sector address from the task file; false if out of range
bool Ide64 :: get_lba(uint32_t &lba)
{
    uint8_t sel = regs->select;
    if (sel & 0x40) {
        lba = ((uint32_t)(sel & 0x0F) << 24) | ((uint32_t)regs->hcyl << 16) | ((uint32_t)regs->lcyl << 8) | regs->sector;
    } else {
        uint32_t cyl = ((uint32_t)regs->hcyl << 8) | regs->lcyl;
        uint32_t head = sel & 0x0F;
        uint32_t sec = regs->sector;
        if ((sec == 0) || (sec > drive.cur_sectors) || (head >= drive.cur_heads) || (cyl >= drive.cur_cylinders)) {
            return false;
        }
        lba = (cyl * drive.cur_heads + head) * drive.cur_sectors + sec - 1;
    }
    return lba < drive.size;
}

// Report the failing sector address in the task file (ata_set_command_block)
void Ide64 :: set_command_block(uint32_t lba)
{
    uint8_t sel = regs->select;
    if (sel & 0x40) {
        regs->select = (sel & 0xF0) | ((lba >> 24) & 0x0F);
        regs->hcyl = (uint8_t)(lba >> 16);
        regs->lcyl = (uint8_t)(lba >> 8);
        regs->sector = (uint8_t)lba;
    } else if (drive.cur_sectors && drive.cur_heads) {
        uint32_t cyl = lba / drive.cur_sectors / drive.cur_heads;
        regs->sector = (uint8_t)(lba % drive.cur_sectors + 1);
        regs->select = (sel & 0xF0) | ((lba / drive.cur_sectors) % drive.cur_heads);
        regs->lcyl = (uint8_t)cyl;
        regs->hcyl = (uint8_t)(cyl >> 8);
    }
}

// Called with the drive locked, when IDEDOS sends a command before the startup
// image is mounted. Keeps the drive busy (up to 30 s) while trying to mount it.
// Returns false if the command must not be completed (reset or abort).
bool Ide64 :: wait_startup_image(void)
{
    FRESULT fres = FR_OK;
    for (int i = 0; (i < 60) && startup_pending && !drive.file; i++) {
        File *f = NULL;
        bool readonly = false;
        const char *name = cfg->get_string(CFG_IDE64_IMAGE);
        fres = open_image(name, &f, readonly);
        if (fres == FR_OK) {
            attach_locked(f, name, readonly);
            break;
        }
        if (regs->events & IDE64_EV_RESET) {
            return false;
        }
        if (abort_request) {
            complete(ATA_ERR_ABRT);
            return false;
        }
        vTaskDelay(configTICK_RATE_HZ / 2);
    }
    if (startup_pending && !drive.file) {
        // Give up now: otherwise every following IDEDOS command waits another 30 s
        startup_pending = false;
        present_mask &= ~0x01;
        printf("IDE64: startup image %s could not be opened (error %d), drive removed\n",
               cfg->get_string(CFG_IDE64_IMAGE), fres);
    }
    return true;
}

void Ide64 :: execute(uint8_t command)
{
    if (!drive.file && startup_pending) {
        if (!wait_startup_image()) {
            return;
        }
    }
    if (!drive.file) {
        complete(ATA_ERR_ABRT);
        return;
    }
    switch (command) {
    case 0x20: case 0x21: // READ SECTORS
        cmd_read();
        break;
    case 0x30: case 0x31: // WRITE SECTORS
        cmd_write();
        break;
    case 0x40: case 0x41: // READ VERIFY SECTORS
    case 0x70:            // SEEK
        cmd_verify();
        break;
    case 0x90: // EXECUTE DEVICE DIAGNOSTIC
        regs->nsect = 1;
        regs->sector = 1;
        regs->lcyl = 0;
        regs->hcyl = 0;
        regs->select = 0;
        complete(0x01); // device 0 passed
        break;
    case 0x91: // INITIALIZE DEVICE PARAMETERS
        cmd_init_params();
        break;
    case 0xEC: // IDENTIFY DEVICE
        cmd_identify();
        break;
    case 0xEF: // SET FEATURES
        cmd_set_features();
        break;
    case 0xE4: // READ BUFFER: the buffer still holds the last sector
        regs->error = 0;
        regs->status = ATA_STAT_DRDY;
        regs->control = IDE64_CTRL_ARM;
        break;
    case 0xE8: // WRITE BUFFER
        regs->error = 0;
        regs->status = ATA_STAT_DRDY;
        regs->control = IDE64_CTRL_ARM | IDE64_CTRL_DATA_OUT;
        if (wait_buffer()) {
            complete(0);
        }
        break;
    case 0x98: case 0xE5: // CHECK POWER MODE: active
        regs->nsect = 0xFF;
        complete(0);
        break;
    case 0xE7: // FLUSH CACHE
        sync_pending = false;
        complete((drive.file->sync() == FR_OK) ? 0 : (ATA_ERR_UNC | ATA_ERR_ABRT));
        break;
    case 0x94: case 0x95: case 0x96: case 0x97: case 0x99: // power management: accepted
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE6:
        complete(0);
        break;
    default: // NOP (0x00) and everything else
        printf("IDE64: unsupported command %02x\n", command);
        complete(ATA_ERR_ABRT);
        break;
    }
}

// Read sectors from the image into the cache: 'wanted' of them, or 'ahead' if that is more
bool Ide64 :: fill_cache(uint32_t lba, int wanted, int ahead)
{
    int count = (ahead > wanted) ? ahead : wanted;
    if (count > IDE64_CACHE_SECTORS) {
        count = IDE64_CACHE_SECTORS;
    }
    if ((uint32_t)count > drive.size - lba) {
        count = drive.size - lba;
    }
    cache_count = 0;
    for (;;) {
        uint32_t transferred = 0;
        uint32_t bytes = (uint32_t)count << 9;
        if ((drive.file->seek64((uint64_t)lba << 9) == FR_OK) &&
            (drive.file->read(cache, bytes, &transferred) == FR_OK)) {
            if (transferred < bytes) { // beyond the end of the file: zeros, as VICE does
                memset(cache + transferred, 0, bytes - transferred);
            }
            cache_lba = lba;
            cache_count = count;
            return true;
        }
        if (count == 1) {
            return false;
        }
        count = 1; // a later sector may be the bad one
    }
}

// Write sectors from the cache to the image. Returns how many were written.
int Ide64 :: write_cache(uint32_t lba, int count)
{
    uint32_t transferred = 0;
    uint64_t end = (uint64_t)(lba + count) << 9;
    if (!count) {
        return 0;
    }
    bool grows = (end > drive.file->get_size64()); // before seek(), which already extends the file
    if (drive.file->seek64((uint64_t)lba << 9) != FR_OK) {
        return 0;
    }
    if (drive.file->write(cache, (uint32_t)count << 9, &transferred) != FR_OK) {
        transferred &= ~511;
        if (transferred == ((uint32_t)count << 9)) {
            transferred = 0;
        }
    }
    // The data is on the storage now. What sync() adds is the directory entry: only the
    // date, unless the file grew. Doing that for every command is slow on some USB
    // sticks, so it waits until the drive is idle.
    last_write = xTaskGetTickCount();
    sync_pending = true;
    if (grows) {
        sync_image();
    }
    return transferred >> 9;
}

void Ide64 :: sync_image(void)
{
    sync_pending = false;
    if (drive.file && (drive.file->sync() != FR_OK)) {
        printf("IDE64: could not update the directory entry of %s\n", drive.name.c_str());
    }
}

void Ide64 :: cmd_read(void)
{
    uint32_t lba;
    int count = regs->nsect ? regs->nsect : 256;

    if (!get_lba(lba)) {
        complete(ATA_ERR_IDNF);
        return;
    }
    int ahead = (lba == read_next) ? IDE64_READ_AHEAD : 0;

    for (int k = 0; k < count; k++, lba++) {
        if (lba >= drive.size) {
            set_command_block(lba);
            complete(ATA_ERR_IDNF);
            return;
        }
        if ((lba < cache_lba) || (lba - cache_lba >= (uint32_t)cache_count)) {
            if (!fill_cache(lba, count - k, ahead)) {
                set_command_block(lba);
                complete(ATA_ERR_UNC | ATA_ERR_ABRT);
                return;
            }
        }
        memcpy(sector_data, cache + ((lba - cache_lba) << 9), 512);
        copy_to_fpga(sector_data);
        read_next = lba + 1;
        regs->error = 0;
        regs->status = ATA_STAT_DRDY;
        if (k < count - 1) {
            regs->control = IDE64_CTRL_ARM | IDE64_CTRL_MORE;
            if (!wait_buffer()) {
                return;
            }
        } else {
            regs->control = IDE64_CTRL_ARM;
        }
    }
}

void Ide64 :: cmd_write(void)
{
    uint32_t lba;
    int count = regs->nsect ? regs->nsect : 256;
    int gathered = 0; // sectors in the cache, not written yet: the ones before lba

    if (!get_lba(lba)) {
        complete(ATA_ERR_IDNF);
        return;
    }
    if (drive.readonly) {
        complete(ATA_ERR_WP | ATA_ERR_ABRT);
        return;
    }
    cache_count = 0; // the buffer is used for the new data
    for (int k = 0; k < count; k++, lba++) {
        if (lba >= drive.size) {
            write_cache(lba - gathered, gathered);
            set_command_block(lba);
            complete(ATA_ERR_IDNF);
            return;
        }
        regs->error = 0;
        regs->status = ATA_STAT_DRDY;
        regs->control = IDE64_CTRL_ARM | IDE64_CTRL_DATA_OUT;
        if (!wait_buffer()) { // reset or unmount: keep what the C64 has sent
            write_cache(lba - gathered, gathered);
            return;
        }
        copy_from_fpga(cache + (gathered << 9));
        gathered++;
        if ((gathered == IDE64_CACHE_SECTORS) || (k == count - 1)) {
            uint32_t first = lba + 1 - gathered;
            int written = write_cache(first, gathered);
            if (written != gathered) {
                set_command_block(first + written);
                complete(ATA_ERR_UNC | ATA_ERR_ABRT);
                return;
            }
            gathered = 0;
        }
    }
    complete(0);
}

void Ide64 :: cmd_verify(void)
{
    uint32_t lba;
    if (!get_lba(lba)) {
        complete(ATA_ERR_IDNF);
        return;
    }
    if (regs->command != 0x70) {
        uint32_t count = regs->nsect ? regs->nsect : 256;
        if (lba + count > drive.size) {
            set_command_block(drive.size);
            complete(ATA_ERR_IDNF);
            return;
        }
    }
    complete(0);
}

void Ide64 :: cmd_init_params(void)
{
    drive.cur_heads = (regs->select & 0x0F) + 1;
    drive.cur_sectors = regs->nsect;
    if ((drive.cur_sectors < 1) || (drive.cur_sectors > 63)) {
        drive.cur_cylinders = 0;
    } else {
        uint32_t sz = (drive.size > 16514064) ? 16514064 : drive.size;
        sz /= drive.cur_heads * drive.cur_sectors;
        drive.cur_cylinders = (sz > 65535) ? 65535 : sz;
    }
    if (drive.cur_cylinders == 0) {
        drive.cur_heads = 0;
        drive.cur_sectors = 0;
        complete(ATA_ERR_ABRT);
        return;
    }
    complete(0);
}

void Ide64 :: cmd_set_features(void)
{
    switch (regs->features) {
    case 0x03: // SET TRANSFER MODE: PIO default / PIO with flow control only
        if ((regs->nsect > 1) && (regs->nsect != 8)) {
            complete(ATA_ERR_ABRT);
            return;
        }
        break;
    case 0x02: case 0x33: case 0x55: case 0x82: case 0x99: case 0xAA:
        break;
    default:
        complete(ATA_ERR_ABRT);
        return;
    }
    complete(0);
}

// ATA strings are stored with the bytes of each word swapped
static void ident_string(uint8_t *b, const char *s, int n)
{
    for (int i = 0; i < n; i += 2) {
        b[i | 1] = *s ? *s++ : ' ';
        b[i] = *s ? *s++ : ' ';
    }
}

void Ide64 :: cmd_identify(void)
{
    uint8_t *r = sector_data;
    memset(r, 0, 512);

#define PUTW(a, v) { r[(a) * 2] = (uint8_t)(v); r[(a) * 2 + 1] = (uint8_t)((v) >> 8); }
#define SETB(a, b) { r[(a) * 2 + (b) / 8] |= (1 << ((b) & 7)); }

    PUTW(0, drive.cf ? 0x848a : 0x0040);
    PUTW(1, drive.cylinders);
    PUTW(3, drive.heads);
    if (!drive.cf) {
        PUTW(4, 512 * drive.sectors);
        PUTW(5, 512);
    }
    PUTW(6, drive.sectors);
    if (drive.cf) {
        PUTW(7, drive.size >> 16);
        PUTW(8, drive.size);
    }
    ident_string(r + 20, "1541ULTIMATE", 20);   // serial number
    PUTW(21, 1);                                 // buffer size in sectors
    ident_string(r + 46, "1.0", 8);              // firmware revision
    ident_string(r + 54, drive.cf ? "ULTIMATE IDE64 CFA" : "ULTIMATE IDE64 HDD", 40);
    SETB(49, 13); // standard timers
    SETB(49, 9);  // LBA
    if (drive.cur_sectors) {
        SETB(53, 0);
        PUTW(54, drive.cur_cylinders);
        PUTW(55, drive.cur_heads);
        PUTW(56, drive.cur_sectors);
        uint32_t i = (uint32_t)drive.cur_cylinders * drive.cur_heads * drive.cur_sectors;
        if (i > drive.size) {
            i = drive.size;
        }
        PUTW(57, i);
        PUTW(58, i >> 16);
    }
    PUTW(60, drive.size);
    PUTW(61, drive.size >> 16);
    SETB(82, 3);  // power management
    SETB(82, 5);  // write cache
    SETB(82, 6);  // look-ahead
    SETB(82, 12); // write buffer
    SETB(82, 13); // read buffer
    SETB(83, 12); // flush cache
    SETB(83, 14);
    SETB(84, 14);
    SETB(85, 3);
    SETB(85, 12);
    SETB(85, 13);
    SETB(86, 12);
    SETB(87, 14);
    PUTW(255, 0xa5);
    for (int i = 0; i < 511; i++) {
        r[511] -= r[i];
    }
#undef PUTW
#undef SETB

    copy_to_fpga(r);
    regs->error = 0;
    regs->status = ATA_STAT_DRDY;
    regs->control = IDE64_CTRL_ARM;
}

/*********************************************************************/
/* Mounting                                                          */
/*********************************************************************/
// filename may be NULL, then path is the full path name
FRESULT Ide64 :: open_image(const char *fullpath, File **f, bool &readonly)
{
    FileManager *fm = FileManager :: getFileManager();
    // Not every file system refuses to open for writing what it can't write (ISO)
    FileInfo info(INFO_SIZE);
    readonly = (fm->fstat(fullpath, info) == FR_OK) && !info.is_writable();
    FRESULT fres = readonly ? FR_WRITE_PROTECTED : fm->fopen(fullpath, FA_READ | FA_WRITE, f);
    if (fres != FR_OK) {
        fres = fm->fopen(fullpath, FA_READ, f);
        readonly = true;
    }
    if (fres != FR_OK) {
        return fres;
    }
    if ((*f)->get_size64() < 512) {
        fm->fclose(*f);
        *f = NULL;
        return FR_INVALID_OBJECT;
    }
    return FR_OK;
}

// The drive must be locked
void Ide64 :: attach_locked(File *f, const char *fullpath, bool readonly)
{
    detach_locked();
    drive.file = f;
    drive.name = fullpath;
    drive.readonly = readonly;
    const char *ext = strrchr(fullpath, '.');
    drive.cf = !(ext && (strcasecmp(ext, ".hdd") == 0));
    drive.detect_geometry();
    if (f->get_size64() >= ((uint64_t)drive.size << 9)) { // a smaller file still has to grow
        f->prepare_random_access();
    }
    mstring rtcname(fullpath);
    rtcname += ".rtc";
    rtc_load(rtcname.c_str()); // the IDEDOS settings follow the image
    startup_pending = false;
    present_mask |= 0x01; // interface 0, master
    write_present();

    printf("IDE64: mounted %s (%u sectors, CHS %u/%u/%u%s)\n", fullpath, drive.size,
           drive.cylinders, drive.heads, drive.sectors, readonly ? ", read only" : "");
}

// For the mount popup; buf must hold 128 bytes. Lines fit a 40 column screen.
void Ide64 :: describe_drive(char *buf)
{
    sprintf(buf, "IDE64 drive: %u sectors (%u MB)\nCHS %u/%u/%u, %s\nReboot the C64 so IDEDOS finds it.",
            drive.size, drive.size >> 11, drive.cylinders, drive.heads, drive.sectors,
            drive.readonly ? "read only" : "read/write");
}

// filename may be NULL, then path is the full path name
FRESULT Ide64 :: mount(const char *path, const char *filename)
{
    File *f = NULL;
    bool readonly = false;
    mstring full(path);
    if (filename) {
        full += filename;
    }
    FRESULT fres = open_image(full.c_str(), &f, readonly);
    if (fres != FR_OK) {
        return fres;
    }
    lock_drive();
    attach_locked(f, full.c_str(), readonly);
    xSemaphoreGive(mutex);
    return FR_OK;
}

/*********************************************************************/
/* DS1302                                                            */
/*********************************************************************/
static uint8_t to_bcd(int v)
{
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

static int from_bcd(uint8_t v)
{
    return (v >> 4) * 10 + (v & 0x0F);
}

void Ide64 :: handle_rtc_events(uint8_t ev)
{
    if (!(ev & IDE64_EV_RTC)) {
        return;
    }
    regs->events = ev & IDE64_EV_RTC;
    if (ev & IDE64_EV_RTC_TIME) {
        set_clock_from_c64();
    }
    if (ev & IDE64_EV_RTC_RAM) {
        for (int i = 0; i < IDE64_RTC_RAM_SIZE; i++) {
            uint8_t b = rtc_regs[32 + i];
            if (b != rtc_ram[i]) {
                rtc_ram[i] = b;
                rtc_dirty = true;
            }
        }
        rtc_changed = xTaskGetTickCount();
    }
}

// Copy the time of the Ultimate's RTC into the DS1302 clock registers
void Ide64 :: update_clock(void)
{
    if (!(regs->iface & 0x80)) { // IDE64 cart not active
        return;
    }
    if (rtc_regs[0] & 0x80) { // clock halted by the C64
        return;
    }
    int y, M, D, wd, h, m, s;
    rtc.get_time(y, M, D, wd, h, m, s);

    uint8_t hours;
    if (rtc_regs[2] & 0x80) { // 12 hour mode: bit 5 = PM
        int h12 = (h % 12) ? (h % 12) : 12;
        hours = 0x80 | ((h >= 12) ? 0x20 : 0) | to_bcd(h12);
    } else {
        hours = to_bcd(h);
    }
    rtc_regs[0] = to_bcd(s);
    rtc_regs[1] = to_bcd(m);
    rtc_regs[2] = hours;
    rtc_regs[3] = to_bcd(D);
    rtc_regs[4] = to_bcd(M);
    rtc_regs[5] = (uint8_t)(wd + 1); // 1 = Sunday
    rtc_regs[6] = to_bcd((1980 + y) % 100);
}

// The C64 set the clock: set the Ultimate's RTC to it
void Ide64 :: set_clock_from_c64(void)
{
    uint8_t r[7];
    for (int i = 0; i < 7; i++) {
        r[i] = rtc_regs[i];
    }
    if (r[0] & 0x80) { // clock halted: keep the Ultimate's clock running
        return;
    }
    int s = from_bcd(r[0] & 0x7F);
    int m = from_bcd(r[1] & 0x7F);
    int h;
    if (r[2] & 0x80) {
        h = from_bcd(r[2] & 0x1F) % 12 + ((r[2] & 0x20) ? 12 : 0);
    } else {
        h = from_bcd(r[2] & 0x3F);
    }
    int D = from_bcd(r[3] & 0x3F);
    int M = from_bcd(r[4] & 0x1F);
    int wd = ((r[5] & 0x07) + 6) % 7; // 1..7 -> 0..6
    int y = 2000 + from_bcd(r[6]) - 1980;

    if ((s > 59) || (m > 59) || (h > 23) || (D < 1) || (D > 31) || (M < 1) || (M > 12)) {
        printf("IDE64: ignoring invalid clock %02x %02x %02x %02x %02x %02x %02x\n",
               r[0], r[1], r[2], r[3], r[4], r[5], r[6]);
        return;
    }
    rtc.set_time_in_chip(rtc.get_correction(), y, M, D, wd, h, m, s);
}

static void write_rtc_file(const char *name, const uint8_t *data);

// Load the RTC RAM from a file. If it doesn't exist, the current contents stay
// (and are saved to it). Settings loaded from an image are copied to flash too:
// the flash copy is what the C64 gets at the next power-up, before USB is up.
void Ide64 :: rtc_load(const char *filename)
{
    FileManager *fm = FileManager :: getFileManager();
    File *f = NULL;
    uint32_t transferred = 0;
    uint8_t data[IDE64_RTC_RAM_SIZE];

    if (rtc_dirty) {
        rtc_save();
    }
    rtc_file = filename;
    bool is_flash = (strcmp(filename, IDE64_RTC_FLASH_FILE) == 0);
    if (fm->fopen(filename, FA_READ, &f) == FR_OK) {
        f->read(data, IDE64_RTC_RAM_SIZE, &transferred);
        fm->fclose(f);
    }
    if (transferred != IDE64_RTC_RAM_SIZE) {
        printf("IDE64: no RTC RAM in %s\n", filename);
        if (!is_flash) {
            rtc_dirty = true; // the image gets the current settings
            rtc_changed = xTaskGetTickCount();
        }
        return;
    }
    memcpy(rtc_ram, data, IDE64_RTC_RAM_SIZE);
    for (int i = 0; i < IDE64_RTC_RAM_SIZE; i++) {
        rtc_regs[32 + i] = rtc_ram[i];
    }
    printf("IDE64: RTC RAM loaded from %s\n", filename);
    if (!is_flash) {
        write_rtc_file(IDE64_RTC_FLASH_FILE, rtc_ram);
    }
}

static void write_rtc_file(const char *name, const uint8_t *data)
{
    FileManager *fm = FileManager :: getFileManager();
    File *f = NULL;
    uint32_t transferred = 0;

    FRESULT fres = fm->fopen(name, FA_WRITE | FA_CREATE_ALWAYS, &f);
    if (fres != FR_OK) {
        printf("IDE64: can't save RTC RAM to %s: %s\n", name, FileSystem :: get_error_string(fres));
        return;
    }
    f->write(data, IDE64_RTC_RAM_SIZE, &transferred);
    fm->fclose(f);
    printf("IDE64: RTC RAM saved to %s\n", name);
}

// Save next to the image, and always to flash too: the flash copy is loaded before
// the C64 starts, while the startup image is only mounted once USB is up, after
// IDEDOS has already read its settings.
void Ide64 :: rtc_save(void)
{
    rtc_dirty = false;
    write_rtc_file(rtc_file.c_str(), rtc_ram);
    if (strcmp(rtc_file.c_str(), IDE64_RTC_FLASH_FILE) != 0) {
        write_rtc_file(IDE64_RTC_FLASH_FILE, rtc_ram);
    }
}

/*********************************************************************/
/* PCLink                                                            */
/*********************************************************************/
// The FT245 USB FIFO of the V4.x cartridge, bridged to a TCP client, as VICE's
// "IDE64 USB server" does. Use with: ideservd -m vice -i <ultimate address>
void Ide64 :: pclink_task(void *a)
{
    ((Ide64 *)a)->pclink_run();
}

void Ide64 :: pclink_run(void)
{
    int port = atoi(cfg->get_string(CFG_IDE64_PCPORT));
    if (port <= 0) {
        port = 64245;
    }

    for (;;) {
        int listenfd = socket(AF_INET, SOCK_STREAM, 0);
        if (listenfd < 0) {
            vTaskDelay(5 * configTICK_RATE_HZ);
            continue;
        }
        struct sockaddr_in serv_addr;
        memset(&serv_addr, 0, sizeof(serv_addr));
        serv_addr.sin_family = AF_INET;
        serv_addr.sin_addr.s_addr = INADDR_ANY;
        serv_addr.sin_port = htons(port);
        if ((bind(listenfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) || (listen(listenfd, 1) < 0)) {
            printf("IDE64 PCLink: can't listen on port %d\n", port);
            closesocket(listenfd);
            vTaskDelay(5 * configTICK_RATE_HZ);
            continue;
        }
        printf("IDE64 PCLink: listening on port %d\n", port);

        for (;;) {
            struct sockaddr_in cli_addr;
            socklen_t clilen = sizeof(cli_addr);
            int sock = accept(listenfd, (struct sockaddr *)&cli_addr, &clilen);
            if (sock < 0) {
                break;
            }
            pclink_serve(sock);
            closesocket(sock);
        }
        closesocket(listenfd);
        vTaskDelay(configTICK_RATE_HZ);
    }
}

void Ide64 :: pclink_serve(int sock)
{
    uint8_t in[256];
    uint8_t out[256];
    int out_len = 0;
    TickType_t out_since = 0;
    int in_len = 0, in_pos = 0;
    TickType_t in_since = 0;
    TickType_t out_last = 0;
    PCLinkReply reply;
    TickType_t last_move = 0;
    int flags = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &flags, sizeof(flags));

    const char *reason = "";
    printf("IDE64 PCLink: client connected\n");
    usb_regs[4] = IDE64_USB_CONNECTED | IDE64_USB_FLUSH;

    for (;;) {
        bool moved = false;

        // C64 -> PC: collect bytes and send them in batches, as VICE does (128 bytes,
        // or a short latency after the first one). One TCP segment per byte runs into
        // lwIP's segment limit and the PC's delayed ACKs; ideservd gives up after 1 s.
        uint8_t head = usb_regs[2];
        uint8_t tail = usb_regs[3];
        if (head != tail) {
            if (out_len == 0) {
                out_since = xTaskGetTickCount();
            }
            int start = out_len;
            while ((tail != head) && (out_len < (int)sizeof(out))) {
                out[out_len++] = usb_tx[tail++];
            }
            usb_regs[3] = tail;
            // The PC waits one second for the rest of a command
            TickType_t t = xTaskGetTickCount();
            reply.from_c64(out + start, out_len - start, (t - out_last) > configTICK_RATE_HZ);
            out_last = t;
            moved = true;
        }
        if ((out_len >= 128) || ((out_len > 0) && ((xTaskGetTickCount() - out_since) >= 1))) {
            if (send(sock, out, out_len, 0) != out_len) {
                reason = "send error";
                break;
            }
            out_len = 0;
        }

        // PC -> C64: as much as fits in the empty RX ring; the rest waits (TCP flow control).
        // select() says whether there is something to read, so a failing recv() is a
        // real error or a close, never "no data yet".
        // The last byte in the buffer may be waiting for the one that comes next.
        if (in_len - in_pos <= 1) {
            fd_set readset;
            struct timeval tv = { 0, 0 };
            FD_ZERO(&readset);
            FD_SET(sock, &readset);
            int sel = select(sock + 1, &readset, NULL, NULL, &tv);
            if (sel < 0) {
                reason = "select failed";
                break;
            }
            if ((sel > 0) && FD_ISSET(sock, &readset)) {
                int rest = in_len - in_pos;
                if (rest) {
                    in[0] = in[in_pos];
                }
                in_pos = 0;
                in_len = rest;
                int r = recv(sock, in + rest, sizeof(in) - rest, 0);
                if (r == 0) {
                    reason = "closed by the PC";
                    break;
                }
                if (r < 0) {
                    reason = "receive error";
                    break;
                }
                in_len += r;
                in_since = xTaskGetTickCount();
            }
        }
        if (in_pos < in_len) {
            const uint16_t mask = IDE64_USB_RX_SIZE - 1;
            uint16_t rx_head = usb_regs[0] | ((uint16_t)usb_regs[5] << 8);
            uint16_t rx_tail = usb_regs[1];          // reading the low byte latches the high byte
            rx_tail |= (uint16_t)usb_regs[6] << 8;
            uint16_t start = rx_head;
            // The ring is not written while the C64 reads from it: the next part waits until the
            // C64 has read everything.
            int room = (rx_head == rx_tail) ? mask : 0;
            int count = reply.to_c64(in + in_pos, in_len - in_pos, room,
                                     (xTaskGetTickCount() - in_since) >= (configTICK_RATE_HZ / 50));
            for (int i = 0; i < count; i++) {
                usb_rx[rx_head] = in[in_pos++];
                rx_head = (rx_head + 1) & mask;
            }
            if (rx_head != start) {
                (void)usb_rx[(rx_head - 1) & mask]; // the data has to be in the ring before the C64 may read it
                usb_regs[5] = (uint8_t)(rx_head >> 8); // high byte first: the low byte write commits
                usb_regs[0] = (uint8_t)rx_head;
                moved = true;
            }
        }

        // While a transfer is going on, keep the rings serviced without sleeping: the
        // C64 drains 255 bytes in a few ms, and a 5 ms tick of sleep (or a time slice
        // given to another task) leaves IDEDOS waiting on an empty FIFO. A real FT245
        // is refilled every USB frame (1 ms). When idle, poll once per tick.
        TickType_t now = xTaskGetTickCount();
        if (moved) {
            last_move = now;
        }
        if ((now - last_move) < (configTICK_RATE_HZ / 10)) {
            taskYIELD();
        } else {
            vTaskDelay(1);
        }
    }
    usb_regs[4] = IDE64_USB_FLUSH; // disconnected: drop both rings
    printf("IDE64 PCLink: client disconnected (%s)\n", reason);
}

void Ide64 :: set_startup_image(const char *fullpath)
{
    cfg->set_string(CFG_IDE64_IMAGE, fullpath);
    cfg->set_value(CFG_IDE64_MOUNT, 1);
    cfg->write();
}

void Ide64 :: unmount(void)
{
    lock_drive();
    startup_pending = false;
    present_mask &= ~0x01;
    write_present();
    detach_locked();
    xSemaphoreGive(mutex);
}

// The drive must be locked
void Ide64 :: detach_locked(void)
{
    cache_count = 0;
    read_next = 0xFFFFFFFF;
    sync_pending = false;
    if (drive.file) {
        drive.file->sync();
        FileManager :: getFileManager()->fclose(drive.file);
        drive.file = NULL;
        drive.name = "";
        printf("IDE64: unmounted\n");
        // keep the current settings, from now on saved to flash
        if (rtc_dirty) {
            rtc_save();
        }
        rtc_file = IDE64_RTC_FLASH_FILE;
    }
}
