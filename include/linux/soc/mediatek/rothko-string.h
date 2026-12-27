#ifndef __MTK_ROTHKO_STRING_H
#define __MTK_ROTHKO_STRING_H

#include <linux/string.h>

static __always_inline char *rothko_copy_padded(char *dest, const char *src, size_t count)
{
	size_t len = strnlen(src, count);

	if (len < count)
		memset(dest, 0, count);
	memcpy(dest, src, len);
	return dest;
}

#endif
