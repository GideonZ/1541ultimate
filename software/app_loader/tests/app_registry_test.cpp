// Host test of the list of registered apps and its file.

#include "app_registry.h"
#include "filemanager.h"
#include "host_test/host_test.h"

extern "C" void outbyte(int) {}

static std::string &registry_file() { return FileManager::getFileManager()->disk[APP_REGISTRY_FILE]; }

static AppManifest manifest(const char *id, const char *version)
{
    AppManifest m;
    memset(&m, 0, sizeof(m));
    strcpy(m.id, id);
    strcpy(m.name, "A \"quoted\" name");
    strcpy(m.version, version);
    m.num_filetypes = 1;
    strcpy(m.filetypes[0].ext, "crt");
    strcpy(m.filetypes[0].label, "Write to Cartridge");
    strcpy(m.filetypes[0].action, "write");
    m.num_tasks = 1;
    strcpy(m.tasks[0].category, "C64 Machine");
    strcpy(m.tasks[0].label, "Dump Cartridge");
    strcpy(m.tasks[0].action, "dump");
    return m;
}

TEST(AppRegistry, IsTheSameAfterAReboot)
{
    FileManager::getFileManager()->disk.clear();
    {
        AppRegistry registry;
        registry.load();
        EXPECT_EQ(0, registry.count());
        EXPECT_TRUE(registry.add(manifest("one", "1.0"), "/Flash/apps/one.u2a"));
        EXPECT_TRUE(registry.add(manifest("two", "1.0"), "/Usb0/two.u2a"));
    }
    AppRegistry registry;
    registry.load();
    EXPECT_EQ(2, registry.count());
    AppEntry *entry = registry.find("two");
    ASSERT_TRUE(entry != NULL);
    AppManifest expected = manifest("two", "1.0");
    EXPECT_TRUE(!memcmp(&entry->manifest, &expected, sizeof(expected)));
    EXPECT_TRUE(!strcmp(entry->path.c_str(), "/Usb0/two.u2a"));
}

TEST(AppRegistry, ReplacesTheSameId)
{
    FileManager::getFileManager()->disk.clear();
    AppRegistry registry;
    registry.add(manifest("one", "1.0"), "/Usb0/one.u2a");
    registry.add(manifest("one", "2.0"), "/Flash/apps/one.u2a");
    EXPECT_EQ(1, registry.count());
    EXPECT_TRUE(!strcmp(registry.get(0)->manifest.version, "2.0"));
    EXPECT_TRUE(!strcmp(registry.get(0)->path.c_str(), "/Flash/apps/one.u2a"));
}

TEST(AppRegistry, RemovesForGood)
{
    FileManager::getFileManager()->disk.clear();
    AppRegistry registry;
    registry.add(manifest("one", "1.0"), "/Usb0/one.u2a");
    registry.add(manifest("two", "1.0"), "/Usb0/two.u2a");
    registry.remove("one");
    registry.remove("unknown");
    AppRegistry after;
    after.load();
    EXPECT_EQ(1, after.count());
    EXPECT_TRUE(after.find("one") == NULL);
}

TEST(AppRegistry, HasALimit)
{
    FileManager::getFileManager()->disk.clear();
    AppRegistry registry;
    char id[8];
    for (int i = 0; i < APP_REGISTRY_MAX_APPS; i++) {
        snprintf(id, sizeof(id), "app%d", i);
        EXPECT_TRUE(registry.add(manifest(id, "1.0"), "/Usb0/a.u2a"));
    }
    EXPECT_FALSE(registry.add(manifest("more", "1.0"), "/Usb0/a.u2a"));
    EXPECT_TRUE(registry.add(manifest("app0", "2.0"), "/Usb0/a.u2a"));
}

TEST(AppRegistry, SurvivesADamagedFile)
{
    const char *texts[] = {"", "x", "[]", "{\"apps\":1}", "{\"apps\":[1,{}]}", "{\"apps\":[{\"id\":\"a\""};
    for (unsigned int i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
        registry_file() = texts[i];
        AppRegistry registry;
        registry.load();
        EXPECT_EQ(0, registry.count());
    }
    // A valid entry next to one without a path and a duplicate
    registry_file() = "{\"apps\":[{\"id\":\"a\",\"name\":\"A\",\"version\":\"1\"},"
                      "{\"id\":\"b\",\"name\":\"B\",\"version\":\"1\",\"path\":\"/Usb0/b.u2a\"},"
                      "{\"id\":\"b\",\"name\":\"C\",\"version\":\"1\",\"path\":\"/Usb0/c.u2a\"}]}";
    AppRegistry registry;
    registry.load();
    EXPECT_EQ(1, registry.count());
    EXPECT_TRUE(!strcmp(registry.get(0)->manifest.name, "B"));
}
