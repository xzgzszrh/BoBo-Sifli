/* stb_truetype implementation unit (public domain / MIT, vendored in the SiFli SDK's LVGL tree). */
#include <rtthread.h>
#include <string.h>
#include <math.h>

#define STBTT_malloc(x, u) ((void)(u), rt_malloc(x))
#define STBTT_free(x, u) ((void)(u), rt_free(x))
/* RT_ASSERT is an if-statement; wrap it so stb's if/else chains stay intact. */
#define STBTT_assert(x) do { RT_ASSERT(x); } while (0)
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype_htcw.h"
