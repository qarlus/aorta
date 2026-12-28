// Sums typed into Start: "12*7", "(3+4)/2", "15% of 80", "2^10".
#include "bar_win.h"
#include <math.h>
#include <stdio.h>

typedef struct { const char *p; int deep, ops; bool bad; } In;
static double sum(In *in);
static void skip(In *in) { while (*in->p == ' ') in->p++; }
static bool take(In *in, const char *s) {
    skip(in);
    size_t n = strlen(s);
    if (_strnicmp(in->p, s, n) != 0) return false;
    in->p += n;
    return true;
}
static double one(In *in) {
    skip(in);
    if (++in->deep > 60) { in->bad = true; return 0; }
    double v = 0;
    if (take(in, "-")) v = -one(in);
    else if (take(in, "+")) v = one(in);
    else if (take(in, "(")) { v = sum(in); if (!take(in, ")")) { skip(in); if (*in->p) in->bad = true; } }
    else {
        double part = 0;
        bool any = false;
        while ((*in->p >= '0' && *in->p <= '9') || (*in->p == ',' && any && in->p[1] >= '0' && in->p[1] <= '9' && in->p[2] && in->p[3])) { if (*in->p != ',') v = v * 10 + (*in->p - '0'); any = true; in->p++; }
        if (*in->p == '.') for (in->p++, part = 0.1; *in->p >= '0' && *in->p <= '9'; in->p++, part /= 10) { v += (*in->p - '0') * part; any = true; }
        in->bad |= !any;
    }
    in->deep--;
    return v;
}
static double power(In *in) {
    double v = one(in);
    while (take(in, "%")) { v /= 100; in->ops++; }
    if (take(in, "^")) { in->ops++; v = pow(v, power(in)); }
    return v;
}
static double product(In *in) {
    double v = power(in);
    for (;;) {
        if (take(in, "*") || take(in, "\xC3\x97") || take(in, "x") || take(in, "of ")) v *= power(in);
        else if (take(in, "/") || take(in, "\xC3\xB7")) v /= power(in);
        else return v;
        in->ops++;
    }
}
static double sum(In *in) {
    double v = product(in);
    for (;;) {
        if (take(in, "+")) v += product(in);
        else if (take(in, "-")) v -= product(in);
        else return v;
        in->ops++;
    }
}
// The answer as text, or nothing when it isn't a sum.
size_t bar_sum(const uint8_t *text, size_t len, uint8_t *out, size_t cap) {
    char t[128];
    if (len == 0 || len >= sizeof t || cap < 40) return 0;
    memcpy(t, text, len);
    t[len] = 0;
    In in = { .p = t };
    double v = sum(&in);
    skip(&in);
    if (in.bad || *in.p || !in.ops || !isfinite(v)) return 0;
    if (fabs(v) < 1e-12) v = 0;
    int n = sprintf_s((char *)out, cap, fabs(v) < 1e15 && v == floor(v) ? "%.0f" : "%.10g", v);
    return n > 0 ? (size_t)n : 0;
}
