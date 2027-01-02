#include "iec_drive.h"
#include "iec_channel.h"
#include "filemanager.h"
#include "userinterface.h"
#include "pattern.h"
#include "command_intf.h"
#include "init_function.h"
#include "json.h"
#include "iec_ui.h"
#ifndef RUNS_ON_PC
#include "itu.h"
#include "timers.h"
#endif

#ifndef FS_ROOT
#define FS_ROOT "/USB0/"
#endif

#define MENU_IEC_SET_DIR     0xCA17
#define MENU_IEC_SAVE_PAR    0xCA18
#define MENU_IEC_SHOW_PARTS  0xCA19

#define CFG_IEC_ENABLE   0x51
#define CFG_IEC_BUS_ID   0x52
#define CFG_IEC_PATH     0x53
#define CFG_IEC_LOG      0x55
#define CFG_IEC_PARTITIONS 0x56
#define CFG_IEC_IDE64    0x57

// "IEC Drive" (SI-107): UCI Only takes the drive off the bus and keeps its UCI target;
// Disabled turns off both. The order of the values keeps a stored setting's meaning.
#define IEC_MODE_UCI_ONLY    0
#define IEC_MODE_ENABLED     1
#define IEC_MODE_DISABLED    2
static const char *iec_modes[] = { "UCI Only", "Enabled", "Disabled" };

// The number the KERNAL is given at $DF1B when the drive is off altogether. It is 5 bits
// wide, and 31 is no device a program opens, so the KERNAL sends everything to the bus.
#define KERNAL_DEVICE_NONE   31

static struct t_cfg_definition iec_config[] = {
    { CFG_IEC_ENABLE,    CFG_TYPE_ENUM,   "IEC Drive",         "%s", iec_modes, 0,  2, 0 },
    { CFG_IEC_BUS_ID,    CFG_TYPE_VALUE,  "Soft Drive Bus ID", "%d", NULL,   8, 30, 11 },
    { CFG_IEC_PARTITIONS, CFG_TYPE_STRING, "Partition config file", "%s", NULL, 0, 255, (long int)"" },
    { CFG_IEC_LOG,       CFG_TYPE_ENUM,   "Log Every Operation", "%s", en_dis, 0, 1, 0 },
    { CFG_IEC_IDE64,     CFG_TYPE_ENUM,   "IDE64 Mode",        "%s", en_dis, 0, 1, 0 },
    { 0xFF, CFG_TYPE_END, "", "", NULL, 0, 0, 0 }
};

// this global will cause us to run!
IecDrive *iec_drive = NULL;
void init_iec_drive(void *_a, void *_b)
{
    iec_drive = new IecDrive();
}
InitFunction iec_drive_init("SoftIEC Drive", init_iec_drive, NULL, NULL, 11);

// Errors 

// Error,ErrorText(,Track,Sector\015) 
// The track and sector will be sent seperately

const char msg00[] = " OK";						//00
const char msg01[] = " FILES SCRATCHED";		//01	Track number shows how many files were removed
const char msg02[] = "PARTITION SELECTED";      //02
const char msg20[] = "READ ERROR"; 				//20 (Block Header Not Found)
//const char msg21[] = "READ ERROR"; 				//21 (No Sync Character)
//const char msg22[] = "READ ERROR"; 				//22 (Data Block not Present)
//const char msg23[] = "READ ERROR"; 				//23 (Checksum Error in Data Block)
//const char msg24[] = "READ ERROR"; 				//24 (Byte Decoding Error)
const char msg25[] = "WRITE ERROR";				//25 (Write/Verify Error)
const char msg26[] = "WRITE PROTECT ON";		//26
//const char msg27[] = "READ ERROR"; 				//27 (Checksum Error in Header)
//const char msg28[] = "WRITE ERROR"; 			//28 (Long Data Block)
const char msg29[] = "DISK ID MISMATCH";		//29
const char msg30[] = "SYNTAX ERROR";			//30 (General)
const char msg31[] = "SYNTAX ERROR";			//31 (Invalid Command)
const char msg32[] = "SYNTAX ERROR";			//32 (Command Line > 58 Characters)
const char msg33[] = "SYNTAX ERROR";			//33 (Invalid Filename)
const char msg34[] = "SYNTAX ERROR";			//34 (No File Given)
const char msg39[] = "SYNTAX ERROR";			//39 (Invalid Command)
const char msg50[] = "RECORD NOT PRESENT";		//50
const char msg51[] = "OVERFLOW IN RECORD";		//51
//const char msg52[] = "FILE TOO LARGE";			//52
const char msg60[] = "WRITE FILE OPEN";			//60
const char msg61[] = "FILE NOT OPEN";			//61
const char msg62[] = "FILE NOT FOUND";			//62
const char msg63[] = "FILE EXISTS";				//63
const char msg64[] = "FILE TYPE MISMATCH";		//64
const char msg65[] = "NO BLOCK";				//65
const char msg66[] = "ILLEGAL TRACK OR SECTOR"; //66, as sd2iec and the 1541 ROM print it
//const char msg67[] = "ILLEGAL SYSTEM T OR S";	//67
const char msg69[] = "FILESYSTEM ERROR";        //69
const char msg70[] = "NO CHANNEL";	            //70
const char msg71[] = "DIRECTORY ERROR";			//71
const char msg72[] = "DISK FULL";				//72
const char msg73[] = "U64HD ULTIMATE DOS V2.0"  ;//73 DOS MISMATCH(Returns DOS Version)
const char msg74[] = "DRIVE NOT READY";			//74
const char msg77[] = "SELECTED PARTITION ILLEGAL"; //77
const char msg98[] = "UNKNOWN DRIVE CODE";      //98, as sd2iec answers (SI-105)
const char msg_c1[] = "BAD COMMAND";			//custom
const char msg_c2[] = "NOT IMPLEMENTED";		//custom
const char msg_c3[] = "BLOCK ACCESS DENIED";    //custom

const IEC_ERROR_MSG last_error_msgs[] = {
		{ 00, msg00, NR_OF_EL(msg00) - 1 },
		{ 01, msg01, NR_OF_EL(msg01) - 1 },
        { 02, msg02, NR_OF_EL(msg02) - 1 },
		{ 20, msg20, NR_OF_EL(msg20) - 1 },
//		{ 21, msg21, NR_OF_EL(msg21) - 1 },
//		{ 22, msg22, NR_OF_EL(msg22) - 1 },
//		{ 23, msg23, NR_OF_EL(msg23) - 1 },
//		{ 24, msg24, NR_OF_EL(msg24) - 1 },
		{ 25, msg25, NR_OF_EL(msg25) - 1 },
		{ 26, msg26, NR_OF_EL(msg26) - 1 },
//		{ 27, msg27, NR_OF_EL(msg27) - 1 },
//		{ 28, msg28, NR_OF_EL(msg28) - 1 },
		{ 29, msg29, NR_OF_EL(msg29) - 1 },
		{ 30, msg30, NR_OF_EL(msg30) - 1 },
		{ 31, msg31, NR_OF_EL(msg31) - 1 },
		{ 32, msg32, NR_OF_EL(msg32) - 1 },
		{ 33, msg33, NR_OF_EL(msg33) - 1 },
		{ 34, msg34, NR_OF_EL(msg34) - 1 },
		{ 39, msg39, NR_OF_EL(msg39) - 1 },
		{ 50, msg50, NR_OF_EL(msg50) - 1 },
		{ 51, msg51, NR_OF_EL(msg51) - 1 },
//		{ 52, msg52, NR_OF_EL(msg52) - 1 },
		{ 60, msg60, NR_OF_EL(msg60) - 1 },
		{ 61, msg61, NR_OF_EL(msg61) - 1 },
		{ 62, msg62, NR_OF_EL(msg62) - 1 },
		{ 63, msg63, NR_OF_EL(msg63) - 1 },
		{ 64, msg64, NR_OF_EL(msg64) - 1 },
		{ 65, msg65, NR_OF_EL(msg65) - 1 },
		{ 66, msg66, NR_OF_EL(msg66) - 1 },
//		{ 67, msg67, NR_OF_EL(msg67) - 1 },
        { 69, msg69, NR_OF_EL(msg69) - 1 },
		{ 70, msg70, NR_OF_EL(msg70) - 1 },
		{ 71, msg71, NR_OF_EL(msg71) - 1 },
		{ 72, msg72, NR_OF_EL(msg72) - 1 },
		{ 73, msg73, NR_OF_EL(msg73) - 1 },
		{ 74, msg74, NR_OF_EL(msg74) - 1 },
        { 77, msg77, NR_OF_EL(msg77) - 1 },
        { 98, msg98, NR_OF_EL(msg98) - 1 },

		{ 75, msg_c1, NR_OF_EL(msg_c1) - 1 },
		{ 76, msg_c2, NR_OF_EL(msg_c2) - 1 },
        { 78, msg_c3, NR_OF_EL(msg_c3) - 1 }
};

#ifndef RUNS_ON_PC
#if U64
extern void caseled_softiec(bool on); // u64_config.cc
#endif

// In the timer task, so it takes no lock and only looks at the drive.
static void led_timer_callback(TimerHandle_t timer)
{
    static bool lit = false;
    bool on = ((IecDrive *)pvTimerGetTimerID(timer))->led_step();
    if (on != lit) {
        lit = on;
#if U64
        caseled_softiec(on);
#else
        ioWrite8(ITU_SD_BUSY, on ? 1 : 0); // the LED that also shows SD card and USB access
#endif
    }
}
#endif

IecDrive :: IecDrive() : SubSystem(SUBSYSID_IEC)
{
#ifndef RUNS_ON_PC
    mutex = xSemaphoreCreateRecursiveMutex();
    partition_config_task = NULL;
#endif
    lock_depth = 0;
    deferred_channel = NULL;
    deferred_pop = 0;
    lock_owner = NULL;
    led_touched = false;
    led_in_command = false;
    led_phase = 0;
    intf = IecInterface :: get_iec_interface();
	fm = FileManager :: getFileManager();
    my_bus_id = 0;
    applied_bus_id = -1;
    write_protect = false;
    clock_offset = 0;
    enable = false;
    uci_enable = false;
    vfs = NULL; // registering the settings makes them take effect before this is built
    fast_request = IEC_FAST_NONE;
    fast_channel = 0;
    partition_config_loaded = false;

    register_store(0x49454300, "SoftIEC Drive Settings", iec_config);
    cfg->set_sort_order(SORT_ORDER_CFG_SOFTIEC);

    enable = false;
    cmd_path = fm->get_new_path("IEC Gui Path");

    last_error_code = ERR_DOS;
    last_error_track = 0;
    last_error_sector = 0;
    current_channel = 0;
    my_bus_id = 10;

    form_fields = JSON::Obj()
        ->add("Number", 1)
        ->add("Name", "NO NAME")
        ->add("Path", "");

    effectuate_registered_settings();

    vfs = new IecFileSystem(this);

    for(int i=0;i<15;i++) {
        channels[i] = new IecChannel(this, i);
    }
    channels[15] = new IecCommandChannel(this, 15);

    // Temporary for testing purposes.
    add_partition(1, "/Temp", "RAMDISK");
    vfs->SetCurrentPartition(1);

    load_partition_config();

    // Register and configure the processor
    slot_id = intf->register_slave(this);
    intf->configure();
#ifndef RUNS_ON_PC
    // USB volumes mount after the drive is initialized; allow them the boot window.
    if (!partition_config_loaded && cfg->get_string(CFG_IEC_PARTITIONS)[0]) {
        xTaskCreate(load_partition_config_task, "IEC Partitions", configMINIMAL_STACK_SIZE,
                    this, PRIO_BACKGROUND, &partition_config_task);
    }
    TimerHandle_t led_timer = xTimerCreate("SoftIEC LED", pdMS_TO_TICKS(IEC_LED_STEP_MS), pdTRUE, this, led_timer_callback);
    if (led_timer) {
        xTimerStart(led_timer, 0);
    }
#endif
}

IecDrive :: ~IecDrive()
{
#ifndef RUNS_ON_PC
    {
        IecDriveLock guard(this); // the task must not be deleted while it holds the lock
        if (partition_config_task) {
            vTaskDelete(partition_config_task);
        }
    }
#endif
    for(int i=0;i<16;i++)
        delete channels[i];

    delete form_fields;
    fm->release_path(cmd_path);
    delete vfs;
    intf->unregister_slave(slot_id);
}

#ifdef RUNS_ON_PC
// The tests stand in for a second task by changing this.
void *iec_drive_pc_task = (void *)1;
static void *current_task(void) { return iec_drive_pc_task; }
#else
static void *current_task(void) { return (void *)xTaskGetCurrentTaskHandle(); }
#endif

void IecDrive :: lock(void)
{
#ifndef RUNS_ON_PC
    xSemaphoreTakeRecursive(mutex, portMAX_DELAY);
#endif
    if (lock_depth++ == 0) {
        lock_owner = current_task();
        take_deferred_pop();
    }
}

// Another task's abort leaves the pop to the next holder of the lock, so it never waits
// for the IEC task and never reads a file (pop_more can read the next block). The task
// that holds the lock pops at once, and may read the block itself.
void IecDrive :: abort_read(IecChannel *channel, int bytes)
{
    if (lock_owner == current_task()) {
        // This task holds the lock, so nobody else touches the channels: pop now, before
        // the caller's next command opens another file or moves the position.
        channel->pop_more(bytes);
        channel->reset_prefetch();
        return;
    }
#ifndef RUNS_ON_PC
    portENTER_CRITICAL();
#endif
    deferred_pop = bytes;
    deferred_channel = channel;
#ifndef RUNS_ON_PC
    portEXIT_CRITICAL();
#endif
}

// With the lock held.
void IecDrive :: take_deferred_pop(void)
{
#ifndef RUNS_ON_PC
    portENTER_CRITICAL();
#endif
    IecChannel *channel = deferred_channel;
    int bytes = deferred_pop;
    deferred_channel = NULL;
#ifndef RUNS_ON_PC
    portEXIT_CRITICAL();
#endif
    if (channel) {
        channel->pop_more(bytes);
        channel->reset_prefetch();
    }
}

void IecDrive :: unlock(void)
{
    if (lock_depth == 1) {
        lock_owner = NULL;
    }
    lock_depth--;
#ifndef RUNS_ON_PC
    xSemaphoreGiveRecursive(mutex);
#endif
}

// How deep the holder of the drive's lock is, 0 when nobody holds it; for the tests.
int iec_drive_lock_depth(IecDrive *drive)
{
    return drive->lock_depth;
}

IecCommandChannel *IecDrive :: get_command_channel(void)
{
    return (IecCommandChannel *)channels[15];
}

IecChannel *IecDrive :: get_data_channel(int chan)
{
    return (IecChannel *)channels[chan & 15];
}

void IecDrive :: effectuate_settings(void)
{
    IecDriveLock guard(this); // configure() holds the IEC processor in reset (CR-6)
    int bus_id = cfg->get_value(CFG_IEC_BUS_ID);
    int mode = cfg->get_value(CFG_IEC_ENABLE);
    bool enabled = (mode == IEC_MODE_ENABLED);
    bool uci = (mode != IEC_MODE_DISABLED);
    // Holding the processor in reset drops a transfer on the bus, so a change of Log Every
    // Operation alone, which is read where it is used, leaves the processor running. The
    // comparison is with the setting, not the live number, which U0> may have moved.
    bool reconfigure = (bus_id != applied_bus_id) || (enabled != enable);
    bool announce = (bus_id != applied_bus_id) || (uci != uci_enable);
    if (bus_id != applied_bus_id) {
        my_bus_id = bus_id;
        applied_bus_id = bus_id;
    }

    enable = enabled;
    uci_enable = uci;
    iec_ide64_names = ide64_mode();
    if (announce) {
        announce_kernal_device();
    }

    if (reconfigure) {
        intf->configure();
    }
    if (vfs && strcmp(cfg->get_string(CFG_IEC_PARTITIONS), applied_partition_config.c_str())) {
        load_partition_config();
    }
}

void IecDrive :: load_partition_config(void)
{
    // A settings writer can replace the string while the startup task waits on I/O.
    mstring path(cfg->get_string(CFG_IEC_PARTITIONS));
    partition_config_loaded = (vfs->LoadPartitions("/", path.length() ? path.c_str() : CFG_FILEPATH "/" IEC_PARTITION_CONFIG) == FR_OK);
    // Reapplying unrelated settings must preserve manual partition changes (SI-103b).
    applied_partition_config = path;
}

#ifndef RUNS_ON_PC
void IecDrive :: load_partition_config_task(void *obj)
{
    IecDrive *drive = (IecDrive *)obj;
    for (int i = 0; i < 40; i++) {
        vTaskDelay(250 / portTICK_PERIOD_MS);
        IecDriveLock guard(drive);
        if (drive->partition_config_loaded || !drive->cfg->get_string(CFG_IEC_PARTITIONS)[0]) {
            break;
        }
        drive->load_partition_config();
    }
    {
        IecDriveLock guard(drive);
        drive->partition_config_task = NULL;
    }
    vTaskDelete(NULL);
}
#endif

void IecDrive :: create_task_items(void)
{
    TaskCategory *iec = TasksCollection :: getCategory("Software IEC", SORT_ORDER_SOFTIEC);
    myActions.turn_on	 = new Action("Turn On",        SUBSYSID_IEC, MENU_IEC_ON);
    myActions.reset      = new Action("Reset",          SUBSYSID_IEC, MENU_IEC_RESET);
    myActions.show_parts = new Action("Show Partitions", SUBSYSID_IEC, MENU_IEC_SHOW_PARTS);
    myActions.set_dir    = new Action("Set Partition here", SUBSYSID_IEC, MENU_IEC_SET_DIR);
    myActions.save_part  = new Action("Save Partitions", SUBSYSID_IEC, MENU_IEC_SAVE_PAR);
    myActions.turn_off	 = new Action("Turn Off",       SUBSYSID_IEC, MENU_IEC_OFF);

    iec->append(myActions.turn_on);
    iec->append(myActions.turn_off);
    iec->append(myActions.reset);
    iec->append(myActions.show_parts);
    iec->append(myActions.set_dir);
    iec->append(myActions.save_part);
}

// called from GUI task
void IecDrive :: update_task_items(bool writablePath)
{
	if (enable) {
		myActions.turn_off->show();
		myActions.turn_on->hide();
	} else {
		myActions.turn_on->show();
		myActions.turn_off->hide();
	}
}

// called from GUI task
SubsysResultCode_e IecDrive :: executeCommand(SubsysCommand *cmd)
{
    const char *path;
    char *pathcopy;
    int res, part;
    char temp[32];
    cmd_path->cd(cmd->path.c_str());

	switch(cmd->functionID) {
		case MENU_IEC_ON:
		case MENU_IEC_OFF: {
            IecDriveLock guard(this);
			enable = (cmd->functionID == MENU_IEC_ON) ? 1 : 0;
			cfg->set_value(CFG_IEC_ENABLE, enable ? IEC_MODE_ENABLED : IEC_MODE_UCI_ONLY);
            if (!uci_enable) {
                uci_enable = true;
                announce_kernal_device();
            }
            intf->configure();
			break;
        }
		case MENU_IEC_RESET:
            reset();
			break;
		case MENU_IEC_SET_DIR:
            if (!cmd->user_interface)
                break;

            form_fields->set("Path", cmd->path.c_str());
            form_fields->set("Number", vfs->GetUnusedPartition());
            // The form waits for the user, so the lock is only taken for the change itself.
            if (form_new_partition(cmd->user_interface, form_fields) == MENU_DONE) {
                vfs->add_partition(form_fields->int_or("Number", 99), form_fields->string_or("Path", "/"), form_fields->string_or("Name", "NO NAME"));
            }
    	    break;
        case MENU_IEC_SAVE_PAR:
            if (!cmd->user_interface)
                break;

            strcpy(temp, "default");
            cmd->user_interface->string_box("Give filename or 'default'", temp, 31);
            FRESULT fres;
            if(strcasecmp(temp, "default") == 0) {
                fres = vfs->SavePartitions(CFG_FILEPATH, IEC_PARTITION_CONFIG);
            } else {
                set_extension(temp, "ipr", 32);
                fres = vfs->SavePartitions(cmd->path.c_str(), temp);
            }
            if (fres != FR_OK) {
                cmd->user_interface->popup(FileSystem :: get_error_string(fres), BUTTON_OK);
            }
            break;
        case MENU_IEC_SHOW_PARTS:
            show_partitions(cmd->user_interface, vfs);
            // We lose focus here
            break;
		default:
			break;
    }
    return SSRET_OK;
}

void IecDrive :: reset(void)
{
    IecDriveLock guard(this);
    effectuate_registered_settings();
    // The settings restart the IEC processor only for a new device number or enable
    // (SI-103b); a reset restarts it in any case, on the number the settings hold.
    my_bus_id = cfg->get_value(CFG_IEC_BUS_ID);
    announce_kernal_device();
    intf->configure();
    for(int i=0; i < 16; i++) {
        channels[i]->reset();
    }
    for(int i=0; i < MAX_PARTITIONS; i++) {
        IecPartition *p = vfs->GetPartition(i);
        if (p) {
            p->cd("/");
        }
    }
    vfs->SetCurrentPartition(1);
    clock_offset = 0;
    last_error_code = ERR_DOS;
    last_error_track = 0;
    last_error_sector = 0;
    current_channel = 0;
    fast_request = IEC_FAST_NONE;
}

// As on a 1541: on while a file is open or a command runs, and blinking after an error until
// the error channel is read or something else succeeds (SI-108).
bool IecDrive :: led_step(void)
{
    bool touched = led_touched;
    led_touched = false;
    led_phase++;
    if (!enable && !uci_enable) {
        return false;
    }
    if (led_in_command) {
        return true;
    }
    if ((last_error_code >= 20) && (last_error_code != ERR_DOS)) {
        return (led_phase & 2) != 0;
    }
    for (int i = 0; i < 15; i++) {
        if (channels[i]->is_open()) {
            return true;
        }
    }
    return touched;
}

t_channel_retval IecDrive :: prefetch_data(uint8_t& data)
{
    IecDriveLock guard(this);
    return channels[current_channel]->prefetch_data(data);
}

t_channel_retval IecDrive :: prefetch_more(int bufsize, uint8_t*&pointer, int &available)
{
    IecDriveLock guard(this);
    return channels[current_channel]->prefetch_more(bufsize, pointer, available);
}

t_channel_retval IecDrive :: push_ctrl(uint16_t ctrl)
{
    IecDriveLock guard(this);
    switch(ctrl) {
        case SLAVE_CMD_ATN:
            current_channel = 0;
            // reset_prefetch();
            break;
        case SLAVE_CMD_EOI:
            return channels[current_channel]->push_command(0x00);
            break;
        default:
            current_channel = (ctrl & 15);
            uint8_t cmd = (uint8_t)(ctrl & 0xF0);
            return channels[current_channel]->push_command(cmd);
    }
    return IEC_OK;
}

t_channel_retval IecDrive :: push_data(uint8_t data)
{
    IecDriveLock guard(this);
    return channels[current_channel]->push_data(data);
}

t_channel_retval IecDrive :: pop_data(void)
{
    IecDriveLock guard(this);
    return channels[current_channel]->pop_data();
}

t_channel_retval IecDrive :: pop_more(int byte_count)
{
    IecDriveLock guard(this);
    return channels[current_channel]->pop_more(byte_count);
}

void IecDrive :: talk(void)
{
    IecDriveLock guard(this);
    channels[current_channel]->talk();
}

// IDE64 mode (doc/softiec_ide64_mode.md): the drive answers IDEDOS as a 1581 does, so
// IDEDOS uses its own speeder with it.
bool IecDrive :: ide64_mode(void)
{
    return cfg->get_value(CFG_IEC_IDE64) > 0;
}

// The speeder's M-E was accepted: the IEC task starts the transfer after the UNLISTEN.
void IecDrive :: request_fast_transfer(int kind, int channel)
{
    fast_request = kind;
    fast_channel = channel;
}

int IecDrive :: take_fast_transfer(int &channel)
{
    IecDriveLock guard(this);
    int kind = fast_request;
    channel = fast_channel;
    fast_request = IEC_FAST_NONE;
    return kind;
}

// Whether every command, open and close is logged, and not only the failures (iec_log.h).
bool IecDrive :: log_every_operation(void)
{
    return cfg->get_value(CFG_IEC_LOG) > 0;
}

// The number a KERNAL that reaches the drive over UCI sends there (SI-107).
void IecDrive :: announce_kernal_device(void)
{
    cmd_if.set_kernal_device_id(uci_enable ? my_bus_id : KERNAL_DEVICE_NONE);
}

// The device number the settings hold, which S-D returns the drive to (SI-101).
int IecDrive :: configured_device_number(void)
{
    return cfg->get_value(CFG_IEC_BUS_ID);
}

// The device number for as long as the drive runs, from U0> (SI-100). It is not written to
// the configuration: HD 9-49 describes the change as temporary.
void IecDrive :: set_device_number(int dev)
{
    my_bus_id = dev;
    announce_kernal_device();
    intf->readdress(slot_id);
}

// called from IEC task, statically
void IecDrive :: set_iec_dir(IecSlave *sl, void *data)
{
    IecDrive *drive = (IecDrive *)sl;
    struct set_part_t *pd = (struct set_part_t *)data;
    IecDriveLock guard(drive);
    IecPartition *p = drive->vfs->GetPartition(pd->partition);
    if (!p) {
        drive->vfs->add_partition(pd->partition, pd->path, pd->name);
    } else {
        p->SetRoot(pd->path);
        p->SetName(pd->name);
    }
    delete[] pd->path;
    delete[] pd->name;
    delete pd;
}

// called from critical section
const char *IecDrive :: get_partition_dir(int p)
{
    return vfs->GetPartitionPath(p, false);
}
                
void IecDrive :: add_partition(int p, const char *path, const char *name)
{
    IecDriveLock guard(this);
    vfs->add_partition(p, path, name);
}

void IecDrive :: set_error(int code, int track, int sector)
{
    last_error_code = code;
    last_error_track = track;
    last_error_sector = sector;
}

void IecDrive :: set_error_fres(FRESULT fres)
{
    int tr=0, sec=0, err = 0;

    switch (fres) {
    case FR_OK:                  err = ERR_ALL_OK;            /* (0) Succeeded */
        break;
    case FR_DISK_ERR:            err = ERR_DRIVE_NOT_READY;   /* (1) A hard error occurred in the low level disk I/O layer */
        break;
    case FR_INT_ERR:             err = ERR_FRESULT_CODE;      /* (2) Assertion failed */
        break;
    case FR_NOT_READY:           err = ERR_DRIVE_NOT_READY;   /* (3) The physical drive cannot work */
        break;
    case FR_NO_FILE:             err = ERR_FILE_NOT_FOUND;    /* (4) Could not find the file */
        break;
    case FR_NO_PATH:             err = ERR_FILE_NOT_FOUND;    /* (5) Could not find the path */
        break;
    case FR_INVALID_NAME:        err = ERR_SYNTAX_ERROR_NAME; /* (6) The path name format is invalid */
        break;
    case FR_DENIED:              err = ERR_DIRECTORY_ERROR;   /* (7) Access denied due to prohibited access or directory full */
        break;
    case FR_EXIST:               err = ERR_FILE_EXISTS;       /* (8) Access denied due to prohibited access */
        break;
    case FR_INVALID_OBJECT:      err = ERR_FRESULT_CODE;      /* (9) The file/directory object is invalid */
        break;
    case FR_WRITE_PROTECTED:     err = ERR_WRITE_PROTECT_ON;  /* (10) The physical drive is write protected */
        break;
    case FR_INVALID_DRIVE:       err = ERR_DRIVE_NOT_READY;   /* (11) The logical drive number is invalid */
        break;
    case FR_NOT_ENABLED:         err = ERR_DRIVE_NOT_READY;   /* (12) The volume has no work area */
        break;
    case FR_NO_FILESYSTEM:       err = ERR_DRIVE_NOT_READY;   /* (13) There is no valid FAT volume */
        break;
    case FR_MKFS_ABORTED:        err = ERR_FRESULT_CODE;      /* (14) The f_mkfs() aborted due to any parameter error */
        break;
    case FR_TIMEOUT:             err = ERR_DRIVE_NOT_READY;   /* (15) Could not get a grant to access the volume within defined period */
        break;
    case FR_LOCKED:              err = ERR_WRITE_FILE_OPEN;   /* (16) The operation is rejected according to the file sharing policy */
        break;
    case FR_NO_MEMORY:           err = ERR_FRESULT_CODE;      /* (17) LFN working buffer could not be allocated */
        break;
    case FR_TOO_MANY_OPEN_FILES: err = ERR_FRESULT_CODE;      /* (18) Number of open files > _FS_SHARE */
        break;
    case FR_INVALID_PARAMETER:   err = ERR_FRESULT_CODE;      /* (19) Given parameter is invalid */
        break;
    case FR_DISK_FULL:           err = ERR_DISK_FULL;         /* (20) OLD FATFS: no more free clusters */
        break;
    case FR_DIR_NOT_EMPTY:       err = ERR_FILE_EXISTS;       /* (21) Directory not empty */
        break;
    default:                     err = ERR_FRESULT_CODE;
    }
    if (err == ERR_FRESULT_CODE) {
        tr = fres;
    }
    set_error(err, tr, sec);
}

int IecDrive ::get_error_string(char *buffer)
{
    int len;
    for (int i = 0; i < NR_OF_EL(last_error_msgs); i++) {
        if (last_error_code == last_error_msgs[i].nr) {
            return sprintf(buffer, "%02d,%s,%02d,%02d\015", last_error_code, last_error_msgs[i].msg,
                            last_error_track, last_error_sector);
        }
    }
    return sprintf(buffer, "99,UNKNOWN,00,00\015");
}
    
void IecDrive :: info(StreamTextLog &b)
{
    IecDriveLock guard(this);
    char buffer[64];
    if(enable) {
        iec_drive->get_error_string(buffer);
        b.format("    Error string:\n    %s\n", buffer);
        for (int i=0; i < MAX_PARTITIONS; i++) {
            const char *p = iec_drive->get_partition_dir(i);
            if (p) {
                b.format("    Partition%3d: %s\n", i, p);
            }
        }
    }
    b.format("\n");
}

void IecDrive :: info(JSON_Object *obj)
{
    IecDriveLock guard(this);
    char buffer[64];
    int len = iec_drive->get_error_string(buffer);
    if (len) {
        buffer[len-1] = 0; // Strip CR
    }
    
    JSON_List *partitions = JSON::List();
    for (int i=0; i < MAX_PARTITIONS; i++) {
        const char *p = iec_drive->get_partition_dir(i);
        if (p) {
            partitions->add(JSON::Obj()->add("id", i)->add("path", p));
        }
    }

    obj ->add("type", "DOS emulation")
        ->add("last_error", buffer)
        ->add("partitions", partitions);
}

void IecDrive :: load_partitions(const char *p, const char *f)
{
    IecDriveLock guard(this);
    if (vfs->LoadPartitions(p, f) == FR_OK) {
        partition_config_loaded = true; // a manual load supersedes a pending startup load
    }
}

#ifndef RUNS_ON_PC
#include "browsable_root.h"
// tester instance
FactoryRegistrator<BrowsableDirEntry *, FileType *> tester_ipr(FileType :: getFileTypeFactory(), FileTypeIPR :: test_type);

FileTypeIPR :: FileTypeIPR(BrowsableDirEntry *br)
{
}

FileTypeIPR :: ~FileTypeIPR()
{
}

int FileTypeIPR :: fetch_context_items(IndexedList<Action *> &list)
{
	list.append(new Action("Load", FileTypeIPR :: load, 0 ));
    return 1;
}

FileType *FileTypeIPR :: test_type(BrowsableDirEntry *br)
{
	FileInfo *inf = br->getInfo();
	if(strcmp(inf->extension, "IPR")==0)
        return new FileTypeIPR(br);
    return NULL;
}

SubsysResultCode_e FileTypeIPR :: load(SubsysCommand *cmd)
{
    if (iec_drive) {
        iec_drive->load_partitions(cmd->path.c_str(), cmd->filename.c_str());
    }
    return SSRET_OK;
}

#endif // RUNS_ON_PC
