// The part of U64Config that control_target.cc calls (palette commands, tune pause). There is no
// configurator unless a test installs one with configurator(); PauseTune records its calls.
#ifndef UCI_STUB_U64_CONFIG_H
#define UCI_STUB_U64_CONFIG_H
#include <stdint.h>
class U64Config {
public:
    int pause_calls;
    bool paused;
    U64Config() : pause_calls(0), paused(false) { }

    static void get_palette_rgb(uint8_t (*)[3]) { }
    static void set_program_palette_rgb(const uint8_t (*)[3]) { }
    static bool set_palette_color(int, const uint8_t *) { return true; }
    static void reset_palette(void) { }
    static U64Config *&configurator() { static U64Config *c = 0; return c; }
    static U64Config *getConfigurator() { return configurator(); }
    void PauseTune(bool pause) { pause_calls++; paused = pause; }
};
#endif
