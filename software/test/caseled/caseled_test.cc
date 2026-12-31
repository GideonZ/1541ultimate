// u64/caseled.h: the settings and the timer of the SoftIEC LED write the same register. Here the
// timer comes at the worst moment, between making the value and writing it, unless it is locked
// out; then it comes right after the lock.
#include <stdio.h>
#include <stdint.h>

static int locked, reg = -1, failures, checks;
static void (*timer)(void);

static void run_timer(void)
{
    if (timer && !locked) {
        void (*t)(void) = timer;
        timer = 0;
        t();
    }
}
static void write_reg(uint8_t v)
{
    run_timer();
    reg = v;
}

#define CASELED_LOCK()    (locked++)
#define CASELED_UNLOCK()  do { locked--; run_timer(); } while (0)
#define CASELED_WRITE(v)  write_reg(v)
#include "caseled.h"

static CaseLeds *leds;
static void activity_on(void)  { leds->set_softiec(true); }
static void activity_off(void) { leds->set_softiec(false); }

static uint8_t shown(uint8_t sel, bool active)
{
    if (active && (sel == CASELED_ANY_ACT)) return CASELED_ON;
    if (active && (sel == CASELED_NOT_ANY_ACT)) return CASELED_OFF;
    return sel;
}

#define CHECK(c) do { checks++; if (!(c)) { printf("line %d: %s (LEDs %d, %d)\n", __LINE__, #c, sel0, sel1); failures++; } } while (0)

int main()
{
    for (int sel0 = 0; sel0 < 16; sel0++) {
        for (int sel1 = 0; sel1 < 16; sel1++) {
            int idle = sel0 | (sel1 << 4);
            int active = shown(sel0, true) | (shown(sel1, true) << 4);
            CaseLeds l = CaseLeds();
            leds = &l;
            l.configure(sel0, sel1);
            CHECK(reg == idle);
            l.set_softiec(true);
            CHECK(reg == active);
            l.configure(sel1, sel0);
            l.configure(sel0, sel1);
            CHECK(reg == active);
            l.set_softiec(false);
            CHECK(reg == idle);

            // the activity begins, and ends, while a setting is changed
            l.configure(CASELED_ANY_ACT, CASELED_ANY_ACT);
            timer = activity_on;
            l.configure(sel0, sel1);
            CHECK(!timer && (reg == active));
            timer = activity_off;
            l.configure(sel0, sel1);
            CHECK(!timer && (reg == idle));
            CHECK(!locked);
        }
    }
    printf("caseled: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
