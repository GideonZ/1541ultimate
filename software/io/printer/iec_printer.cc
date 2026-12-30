/*
##########################################################################
##                                                                      ##
##   RENE GARCIA                        GNU General Public Licence V3   ##
##                                                                      ##
##########################################################################
##                                                                      ##
##      Project : MPS Emulator                                          ##
##      Class   : IecPrinter                                            ##
##      Piece   : iec_printer.cc                                        ##
##      Language: C ANSI                                                ##
##      Author  : Rene GARCIA                                           ##
##                                                                      ##
##########################################################################
*/

        /*-
         *
         *  $Id:$
         *
         *  $URL:$
         *
        -*/

/******************************  Inclusions  ****************************/

#include "iec_printer.h"
#include "endianness.h"
#include "init_function.h"

/******************************  Definitions  ***************************/

#define CFG_PRINTER_ID         0x30
#define CFG_PRINTER_FILENAME   0x31
#define CFG_PRINTER_TYPE       0x32
#define CFG_PRINTER_DENSITY    0x33
#define CFG_PRINTER_EMULATION  0x34
#define CFG_PRINTER_CBM_CHAR   0x35
#define CFG_PRINTER_EPSON_CHAR 0x36
#define CFG_PRINTER_IBM_CHAR   0x37
#define CFG_PRINTER_ENABLE     0x38
#define CFG_PRINTER_PAGETOP    0x39
#define CFG_PRINTER_PAGEHEIGHT 0x3A
#define CFG_PRINTER_PLOT_TYPE  0x3B

#define EMULATION_PLOTTER      4       /* the entry of pr_emu that is no matrix printer */
#define OUTPUT_TYPE_SVG        4       /* set_output_type(): the first one of the plotter */

#define MENU_PRINTER_ON        0x1230
#define MENU_PRINTER_OFF       0x1231
#define MENU_PRINTER_FLUSH     0x1232
#define MENU_PRINTER_RESET     0x1233

/************************************************************************
*                                                                       *
*               G L O B A L   M O D U L E   V A R I A B L E S           *
*                                                                       *
************************************************************************/

/* =======  Lookup table for ASCII output (ISO 8859-1 to keep pound sign) */
uint8_t IecPrinter::ascii_lut[256] =
{//  0   1   2   3   4   5   6   7   8   9   A   B   C   D   E   F
     0,  0,  0,  0,  0,  0,  0,  0,  0,  9, 10,  0,  0, 13,  0,  0, // 0
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, // 1
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, // 2
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, // 3
    64, 97, 98, 99,100,101,102,103,104,105,106,107,108,109,110,111, // 4
   112,113,114,115,116,117,118,119,120,121,122, 91,163, 93, 94, 95, // 5
    45, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, // 6
    80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 43, 32,124, 32, 32, // 7
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, // 8
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, // 9
    32, 32, 32, 45, 45,124, 32, 32, 32, 32,124, 43, 32, 43, 43, 32, // A
    43, 43, 43, 43,124, 32, 32, 45, 32, 32, 32, 32, 32, 43, 32, 32, // B
    45, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, // C
    80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 43, 32,124, 32, 32, // D
    32, 32, 32, 45, 45,124, 32, 32, 32, 32,124, 43, 32, 43, 43, 32, // E
    43, 43, 43, 43,124, 32, 32, 45, 32, 32, 32, 32, 32, 43, 32, 32  // F
};

/* =======  User interface menu items */

static const char *pr_typ[] = { "RAW", "ASCII", "PNG B&W", "PNG COLOR" };
static const char *pr_plt[] = { "SVG ideal", "SVG realistic" };
static const char *pr_ink[] = { "Low", "Medium", "High", "Squares" };
static const char *pr_emu[] = { "Commodore MPS", "Epson FX-80/JX-80", "IBM Graphics Printer", "IBM Proprinter",
                                "Commodore 1520 plotter" };
static const char *pr_cch[] = { "USA/UK", "Denmark", "France/Italy", "Germany", "Spain", "Sweden", "Switzerland" };
static const char *pr_ech[] = { "Basic", "USA", "France", "Germany", "UK", "Denmark I",
                                "Sweden", "Italy", "Spain", "Japan", "Norway", "Denmark II" };
static const char *pr_ich[] = { "International 1", "International 2", "Israel", "Greece", "Portugal", "Spain" };

static struct t_cfg_definition iec_printer_config[] = {
    { CFG_PRINTER_ENABLE,     CFG_TYPE_ENUM,   "IEC printer",       "%s", en_dis, 0,  1, 0 },
    { CFG_PRINTER_ID,         CFG_TYPE_VALUE,  "Bus ID",            "%d", NULL,   4,  7, 4 },
    { CFG_PRINTER_FILENAME,   CFG_TYPE_STRING, "Output file",       "%s", NULL,   1, 31, (int) FS_ROOT "printer" },
    { CFG_PRINTER_EMULATION,  CFG_TYPE_ENUM,   "Emulation",         "%s", pr_emu, 0,  4, 0 },
    { CFG_PRINTER_TYPE,       CFG_TYPE_ENUM,   "Output type",       "%s", pr_typ, 0,  3, 2 },
    { CFG_PRINTER_PLOT_TYPE,  CFG_TYPE_ENUM,   "Output type (Plotter)", "%s", pr_plt, 0, 1, 0 },
    { CFG_PRINTER_DENSITY,    CFG_TYPE_ENUM,   "Ink density",       "%s", pr_ink, 0,  3, 1 },
    { CFG_PRINTER_PAGETOP,    CFG_TYPE_VALUE,  "Page top margin (default is 5)", "%d", NULL, 0, IEC_PRINTER_PAGE_LINES-1, 5 },
    { CFG_PRINTER_PAGEHEIGHT, CFG_TYPE_VALUE,  "Page height (default is 60)",    "%d", NULL, 1, IEC_PRINTER_PAGE_LINES+1, 60 },
    { CFG_PRINTER_CBM_CHAR,   CFG_TYPE_ENUM,   "Commodore charset", "%s", pr_cch, 0,  6, 0 },
    { CFG_PRINTER_EPSON_CHAR, CFG_TYPE_ENUM,   "Epson charset",     "%s", pr_ech, 0, 11, 0 },
    { CFG_PRINTER_IBM_CHAR,   CFG_TYPE_ENUM,   "IBM table 2",       "%s", pr_ich, 0,  5, 0 },
    { 0xFF,                   CFG_TYPE_END,    "",                  "",   NULL,   0,  0, 0 }
};

/* =======  The files of the plotter */

PlotterFile::PlotterFile()
{
    fm = FileManager::getFileManager();
    path = fm->get_new_path("plotter");
    f = NULL;
    basename[0] = 0;
}

void PlotterFile::set_filename(const char *name)
{
    if (!strncmp(basename, name, sizeof(basename) - 1))
        return;         /* this comes with a change of any setting: the drawing goes on */
    eject();
    strncpy(basename, name, sizeof(basename) - 1);
    basename[sizeof(basename) - 1] = 0;
}

bool PlotterFile::file_do_open(bool new_page)
{
    FRESULT fres = FR_OK;

    f = NULL;
    if (new_page)
    {
        /* One more than the highest number in use, like the pages of the printers. After 999 the
         * numbers that are still free are used. A file that is there is never overwritten. */
        int number = highest_page_number(fm, path, basename, "svg") + 1;
        if (number > 999)
            number = 1;
        do {
            sprintf(filename, "%s-%03d.svg", basename, number);
            fres = fm->fopen(filename, FA_WRITE | FA_CREATE_NEW, &f);
        } while ((fres == FR_EXIST) && (++number < 1000));
    }
    else
    {
        fres = fm->fopen(filename, FA_WRITE, &f);
    }
    if (fres != FR_OK)
    {
        printf("Can't open plotter file %s: %s\n", filename, FileSystem :: get_error_string(fres));
        f = NULL;
    }
    return (f != NULL);
}

bool PlotterFile::file_do_write(uint32_t pos, const char *data, int length)
{
    uint32_t bytes = 0;
    return (f->seek(pos) == FR_OK) && (f->write(data, length, &bytes) == FR_OK) && (bytes == (uint32_t)length);
}

void PlotterFile::file_do_close(void)
{
    fm->fclose(f);
    f = NULL;
}

/* =======  Settings page: the settings that the emulated device has no use for are greyed out. They keep their values. */
static void show_used_settings(ConfigStore *cfg)
{
    static const uint8_t matrix_only[] = {
        CFG_PRINTER_TYPE, CFG_PRINTER_DENSITY, CFG_PRINTER_PAGETOP, CFG_PRINTER_PAGEHEIGHT,
        CFG_PRINTER_CBM_CHAR, CFG_PRINTER_EPSON_CHAR, CFG_PRINTER_IBM_CHAR };
    bool plotter = (cfg->get_value(CFG_PRINTER_EMULATION) == EMULATION_PLOTTER);
    for (unsigned i = 0; i < sizeof(matrix_only); i++)
    {
        if (plotter)
            cfg->disable(matrix_only[i]);
        else
            cfg->enable(matrix_only[i]);
    }
    if (plotter)
        cfg->enable(CFG_PRINTER_PLOT_TYPE);
    else
        cfg->disable(CFG_PRINTER_PLOT_TYPE);
}

static int emulation_changed(ConfigItem *item)
{
    item->store->set_need_effectuate();
    show_used_settings(item->store);
    return 1;
}

/* =======  Subsystem creation and registration */

/* This is the pointer to the virtual printer */
IecPrinter *iec_printer = NULL;

/* This will create the IecPrinter object */
static void init_printer(void *_a, void *_b)
{
    iec_printer = new IecPrinter();
}

/*-
 *
 *  This global will cause us to run!
 *
-*/
InitFunction iec_printer_init("Printer", init_printer, NULL, NULL, 12);

/************************************************************************
*                  IecPrinter::effectuate_settings()            Public  *
*                  ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                    *
* Function : Load and apply virtual printer configuration from nvram    *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    (none)                                                             *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (none)                                                             *
*                                                                       *
************************************************************************/

void IecPrinter::effectuate_settings(void)
{
    show_used_settings(cfg);        /* also for values that were loaded, not chosen in the menu */

    /* Bus part, on the calling task: the device number and whether the printer is on */
    int new_addr = cfg->get_value(CFG_PRINTER_ID);
    uint8_t new_enable = uint8_t(cfg->get_value(CFG_PRINTER_ENABLE));
    bool enable_changed = (new_enable != printer_enable);
    bool addr_changed = (new_addr != printer_iec_addr);

    /* The rest, as the settings are now: the printer task applies this copy, in stream order */
    PrinterSettings s;
    strncpy(s.filename, cfg->get_string(CFG_PRINTER_FILENAME), sizeof(s.filename) - 1);
    s.filename[sizeof(s.filename) - 1] = 0;
    s.emulation = cfg->get_value(CFG_PRINTER_EMULATION);
    s.type = (s.emulation == EMULATION_PLOTTER) ? OUTPUT_TYPE_SVG + cfg->get_value(CFG_PRINTER_PLOT_TYPE)
                                                : cfg->get_value(CFG_PRINTER_TYPE);
    s.density = cfg->get_value(CFG_PRINTER_DENSITY);
    s.cbm_charset = cfg->get_value(CFG_PRINTER_CBM_CHAR);
    s.epson_charset = cfg->get_value(CFG_PRINTER_EPSON_CHAR);
    s.ibm_charset = cfg->get_value(CFG_PRINTER_IBM_CHAR);
    s.page_top = cfg->get_value(CFG_PRINTER_PAGETOP);
    s.page_height = cfg->get_value(CFG_PRINTER_PAGEHEIGHT);

    /* If printable area is bigger than page, reduce it */
    if ((s.page_top + s.page_height) > IEC_PRINTER_PAGE_LINES+1)
    {
        s.page_height = IEC_PRINTER_PAGE_LINES + 1 - s.page_top;
        cfg->set_value(CFG_PRINTER_PAGEHEIGHT, s.page_height);
    }

    /* The big ring exists while the printer is on */
    if (new_enable)
        spool.allocate();

    /* Printer ID and enable are stored before configure(), which reads both from this object (#1083).
     * configure() holds the IEC processor in reset, so a job on the bus loses the rest of it (the C64 sees
     * 'device not present'): it is only called when the enable value changes. A new device number alone is
     * written without the reset. */
    printer_iec_addr = new_addr;
    printer_enable = new_enable;

    if (enable_changed)
        iec_if->configure();
    else if (addr_changed && printer_enable)
        iec_if->readdress(slot_id);

    /* Switched off: what was accepted and not printed yet is lost, as in a printer */
    if (enable_changed && !new_enable)
        spool.abort(PRINTER_SPOOL_ABORT_RESET | PRINTER_SPOOL_ABORT_RELEASE);

    if (taskHandle)
        spool.post_settings(s);
    else
        apply_settings(s);
}

/************************************************************************
*                    IecPrinter::apply_settings(s)             Private  *
*                    ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                      *
* Function : Apply virtual printer configuration                        *
*            (printer task, or the constructor before the task exists)  *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    s : (PrinterSettings) the settings at the time they were changed   *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (none)                                                             *
*                                                                       *
************************************************************************/

void IecPrinter::apply_settings(const PrinterSettings &s)
{
    /* Text that waits for a full buffer belongs to the file it was printed for */
    if (buffer_pointer && (output_type == PRINTER_RAW_OUTPUT || output_type == PRINTER_ASCII_OUTPUT) &&
        strcmp(output_filename_buf, s.filename))
        flush();

    strcpy(output_filename_buf, s.filename);
    set_filename(output_filename_buf);
    set_output_type(s.type);
    set_ink_density(s.density);
    set_emulation(s.emulation);
    set_cbm_charset(s.cbm_charset);
    set_epson_charset(s.epson_charset);
    set_ibm_charset(s.ibm_charset);
    set_page_top(s.page_top);
    set_page_height(s.page_height);
}

/************************************************************************
*                    IecPrinter::create_task_items()            Public  *
*                    ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                    *
* Function : Create context F5 menu items for the virtual printer tasks *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    (none)                                                             *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (none)                                                             *
*                                                                       *
************************************************************************/

void IecPrinter::create_task_items(void)
{
    /* Create items */
    myActions.eject    = new Action("Flush/Eject", SUBSYSID_PRINTER, MENU_PRINTER_FLUSH);
    myActions.reset    = new Action("Reset",       SUBSYSID_PRINTER, MENU_PRINTER_RESET);
    myActions.turn_on  = new Action("Turn On",     SUBSYSID_PRINTER, MENU_PRINTER_ON);
    myActions.turn_off = new Action("Turn Off",    SUBSYSID_PRINTER, MENU_PRINTER_OFF);

    /* Create collection and attach items */
    TaskCategory *prt = TasksCollection :: getCategory("Printer", SORT_ORDER_PRINTER);
    prt->append(myActions.eject);
    prt->append(myActions.reset);
    prt->append(myActions.turn_on);
    prt->append(myActions.turn_off);
}

/************************************************************************
*              IecPrinter::update_task_items(writable,path)     Public  *
*              ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~             *
* Function : Update context F5 menu items for the virtual printer tasks *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    writable : (bool) ignored                                          *
*    path     : (Path *) ignored                                        *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (none)                                                             *
*                                                                       *
************************************************************************/

void IecPrinter::update_task_items(bool writablePath)
{
    if (printer_enable) {
        myActions.turn_off->show();
        myActions.turn_on->hide();
        myActions.eject->enable();
        myActions.reset->enable();
    } else {
        myActions.turn_off->hide();
        myActions.turn_on->show();
        myActions.eject->disable();
        myActions.reset->disable();
    }
}

/* What the GUI task keeps while it waits for a flush: the blocks of the printer task not drawn yet */
struct FlushProgress {
    UserInterface *ui;
    volatile uint32_t *blocks;
    uint32_t seen;
};

static void flush_progress_tick(void *arg)
{
    FlushProgress *fp = (FlushProgress *) arg;
    uint32_t now = *fp->blocks;
    if (now != fp->seen) {
        fp->ui->update_progress(NULL, (int)(now - fp->seen));
        fp->seen = now;
    }
}

/************************************************************************
*                     IecPrinter::executeCommand(cmd)           Public  *
*                     ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                   *
* Function : Callback called when user selects one task menu item       *
*            called from GUI task                                       *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    cmd : (SubsysCommand *) item selected by user                      *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (int) always 0                                                     *
*                                                                       *
************************************************************************/

SubsysResultCode_e IecPrinter::executeCommand(SubsysCommand *cmd)
{
    UserInterface *ui = cmd->user_interface;    /* all screen work is done here, in the GUI task */

    switch(cmd->functionID)
    {
        case MENU_PRINTER_ON:
            reset();
            spool.allocate();
            printer_enable = 1;
            cfg->set_value(CFG_PRINTER_ENABLE, printer_enable);
            iec_if->configure();
            break;

        case MENU_PRINTER_OFF:
            printer_enable = 0;
            cfg->set_value(CFG_PRINTER_ENABLE, printer_enable);
            iec_if->configure();
            spool.abort(PRINTER_SPOOL_ABORT_RESET | PRINTER_SPOOL_ABORT_RELEASE);   /* what is not printed yet is lost, the ring is given back */
            break;

        case MENU_PRINTER_FLUSH:

            /*-
             *  Modal dialog while printing
             *
             *  a progress bar shows how manu blocs have been compressed in deflate method
             *  the total number of blocs depends on data size to compress, 8 blocs for
             *  B&W printer pages and 20 blocs for color pages
            -*/

            ui->show_progress("Flushing/Ejecting page...", is_color ? 20 : 8);

            /*-
             *  Post the flush and wait for the printer task to do it, but not for ever: when the
             *  backlog is longer than IEC_PRINTER_FLUSH_WAIT_MS this dialog closes and the page is
             *  ejected when the printer task gets there (in stream order) all the same.
            -*/
            {
                FlushProgress fp = { ui, &flush_blocks, flush_blocks };
                bool done = spool.flush_and_wait(IEC_PRINTER_FLUSH_WAIT_MS, flush_progress_tick, &fp);
                ui->hide_progress();
                if (!done)      /* still being rendered: say so, the page is saved when it is done */
                    ui->popup("The page is still printing.\nIt is saved when it is done.", BUTTON_OK);
            }
            break;

        case MENU_PRINTER_RESET:
            spool.abort(PRINTER_SPOOL_ABORT_RESET);   /* what is not printed yet is lost */
            break;

        default:
            break;
    }

    return SSRET_OK;
}

/************************************************************************
*                 IecPrinter::updateFlushProgressBar()          Public  *
*                 ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                  *
* Function : Callback called when one bloc has been compressed in PNG   *
*            generation routine (printer task). It only counts; the GUI *
*            task moves the progress bar of the Action menu             *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    (none)                                                             *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (none)                                                             *
*                                                                       *
************************************************************************/

void IecPrinter::updateFlushProgressBar(void)
{
    /* Called from the printer task: it only counts. The GUI task draws (flush_progress_tick). */
    flush_blocks++;
}

/************************************************************************
*                         IecPrinter::IecPrinter()         Constructor  *
*                         ~~~~~~~~~~~~~~~~~~~~~~~~                      *
* Function : Instanciate one IecPrinter object                          *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    (none)                                                             *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (none)                                                             *
*                                                                       *
************************************************************************/

IecPrinter::IecPrinter() : SubSystem(SUBSYSID_PRINTER)
{
    fm = FileManager::getFileManager();

    /* Create printer settings page in F2 menu */
    register_store(0x4d505300, "Printer Settings", iec_printer_config);
    cfg->set_change_hook(CFG_PRINTER_EMULATION, emulation_changed);
    cfg->set_sort_order(SORT_ORDER_CFG_PRINTER);
    
    /* Initial values */
    output_filename = NULL;
    f = NULL;
    printer_iec_addr = 4;
    mps = MpsPrinter::getMpsPrinter();
    buffer_pointer = 0;
    output_type = PRINTER_UNSET_OUTPUT;
    flush_blocks = 0;
    is_color = false;
    printer_enable = 0;
    output_filename_buf[0] = 0;
    taskHandle = NULL;
    slot_id = -1;

    /* Read configuration from nvram if it exists */
    effectuate_registered_settings();

    /* Register printer with the interface */
    IecInterface *interface = IecInterface :: get_iec_interface();
    slot_id = interface->register_slave(this);
    interface->configure();

    /* Create the task, storing the handle. */
    xTaskCreate((TaskFunction_t) IecPrinter::task, "Virtual Printer",
                configMINIMAL_STACK_SIZE, this,
                PRIO_BACKGROUND, &taskHandle);
}

/************************************************************************
*                         IecPrinter::~IecPrinter()         Destructor  *
*                         ~~~~~~~~~~~~~~~~~~~~~~~~~                     *
* Function : Delete a IecPrinter object                                 *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    (none)                                                             *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (none)                                                             *
*                                                                       *
************************************************************************/

IecPrinter::~IecPrinter()
{
    /* Remove task from process list */
    vTaskDelete(taskHandle);

    /* Remove the spool */
    spool.release();

    /* Close/flush output file */
    close_file();
}

/************************************************************************
*                       IecPrinter::push_data(b)                Public  *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~                        *
* Function : Interpret one data byte received by data IEC channel       *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    b : (uint8_t) received data byte                                   *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

t_channel_retval IecPrinter::push_data(uint8_t b)
{
    return spool.push((PRINTER_EVENT_DATA << 8) | b) ? IEC_OK : IEC_BYTE_LOST;
}

/************************************************************************
*                       IecPrinter::_push_data(b)              Private  *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~~                       *
* Function : Interpret one data byte received by data IEC channel       *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    b : (uint8_t) received data byte                                   *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK on success or IEC_BYTE_LOST if an error occured             *
*                                                                       *
************************************************************************/

t_channel_retval IecPrinter::_push_data(uint8_t b)
{
    if (output_type == PRINTER_SVG_OUTPUT)
    {
        plotter.data(b);
        return IEC_OK;
    }

    if (output_type == PRINTER_ASCII_OUTPUT)
    {
        if ((buffer[buffer_pointer] = ascii_lut[b]))
            buffer_pointer++;
    }
    else
    {
        buffer[buffer_pointer++] = b;
    }

    if(buffer_pointer == IEC_PRINTER_BUFFERSIZE)
    {
        switch (output_type)
        {
            case PRINTER_PNG_OUTPUT:
                mps->Interpreter(buffer,IEC_PRINTER_BUFFERSIZE);
                buffer_pointer = 0;
                break;

            case PRINTER_RAW_OUTPUT:
            case PRINTER_ASCII_OUTPUT:
                if(!f)
                    open_file();

                if (f)
                {
                    uint32_t bytes;
                    f->write(buffer, IEC_PRINTER_BUFFERSIZE, &bytes);
                    buffer_pointer = 0;
                }
                else
                {
                    buffer_pointer--;
                    return IEC_BYTE_LOST;
                }

                break;
        }
    }

    return IEC_OK;
}

/************************************************************************
*                       IecPrinter::push_command(b)             Public  *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~~~~                     *
* Function : Interpret one data byte received by IEC command channel    *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    b : (uint8_t) received command byte                                *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

t_channel_retval IecPrinter::push_ctrl(uint16_t b)
{
    uint8_t value;

    switch(b) {
        case SLAVE_CMD_EOI:
            value = 0xFF;
            break;
        case SLAVE_CMD_ATN:
            value = 0xFE;
            break;
        default:
            value = (uint8_t)(b & 7);
            if ((b & 0xF8) != 0x60)     /* open, close, or a channel above 7: the plotter ignores them */
                value |= IEC_PRINTER_OTHER_CMD;
    }

    return spool.push((PRINTER_EVENT_CMD << 8) | value) ? IEC_OK : IEC_BYTE_LOST;
}

/************************************************************************
*                       IecPrinter::push_command(b)            Private  *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~~~~                     *
* Function : Interpret one data byte received by IEC command channel    *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    b : (uint8_t) received command byte                                *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

t_channel_retval IecPrinter::_push_command(uint8_t b)
{
    if (output_type == PRINTER_SVG_OUTPUT)
    {
        if (b == 0xFF)
            plotter.eoi();
        else if (b == 0xFE)
            plotter.listen(0);      /* text, if no channel follows: OPEN 4,6 */
        else
            plotter.listen((b < 8) ? b : -1);
        return IEC_OK;
    }

    if (b < 0xFE)
        b &= ~IEC_PRINTER_OTHER_CMD;

    switch(b) {
        case 0xFE: // Received printer OPEN
        case 0x00: // CURSOR UP (graphics/upper case) mode (default)
            if (output_type == PRINTER_PNG_OUTPUT) {
                if (buffer_pointer)
                {
                    mps->Interpreter(buffer,buffer_pointer);
                    buffer_pointer=0;
                }
                mps->setCharsetVariant(0);
            }

            break;

        case 0x07: // CURSOR DOWN (upper case/lower case) mode
            if (output_type == PRINTER_PNG_OUTPUT) {
                if (buffer_pointer)
                {
                    mps->Interpreter(buffer,buffer_pointer);
                    buffer_pointer=0;
                }
                mps->setCharsetVariant(1);
            }

            break;

        case 0xFF: // Received EOI (Close file)
            if (output_type != PRINTER_PNG_OUTPUT) close_file();
            break;
    }

    return IEC_OK;
}

/************************************************************************
*                           IecPrinter::flush()                 Pubic   *
*                           ~~~~~~~~~~~~~~~~~~~                         *
* Function : Force remaining bytes in printer buffer to be output to    *
*            file in RAW and ASCII output mode                          *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    none                                                               *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::flush(void)
{
    if (buffer_pointer && output_type != PRINTER_PNG_OUTPUT && !f)
        open_file();

    close_file();

    return IEC_OK;
}

/************************************************************************
*                           IecPrinter::reset()                 Pubic   *
*                           ~~~~~~~~~~~~~~~~~~~                         *
* Function : Reset printer emulation settings to defaults               *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    none                                                               *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::_reset(void)
{
    buffer_pointer = 0;
    mps->Reset();
    plotter.reset();

    return IEC_OK;
}

/* The backlog has been discarded: a RAW or ASCII file does not stay open, and what was in the buffer is lost. */
int IecPrinter::_abort(uint8_t kinds)
{
    buffer_pointer = 0;

    if (output_type != PRINTER_PNG_OUTPUT)
        close_file();

    if (kinds & PRINTER_SPOOL_ABORT_RESET)
        _reset();

    return IEC_OK;
}

/************************************************************************
*                                   task()                      Static  *
*                                   ~~~~~~                              *
* Function : Low priority iec printer task. Notice that task is loaded  *
*            even if printer is disabled. It will not run at all.       *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    (IecPrinter *) pointer to object printer that ccreated this task   *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    none                                                               *
*                                                                       *
************************************************************************/

void IecPrinter::task(IecPrinter *p)
{
    uint16_t ev;
    PrinterSpoolCtl ctl;

    p->spool.set_consumer(xTaskGetCurrentTaskHandle());

    for(;;)
    {
        switch (p->spool.next(ev, ctl))
        {
            case PRINTER_SPOOL_EVENT:
                if ((ev >> 8) == PRINTER_EVENT_DATA)
                    p->_push_data(ev & 0xFF);
                else
                    p->_push_command(ev & 0xFF);
                break;

            case PRINTER_SPOOL_CTRL:
                /* A flush that was posted before the settings changed is done with the old settings */
                if (ctl.flush_first && ctl.flushes)
                {
                    p->flush();
                    p->spool.flush_done(ctl.flush_gen);
                    ctl.flushes = 0;
                }

                /* The output type changed more than once in this marker: what a toggle does, done once */
                if (ctl.type_changed)
                    p->flush();

                if (ctl.has_settings)
                    p->apply_settings(ctl.settings);

                if (ctl.flushes)
                {
                    p->flush();
                    p->spool.flush_done(ctl.flush_gen);
                }
                break;

            case PRINTER_SPOOL_ABORT:
                /* The backlog is gone already; so is what the printer had half done */
                p->_abort(ctl.abort_kinds);
                break;

            default:
                /* Nothing to do. A drawing is made a complete file when the C64 has been quiet for a while */
                if (p->plotter.busy())
                {
                    if (!p->spool.wait(pdMS_TO_TICKS(IEC_PRINTER_PLOTTER_IDLE_MS)))
                        p->plotter.finish();
                }
                else
                    p->spool.wait();
                break;
        }
    }
}

/************************************************************************
*                     IecPrinter::set_filename(file)            Pubic   *
*                     ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                    *
* Function : Set output filename for printer                            *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    file: (char *) filename (with absolute path)                       *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_filename(const char *file)
{
    output_filename = file;
    mps->setFilename((char *)output_filename);
    plotter.set_filename(output_filename);

    return IEC_OK;
}

/************************************************************************
*                       IecPrinter::set_page_top(d)             Pubic   *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~~~~                     *
* Function : Set printer page top margin (in text lines)                *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) from 0 to 69                                              *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    Always IEC_OK                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_page_top(int d)
{
    if (output_type == PRINTER_PNG_OUTPUT && buffer_pointer)
    {
        mps->Interpreter(buffer,buffer_pointer);
        buffer_pointer=0;
    }

    mps->setTopMargin(d * IEC_PRINTER_PIXLINE);

    return IEC_OK;
}

/************************************************************************
*                      IecPrinter::set_page_height(d)           Pubic   *
*                      ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                   *
* Function : Set printable page height (in text lines)                  *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) from 1 to 70                                              *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    Always IEC_OK                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_page_height(int d)
{
    if (output_type == PRINTER_PNG_OUTPUT && buffer_pointer)
    {
        mps->Interpreter(buffer,buffer_pointer);
        buffer_pointer=0;
    }

    mps->setPrintableHeight(d * IEC_PRINTER_PIXLINE);

    return IEC_OK;
}

/************************************************************************
*                       IecPrinter::set_emulation(d)            Pubic   *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~~~~~                    *
* Function : Set printer emulation (not RAW or ASCII)                   *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) Emulated printer to enable                                *
*         0 = Commodore MPS printer                                     *
*         1 = Epson FX-80 printer                                       *
*         2 = IBM Graphics Printer                                      *
*         3 = IBM Proprinter                                            *
*         4 = Commodore 1520 plotter: no change here, see               *
*             set_output_type()                                         *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_emulation(int d)
{
    if (output_type == PRINTER_PNG_OUTPUT && buffer_pointer)
    {
        mps->Interpreter(buffer,buffer_pointer);
        buffer_pointer=0;
    }

    switch (d)
    {
        case 0: mps->setInterpreter(MPS_PRINTER_INTERPRETER_CBM); break;
        case 1: mps->setInterpreter(MPS_PRINTER_INTERPRETER_EPSONFX80); break;
        case 2: mps->setInterpreter(MPS_PRINTER_INTERPRETER_IBMGP); break;
        case 3: mps->setInterpreter(MPS_PRINTER_INTERPRETER_IBMPP); break;
    }

    return IEC_OK;
}

/************************************************************************
*                      IecPrinter::set_ink_density(d)           Pubic   *
*                      ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                   *
* Function : Set ink density for printer emulation                      *
*            flush print buffer if not empty before changing density    *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) ink density                                               *
*         0 = low                                                       *
*         1 = medium                                                    *
*         2 = high                                                      *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_ink_density(int d)
{
    if (output_type == PRINTER_PNG_OUTPUT && buffer_pointer)
    {
        mps->Interpreter(buffer,buffer_pointer);
        buffer_pointer=0;
    }

    mps->setDotSize(d);

    return IEC_OK;
}

/************************************************************************
*                      IecPrinter::set_cbm_charset(d)           Pubic   *
*                      ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                   *
* Function : Change commodore charset for MPS printer emulation         *
*            flush print buffer if not empty before changing charset    *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) charset                                                   *
*         0 = USA/UK                  4 = Spain                         *
*         1 = Denmark                 5 = Sweden                        *
*         2 = France/Italy            6 = Switzerland                   *
*         3 = Germany                                                   *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_cbm_charset(int d)
{
    if (output_type == PRINTER_PNG_OUTPUT && buffer_pointer)
    {
        mps->Interpreter(buffer,buffer_pointer);
        buffer_pointer=0;
    }

    mps->setCBMCharset(d);

    return IEC_OK;
}

/************************************************************************
*                     IecPrinter::set_epson_charset(d)          Pubic   *
*                     ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                  *
* Function : Change epson charset for FX-80 printer emulation           *
*            flush print buffer if not empty before changing charset    *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) charset                                                   *
*         0 = Basic                  6 = Sweden                         *
*         1 = USA                    7 = Italy                          *
*         2 = France                 8 = Spain                          *
*         3 = Germany                9 = Japan                          *
*         4 = UK                    10 = Norway                         *
*         5 = Denmark I             11 = Denmark II                     *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_epson_charset(int d)
{
    if (output_type == PRINTER_PNG_OUTPUT && buffer_pointer)
    {
        mps->Interpreter(buffer,buffer_pointer);
        buffer_pointer=0;
    }

    mps->setEpsonCharset(d);

    return IEC_OK;
}

/************************************************************************
*                      IecPrinter::set_ibm_charset(d)           Pubic   *
*                      ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                   *
* Function : Change ibm charset for GP and PP printer emulation         *
*            flush print buffer if not empty before changing charset    *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) charset                                                   *
*         0 = International 1           3 = Greece                      *
*         1 = International 2           4 = Portugal                    *
*         2 = Israel                    5 = Spain                       *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_ibm_charset(int d)
{
    if (output_type == PRINTER_PNG_OUTPUT && buffer_pointer)
    {
        mps->Interpreter(buffer,buffer_pointer);
        buffer_pointer=0;
    }

    mps->setIBMCharset(d);

    return IEC_OK;
}

/************************************************************************
*                      IecPrinter::set_output_type(t)           Pubic   *
*                      ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                   *
* Function : Change virtual printer output type                         *
*            flush print buffer if type is different from current one   *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    d: (int) charset                                                   *
*         0 = RAW                                                       *
*         1 = ASCII                                                     *
*         2 = PNG (greyscale printer emulation)                         *
*         3 = PNG (color printer emulation)                             *
*         4 = SVG (Commodore 1520 plotter)                              *
*         5 = SVG (the same, with the flaws of the mechanism)           *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    IEC_OK always                                                      *
*                                                                       *
************************************************************************/

int IecPrinter::set_output_type(int t)
{
    t_printer_output_type new_output_type = output_type;

    switch (t)
    {
        case 0: // RAW output format
            new_output_type = PRINTER_RAW_OUTPUT;
            break;

        case 1: // ASCII output format
            new_output_type = PRINTER_ASCII_OUTPUT;
            break;

        case 2: // PNG grey output format
            new_output_type = PRINTER_PNG_OUTPUT;
            mps->setColorMode(is_color=false);
            break;

        case 3: // PNG color output format
            new_output_type = PRINTER_PNG_OUTPUT;
            mps->setColorMode(is_color=true);
            break;

        case 4: // SVG, drawn by a plotter
        case 5: // the same, with the flaws of the mechanism
            new_output_type = PRINTER_SVG_OUTPUT;
            plotter.set_realistic(t == 5);
            break;
    }

    // Don't close file on first selection (from nvram or default)
    if ((output_type != PRINTER_UNSET_OUTPUT) && (new_output_type != output_type))
    {
        flush();                /* text that waits for a full buffer goes to its own file ... */
        buffer_pointer = 0;     /* ... and never into the next output, also when that file can't be opened */
    }

    output_type = new_output_type;

    return IEC_OK;
}

/************************************************************************
*                           IecPrinter::open_file()           Private   *
*                           ~~~~~~~~~~~~~~~~~~~~~~~                     *
* Function : Open file to write output data                             *
*            append to existing file or create file if not existing     *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    none                                                               *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (int) 0 on success, other value on failure                         *
*                                                                       *
************************************************************************/

int IecPrinter::open_file(void)
{
    char filename[40];

    /* Add .txt extension if ASCII output type */
    sprintf(filename,(output_type == PRINTER_ASCII_OUTPUT) ? "%s.txt" : "%s", output_filename);

    FRESULT fres = fm->fopen((const char *) NULL, filename, FA_WRITE|FA_OPEN_ALWAYS, &f);

    if(f)
    {
        printf("Successfully opened printer file %s\n", filename);
        f->seek(f->get_size());
    }
    else
    {
        FRESULT fres = fm->fopen((const char *) filename, FA_WRITE|FA_CREATE_NEW, &f);

        if(f)
        {
            printf("Successfully created printer file %s\n", filename);
        }
        else
        {
            printf("Can't open printer file %s: %s\n", filename, FileSystem :: get_error_string(fres));
            return 1;
        }
    }

    return 0;
}

/************************************************************************
*                           IecPrinter::close_file()          Private   *
*                           ~~~~~~~~~~~~~~~~~~~~~~~~                    *
* Function : Close output file (and flush data in printer buffer before *
*            closing file)                                              *
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    none                                                               *
*                                                                       *
*-----------------------------------------------------------------------*
* Outputs:                                                              *
*                                                                       *
*    (int) 0 always                                                     *
*                                                                       *
************************************************************************/

int IecPrinter::close_file(void) // file should be open
{
    switch (output_type)
    {
        case PRINTER_SVG_OUTPUT:
            plotter.eject();
            break;

        case PRINTER_PNG_OUTPUT:
            if (buffer_pointer > 0)
            {
                mps->Interpreter(buffer, buffer_pointer);
                buffer_pointer=0;
            }

            mps->FormFeed();

            break;

        case PRINTER_RAW_OUTPUT:
        case PRINTER_ASCII_OUTPUT:
            if(f)
            {
                if (buffer_pointer > 0)
                {
                    uint32_t bytes;

                    f->write(buffer, buffer_pointer, &bytes);
                    buffer_pointer = 0;
                }

                fm->fclose(f);
                f = NULL;
            }

            break;
    }

    return 0;
}

/************************************************************************
*                       IecPrinter::info(JSON_Object *)        Public   *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                 *
* Function: Provide information about the printer in JSON format        * 
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    j : JSON Object. This is the entry that belongs to the device on   *
*        the bus. We can add custom properties here.                    *
*                                                                       *
************************************************************************/
void IecPrinter :: info(JSON_Object *_j)
{
    // Add JSON entries to the object
    // j->add("test", false);
}

/************************************************************************
*                       IecPrinter::info(StreamTextLog&)       Public   *
*                       ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~                *
* Function: Provide information about the printer for SystemInfo screen * 
*-----------------------------------------------------------------------*
* Inputs:                                                               *
*                                                                       *
*    log : Log Object to which we can add text in ASCII format          *
*          Indent should be 4.                                          *
*                                                                       *
************************************************************************/
void IecPrinter :: info(StreamTextLog& _log)
{
    // BusID and Enable have already been printed, so we can simply print more info about charset etc.
    // log.format("    TestInfo from Printer.\n");
}

/****************************  END OF FILE  ****************************/
