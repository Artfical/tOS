#include "string.h"
#include <stdint.h>

size_t strlen(const char *str)
{
    size_t len = 0;
    while (str[len])
        len++;
    return len;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}

char *strcpy(char *dest, const char *src)
{
    char *d = dest;
    while ((*d++ = *src++));
    return dest;
}

char *strncpy(char *dest, const char *src, size_t n)
{
    size_t i;
    for (i = 0; i < n && src[i]; i++)
        dest[i] = src[i];
    for (; i < n; i++)
        dest[i] = '\0';
    return dest;
}

char *strcat(char *dest, const char *src)
{
    char *d = dest;
    while (*d) d++;
    while ((*d++ = *src++));
    return dest;
}

char *strchr(const char *str, int c)
{
    while (*str) {
        if (*str == (char)c) return (char *)str;
        str++;
    }
    return (c == '\0') ? (char *)str : NULL;
}

/* The memory functions move a word at a time: the desktop copies and compares whole screens (3.5 MB) every frame, and a byte at a time is a
 * tenth of the speed. `cld` first: a program may have left the direction flag set. A copy whose ranges overlap in a way that a byte-at-a-time
 * forward copy gives a different result for than a word-at-a-time one (the destination just ahead of the source) stays a byte loop. */
typedef uint64_t u64u_t __attribute__((may_alias, aligned(1)));

void *memset(void *ptr, int value, size_t num)
{
    unsigned char *p = (unsigned char *)ptr;
    if (num >= 32) {
        uint64_t v = (unsigned char)value * 0x0101010101010101ull;
        size_t q = num >> 3;
        unsigned char *d = p;
        __asm__ volatile("cld; rep stosq" : "+D"(d), "+c"(q) : "a"(v) : "memory");
        p = d;
        num &= 7;
    }
    while (num--) *p++ = (unsigned char)value;
    return ptr;
}

void *memcpy(void *dest, const void *src, size_t num)
{
    unsigned char *d = (unsigned char *)dest;
    const unsigned char *s = (const unsigned char *)src;
    int ahead = d > s ? (size_t)(d - s) < num : (size_t)(s - d) < 8;           /* overlapping so that words would differ from bytes */
    if (num >= 32 && !ahead) {
        size_t q = num >> 3;
        __asm__ volatile("cld; rep movsq" : "+D"(d), "+S"(s), "+c"(q) : : "memory");
        num &= 7;
    }
    while (num--) *d++ = *s++;
    return dest;
}

void *memmove(void *dest, const void *src, size_t num)
{
    unsigned char *d = (unsigned char *)dest;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) {
        if (num >= 32 && (size_t)(s - d) >= 8) {
            while (num >= 8) { *(u64u_t *)d = *(const u64u_t *)s; d += 8; s += 8; num -= 8; }
        }
        while (num--) *d++ = *s++;
    } else if (d > s) {
        d += num; s += num;
        if (num >= 32 && (size_t)(d - s) >= 8) {
            while (num >= 8) { d -= 8; s -= 8; *(u64u_t *)d = *(const u64u_t *)s; num -= 8; }
        }
        while (num--) *--d = *--s;
    }
    return dest;
}

int memcmp(const void *a, const void *b, size_t num)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    while (num >= 8 && *(const u64u_t *)pa == *(const u64u_t *)pb) { pa += 8; pb += 8; num -= 8; }
    for (size_t i = 0; i < num; i++) {
        if (pa[i] != pb[i]) return pa[i] - pb[i];
    }
    return 0;
}

static char *strtok_ptr = NULL;

char *strtok(char *str, const char *delim)
{
    if (str) strtok_ptr = str;
    if (!strtok_ptr) return NULL;

    char *start = strtok_ptr;
    while (*strtok_ptr) {
        const char *d = delim;
        int is_delim = 0;
        while (*d) { if (*strtok_ptr == *d) { is_delim = 1; break; } d++; }
        if (is_delim) {
            *strtok_ptr = '\0';
            strtok_ptr++;
            if (strtok_ptr == start + 1 && *start == '\0') { start = strtok_ptr; continue; }
            return start;
        }
        strtok_ptr++;
    }
    strtok_ptr = NULL;
    return (*start) ? start : NULL;
}

unsigned long atoul(const char *str)
{
    unsigned long result = 0;
    while (*str >= '0' && *str <= '9') {
        result = result * 10 + (*str - '0');
        str++;
    }
    return result;
}

char *strstr(const char *haystack, const char *needle)
{
    if (!*needle) return (char *)haystack;
    while (*haystack) {
        const char *h = haystack;
        const char *n = needle;
        while (*h && *n && *h == *n) { h++; n++; }
        if (!*n) return (char *)haystack;
        haystack++;
    }
    return NULL;
}

char *strncat(char *dest, const char *src, size_t n)
{
    char *d = dest + strlen(dest);
    size_t i = 0;
    while (i < n && src[i]) { d[i] = src[i]; i++; }
    d[i] = 0;
    return dest;
}
