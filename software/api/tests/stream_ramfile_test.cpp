#include "host_test/host_test.h"
#include "stream_ramfile.h"

static int fail_at, calls, frees;
static bool watching;

extern "C" void *__real_malloc(size_t);
extern "C" void __real_free(void *);

extern "C" void *__wrap_malloc(size_t size)
{
    if (watching && ++calls == fail_at) {
        return NULL;
    }
    return __real_malloc(size);
}

extern "C" void __wrap_free(void *p)
{
    if (watching && p) {
        frees++;
    }
    __real_free(p);
}

static void check_blocks(bool single)
{
    const int blocksize = 16;
    uint8_t data[5 * blocksize + 3];
    for (unsigned i = 0; i < sizeof(data); i++) {
        data[i] = i;
    }
    const int blocks = (sizeof(data) + blocksize - 1) / blocksize;
    for (fail_at = 0; fail_at <= blocks; fail_at++) {
        calls = frees = 0;
        watching = true;
        {
            StreamRamFile file(blocksize, true);
            if (single) {
                for (uint8_t c : data) {
                    file.charout(c);
                }
            } else {
                file.write(data, sizeof(data));
            }
            if (fail_at) {
                file.charout('x');
                file.write(data, sizeof(data));
            }
            watching = false;
            EXPECT_EQ(fail_at != 0, file.allocationFailed());
            EXPECT_EQ(fail_at ? fail_at : blocks, calls);
            int expected = fail_at ? (fail_at - 1) * blocksize : (int)sizeof(data);
            EXPECT_EQ(expected, file.getLength());
            for (int pass = 0; pass < 2; pass++) {
                char buf[7];
                int offset = 0, n;
                while ((n = file.read(buf, sizeof(buf))) > 0) {
                    ASSERT_TRUE(offset + n <= expected);
                    EXPECT_EQ(0, memcmp(data + offset, buf, n));
                    offset += n;
                }
                EXPECT_EQ(expected, offset);
                EXPECT_EQ(0, file.read(buf, sizeof(buf)));
                file.reset_read();
            }
            watching = true;
        }
        watching = false;
        EXPECT_EQ(fail_at ? fail_at - 1 : blocks, frees);
    }
}

TEST(StreamRamFileTest, WriteFailsAtEachBlock) { check_blocks(false); }
TEST(StreamRamFileTest, CharoutFailsAtEachBlock) { check_blocks(true); }
