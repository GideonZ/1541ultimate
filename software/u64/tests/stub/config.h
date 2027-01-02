// The part of the configuration classes that sid_device_sidkick uses.
#ifndef CONFIG_H
#define CONFIG_H

#include <string.h>

#define CFG_TYPE_ENUM 1
#define CFG_TYPE_END  0xFF
#define SORT_ORDER_CFG_SIDREP 0

struct t_cfg_definition {
    int id;
    int type;
    const char *item_text;
    const char *item_format;
    const char **items;
    int min, max;
    int def;
};

class ConfigStore;
struct ConfigItem {
    ConfigStore *store;
    int value;
    int (*hook)(ConfigItem *);

    int getValue(void) { return value; }
    void setValueQuietly(int v) { value = v; }
    void change(int v) { value = v; hook(this); }
};

class ConfigStore {
public:
    ConfigItem item;

    ConfigStore(const char *, const char *, t_cfg_definition *defs, void *) : item() {
        item.store = this;
        item.value = defs->def;
    }
    virtual ~ConfigStore() { }
    virtual void effectuate(void) { }
    virtual void at_open_config(void) { }

    ConfigItem *find_item(int) { return &item; }
    void set_effectuated(void) { }
    void set_sort_order(int) { }
    void set_hook_object(void *) { }
    void set_change_hook(int, int (*hook)(ConfigItem *)) { item.hook = hook; }
};

class ConfigManager {
public:
    ConfigStore *added, *all[8];
    int count;

    static ConfigManager *getConfigManager(void) { static ConfigManager m; return &m; }
    void add_custom_store(ConfigStore *store) { added = all[count++] = store; }
};

#endif
