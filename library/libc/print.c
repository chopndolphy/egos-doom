/*
 * (C) 2026, Cornell University
 * All rights reserved.
 *
 * Description: formatted printing
 * format_to_str() converts a format into a C string:
 * e.g., converts ("%s-%d%s", "egos", 2, "k+") to "egos-2k+".
 * term_write() prints the converted C string to the screen.
 */

#include "egos.h"
#include "servers.h"
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

static void append_uint_decimal(char *out, unsigned int v) {
    char *p = out + strlen(out);
    char digits[11];
    int n = 0;

    if (v == 0) {
        digits[n++] = '0';
    } else {
        while (v) {
            digits[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n--) {
        *p++ = digits[n];
    }
    *p = '\0';
}

void format_to_str(char* out, const char* fmt, va_list args) {
    for (out[0] = 0; *fmt != '\0'; fmt++) {
        if (*fmt != '%') {
            strncat(out, fmt, 1);
        } else {
            fmt++;
            if (*fmt == 's') {
                strcat(out, va_arg(args, char*));
            } else if (*fmt == 'd' || *fmt == 'i') {
                /* %i is equivalent to %d (POSIX/C). */
                itoa(va_arg(args, int), out + strlen(out), 10);
            } else if (*fmt == 'u') {
                append_uint_decimal(out, va_arg(args, unsigned int));
            } else if (*fmt == 'x') {
                itoa(va_arg(args, int), out + strlen(out), 16);
            } else if (*fmt == 'p') {
                /* void* as unsigned hex (ILP32: fixed width like common libc). */
                unsigned long v = (unsigned long)va_arg(args, void*);
                static const char xd[] = "0123456789abcdef";
                size_t len = strlen(out);
                out[len++] = '0';
                out[len++] = 'x';
                for (int i = 0; i < 8; i++) {
                    out[len++] = xd[(v >> (28 - i * 4)) & 0xf];
                }
                out[len] = '\0';
            } else if (*fmt == '%') {   // print '%'
                size_t len = strlen(out);
                out[len] = '%';
                out[len+1] = '\0';
            } else if (*fmt == 'f') {
                double v = va_arg(args, double);

                /* handle sign */
                if (v < 0) {
                    size_t len = strlen(out);
                    out[len] = '-';
                    out[len + 1] = '\0';
                    v = -v;
                }

                /* scale and round to two decimals */
                unsigned long long scaled = (unsigned long long)(v * 100.0 + 0.5);
                unsigned long long ipart  = scaled / 100;
                unsigned long long fpart  = scaled % 100;
                /* integer part */
                itoa((int)ipart, out + strlen(out), 10);
                /* decimal point */
                strcat(out, ".");
                /* fractional part: always two digits */
                size_t len = strlen(out);
                out[len]     = '0' + (fpart / 10);
                out[len + 1] = '0' + (fpart % 10);
                out[len + 2] = '\0';
            }

            /* [lab1-ex7] TODO: %c, %lld, %llu, %llx (also see man va_arg / itoa). */
            else {
                char tmp[2];
                tmp[0] = *fmt;
                tmp[1] = '\0';
                FATAL("printf cannot parse the format: '%%%s'", tmp);
            }

        }
    }
}

#define LOG(prefix, suffix)                                                    \
    char buf[512];                                                             \
    strcpy(buf, prefix);                                                       \
    va_list args;                                                              \
    va_start(args, format);                                                    \
    format_to_str(buf + strlen(prefix), format, args);                         \
    va_end(args);                                                              \
    strcat(buf, suffix);                                                       \
    term_write(buf, strlen(buf));

int my_printf(const char* format, ...) { LOG("", ""); }

int INFO(const char* format, ...) { LOG("[INFO] ", "\n\r") }

int FATAL(const char* format, ...) {
    LOG("\x1B[1;31m[FATAL] ", "\x1B[1;0m\n\r") /* \x1B[1;31m means red. */
    while (1);
}

int SUCCESS(const char* format, ...) {
    LOG("\x1B[1;32m[SUCCESS] ", "\x1B[1;0m\n\r") /* \x1B[1;32m means green. */
}

int CRITICAL(const char* format, ...) {
    LOG("\x1B[1;33m[CRITICAL] ", "\x1B[1;0m\n\r") /* \x1B[1;33m means yellow. */
}
