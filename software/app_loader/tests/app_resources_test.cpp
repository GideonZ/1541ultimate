// Host test of the memory and the files of an app, and of U2P_HAS().

#include "FreeRTOS.h"
#include "app_api.h"
#include "app_resources.h"
#include "filemanager.h"
#include "host_test/host_test.h"

#include <stdlib.h>

static int heap_blocks = 0;
static bool heap_full = false;

void *pvPortMalloc(size_t size)
{
    if (heap_full) {
        return NULL;
    }
    heap_blocks++;
    return malloc(size);
}

void vPortFree(void *ptr)
{
    heap_blocks--;
    free(ptr);
}

static FileManager *fm() { return FileManager::getFileManager(); }

TEST(AppMemory, IsFreedByTheApp)
{
    void *a = app_mem_malloc(10);
    void *b = app_mem_malloc(20);
    EXPECT_TRUE(a && b && (heap_blocks == 2));
    app_mem_free(a);
    app_mem_free(b);
    app_mem_free(NULL);
    EXPECT_EQ(0, heap_blocks);
    EXPECT_EQ(0, app_resources_release());
}

TEST(AppMemory, IsReleasedAfterTheApp)
{
    app_mem_malloc(10);
    void *b = app_mem_malloc(20);
    app_mem_malloc(30);
    app_mem_free(b);
    EXPECT_EQ(2, app_resources_release());
    EXPECT_EQ(0, heap_blocks);
}

TEST(AppMemory, ReallocKeepsTheContent)
{
    char *p = (char *)app_mem_realloc(NULL, 4);
    memcpy(p, "abc", 4);
    p = (char *)app_mem_realloc(p, 1000);
    EXPECT_TRUE(!strcmp(p, "abc"));
    p = (char *)app_mem_realloc(p, 2);
    EXPECT_TRUE(p[0] == 'a' && p[1] == 'b');
    EXPECT_EQ(1, heap_blocks);
    heap_full = true;
    EXPECT_TRUE(app_mem_realloc(p, 2000) == NULL);
    EXPECT_TRUE(app_mem_malloc(1) == NULL);
    heap_full = false;
    EXPECT_TRUE(p[0] == 'a');
    EXPECT_EQ(1, app_resources_release());
    EXPECT_EQ(0, heap_blocks);
}

TEST(AppMemory, IgnoresForeignPointers)
{
    char other[64];
    void *a = app_mem_malloc(10);
    app_mem_free(other + 32);
    EXPECT_TRUE(app_mem_realloc(other + 32, 10) == NULL);
    EXPECT_TRUE(app_mem_malloc((size_t)-1) == NULL);
    EXPECT_EQ(1, heap_blocks);
    app_mem_free(a);
    EXPECT_EQ(0, heap_blocks);
}

TEST(AppFiles, WriteAndRead)
{
    char buf[8] = {0};
    void *f = app_file_open("/Temp/a", "wb");
    EXPECT_EQ(5, app_file_write(f, "hello", 5));
    EXPECT_EQ(U2P_OK, app_file_close(f));
    EXPECT_EQ(1, app_file_exists("/Temp/a"));
    EXPECT_EQ(0, app_file_exists("/Temp/b"));
    f = app_file_open("/Temp/a", "rb");
    EXPECT_EQ(U2P_OK, app_file_seek(f, 1));
    EXPECT_EQ(4, app_file_read(f, buf, 8));
    EXPECT_TRUE(!strcmp(buf, "ello"));
    EXPECT_EQ(U2P_ERR_IO, app_file_seek(f, 100));
    EXPECT_EQ(U2P_OK, app_file_close(f));
    EXPECT_EQ(0, fm()->open);
}

TEST(AppFiles, AreClosedAfterTheApp)
{
    app_file_open("/Temp/a", "w");
    app_file_open("/Temp/b", "w");
    EXPECT_EQ(2, fm()->open);
    EXPECT_EQ(2, app_resources_release());
    EXPECT_EQ(0, fm()->open);
}

TEST(AppFiles, ReportErrors)
{
    char buf[8];
    EXPECT_TRUE(app_file_open("/Temp/missing", "r") == NULL);
    EXPECT_TRUE(app_file_open("/Temp/a", "a") == NULL);
    EXPECT_TRUE(app_file_open(NULL, "r") == NULL);
    EXPECT_EQ(U2P_ERR_ARG, app_file_read(buf, buf, 1));
    EXPECT_EQ(U2P_ERR_ARG, app_file_close(NULL));
    void *f = app_file_open("/Temp/a", "w");
    EXPECT_EQ(U2P_ERR_ARG, app_file_write(f, buf, -1));
    fm()->last->broken = true;
    EXPECT_EQ(U2P_ERR_IO, app_file_write(f, "x", 1));
    fm()->last->valid = false; // the drive was removed
    EXPECT_EQ(U2P_ERR_ARG, app_file_write(f, "x", 1));
    EXPECT_EQ(U2P_OK, app_file_close(f));
    EXPECT_EQ(U2P_ERR_ARG, app_file_close(f));
    EXPECT_EQ(0, fm()->open);
}

TEST(AppTables, HasKnowsAnOlderFirmware)
{
    u2p_mem_api_t table = {sizeof(u2p_mem_api_t), app_mem_malloc, app_mem_free, app_mem_realloc};
    const u2p_mem_api_t *mem = &table;
    EXPECT_TRUE(U2P_HAS(mem, realloc));
    table.size = offsetof(u2p_mem_api_t, realloc);
    EXPECT_TRUE(U2P_HAS(mem, free));
    EXPECT_FALSE(U2P_HAS(mem, realloc));
    mem = NULL;
    EXPECT_FALSE(U2P_HAS(mem, free));
}
