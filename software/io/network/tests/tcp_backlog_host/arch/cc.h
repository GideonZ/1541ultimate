// lwIP wants an arch/cc.h; the host compiler's defaults are enough.
#ifndef HOST_TCP_BACKLOG_CC_H
#define HOST_TCP_BACKLOG_CC_H
#include <stdlib.h>
#define LWIP_PLATFORM_ASSERT(x) do { } while (0)
#define LWIP_RAND() ((u32_t)rand())
#endif
