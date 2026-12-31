#ifndef CASELED_H
#define CASELED_H

#include <stdint.h>

// The case LEDs, two nibbles with an entry of ledselects each. The FPGA's "Any Activity" does
// not know the SoftIEC drive, so while that is active, a LED that shows any activity is
// switched on, and one that shows the inverse is switched off (SI-108).
//
// The settings and the timer task both get here. The timer can interrupt the settings, and only
// writes when the activity changes, so the value has to be made and written in one go: CASELED_LOCK
// keeps the timer out. The file that includes this defines CASELED_LOCK, CASELED_UNLOCK and
// CASELED_WRITE.
#define CASELED_ON          0
#define CASELED_OFF         1
#define CASELED_ANY_ACT     8
#define CASELED_NOT_ANY_ACT 12

// No constructor: it is a static object, and all zero is right
class CaseLeds
{
    volatile uint8_t configured;
    volatile bool softiec_active;

    uint8_t selector(uint8_t sel) const
    {
        if (softiec_active) {
            if (sel == CASELED_ANY_ACT) {
                return CASELED_ON;
            }
            if (sel == CASELED_NOT_ANY_ACT) {
                return CASELED_OFF;
            }
        }
        return sel;
    }

    void write(void)
    {
        uint8_t both = configured;
        uint8_t value = (selector(both >> 4) << 4) | selector(both & 15);
        CASELED_WRITE(value);
    }

public:
    void configure(uint8_t sel0, uint8_t sel1)
    {
        CASELED_LOCK();
        configured = (sel1 << 4) | sel0;
        write();
        CASELED_UNLOCK();
    }

    void set_softiec(bool on)
    {
        CASELED_LOCK();
        softiec_active = on;
        write();
        CASELED_UNLOCK();
    }
};

#endif
