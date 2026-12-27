// Host test of ConfigIO::S_load_associated_config and S_load_associated_config_usr
// (configio.cc), cut out of the file as they are: the name of the file that is loaded
// next to a program.
#include "host_test/host_test.h"
#include "associated_config_env.h"

extern "C" void outbyte(int) { }

static char loaded[256];

SubsysResultCode_e ConfigIO :: S_load_and_effectuate(SubsysCommand *cmd)
{
    strncpy(loaded, cmd->filename.c_str(), sizeof(loaded) - 1);
    return SSRET_OK;
}

#include "output/associated_config.cc"

static const char *associated(const char *program, bool usr = false)
{
    SubsysCommand cmd(0, 0, 0, 0, "/Usb0/games/", program);
    loaded[0] = 0;
    if (usr) {
        ConfigIO::S_load_associated_config_usr(&cmd);
    } else {
        ConfigIO::S_load_associated_config(&cmd);
    }
    return loaded;
}

TEST(AssociatedConfigTest, ReplacesTheExtension)
{
    EXPECT_EQ(std::string("sc.cfg"), std::string(associated("sc.prg")));
    EXPECT_EQ(std::string("game.v2.cfg"), std::string(associated("game.v2.prg")));
    EXPECT_EQ(std::string("sc.usr"), std::string(associated("sc.prg", true)));
}

TEST(AssociatedConfigTest, AppendsToANameWithoutExtension)
{
    EXPECT_EQ(std::string("scnoext.cfg"), std::string(associated("scnoext")));
    EXPECT_EQ(std::string("temp0004.cfg"), std::string(associated("temp0004")));   // a REST upload
    EXPECT_EQ(std::string("x.cfg"), std::string(associated("x")));
    EXPECT_EQ(std::string("scnoext.usr"), std::string(associated("scnoext", true)));
}
