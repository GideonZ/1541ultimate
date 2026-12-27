/*
 * Runs the modem's real command mode (Modem::ModemTask in modem.cc) and feeds it what the
 * C64 writes to the ACIA, as the ACIA interrupt does on the device. Each step checks whether
 * the AT command it ends with is answered with OK.
 */
#include "FreeRTOS.h"
#include "modem.cc"

#include <pthread.h>
#include <unistd.h>

// ---- the network, not used here --------------------------------------------------------
extern "C" {
int host_modem_socket(int, int, int) { return -1; }
int host_modem_connect(int, const struct sockaddr *, socklen_t) { return -1; }
int host_modem_closesocket(int) { return 0; }
ssize_t host_modem_recv(int, void *, size_t, int) { return 0; }
ssize_t host_modem_send(int, const void *, size_t n, int) { return (ssize_t)n; }
int host_modem_setsockopt(int, int, int, const void *, socklen_t) { return 0; }
int host_modem_gethostbyname_r(const char *, struct hostent *, char *, size_t, struct hostent **out, int *)
{
    *out = NULL;
    return 1;
}
}

// ---- the hardware and RTOS around it -------------------------------------------------
static pthread_mutex_t rx_lock = PTHREAD_MUTEX_INITIALIZER;
static char rx[1024];             // what the modem sent to the C64 since the last check
static int rx_len = 0;
static volatile int fences = 0;

// SETHS with this value is never sent by the modem; the test uses it to see that the modem
// task has handled every message posted before it.
static const uint8_t kFence = 0xEE;

Acia acia(0);
Acia::Acia(uint32_t) {}
int Acia::SendToRx(uint8_t *data, int len)
{
    pthread_mutex_lock(&rx_lock);
    for (int i = 0; i < len && rx_len < (int)sizeof(rx) - 1; i++) {
        rx[rx_len++] = (char)data[i];
    }
    rx[rx_len] = 0;
    pthread_mutex_unlock(&rx_lock);
    return len;
}
int Acia::init(uint16_t, bool, QueueHandle_t, QueueHandle_t, DataBuffer *) { return 0; }
void Acia::deinit(void) {}
void Acia::SetHS(uint8_t value) { if (value == kFence) fences = fences + 1; }
void Acia::SetDCD(uint8_t) {}
void Acia::SetDSR(uint8_t) {}
void Acia::SetCTS(uint8_t) {}
void Acia::EnableRTSInRx(uint8_t) {}
void Acia::SetRxPushback(uint8_t) {}
int Acia::GetRxSpace(void) { return 0; }
volatile uint8_t *Acia::GetRxPointer(void) { static uint8_t buffer[512]; return buffer; }
void Acia::AdvanceRx(int) {}
InitFunction::InitFunction(const char *, initFunction_t, void *, void *, int) {}
InitFunction::~InitFunction() {}
uint32_t getFpgaCapabilities(void) { return 0; }
ListenerSocket::ListenerSocket(const char *, SpawnFunction_t, const char *) {}
ListenerSocket::~ListenerSocket() {}
int ListenerSocket::Start(int) { return 0; }

static Modem *m;
static void *modem_thread(void *) { m->ModemTask(); return NULL; }

static void post(uint8_t type, uint8_t value, uint16_t length)
{
    AciaMessage_t msg;
    msg.messageType = type;
    msg.smallValue = value;
    msg.dataLength = length;
    xQueueSend(m->aciaQueue, &msg, portMAX_DELAY);
}

// What the ACIA interrupt does when the C64 has written bytes.
static void c64_writes(const char *text)
{
    int len = (int)strlen(text);
    m->aciaTxBuffer->Put((uint8_t *)text, len);
    post(ACIA_MSG_TXDATA, 0, (uint16_t)len);
}

// What the ACIA interrupt does when the C64 changes DTR (command register bit 0; a C64 reset clears it).
static void c64_sets_dtr(bool on)
{
    post(ACIA_MSG_HANDSH, on ? ACIA_HANDSH_DTR : 0, 0);
}

// Waits until the modem task has handled every message posted so far.
static void settle(void)
{
    int target = fences + 1;
    post(ACIA_MSG_SETHS, kFence, 0);
    for (int spins = 0; fences < target && spins < 5000; spins++) {
        usleep(1000);
    }
}

// Copies what the modem sent since the last call into `out`, with CR shown as '|'.
static void take_rx(char *out, int size)
{
    pthread_mutex_lock(&rx_lock);
    snprintf(out, size, "%s", rx);
    rx_len = 0;
    rx[0] = 0;
    pthread_mutex_unlock(&rx_lock);
    for (char *p = out; *p; p++) if (*p == '\r') *p = '|';
}

static int failures = 0;
static void expect_ok(const char *what)
{
    settle();
    char r[1024];
    take_rx(r, sizeof(r));
    bool ok = strstr(r, "OK") != NULL;
    printf("%-44s modem sent '%s' %s\n", what, r, ok ? "ok" : "FAIL");
    if (!ok) failures++;
}

int main()
{
    m = new Modem();
    pthread_t t;
    pthread_create(&t, NULL, modem_thread, NULL);
    c64_sets_dtr(true);
    settle();
    char discard[1024];
    take_rx(discard, sizeof(discard));

    c64_writes("AT\r");
    expect_ok("AT CR");

    // A stray A before the command, e.g. the end of earlier text.
    c64_writes("A");
    settle();
    c64_writes("AT\r");
    expect_ok("A, then AT CR");

    c64_writes("AAT\r");
    expect_ok("AAT CR");

    // A partial command when the C64 drops DTR (a reset, or the program ends).
    c64_writes("AT");
    settle();
    c64_sets_dtr(false);
    c64_sets_dtr(true);
    c64_writes("AT\r");
    expect_ok("AT, DTR low and high again, then AT CR");

    c64_writes("AT\r");
    expect_ok("AT CR");

    printf(failures ? "FAILED\n" : "PASSED\n");
    return failures ? 1 : 0;
}
