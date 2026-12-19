// ASCII-only iswspace(), linked in place of newlib's.
//
// newlib's iswspace() pulls in its Unicode category table and the JIS
// conversion table (_jp2uc), about 28 KB. The only caller in this firmware is
// the scanf engine behind tzset() (svfiscanf), which only ever sees ASCII.
// The U2 application image is short of flash space, so it links this instead.
#include <wctype.h>

int iswspace(wint_t c)
{
    return (c == ' ') || ((c >= '\t') && (c <= '\r'));
}
