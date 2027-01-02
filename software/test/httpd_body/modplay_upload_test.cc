// POST runners:modplay through the real dispatcher (api/routes.cc), route (api/route_runners.cc),
// multipart parser and REU writer: of a form with several parts only the first one is the module,
// and the player starts when it is there. A mapped page stands in for the REU.
//
// The other routes of these two files need the rest of the firmware. Nothing here calls them, so
// the linker is told to leave them unresolved.
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include "routes.h"
#include "attachment_reu.h"
#include "filetype_reu.h"
#include "itu.h"
#include "network_config.h"

extern "C" void outbyte(int c) { char ch = (char)c; (void)!write(1, &ch, 1); }
// As in newlib, the C library of the firmware: an empty string has no token. In glibc it has an
// empty one, which the REST code would take for a parameter without a name.
extern "C" char *strsep(char **text, const char *delimiters)
{
    char *start = *text;
    if (!start || !*start) {
        *text = NULL;
        return NULL;
    }
    char *end = start + strcspn(start, delimiters);
    *text = *end ? end + 1 : NULL;
    *end = 0;
    return start;
}

// The table of routes is made once and stays, as in the firmware
extern "C" const char *__lsan_default_suppressions() { return "leak:ApiCallRegistrar\nleak:getRoutesList\n"; }
extern "C" int execute_api_v1(HTTPReqMessage *req, HTTPRespMessage *resp);

static int failures = 0;
static void check(bool ok, const char *name)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) failures++;
}

static uint32_t capabilities;
extern "C" uint32_t getFpgaCapabilities() { return capabilities; }

// No password is set. The settings object itself is never touched, so memory will do for it.
uint64_t network_config_memory[(sizeof(NetworkConfig) + 7) / 8] __asm__("networkConfig");
const char *ConfigStore :: get_string(uint8_t id) { return ""; }

// What the player finds in the REU at the moment it starts
static int started;
static char module[64];
void FileTypeREU :: start_modplayer()
{
    started++;
    memcpy(module, (void *)REU_MEMORY_BASE, sizeof(module));
}

// Returns the status code of the answer
static int post(const char *type, const char *body, int step)
{
    static char url[] = "/v1/runners:modplay";
    HTTPReqMessage req;
    HTTPRespMessage resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    memset((void *)REU_MEMORY_BASE, '.', 64);
    started = 0;
    req.Header.Method = HTTP_POST;
    req.Header.URI = url;
    req.ContentType = type;
    req.bodyType = eTotalSize;
    req.bodySize = strlen(body);

    if (execute_api_v1(&req, &resp) != 0) {
        return 0;
    }
    if (req.bodyType != eNoBody) {
        int length = strlen(body);
        for (int i = 0; i < length; i += step) {
            int n = (length - i < step) ? (length - i) : step;
            req.BodyCB(req.BodyContext, (uint8_t *)body + i, n);
        }
        req.BodyCB(req.BodyContext, NULL, 0);
    }
    int code = 0;
    sscanf((const char *)resp._buf, "HTTP/%*s %d", &code);
    uint8_t rest[256];
    while (resp.BodyCB && (resp.BodyCB(resp.BodyContext, rest, sizeof rest) > 0)) { }
    return code;
}

static bool module_is(const char *expected)
{
    int n = strlen(expected);
    return (started == 1) && !memcmp(module, expected, n) && (module[n] == '.');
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
        capabilities = CAPAB_SAMPLER;
        check((post("application/octet-stream", "MODULE", steps[i]) == 200) && module_is("MODULE"), "raw_module");
        check((post(FORM, PART("file", "MODULE") END, steps[i]) == 200) && module_is("MODULE"), "form_with_one_part");
        check((post(FORM, PART("file", "MODULE") PART("note", "hi") END, steps[i]) == 200) && module_is("MODULE"),
              "a_short_part_behind_the_module_is_ignored");
        check((post(FORM, PART("file", "MODULE") PART("note", "something longer") END, steps[i]) == 200) &&
              module_is("MODULE"), "a_long_part_behind_the_module_is_ignored");
        capabilities = 0;
        check((post(FORM, PART("file", "MODULE") PART("note", "hi") END, steps[i]) == 501) && !started, "no_sampler");
    }
    check((post(FORM, "", 1) == 412) && !started, "no_body");
    printf("modplay_upload: %d failed\n", failures);
    return failures ? 1 : 0;
}
