/**
 * @file rtos_libc.c
 * @brief Replacement C library routines; not yet exact stock-library recovery.
 *
 * The former custom scheduler was removed. The application now links the
 * instruction-derived kernel/port in reconstruction/rtos128.c and its .S file.
 * See docs/V128_RECONSTRUCTION.md for verification and remaining limitations.
 */

#include "tc22_hw.h"
#include <stdarg.h>

/* 0x0802B9CE: Standard integer absolute value. */
int32_t tc22_abs(int32_t v)
{
    return (v < 0) ? -v : v;
}

/* 0x0802B928: __aeabi_memcpy / memcpy. */
void *tc22_memcpy_impl(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n-- > 0U) {
        *d++ = *s++;
    }
    return dst;
}

/* Standard memset helper emitted by GCC for local struct/array zeroing.
 * Note: stock 0x08030FC8 is memchr(s, c, n); stock uses __aeabi_memclr/inline stores. */
void *tc22_memset_impl(void *dst, int val, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n-- > 0U) {
        *d++ = (uint8_t)val;
    }
    return dst;
}

/* 0x0802BBEC: Standard strcpy. */
char *tc22_strcpy_impl(char *dst, const char *src)
{
    char *ret = dst;
    while ((*dst++ = *src++) != '\0') {
    }
    return ret;
}

/* 0x0802DE14: Standard strlen. */
uint32_t tc22_strlen(const char *s)
{
    const char *p = s;
    while (*p != '\0') {
        p++;
    }
    return (uint32_t)(p - s);
}

/* =========================================================================
 * Standalone Stack-Only sprintf (replaces newlib siprintf, adds %f support)
 * ========================================================================= */

static void tc22_fmt_emit_padded(char **out, const char *body, int len,
                                 char sign_ch, int width,
                                 int left_align, int zero_pad)
{
    int sign_len = (sign_ch != '\0') ? 1 : 0;
    int pad = width - (len + sign_len);
    if (pad < 0) {
        pad = 0;
    }

    if (!left_align && !zero_pad) {
        while (pad-- > 0) {
            *(*out)++ = ' ';
        }
    }
    if (sign_ch != '\0') {
        *(*out)++ = sign_ch;
    }
    if (!left_align && zero_pad) {
        while (pad-- > 0) {
            *(*out)++ = '0';
        }
    }
    for (int i = 0; i < len; i++) {
        *(*out)++ = body[i];
    }
    if (left_align) {
        while (pad-- > 0) {
            *(*out)++ = ' ';
        }
    }
}

static int tc22_fmt_u64(char *tmp, uint64_t v, unsigned int base, int upper)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char rev[24];
    int n = 0;
    if (v == 0ULL) {
        rev[n++] = '0';
    } else {
        while (v > 0ULL) {
            rev[n++] = digits[v % base];
            v /= base;
        }
    }
    for (int i = 0; i < n; i++) {
        tmp[i] = rev[n - 1 - i];
    }
    return n;
}

/* 0x0802A0D8: __2sprintf — Standalone Stack-Only sprintf (supports %d/%u/%x/%X/%c/%s/%f) */
int tc22_sprintf(char *buf, const char *fmt, ...)
{
    char *out = buf;
    va_list ap;
    va_start(ap, fmt);

    while (*fmt != '\0') {
        if (*fmt != '%') {
            *out++ = *fmt++;
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            *out++ = *fmt++;
            continue;
        }

        int left_align = 0;
        int zero_pad = 0;
        char plus_ch = '\0';
        for (;;) {
            if (*fmt == '-') {
                left_align = 1;
            } else if (*fmt == '0') {
                zero_pad = 1;
            } else if (*fmt == '+') {
                plus_ch = '+';
            } else if (*fmt == ' ') {
                if (plus_ch == '\0') {
                    plus_ch = ' ';
                }
            } else {
                break;
            }
            fmt++;
        }
        if (left_align) {
            zero_pad = 0;
        }

        int width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9') {
                prec = prec * 10 + (*fmt - '0');
                fmt++;
            }
        }

        int is_long = 0;
        if (*fmt == 'l') {
            is_long = 1;
            fmt++;
        }

        char spec = *fmt;
        if (spec == '\0') {
            break;
        }
        fmt++;

        if (spec == 'c') {
            char ch = (char)va_arg(ap, int);
            tc22_fmt_emit_padded(&out, &ch, 1, '\0', width, left_align, 0);
        } else if (spec == 's') {
            const char *s = va_arg(ap, const char *);
            if (s == (const char *)0) {
                s = "(null)";
            }
            int slen = 0;
            while (s[slen] != '\0' && (prec < 0 || slen < prec)) {
                slen++;
            }
            tc22_fmt_emit_padded(&out, s, slen, '\0', width, left_align, 0);
        } else if (spec == 'd' || spec == 'i' || spec == 'u' ||
                   spec == 'x' || spec == 'X') {
            char tmp[24];
            char sign_ch = '\0';
            uint64_t uv;
            unsigned int base = (spec == 'x' || spec == 'X') ? 16U : 10U;

            if (spec == 'd' || spec == 'i') {
                int32_t sv = is_long ? (int32_t)va_arg(ap, long)
                                     : (int32_t)va_arg(ap, int);
                if (sv < 0) {
                    sign_ch = '-';
                    uv = (uint64_t)(-(int64_t)sv);
                } else {
                    sign_ch = plus_ch;
                    uv = (uint64_t)(uint32_t)sv;
                }
            } else {
                uv = is_long ? (uint64_t)(uint32_t)va_arg(ap, unsigned long)
                             : (uint64_t)va_arg(ap, unsigned int);
            }

            int dlen = tc22_fmt_u64(tmp, uv, base, spec == 'X');
            if (prec > 0) {
                zero_pad = 0;
            }
            if (prec == 0 && uv == 0ULL) {
                dlen = 0;
            } else if (prec > dlen && prec <= (int)sizeof(tmp)) {
                int pad0 = prec - dlen;
                for (int i = dlen - 1; i >= 0; i--) {
                    tmp[i + pad0] = tmp[i];
                }
                for (int i = 0; i < pad0; i++) {
                    tmp[i] = '0';
                }
                dlen = prec;
            }
            tc22_fmt_emit_padded(&out, tmp, dlen, sign_ch, width, left_align, zero_pad);
        } else if (spec == 'f' || spec == 'F') {
            double d = va_arg(ap, double);
            uint64_t bits = 0ULL;
            tc22_memcpy_impl(&bits, &d, sizeof(bits));
            char sign_ch = ((bits >> 63) != 0ULL) ? '-' : plus_ch;
            uint32_t exp = (uint32_t)((bits >> 52) & 0x7FFULL);
            if (exp == 0x7FFU) {
                const char *sp_str = ((bits & 0x000FFFFFFFFFFFFFULL) != 0ULL) ? "nan" : "inf";
                tc22_fmt_emit_padded(&out, sp_str, 3, sign_ch, width, left_align, 0);
            } else {
                if (sign_ch == '-') {
                    d = -d;
                }
                int fprec = (prec < 0) ? 6 : ((prec > 9) ? 9 : prec);
                uint64_t p10 = 1ULL;
                for (int i = 0; i < fprec; i++) {
                    p10 *= 10ULL;
                }
                uint64_t scaled = (uint64_t)(d * (double)p10 + 0.5);
                uint64_t ip = scaled / p10;
                uint64_t fp = scaled % p10;

                char tmp[36];
                int n = tc22_fmt_u64(tmp, ip, 10U, 0);
                if (fprec > 0) {
                    tmp[n++] = '.';
                    char fbuf[12];
                    int fl = tc22_fmt_u64(fbuf, fp, 10U, 0);
                    for (int i = 0; i < fprec - fl; i++) {
                        tmp[n++] = '0';
                    }
                    for (int i = 0; i < fl; i++) {
                        tmp[n++] = fbuf[i];
                    }
                }
                tc22_fmt_emit_padded(&out, tmp, n, sign_ch, width, left_align, zero_pad);
            }
        } else {
            *out++ = '%';
            *out++ = spec;
        }
    }

    *out = '\0';
    va_end(ap);
    return (int)(out - buf);
}
