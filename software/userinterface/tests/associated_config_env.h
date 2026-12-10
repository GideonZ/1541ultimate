// Stand-ins for the part of subsys.h and configio.h that S_load_associated_config and
// S_load_associated_config_usr use. S_load_and_effectuate is defined by the test.
#ifndef ASSOCIATED_CONFIG_ENV_H
#define ASSOCIATED_CONFIG_ENV_H
#include <string.h>
#include "mystring.h"
#include "pattern.h"

class UserInterface;

typedef enum { SSRET_OK = 0 } SubsysResultCode_e;

class SubsysCommand {
public:
    UserInterface *user_interface;
    mstring path;
    mstring filename;
    SubsysCommand(UserInterface *ui, int, int, int, const char *p, const char *f)
        : user_interface(ui), path(p), filename(f) { }
};

class ConfigIO {
public:
    static SubsysResultCode_e S_load_and_effectuate(SubsysCommand *cmd);
    static SubsysResultCode_e S_load_associated_config(SubsysCommand *cmd);
    static SubsysResultCode_e S_load_associated_config_usr(SubsysCommand *cmd);
};
#endif
