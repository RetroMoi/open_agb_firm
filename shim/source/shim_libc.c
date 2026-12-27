/*
 *   Minimal freestanding string/memory routines for the shim blob.
 *   Volatile pointers keep the compiler from turning the loops back into
 *   calls to themselves.
 */

#include <stddef.h>
#include <stdint.h>

void *memset(void *dst, int c, size_t n)
{
	volatile uint8_t *p = (volatile uint8_t*)dst;
	const uint8_t v = (uint8_t)c;
	while (n--)
		*p++ = v;
	return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
	volatile uint8_t *d = (volatile uint8_t*)dst;
	const volatile uint8_t *s = (const volatile uint8_t*)src;
	while (n--)
		*d++ = *s++;
	return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t*)dst;
	const uint8_t *s = (const uint8_t*)src;
	if (d < s)
	{
		while (n--)
			*d++ = *s++;
	}
	else if (d > s)
	{
		d += n;
		s += n;
		while (n--)
			*--d = *--s;
	}
	return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *p = (const uint8_t*)a;
	const uint8_t *q = (const uint8_t*)b;
	while (n--)
	{
		if (*p != *q)
			return (int)*p - (int)*q;
		p++;
		q++;
	}
	return 0;
}
