// Just enough of the configuration store for TapeController: every setting reads as 0.
#ifndef TAPE_CONTROLLER_TEST_CONFIG_H
#define TAPE_CONTROLLER_TEST_CONFIG_H
#include <stdint.h>
#define CFG_TYPE_ENUM 1
#define CFG_TYPE_END  0xFF
#define SORT_ORDER_CFG_TAPE 0
struct t_cfg_definition {
    int id, type;
    const char *text, *format;
    const char **items;
    int min, max, def;
};
struct ConfigStore {
    int get_value(int) { return 0; }
    void set_sort_order(int) { }
};
class ConfigurableObject
{
protected:
    ConfigStore *cfg;
    void register_store(uint32_t, const char *, t_cfg_definition *) { static ConfigStore store; cfg = &store; }
    void effectuate_registered_settings(void) { }
};
#endif
