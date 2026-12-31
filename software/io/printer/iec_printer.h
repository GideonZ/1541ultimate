/*
##########################################################################
##                                                                      ##
##   RENE GARCIA                        GNU General Public Licence V3   ##
##                                                                      ##
##########################################################################
##                                                                      ##
##      Project : MPS Emulator                                          ##
##      Class   : IecPrinter                                            ##
##      Piece   : iec_printer.h                                         ##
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

/******************************  Includes  ****************************/

#ifndef IEC_PRINTER_H
#define IEC_PRINTER_H

#include <stdint.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "menu.h"
#include "config.h"
#include "userinterface.h"
#include "iec_interface.h"
#include "subsys.h"
#include "dump_hex.h"
#include "filemanager.h"
#include "mystring.h"
#include "mps_printer.h"
#include "page_number.h"
#include "printer_spool.h"
#include "plotter_1520.h"

/*******************************  Constants  ****************************/

#define IEC_PRINTER_BUFFERSIZE  256
#define IEC_PRINTER_EVENT_CMD   0

/* How long the Flush/Eject menu item waits for the printer task */
#ifndef IEC_PRINTER_FLUSH_WAIT_MS
#define IEC_PRINTER_FLUSH_WAIT_MS 20000
#endif

/* The plotter's file is made complete when nothing has come for this long */
#define IEC_PRINTER_PLOTTER_IDLE_MS 1000

/* Added to the channel of a bus command that is not one for data to a channel from 0 to 7 */
#define IEC_PRINTER_OTHER_CMD 0x10

/* Max text lines in a page */
#define IEC_PRINTER_PAGE_LINES	70

/* Height of a line of text in pixels */
#define IEC_PRINTER_PIXLINE     36

/*********************************  Types  ******************************/

enum t_printer_output_type {
    PRINTER_UNSET_OUTPUT=0,
    PRINTER_PNG_OUTPUT,
    PRINTER_RAW_OUTPUT,
    PRINTER_ASCII_OUTPUT,
    PRINTER_SVG_OUTPUT          /* a Commodore 1520 plotter instead of a printer */
};

/* Type of an event in the spool (bits 8-9; the value is in bits 0-7) */
enum t_printer_event_type {
    PRINTER_EVENT_CMD=0,
    PRINTER_EVENT_DATA
};


/*======================================================================*/
/* The files of the plotter: <output file>-001.svg and so on            */
/*======================================================================*/

class PlotterFile : public Plotter1520
{
        FileManager *fm;
        File *f;
        char basename[64];          /* its own copy: the caller changes the string before it says so */
        Path *path;                 /* to look for the numbers that are in use */
        char filename[80];

    protected:
        bool file_do_open(bool new_page);
        bool file_do_write(uint32_t pos, const char *data, int length);
        void file_do_close(void);

    public:
        PlotterFile();
        void set_filename(const char *name);
};

/*======================================================================*/
/* Class IecPrinter                                                     */
/*======================================================================*/

class IecPrinter : public IecSlave, SubSystem, ObjectWithMenu, ConfigurableObject
{
    private:
        /* Slot ID at registration with the interface */
        int slot_id;

        /* PETASCII to ASCII lookup table */
        static uint8_t ascii_lut[256];

        /* Ultimate IEC interface */
        IecInterface *interface;

        /* Ultimate filesystem interface */
        FileManager *fm;

        /* Output base filename (the printer task's own copy) */
        char output_filename_buf[64];
        const char *output_filename;

        /* Printer IEC address */
        int printer_iec_addr;

        /* Printer enabled or not */
        uint8_t printer_enable;

        /* Printer emulation interface */
        MpsPrinter *mps;

        /* Plotter emulation, for the SVG output */
        PlotterFile plotter;

        /* Printer buffer and its pointer */
        uint8_t buffer[IEC_PRINTER_BUFFERSIZE];
        int  buffer_pointer;

        /* Output file descriptor */
        File *f;

        /* Selected output type (RAW, PNG, ASCII) */
        t_printer_output_type output_type;

        /* Printer is color (only used for progress bar) */
        bool is_color;

        /* Deflate blocks done by the printer task; the GUI task turns them into progress bar steps */
        volatile uint32_t flush_blocks;

        /* The printer task itself */
        TaskHandle_t taskHandle;

        /* Spool that carries the IEC data, and the menu and settings markers, to the printer task */
        PrinterSpool spool;

        /*==============================================*/
        /*                 M E T H O D S                */
        /*==============================================*/

        /* =======  Printter task related methods */
        static void task(IecPrinter *iecPrinter);
        t_channel_retval _push_data(uint8_t b);
        t_channel_retval _push_command(uint8_t b);
        int _reset(void);
        int _abort(uint8_t kinds);
        void apply_settings(const PrinterSettings &s);

        /* -------  User action menu */
        struct {
            Action *turn_on;
            Action *turn_off;
            Action *eject;
            Action *reset;
        } myActions;

    public:
        IecPrinter(void);
        ~IecPrinter(void);

        /* ====== IecSlave functions */
        // void reset(void); // FIXME
        t_channel_retval push_data(uint8_t b);
        t_channel_retval push_ctrl(uint16_t b);
        bool is_enabled(void) { return printer_enable; }
        uint8_t get_address(void) { return (uint8_t) printer_iec_addr; }
        uint8_t get_type(void) { return 0x50; }
        const char *iec_identify(void) { return "Printer Emulation"; }
        void info(JSON_Object *);
        void info(StreamTextLog&);

        int flush(void);
        /* =======  Interface menu */
        void create_task_items();
        void update_task_items(bool writablePath);
        void effectuate_settings(void); // from ConfigurableObject
        SubsysResultCode_e executeCommand(SubsysCommand *cmd); // from SubSystem
        const char *identify(void) { return "Virtual Printer"; }
        void updateFlushProgressBar(void);

        /* =======  Setters */
        int set_filename(const char *file);
        int set_emulation(int d);
        int set_ink_density(int d);
        int set_cbm_charset(int d);
        int set_epson_charset(int d);
        int set_ibm_charset(int d);
        int set_output_type(int t);
        int set_page_top(int d);
        int set_page_height(int d);

    private:
        /* =======  Output file management */
        int open_file(void);
        int close_file(void);
};

extern IecPrinter *iec_printer;

#endif /* IEC_PRINTER_H */

/****************************  END OF FILE  ****************************/
