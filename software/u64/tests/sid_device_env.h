/*
 * sid_device_env.h
 *
 * The world that the parts of the SID chip drivers (sid_device_sidkick.cc and
 * sid_device_fpgasid.cc, cut out as they are, see the Makefile) run in on the host: the
 * drivers with only the members that code uses, and the registers of the chip in the socket as
 * a log of the writes. The Makefile turns the one line that takes the register pointer
 * (volatile uint8_t *base = pre();) into a reference to that log.
 */
#ifndef SID_DEVICE_ENV_H_
#define SID_DEVICE_ENV_H_

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>

#include "../../io/usb/tests/host_test/host_test.h"

// the cartridge mode register of the C64, which the drivers set to Ultimax to reach the I/O range
extern uint8_t C64_MODE;
#define MODE_ULTIMAX 0x02

// what happened to the chip: "pre", "1f=ff" (a register write, "@" added when C64_MODE was not
// Ultimax then), "wait 5", "post"
extern std::string chip_log;

class RegisterLog {
    struct Register {
        int index;
        Register &operator=(int value)
        {
            char b[16];
            snprintf(b, sizeof(b), "%02x=%02x%s", index, value & 0xFF, (C64_MODE == MODE_ULTIMAX) ? "" : "@");
            chip_log += (chip_log.empty() ? "" : " ");
            chip_log += b;
            return *this;
        }
    };
public:
    Register operator[](int index) { Register r = { index }; return r; }
};

inline void log_event(const char *event)
{
    chip_log += (chip_log.empty() ? "" : " ");
    chip_log += event;
}

inline void wait_ms(int ms)
{
    char b[16];
    snprintf(b, sizeof(b), "wait %d", ms);
    log_event(b);
}

class SidDevice {
    RegisterLog registers;
public:
    uint8_t pre_mode;
    RegisterLog &pre(void) { log_event("pre"); return registers; }
    void post(void) { log_event("post"); }
};

class SidDeviceSidKick : public SidDevice {
public:
    uint8_t sid2Type;
    bool u64Build;
    bool HasSecondSid(void);
    void SetSecondSidType(int type);
};

struct FpgaSidSettings {
    int mode; // CFG_FPGASID_MODE: 1 = stereo, the second SID is selected by the extra address pin
    int get_value(int id);
};

class SidDeviceFpgaSid : public SidDevice {
public:
    struct Config {
        FpgaSidSettings settings;
        FpgaSidSettings *getConfigStore() { return &settings; }
    };
    struct FpgaSidConfig {
        static bool dukestah; // the Dukestah adapter: the two SIDs are in the two sockets
        static bool isDukestahAdapterPresent() { return dukestah; }
    };
    Config storage;
    Config *config = &storage;
    bool HasSecondSid(void);
    void SetSecondSidType(int type);
};

#endif
