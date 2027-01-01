/*
 * Host test of the printer's own command paths (iec_printer.cc itself, against the stand-ins in
 * host_printer/): the Flush/Eject menu item posts a flush and comes back within the bound,
 * Turn Off and Reset discard the backlog and reset the page emulation, and a RAW file does not
 * stay open.
 */
#include "host_printer/stubs.h"
#include <sstream>
#include <pthread.h>
#include <unistd.h>
#include <atomic>
#define private public
#include "iec_printer.h"
#undef private

Record rec;
pthread_t gui_thread;
void (*ui_popup_hook)(void);
void (*render_hook)(void);
ConfigStore *host_cfg;
std::atomic<int> host_ring_live(0);
IecInterface *iec_if;
bool host_start_tasks = true;
TaskHandle_t host_dummy_handle = (TaskHandle_t) &host_dummy_handle;
struct PrinterTaskArgs { TaskFunction_t fn; void *arg; };
static void *task_thread(void *a)
{
    PrinterTaskArgs *t = (PrinterTaskArgs *) a;
    t->fn(t->arg);
    return NULL;
}
static PrinterTaskArgs *held_task;
static void start_task(PrinterTaskArgs *t)
{
    pthread_t th;
    pthread_create(&th, NULL, task_thread, t);
    pthread_detach(th);
}
BaseType_t xTaskCreate(TaskFunction_t fn, const char *, int, void *arg, int, TaskHandle_t *h)
{
    *h = host_dummy_handle;
    PrinterTaskArgs *t = new PrinterTaskArgs;
    t->fn = fn; t->arg = arg;
    if (held_task) delete held_task;    /* one that nobody started */
    held_task = NULL;
    if (host_start_tasks)
        start_task(t);
    else
        held_task = t;                  /* the test starts it when it wants */
    return pdPASS;
}

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static bool wait_until(bool (*f)(void), int ms)
{
    for (int i = 0; i < ms; i++) {
        if (f()) return true;
        usleep(1000);
    }
    return f();
}

#define MENU_ON 0x1230
#define MENU_OFF 0x1231
#define MENU_FLUSH 0x1232
#define MENU_RESET 0x1233

static void configure_printer(int type)
{
    host_cfg->values[0x38] = 1;        /* enabled */
    host_cfg->values[0x30] = 4;
    host_cfg->values[0x32] = type;     /* 0 RAW, 2 PNG */
    host_cfg->values[0x39] = 5;
    host_cfg->values[0x3A] = 60;
    host_cfg->strings[0x31] = "/printer";
}

static void menu(IecPrinter *p, UserInterface *ui, int id)
{
    SubsysCommand c;
    gui_thread = pthread_self();
    c.user_interface = ui;
    c.functionID = id;
    p->executeCommand(&c);
}

static bool form_feed_done(void) { return rec.form_feed >= 1; }
static bool mps_reset_done(void) { return rec.mps_reset >= 1; }
static bool file_closed(void) { return rec.file_is_open == 0 && rec.file_closes >= 1; }

/* Flush/Eject: the flush reaches the printer task, in stream order, and the menu comes back. */
static void test_flush_served(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    iec_if = IecInterface::get_iec_interface();
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    for (int i = 0; i < 100; i++) p->push_data('A');
    TickType_t t0 = xTaskGetTickCount();
    menu(p, &ui, MENU_FLUSH);
    TickType_t used = xTaskGetTickCount() - t0;
    CHECK(rec.form_feed == 1);                  /* the page was ejected, by the printer task, before the menu came back */
    CHECK(rec.interpreted_bytes == 100);        /* with the bytes accepted before it */
    CHECK(used < IEC_PRINTER_FLUSH_WAIT_MS);
    CHECK(rec.progress_shown == 1 && rec.progress_hidden == 1);
    CHECK(rec.popups == 0);                     /* the page was done in time: nothing to explain */
}

/* The printer task counts a deflate block while the popup of a Flush/Eject is open: the screen is not
 * touched (the progress box is gone; before, this wrote through the freed box and froze the device). */
static IecPrinter *hook_printer;
static void block_during_popup(void) { hook_printer->updateFlushProgressBar(); }

static void test_flush_block_during_popup(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    host_start_tasks = false;           /* nobody serves the flush: the wait times out and the popup opens */
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    hook_printer = p;
    ui_popup_hook = block_during_popup;
    menu(p, &ui, MENU_FLUSH);
    ui_popup_hook = NULL;
    CHECK(rec.popups == 1);
    CHECK(rec.ui_violations == 0);
}

/* A block counted after the command has returned: no screen work either. */
static void test_block_after_command(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    host_start_tasks = false;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    menu(p, &ui, MENU_FLUSH);
    p->updateFlushProgressBar();
    CHECK(rec.ui_violations == 0);
    CHECK(rec.progress_steps == 0);
}

/* Blocks counted by another task during the wait show up on the progress bar, drawn by the GUI task. */
static void *block_thread(void *a)
{
    IecPrinter *p = (IecPrinter *) a;
    for (int i = 0; i < 3; i++) {
        usleep(20000);
        p->updateFlushProgressBar();
    }
    return NULL;
}

static void test_flush_progress_from_gui_task(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    host_start_tasks = false;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    pthread_t th;
    pthread_create(&th, NULL, block_thread, p);
    menu(p, &ui, MENU_FLUSH);
    pthread_join(th, NULL);
    CHECK(rec.progress_steps == 3);     /* every block, none twice */
    CHECK(rec.ui_violations == 0);      /* drawn in the task of the menu, while the box was shown */
}

/* The report of 11-17 (OPEN 1,4 / PRINT#1,"test page no. 1";CHR$(12); / PRINT#1,"test page no. 2";CHR$(12); / CLOSE 1), with
 * Flush/Eject chosen while page 1 is being rendered and page 2 is already spooled: every deflate block of both pages is
 * counted by the printer task, from the menu's first moment (before the box is drawn) to the end; the screen is the GUI's. */
static IecPrinter *render_printer;
static void render_blocks(void)
{
    for (int i = 0; i < 8; i++) {
        usleep(4000);
        render_printer->updateFlushProgressBar();
    }
}

static void *two_pages_thread(void *a)
{
    IecPrinter *p = (IecPrinter *) a;
    const char *l1 = "test page no. 1", *l2 = "test page no. 2";
    for (const char *c = l1; *c; c++) p->push_data(*c);
    p->push_data(12);
    for (const char *c = l2; *c; c++) p->push_data(*c);
    p->push_data(12);
    return NULL;
}

static void test_flush_during_page_render(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    render_printer = p;
    render_hook = render_blocks;
    two_pages_thread(p);                        /* both pages are spooled; the printer task starts on page 1 */
    usleep(15000);                              /* page 1 is being rendered */
    menu(p, &ui, MENU_FLUSH);
    render_hook = NULL;
    CHECK(rec.ui_violations == 0);              /* no screen work from the printer task, before, during or after the box */
    CHECK(rec.form_feed == 3);                  /* page 1, page 2 and the ejection of the flush, in stream order */
    CHECK(rec.progress_shown == 1 && rec.progress_hidden == 1);
    CHECK(rec.popups == 0);
}

/* Nobody serves it: the menu comes back after the bound, and the flush is still there for later. */
static void test_flush_bounded(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    host_start_tasks = false;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    TickType_t t0 = xTaskGetTickCount();
    menu(p, &ui, MENU_FLUSH);
    TickType_t used = xTaskGetTickCount() - t0;
    CHECK(used >= IEC_PRINTER_FLUSH_WAIT_MS - 20 && used < IEC_PRINTER_FLUSH_WAIT_MS + 1500);
    CHECK(rec.progress_hidden == 1);            /* the dialog went away */
    CHECK(rec.popups == 1);                     /* and said why: the page is not lost, it is still being printed */
    CHECK(strstr(rec.popup_text, "still printing") != NULL);
    CHECK(rec.form_feed == 0);
    delete p;                                   /* nothing runs it: the object, its ring and its settings go with it */
    delete host_cfg; host_cfg = NULL;
    delete held_task; held_task = NULL;
}

/* Enable/disable and destroy, over and over, with nothing consuming: every ring comes back, no file stays open. */
static void test_teardown_cycles(void)
{
    host_start_tasks = false;
    const int base = host_ring_live;            /* rings of the printers the other tests keep running */
    for (int i = 0; i < 20; i++) {
        rec.reset();
        host_cfg = new ConfigStore;
        configure_printer(i % 2 ? 0 : 2);
        IecPrinter *p = new IecPrinter;
        UserInterface ui;
        CHECK(p->spool.allocated());            /* the ring exists while the printer is on */
        CHECK(host_ring_live == base + 1);
        for (int k = 0; k < 3000; k++) p->push_data('A');   /* more than the small ring holds: the backlog stays queued */
        menu(p, &ui, MENU_OFF);
        uint16_t ev; PrinterSpoolCtl ctl;           /* the printer task's part, done here: it takes the abort, which gives the ring back */
        while (p->spool.next(ev, ctl) != PRINTER_SPOOL_NONE) { }
        CHECK(host_ring_live == base);             /* Turn Off gives it back, backlog or not */
        CHECK(!p->spool.allocated());
        menu(p, &ui, MENU_ON);
        CHECK(host_ring_live == base + 1);
        for (int k = 0; k < 3000; k++) p->push_data('B');
        delete p;                               /* destroyed while on with a backlog: the ring is freed */
        CHECK(host_ring_live == base);
        CHECK(rec.file_is_open == 0);
        delete host_cfg; host_cfg = NULL;
        delete held_task; held_task = NULL;
    }
}

/* Turn Off: the backlog is gone, the emulation is reset, the RAW file is closed, the ring is given back. */
static void test_turn_off(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(0);                       /* RAW */
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    for (int i = 0; i < 300; i++) p->push_data('B');    /* more than one buffer: the file is open */
    CHECK(wait_until([] { return rec.file_is_open == 1; }, 2000));
    for (int i = 0; i < 100; i++) p->push_data('C');
    CHECK(p->spool.allocated());
    int configures = rec.configure;
    menu(p, &ui, MENU_OFF);
    CHECK(!p->is_enabled());
    CHECK(rec.configure == configures + 1);
    CHECK(wait_until(file_closed, 2000));       /* no RAW file stays open */
    CHECK(wait_until(mps_reset_done, 2000));    /* the emulation is reset */
    for (int i = 0; i < 2000 && p->spool.allocated(); i++) usleep(1000);
    CHECK(!p->spool.allocated());               /* and the ring is given back */
    CHECK(p->spool.pending() == 0);
}

static void test_reset(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    for (int i = 0; i < 100; i++) p->push_data('A');
    int configures = rec.configure;
    menu(p, &ui, MENU_RESET);
    CHECK(wait_until(mps_reset_done, 2000));
    CHECK(rec.form_feed == 0);                  /* reset is not an eject */
    CHECK(rec.configure == configures);         /* and does not touch the bus */
}

/* A settings write in the middle of a job must not reset the IEC processor (configure() does, and the C64 then sees
 * 'device not present'): the bus is configured only when the enable value changes, #1083's ordering kept. */
static void test_settings_configure_bus(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(2);
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    int configures = rec.configure;
    p->effectuate_settings();                   /* nothing changed */
    CHECK(rec.configure == configures);
    host_cfg->values[0x32] = 0;                 /* another output type, mid-job */
    p->effectuate_settings();
    CHECK(rec.configure == configures);
    host_cfg->values[0x30] = 5;                 /* another device number: written, no reset */
    p->effectuate_settings();
    CHECK(rec.configure == configures);
    CHECK(rec.readdress == 1);
    host_cfg->values[0x38] = 0;                 /* switched off by the settings */
    p->effectuate_settings();
    CHECK(rec.configure == configures + 1);
    CHECK(!p->is_enabled());
    host_cfg->values[0x38] = 1;                 /* and on again: enable stored before configure() (#1083) */
    p->effectuate_settings();
    CHECK(rec.configure == configures + 2);
    CHECK(p->is_enabled());
}

/* RAW -> PNG -> RAW with no byte between (settings changed through the configuration): each change is carried out,
 * so the file is closed by the first and the page ejected by the second, as the old firmware did at once. */
static void test_toggle_burst(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(0);                       /* RAW */
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    for (int i = 0; i < 300; i++) p->push_data('B');
    CHECK(wait_until([] { return rec.file_is_open == 1; }, 2000));
    host_cfg->values[0x32] = 2; p->effectuate_settings();     /* PNG */
    host_cfg->values[0x32] = 0; p->effectuate_settings();     /* RAW */
    CHECK(wait_until([] { return rec.file_closes >= 1; }, 2000));   /* RAW -> PNG closed the file */
    CHECK(wait_until([] { return rec.form_feed >= 1; }, 2000));     /* PNG -> RAW ejected the page */
    CHECK(rec.form_feed == 1 && rec.file_closes == 1);
}

/* Less than a buffer of RAW text is still waiting when the output type changes: it goes to its own file, not to the
 * next page. */
static void test_waiting_text_type_change(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(0);                       /* RAW */
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    for (int i = 0; i < 100; i++) p->push_data('B');
    host_cfg->values[0x32] = 2; p->effectuate_settings();     /* PNG */
    for (int i = 0; i < 30; i++) p->push_data('C');
    host_cfg->values[0x32] = 0; p->effectuate_settings();     /* RAW: the page is ejected */
    CHECK(wait_until(form_feed_done, 2000));
    CHECK(rec.written_bytes == 100);
    CHECK(rec.file_closes == 1);
    CHECK(rec.interpreted_bytes == 30);         /* only what was printed for the page */
}

/* The same for a new file name: the waiting text belongs to the old one. Other settings leave it alone. */
static void test_waiting_text_new_name(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(0);                       /* RAW */
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;
    for (int i = 0; i < 100; i++) p->push_data('B');
    host_cfg->values[0x33] = 2; p->effectuate_settings();     /* ink density */
    usleep(100000);
    CHECK(rec.file_opens == 0);
    host_cfg->strings[0x31] = "/other"; p->effectuate_settings();
    CHECK(wait_until(file_closed, 2000));
    CHECK(rec.written_bytes == 100 && !strcmp(rec.last_name, "/printer"));
    for (int i = 0; i < 20; i++) p->push_data('C');
    menu(p, &ui, MENU_FLUSH);
    CHECK(rec.written_bytes == 120 && !strcmp(rec.last_name, "/other"));
}

/* The marker list is full while the printer task has not run: the toggles beyond it are merged, and the
 * output type that is swallowed is still passed on, so the page is ejected once more than without it. */
static void test_toggle_burst_full_list(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(0);                       /* RAW */
    host_start_tasks = false;
    IecPrinter *p = new IecPrinter;
    for (int i = 0; i < 300; i++) p->push_data('B');
    for (int i = 0; i < PRINTER_SPOOL_CTRL_DEPTH; i++) {
        host_cfg->values[0x32] = (i % 2 == 0) ? 2 : 0;
        p->effectuate_settings();               /* PNG, RAW, PNG, ... : the list is full, the last one is RAW */
    }
    host_cfg->values[0x32] = 2; p->effectuate_settings();     /* merged into the last: PNG ... */
    host_cfg->values[0x32] = 0; p->effectuate_settings();     /* ... and RAW again */
    start_task(held_task);
    CHECK(wait_until([] { return rec.form_feed >= 5; }, 3000));
    usleep(200000);
    CHECK(rec.form_feed == 5);                  /* 3 for the PNG -> RAW changes, 2 for the last marker (the passed-on toggle and the change); the stub counts every FormFeed call, the real MpsPrinter::FormFeed prints nothing on a clean page, so this is not a device page count */
    CHECK(rec.file_closes == 1);
}

/* One transmission to the plotter. ctrl: the byte after LISTEN, or -1 when the program gave no secondary address */
static void send(IecPrinter *p, int ctrl, const char *s)
{
    p->push_ctrl(SLAVE_CMD_ATN);
    if (ctrl >= 0) p->push_ctrl(ctrl);
    for (; *s; s++) p->push_data((uint8_t) *s);
    p->push_ctrl(SLAVE_CMD_EOI);
}

static int greyed_out(void)
{
    int n = 0;
    for (int id = 0x30; id <= 0x3B; id++) n += host_cfg->disabled[id];
    return n;
}

/* The settings that the chosen device doesn't use are greyed out, at once in the menu, and keep their values:
 * seven for the plotter, and the plotter's own one (0x3B) for the matrix printers */
static void test_plotter_settings(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(3);
    host_cfg->values[0x34] = 4;                 /* the plotter */
    host_cfg->values[0x3B] = 1;
    iec_if = IecInterface::get_iec_interface();
    IecPrinter *p = new IecPrinter;
    ConfigItem emulation = { host_cfg };
    p->effectuate_settings();                   /* the emulation as it was loaded */
    CHECK(greyed_out() == 7);
    CHECK(!host_cfg->disabled[0x30] && !host_cfg->disabled[0x31] && !host_cfg->disabled[0x34] && !host_cfg->disabled[0x38]);
    CHECK(!host_cfg->disabled[0x3B]);
    for (int e = 0; e < 5; e++) {               /* chosen in the menu */
        int before = host_cfg->need_effectuate;
        host_cfg->values[0x34] = e;
        CHECK(host_cfg->hook && host_cfg->hook(&emulation) == 1);
        CHECK(greyed_out() == ((e < 4) ? 1 : 7));
        CHECK(host_cfg->disabled[0x3B] == (e < 4));
        CHECK(host_cfg->need_effectuate == before + 1);
    }
    CHECK(host_cfg->values[0x32] == 3 && host_cfg->values[0x3B] == 1);
}

/* The plotter: which transmissions draw, and what starts a new file */
static void test_plotter(void)
{
    rec.reset();
    host_cfg = new ConfigStore;
    configure_printer(0);                       /* RAW, which is for the printers only */
    host_cfg->values[0x34] = 4;
    host_cfg->values[0x30] = 6;
    iec_if = IecInterface::get_iec_interface();
    host_start_tasks = true;
    IecPrinter *p = new IecPrinter;
    UserInterface ui;

    /* neither an OPEN with a name nor a CLOSE is text, and the channels above 7 don't exist */
    send(p, 0xF0, "HELLO");
    send(p, 0xE0, "HELLO");
    send(p, 0x68, "HELLO");
    /* a channel after LISTEN is that channel, not text: this only moves the pen */
    send(p, 0x61, "M,100,0\r");
    usleep(100000);
    CHECK(rec.files_created == 0);

    /* OPEN 4,6: the KERNAL sends no secondary address, and that is text */
    send(p, -1, "HELLO\r");
    CHECK(wait_until([] { return rec.files_created == 1; }, 2000));

    /* other settings leave the drawing alone, before and after its file was completed */
    host_cfg->values[0x30] = 7; p->effectuate_settings();
    host_cfg->values[0x33] = 2; p->effectuate_settings();
    host_cfg->values[0x32] = 2; p->effectuate_settings();     /* the output type of the printers */
    send(p, 0x61, "D,200,0\r");
    CHECK(wait_until(file_closed, 3000));
    host_cfg->values[0x30] = 6; p->effectuate_settings();
    send(p, 0x61, "D,300,0\r");
    usleep(100000);
    CHECK(rec.files_created == 1);

    /* a new name, the other mode and Flush/Eject start a new file */
    host_cfg->strings[0x31] = "/other"; p->effectuate_settings();
    send(p, 0x61, "D,200,0\r");
    CHECK(wait_until([] { return rec.files_created == 2; }, 2000));
    host_cfg->values[0x3B] = 1; p->effectuate_settings();
    send(p, 0x61, "D,300,0\r");
    CHECK(wait_until([] { return rec.files_created == 3; }, 2000));
    menu(p, &ui, MENU_FLUSH);
    send(p, 0x61, "D,200,0\r");
    CHECK(wait_until([] { return rec.files_created == 4; }, 2000));

    /* the numbers go on, a file that is there is skipped, and they start at 001 again when all files are gone */
    std::set<std::string> &files = FileManager::getFileManager()->host_files;
    CHECK(!strcmp(rec.last_name, "/other-003.svg"));
    files.insert("/other-004.svg");
    menu(p, &ui, MENU_FLUSH);
    send(p, 0x61, "D,100,0\r");
    CHECK(wait_until([] { return rec.files_created == 5; }, 2000));
    CHECK(!strcmp(rec.last_name, "/other-005.svg"));
    menu(p, &ui, MENU_FLUSH);
    files.clear();
    send(p, 0x61, "D,200,0\r");
    CHECK(wait_until([] { return rec.files_created == 6; }, 2000));
    CHECK(!strcmp(rec.last_name, "/other-001.svg"));
    menu(p, &ui, MENU_FLUSH);
    send(p, 0x61, "D,100,0\r");
    CHECK(wait_until([] { return rec.files_created == 7; }, 2000));
    CHECK(!strcmp(rec.last_name, "/other-002.svg"));

    /* always one more than the highest number in use, as calcPageNum does for the PNG files: gaps stay */
    static const struct { const char *files; const char *next; } numbers[] = {
        { "",                                                        "/usb/other-001.svg" },
        { "/usb/other-001.svg /usb/other-002.svg /usb/other-003.svg", "/usb/other-004.svg" },
        { "/usb/other-002.svg /usb/other-003.svg",                   "/usb/other-004.svg" },
        { "/usb/other-005.svg /usb/other-006.svg",                   "/usb/other-007.svg" },
        { "/usb/other-001.svg /usb/other-003.svg",                   "/usb/other-004.svg" },
        /* what does not count: other names, types and folders */
        { "/usb/other-007.png /usb/othe-008.svg /usb/another-009.svg /usb/other-1234.svg /usb/other-01.svg "
          "/usb/other-0a1.svg /usb/other-010.svgx /usb/other010.svg /other-011.svg /usb/sub/other-012.svg", "/usb/other-001.svg" },
        /* after 999, what is still free */
        { "/usb/other-001.svg /usb/other-003.svg /usb/other-999.svg", "/usb/other-002.svg" },
    };
    host_cfg->strings[0x31] = "/usb/other"; p->effectuate_settings();
    for (unsigned i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++) {
        menu(p, &ui, MENU_FLUSH);
        files.clear();
        std::istringstream names(numbers[i].files);
        for (std::string n; names >> n; )
            files.insert(n);
        FileManager::getFileManager()->host_dirs.insert("/usb/other-500.svg");
        static int before;
        before = rec.files_created;
        send(p, 0x61, "D,200,0\r"); send(p, 0x61, "D,100,0\r");
        CHECK(wait_until([] { return rec.files_created == before + 1; }, 2000));
        CHECK(!strcmp(rec.last_name, numbers[i].next));
    }
}

/* One test in a thread with a bounded time: a test that blocks fails a check, it does not hang. */
struct Bounded {
    void (*fn)(void);
    std::atomic<bool> done;
};
static void *bounded_main(void *arg)
{
    Bounded *b = (Bounded *) arg;
    b->fn();
    b->done = true;
    return NULL;
}
static void run_bounded(const char *name, void (*fn)(void), int seconds)
{
    Bounded *b = new Bounded;
    b->fn = fn;
    b->done = false;
    pthread_t t;
    pthread_create(&t, NULL, bounded_main, b);
    for (int i = 0; i < seconds * 100 && !b->done; i++)
        usleep(10000);
    checks++;
    if (b->done) {
        pthread_join(t, NULL);
        delete b;
    } else {
        failures++;
        printf("FAIL %s: did not finish in %d s (blocked)\n", name, seconds);
        pthread_cancel(t);
        pthread_join(t, NULL);
    }
}
#define RUN(t) run_bounded(#t, t, 15)

int main(void)
{
    RUN(test_flush_served);
    RUN(test_flush_bounded);
    RUN(test_flush_block_during_popup);
    RUN(test_block_after_command);
    RUN(test_flush_progress_from_gui_task);
    RUN(test_flush_during_page_render);
    RUN(test_teardown_cycles);
    RUN(test_turn_off);
    RUN(test_reset);
    RUN(test_settings_configure_bus);
    RUN(test_toggle_burst);
    RUN(test_toggle_burst_full_list);
    RUN(test_waiting_text_type_change);
    RUN(test_waiting_text_new_name);
    RUN(test_plotter);
    RUN(test_plotter_settings);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
