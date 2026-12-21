#ifndef USBSCSI_H
#define USBSCSI_H

#include "usb_base.h"
#include "usb_device.h"
#include "blockdev.h"
#include "file_device.h"
#include "usb_bot_policy.h"
#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "usb_scsi_max_lun.h"

struct t_cbw
{
    uint8_t  signature[4];
    uint32_t tag;
    uint32_t data_length;
    uint8_t  flags;
    uint8_t  lun;
    uint8_t  cmd_length;
    uint8_t  cmd[16];
};

#define CBW_IN  0x80
#define CBW_OUT 0x00

class UsbScsi;
class FileManager;

#ifndef BOOTLOADER
class UsbScsiDriver : public UsbDriver
{
	bool poll_enable;
	FileManager *file_manager;
	FileDevice *path_dev[USB_SCSI_LUN_SLOTS];
	UsbScsi *scsi_blk_dev[USB_SCSI_LUN_SLOTS];
	t_device_state state_copy[USB_SCSI_LUN_SLOTS];
	uint16_t poll_interval[USB_SCSI_LUN_SLOTS];
	bool media_seen[USB_SCSI_LUN_SLOTS];
	SemaphoreHandle_t mutex;
	BotWriteLock write_lock; // read-only after a Reset Recovery, until the device is re-enumerated
	
	int max_lun;
	int current_lun;
    int get_max_lun(UsbDevice *dev);
    int mass_storage_reset(void);
    int reset_recovery(void);

    uint32_t      id;
    struct t_pipe bulk_in;
    struct t_pipe bulk_out;
    uint8_t       stat_resp[32];
    uint8_t       sense_data[32];
    struct t_cbw    cbw;

    UsbDevice *device;
    UsbInterface *interface;
    UsbBase *host;
public:

    static UsbDriver *test_driver(UsbInterface *dev);
	UsbScsiDriver(UsbInterface *intf);
	~UsbScsiDriver();

	UsbDevice  *getDevice(void) { return device; }
	bool is_read_only(void) { return write_lock.refuses_write(); }
	void install(UsbInterface *dev);
	void deinstall(UsbInterface *dev);
	void poll(void);

    int status_transport(int, int);
    virtual int  request_sense(int lun, bool debug = false, bool handle = false);
    virtual int  exec_command(int lun, int cmdlen, bool out, uint8_t *cmd, int resplen, uint8_t *response, bool debug = false);
	void print_sense_error(uint8_t *);
};
#endif

class UsbScsi : public BlockDevice
{
    bool       initialized;
    UsbScsiDriver *driver;
    bool       no_more;
    int        lun;
    int		   max_lun;
    int		   removable;
    uint32_t      capacity;
    int        block_size;

    char	   name[16];
    char       disp_name[32];
    
public:
    UsbScsi(UsbScsiDriver *drv, int unit, int max_lun);
    ~UsbScsi();

    void reset(void);
    char *get_name(void) { return name; }
    char *get_disp_name(void) { return disp_name; }

    void inquiry(void);
	bool test_unit_ready(void);
    void handle_sense_error(uint8_t *);
    DRESULT read_capacity(uint32_t *num_blocks, uint32_t *block_size);

    DSTATUS init(void);
    DSTATUS status(void);
    DRESULT read(uint8_t *, uint32_t, int);
    DRESULT write(const uint8_t *, uint32_t, int);
    DRESULT ioctl(uint8_t, void *);

};

#endif
