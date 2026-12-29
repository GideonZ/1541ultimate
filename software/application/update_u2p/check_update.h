#ifndef CHECK_UPDATE_H
#define CHECK_UPDATE_H

#include <stdint.h>

// The same sum as tools/checksum.c, which writes the expected values to checksums.h.
static int calc_checksum(uint8_t *buffer, uint8_t *buffer_end)
{
    int check = 0;
    int b;
    while(buffer != buffer_end) {
        b = (int)*buffer;
        if(check < 0)
            check = check ^ 0x801618D5; // makes it positive! ;)
        check <<= 1;
        check += b;
        buffer++;
    }
    return check;
}

typedef struct {
    const char *name;
    const void *start;
    const void *end;
    uint32_t checksum; // unsigned: the values in checksums.h may have the top bit set
} t_update_part;

// Returns the name of the first part that differs from what was built, or NULL when all is well.
// Verifying the flash can't find this: it only compares with what is in memory.
static const char *find_damaged_part(const t_update_part *parts, int count)
{
    for (int i = 0; i < count; i++) {
        if ((uint32_t)calc_checksum((uint8_t *)parts[i].start, (uint8_t *)parts[i].end) != parts[i].checksum) {
            return parts[i].name;
        }
    }
    return 0;
}

#endif
