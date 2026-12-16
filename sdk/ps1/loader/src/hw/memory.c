/* memcpy/memset/memcmp for the freestanding images. */
#include <string.h>

void *memcpy(void *restrict destination, const void *restrict source, size_t count)
{
    unsigned char *out = destination;
    const unsigned char *in = source;
    while (count-- != 0) {
        *out++ = *in++;
    }
    return destination;
}

void *memset(void *destination, int value, size_t count)
{
    unsigned char *out = destination;
    while (count-- != 0) {
        *out++ = (unsigned char)value;
    }
    return destination;
}

int memcmp(const void *left, const void *right, size_t count)
{
    const unsigned char *a = left;
    const unsigned char *b = right;
    while (count-- != 0) {
        int difference = *a++ - *b++;
        if (difference) {
            return difference;
        }
    }
    return 0;
}
