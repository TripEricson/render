#ifndef UTILITY_H
#define UTILITY_H

#include <stdio.h>
#include <string.h>
#include <sys/types.h>

/**
 * @brief Copies a string into a fixed-size field: at most size-1 characters,
 * always ending the string. Same result as strncpy(dst, src, size - 1) on a
 * zeroed field, but never leaves dst unterminated, and gcc doesn't flag it.
 */
static inline void copy_str(char* dst, size_t size, const char* src) {
    if (!size) return;
    size_t n = strnlen(src, size - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/**
 * @brief Prints a string to a file, escaping characters for HTML.
 * @param f File pointer to write to
 * @param xml_content String to escape and write
 */
void fprintf_escaped_xml(FILE *f, const char *xml_content);
void print_hex_dump(const char* prefix, const u_char* buffer, int len);

#endif // UTILITY_H
