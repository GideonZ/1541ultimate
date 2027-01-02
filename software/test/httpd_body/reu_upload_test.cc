// An upload into the REU (api/attachment_reu.h, POST machine:writemem?space=reu) is written as
// it comes in. When a form has several parts, only the first one counts, as for the other
// uploads. The real multipart parser feeds the writer; a mapped page stands in for the REU.
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include "attachment_reu.h"

extern "C" void outbyte(int c) { char ch = (char)c; (void)!write(1, &ch, 1); }

static int failures = 0;
static void check(bool ok, const char *name)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) failures++;
}

static int reported;
static int finished(ArgsURI& args, HTTPReqMessage *req, ResponseWrapper *resp, void *body)
{
    reported = (int)((REUWriter *)body)->get_size();
    return 0;
}

// Sends the body in pieces of 'step' bytes; the REU has room for 'room' bytes
static void upload(const char *type, const char *body, int step, uint32_t room)
{
    static const ApiCall_t call = { HTTP_POST, "machine", "writemem", finished, NULL, 0, NULL };
    HTTPReqMessage req;
    HTTPRespMessage resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    memset((void *)REU_MEMORY_BASE, '.', 64);
    reported = -1;
    req.ContentType = type;

    REUWriter *writer = new REUWriter();
    writer->create_callback(&req, &resp, new ArgsURI(), &call);
    writer->set_range(0, room);
    setup_multipart(&req, &REUWriter::collect_wrapper, writer);
    int length = strlen(body);
    for (int i = 0; i < length; i += step) {
        int n = (length - i < step) ? (length - i) : step;
        req.BodyCB(req.BodyContext, (uint8_t *)body + i, n);
    }
    req.BodyCB(req.BodyContext, NULL, 0);
}

static bool reu_is(const char *expected)
{
    int n = strlen(expected);
    return !memcmp((void *)REU_MEMORY_BASE, expected, n) && (((char *)REU_MEMORY_BASE)[n] == '.');
}

#define FORM "multipart/form-data; boundary=XyZ"
#define PART(name, data) "--XyZ\r\nContent-Disposition: form-data; name=\"" name "\"\r\n\r\n" data "\r\n"
#define END "--XyZ--\r\n"

int main()
{
    void *reu = mmap((void *)REU_MEMORY_BASE, 4096, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (reu != (void *)REU_MEMORY_BASE) {
        perror("no memory for the REU");
        return 1;
    }
    static const int steps[] = { 1, 7, 4096 };
    for (int i = 0; i < 3; i++) {
        printf("in pieces of %d bytes:\n", steps[i]);
        upload("application/octet-stream", "ABCDEF", steps[i], 64);
        check(reu_is("ABCDEF") && (reported == 6), "raw_body");
        upload(FORM, PART("file", "ABCDEF") END, steps[i], 64);
        check(reu_is("ABCDEF") && (reported == 6), "one_part");
        upload(FORM, PART("file", "ABCDEF") PART("note", "hi") END, steps[i], 64);
        check(reu_is("ABCDEF") && (reported == 6), "second_part_is_ignored");
        upload(FORM, PART("file", "ABCDEFGHIJKL") PART("note", "hi") END, steps[i], 8);
        check(reu_is("ABCDEFGH") && (reported == 12), "first_part_too_long_is_reported");
    }
    printf("reu_upload: %d failed\n", failures);
    return failures ? 1 : 0;
}
