/* calc: a calculator in decimal (floating point), hexadecimal and binary.
 *
 * What you type is an expression, with the usual precedence and parentheses (missing closing
 * ones are added); its value shows under it as you type. = moves both into the history: tap
 * an entry to use its value again.
 *
 * DEC works in doubles (15 significant digits), with ^ (power), SQRT, % (a hundredth) and PI.
 * HEX and BIN work in integers of a word size of 8 to 64 bits, two's complement, wrapping as
 * a CPU does, with AND, OR, XOR, NOT, MOD, << and >> (logical). Under the value are its DEC,
 * HEX and BIN forms; tap one to copy it. Switching the base converts the value.
 *
 * A hardware keyboard works too: digits and A-F, + - * / ( ), ^ (power in DEC, XOR in HEX
 * and BIN), % (MOD in HEX and BIN), & | ~ < >, Enter or =, Backspace, Esc (clear), Tab (the
 * next base), Ctrl+C and Ctrl+V. The state is saved to a file. */
#include "capk.h"
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DEC, HEX, BIN };
static const char *const base_name[3] = { "DEC", "HEX", "BIN" };

#define EXPR_MAX 160
#define HIST_MAX 30

typedef struct { double d; int64_t i; } val;   /* d in DEC, i (sign-extended) in HEX and BIN */

typedef struct {
    int32_t base, bits;
    val v;
    char expr[EXPR_MAX];
} entry;

/* saved to calc.dat */
static struct {
    uint32_t magic;
    int32_t base, bits;                 /* bits: the word size of HEX and BIN */
    int32_t fresh;                      /* expr is the last result: a digit starts anew */
    char expr[EXPR_MAX];
    int32_t nhist;
    entry hist[HIST_MAX];               /* newest last */
} st;
#define MAGIC 0x43414c31u               /* "CAL1" */

static capk_app *app;
static const char *err;                 /* why the last = failed, until the next key */

static void save(void)
{
    if (capk_save(app, "calc.dat", &st, sizeof st)) LOGE("calc: cannot save");
}

/* ------------------------------------------------------------------ numbers */

static uint64_t mask_of(int bits) { return bits >= 64 ? ~0ULL : (1ULL << bits) - 1; }

/* the low `bits` bits of v, sign-extended */
static int64_t wrap(uint64_t v, int bits)
{
    uint64_t m = mask_of(bits);
    v &= m;
    if (bits < 64 && (v >> (bits - 1) & 1)) v |= ~m;
    return (int64_t)v;
}

static int digit_value(int c)
{
    return isdigit(c) ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int radix(int base) { return base == HEX ? 16 : base == BIN ? 2 : 10; }

#define COUNT(a) (sizeof (a) / sizeof *(a))

static void grouped(char *out, size_t n, const char *raw, int base);

/* v as text in `base`: raw (as it can be typed back) or grouped for reading (1,234.5 and
   FFFF FFFF). DEC gives 15 significant digits, exponents as 1E+20. */
static void format(char *out, size_t n, val v, int base, int bits, int group)
{
    char raw[80];
    if (base == DEC) {
        snprintf(raw, sizeof raw, "%.15g", v.d == 0 ? 0.0 : v.d);    /* no -0 */
        for (char *p = raw; *p; p++)
            if (*p == 'e') *p = 'E';
    } else {
        uint64_t u = (uint64_t)v.i & mask_of(bits);
        int k = 0;
        char rev[65];
        int shift = base == HEX ? 4 : 1;
        do { rev[k++] = "0123456789ABCDEF"[u & (base == HEX ? 15 : 1)]; u >>= shift; } while (u);
        while (base == BIN && k % 4) rev[k++] = '0';                 /* whole nibbles */
        for (int j = 0; j < k; j++) raw[j] = rev[k - 1 - j];
        raw[k] = 0;
    }
    if (!group) { snprintf(out, n, "%s", raw); return; }
    grouped(out, n, raw, base);
}

/* raw's digits before the point (and exponent) in groups: 3 with ',' in DEC, 4 with ' ' else */
static void grouped(char *out, size_t n, const char *raw, int base)
{
    const char *s = raw;
    size_t o = 0;
    if (*s == '-' && o + 1 < n) out[o++] = *s++;
    size_t run = strcspn(s, ".E");
    int every = base == DEC ? 3 : 4;
    char sep = base == DEC ? ',' : ' ';
    for (size_t j = 0; j < run && o + 2 < n; j++) {
        if (j && (run - j) % every == 0) out[o++] = sep;
        out[o++] = s[j];
    }
    snprintf(out + o, n - o, "%s", s + run);
}

/* v, in `from` with from_bits, as a value in `to` with `bits`; NULL, or why it cannot be.
   Between word sizes the digits stay: FF in 8 bits is FF in 16, not FFFF. */
static const char *convert(val v, int from, int from_bits, int to, int bits, val *out)
{
    val r = { 0, 0 };
    if (from == DEC && to != DEC) {
        if (!isfinite(v.d) || fabs(v.d) >= 9223372036854775807.0) return "TOO BIG";
        r.i = wrap((uint64_t)(int64_t)trunc(v.d), bits);     /* the fraction goes */
    } else if (from != DEC && to == DEC) {
        r.d = (double)v.i;
    } else if (to == DEC) {
        r.d = v.d;
    } else {
        r.i = wrap((uint64_t)v.i & mask_of(from_bits), bits);
    }
    *out = r;
    return NULL;
}

/* ------------------------------------------------------------------ the evaluator */

/* recursive descent: binary operators by the precedence in ops[] (OR loosest, then XOR,
   AND, << >>, + -, * / MOD), then
     unary: ("-" | "+" | "NOT") unary | power
     power: postfix ("^" unary)?       postfix: primary "%"*
     primary: number | "PI" | "(" or ")" | "SQRT(" or ")"      (")" may be missing at the end) */
static struct { const char *s; int base, bits; const char *err; } P;
enum { ADD, SUB, MUL, DIV, MOD, POW, AND, OR, XOR, SHL, SHR };

static void fail(const char *m) { if (!P.err) P.err = m; }

/* the token t next? Words must end there (OR is not the start of ORANGE) */
static int accept(const char *t)
{
    while (*P.s == ' ') P.s++;
    size_t n = strlen(t);
    if (strncmp(P.s, t, n)) return 0;
    if (isupper(t[n - 1]) && (isupper(P.s[n]) || isdigit(P.s[n]))) return 0;
    P.s += n;
    return 1;
}

/* a DEC value as a 64-bit integer, for the bitwise operators */
static int64_t whole(double d)
{
    if (d != floor(d) || fabs(d) >= 9223372036854775807.0) {
        fail("NEEDS WHOLE NUMBERS");
        return 0;
    }
    return (int64_t)d;
}

static int64_t int_op(int op, int64_t a, int64_t b, int bits)
{
    uint64_t x = (uint64_t)a, y = (uint64_t)b, r = 0;
    switch (op) {
    case ADD: r = x + y; break;
    case SUB: r = x - y; break;
    case MUL: r = x * y; break;
    case DIV:
    case MOD:
        if (!b) { fail("DIVIDE BY ZERO"); return 0; }
        if (b == -1) r = op == DIV ? 0 - x : 0;             /* INT64_MIN / -1 wraps */
        else r = (uint64_t)(op == DIV ? a / b : a % b);
        break;
    case POW:
        if (b < 0) { fail("NEGATIVE POWER"); return 0; }
        r = 1;
        for (; b; b >>= 1, x *= x)
            if (b & 1) r *= x;
        break;
    case AND: r = x & y; break;
    case OR: r = x | y; break;
    case XOR: r = x ^ y; break;
    case SHL: r = b < 0 || b >= bits ? 0 : x << b; break;
    case SHR: r = b < 0 || b >= bits ? 0 : (x & mask_of(bits)) >> b; break;
    }
    return wrap(r, bits);
}

static val binop(int op, val a, val b)
{
    val r = { 0, 0 };
    if (P.base != DEC) { r.i = int_op(op, a.i, b.i, P.bits); return r; }
    switch (op) {
    case ADD: r.d = a.d + b.d; break;
    case SUB: r.d = a.d - b.d; break;
    case MUL: r.d = a.d * b.d; break;
    case DIV: if (b.d == 0) fail("DIVIDE BY ZERO"); else r.d = a.d / b.d; break;
    case MOD: if (b.d == 0) fail("DIVIDE BY ZERO"); else r.d = fmod(a.d, b.d); break;
    case POW: r.d = pow(a.d, b.d); break;
    default: {
        int64_t x = whole(a.d), y = whole(b.d);
        r.d = P.err ? 0 : (double)int_op(op, x, y, 64);
    }
    }
    if (isnan(r.d)) fail("NOT A NUMBER");
    else if (isinf(r.d)) fail("TOO BIG");
    return r;
}

static val expr_or(void);
static val unary(void);

static val number(void)
{
    val v = { 0, 0 };
    while (*P.s == ' ') P.s++;
    const char *s = P.s;
    int digits = 0;
    if (P.base == DEC) {
        for (; isdigit(*s); s++) digits++;
        if (*s == '.')
            for (s++; isdigit(*s); s++) digits++;
        if (digits && *s == 'E') {
            const char *e = s + 1 + (s[1] == '+' || s[1] == '-');
            if (!isdigit(*e)) { fail("SYNTAX"); return v; }
            for (s = e; isdigit(*s); s++) {}
        }
        char buf[64];
        size_t n = (size_t)(s - P.s);
        if (!digits || n >= sizeof buf) { fail("SYNTAX"); return v; }
        memcpy(buf, P.s, n);
        buf[n] = 0;
        v.d = strtod(buf, NULL);
        if (isinf(v.d)) fail("TOO BIG");
    } else {
        int r = radix(P.base), d;
        uint64_t u = 0, m = mask_of(P.bits);
        for (; (d = digit_value(*s)) >= 0 && d < r; s++, digits++) {
            if (u > (m - (uint64_t)d) / (uint64_t)r) {
                static char msg[32];
                snprintf(msg, sizeof msg, "TOO BIG FOR %d BITS", P.bits);
                fail(msg);
                return v;
            }
            u = u * (uint64_t)r + (uint64_t)d;
        }
        if (!digits) { fail("SYNTAX"); return v; }
        v.i = wrap(u, P.bits);
    }
    P.s = s;
    return v;
}

/* after "(" or "SQRT(": the inside, and its ")" unless the expression ends first */
static val group(void)
{
    val v = expr_or();
    if (!accept(")") && *P.s) fail("SYNTAX");
    return v;
}

static val primary(void)
{
    val v = { 0, 0 };
    if (accept("(")) return group();
    if (accept("SQRT(")) {
        v = group();
        if (P.base != DEC) fail("SQRT NEEDS DEC");
        else if (v.d < 0) fail("SQRT OF A NEGATIVE");
        else v.d = sqrt(v.d);
        return v;
    }
    if (accept("PI")) {
        if (P.base != DEC) fail("PI NEEDS DEC");
        v.d = M_PI;
        return v;
    }
    return number();
}

static val postfix(void)
{
    val v = primary();
    while (accept("%")) {
        if (P.base != DEC) fail("% NEEDS DEC");
        v.d /= 100;
    }
    return v;
}

static val power(void)
{
    val v = postfix();
    if (accept("^")) v = binop(POW, v, unary());       /* right to left: 2^3^2 = 2^9 */
    return v;
}

static val unary(void)
{
    val v = { 0, 0 };
    if (accept("-")) {
        v = unary();
        if (P.base == DEC) v.d = -v.d;
        else v.i = wrap(0 - (uint64_t)v.i, P.bits);
        return v;
    }
    if (accept("+")) return unary();
    if (accept("NOT")) {
        v = unary();
        if (P.base == DEC) { int64_t x = whole(v.d); v.d = P.err ? 0 : (double)~x; }
        else v.i = wrap(~(uint64_t)v.i, P.bits);
        return v;
    }
    return power();
}

/* the binary operators, by precedence: 0 binds loosest */
static const struct { const char *tok; int code, prec; } ops[] = {
    { "OR", OR, 0 }, { "XOR", XOR, 1 }, { "AND", AND, 2 }, { "<<", SHL, 3 }, { ">>", SHR, 3 },
    { "+", ADD, 4 }, { "-", SUB, 4 }, { "*", MUL, 5 }, { "/", DIV, 5 }, { "MOD", MOD, 5 },
};

/* operands joined by the operators of precedence prec (left to right); past the last, unary */
static val binary(int prec)
{
    if (prec > 5) return unary();
    val v = binary(prec + 1);
    for (int more = 1; more && !P.err;) {
        more = 0;
        for (size_t k = 0; k < COUNT(ops); k++)
            if (ops[k].prec == prec && accept(ops[k].tok)) {
                v = binop(ops[k].code, v, binary(prec + 1));
                more = 1;
                break;
            }
    }
    return v;
}

static val expr_or(void) { return binary(0); }

/* s's value in base with bits: NULL, or what is wrong ("" if s is empty) */
static const char *eval(const char *s, int base, int bits, val *out)
{
    P.s = s;
    P.base = base;
    P.bits = bits;
    P.err = NULL;
    while (*P.s == ' ') P.s++;
    if (!*P.s) return "";
    val v = expr_or();
    while (*P.s == ' ') P.s++;
    if (*P.s) fail("SYNTAX");
    if (!P.err) *out = v;
    return P.err;
}

/* ------------------------------------------------------------------ editing */

/* the binary operators as they are written, words with spaces around them */
static const char *const binops[] = { " MOD ", " AND ", " OR ", " XOR ", " << ", " >> ",
                                      "+", "-", "*", "/", "^" };
/* what a value follows; the end of these takes no operator */
static const char *const openers[] = { "SQRT(", "(", "NOT " };

static int ends_with(const char *s, const char *t)
{
    size_t n = strlen(s), k = strlen(t);
    return n >= k && !memcmp(s + n - k, t, k);
}

/* the operator or opener s ends with, or NULL */
static const char *last_op(const char *s, int binary)
{
    const char *const *list = binary ? binops : openers;
    size_t n = binary ? COUNT(binops) : COUNT(openers);
    for (size_t k = 0; k < n; k++)
        if (ends_with(s, list[k])) return list[k];
    return NULL;
}

/* a character a number can have in the current base */
static int num_char(int c)
{
    if (st.base == DEC) return isdigit(c) || c == '.' || c == 'E';
    int d = digit_value(c);
    return d >= 0 && d < radix(st.base);
}

/* the expression's first n characters end in a value: an operator may follow */
static int ends_value(size_t n)
{
    if (!n) return 0;
    char c = st.expr[n - 1];
    if (c == ')' || c == '%' || (n >= 2 && !memcmp(st.expr + n - 2, "PI", 2))) return 1;
    if (st.base == DEC && c == 'E') return 0;           /* an exponent being typed */
    return c != ' ' && num_char(c);
}

static int value_end(void) { return ends_value(strlen(st.expr)); }

/* a value may start here: at the start, or after an operator or an opener */
static int expects_value(void)
{
    return !st.expr[0] || last_op(st.expr, 0) || last_op(st.expr, 1);
}

/* where the last operand starts: a number, PI, or a group with its SQRT; -1 if none */
static int operand_start(void)
{
    const char *s = st.expr;
    int i = (int)strlen(s);
    while (i > 0 && s[i - 1] == '%') i--;
    if (i > 0 && s[i - 1] == ')') {
        for (int depth = 0; i > 0; i--) {
            if (s[i - 1] == ')') depth++;
            if (s[i - 1] == '(' && --depth == 0) break;
        }
        if (i == 0) return -1;
        i--;                                            /* onto the "(" */
        if (i >= 4 && !memcmp(s + i - 4, "SQRT", 4)) i -= 4;
        return i;
    }
    if (i >= 2 && !memcmp(s + i - 2, "PI", 2)) return i - 2;
    int end = i;
    for (;;) {
        while (i > 0 && num_char(s[i - 1])) i--;
        /* DEC: 1E-5 is one number */
        if (st.base == DEC && i >= 3 && (s[i - 1] == '-' || s[i - 1] == '+') && s[i - 2] == 'E'
            && (isdigit(s[i - 3]) || s[i - 3] == '.')) { i -= 2; continue; }
        break;
    }
    return i < end ? i : -1;
}

static void insert(int at, const char *t)
{
    size_t n = strlen(st.expr), k = strlen(t);
    if (n + k >= EXPR_MAX) return;
    memmove(st.expr + at + k, st.expr + at, n - (size_t)at + 1);
    memcpy(st.expr + at, t, k);
}

static void append(const char *t) { insert((int)strlen(st.expr), t); }

static void cut(int at, size_t k)
{
    memmove(st.expr + at, st.expr + at + k, strlen(st.expr + at + k) + 1);
}

/* a digit starts a new expression after =, and a value after a value multiplies */
static void start_value(void)
{
    if (st.fresh) { st.expr[0] = 0; st.fresh = 0; }
    if (ends_with(st.expr, ")") || ends_with(st.expr, "%") || ends_with(st.expr, "PI"))
        append("*");
}

static void type_digit(char c)
{
    start_value();
    int k = operand_start();
    if (k >= 0 && !strcmp(st.expr + k, "0")) cut(k, 1);   /* not 05 */
    char t[2] = { c, 0 };
    append(t);
}

static void type_exponent(void)                  /* DEC: E after the digits of a number */
{
    int k = operand_start();
    if (st.base != DEC || st.fresh || k < 0 || strchr(st.expr + k, 'E')
        || !isdigit(st.expr[strlen(st.expr) - 1])) return;
    append("E");
}

static void type_point(void)
{
    if (st.base != DEC) return;
    start_value();
    int k = operand_start();
    if (k >= 0 && (strchr(st.expr + k, '.') || strchr(st.expr + k, 'E'))) return;
    append(k >= 0 ? "." : "0.");
}

static void type_op(const char *op)
{
    st.fresh = 0;
    size_t n = strlen(st.expr);
    int minus = !strcmp(op, "-");
    if (st.base == DEC && n && st.expr[n - 1] == 'E') {  /* the exponent's sign */
        if (minus || !strcmp(op, "+")) append(op);
        return;
    }
    if (value_end()) { append(op); return; }
    if (!n || last_op(st.expr, 0)) {                     /* only a minus starts a value */
        if (minus) append("-");
        return;
    }
    const char *last = last_op(st.expr, 1);
    if (!last) return;
    /* after an operator: a minus there is a sign, unless it follows + or -; else replace */
    if (minus && strcmp(last, "+") && strcmp(last, "-")) { append("-"); return; }
    if (minus && !strcmp(last, "-")) return;
    cut((int)(n - strlen(last)), strlen(last));
    const char *l2 = !strcmp(last, "-") ? last_op(st.expr, 1) : NULL;
    if (l2) cut((int)(strlen(st.expr) - strlen(l2)), strlen(l2));   /* that was a sign */
    if (value_end()) append(op);
}

static void type_open(const char *t)               /* "(", "SQRT(" or "PI" */
{
    start_value();
    if (value_end()) append("*");
    append(t);
}

static void type_close(void)
{
    int open = 0;
    for (const char *p = st.expr; *p; p++) open += (*p == '(') - (*p == ')');
    if (open > 0 && value_end()) { st.fresh = 0; append(")"); }
}

static void type_percent(void)
{
    if (st.base == DEC && value_end()) { st.fresh = 0; append("%"); }
}

/* +/-: the sign of the last operand */
static void negate(void)
{
    st.fresh = 0;
    int k = operand_start();
    size_t n = strlen(st.expr);
    if (k < 0) {                                    /* no operand yet: a sign for it */
        if (n && st.expr[n - 1] == '-' && !ends_value(n - 1)) st.expr[n - 1] = 0;  /* had one */
        else if (expects_value()) append("-");
        return;
    }
    /* a sign before it (not a minus between two values): take it away */
    if (k > 0 && st.expr[k - 1] == '-' && !ends_value((size_t)k - 1)) cut(k - 1, 1);
    else insert(k, "-");
}

/* NOT: on the last operand, or to come */
static void apply_not(void)
{
    if (st.base == DEC) return;
    st.fresh = 0;
    int k = operand_start();
    if (k < 0) {
        if (expects_value()) append("NOT ");
        return;
    }
    if (k >= 4 && !memcmp(st.expr + k - 4, "NOT ", 4)) cut(k - 4, 4);
    else insert(k, "NOT ");
}

/* DEL: the last operator or opener whole, PI whole, else one character */
static void backspace(void)
{
    st.fresh = 0;
    const char *t = last_op(st.expr, 1);
    if (!t) t = last_op(st.expr, 0);
    if (!t && ends_with(st.expr, "PI")) t = "PI";
    size_t n = strlen(st.expr), k = t ? strlen(t) : n > 0;
    st.expr[n - k] = 0;
}

static void clear(void)
{
    st.expr[0] = 0;
    st.fresh = 0;
}

static int plain(val v);

/* = : the value into the history, and in place of the expression */
static void equals(void)
{
    val v;
    const char *e = eval(st.expr, st.base, st.bits, &v);
    if (e) {
        if (*e) { err = e; LOGI("calc: %s: %s", st.expr, e); }
        return;
    }
    if (st.fresh || plain(v)) { st.fresh = 1; return; }  /* nothing was worked out */
    if (st.nhist == HIST_MAX) {
        memmove(st.hist, st.hist + 1, (HIST_MAX - 1) * sizeof *st.hist);
        st.nhist--;
    }
    entry *h = &st.hist[st.nhist++];
    h->base = st.base;
    h->bits = st.bits;
    h->v = v;
    snprintf(h->expr, sizeof h->expr, "%s", st.expr);
    char result[80];
    format(result, sizeof result, v, st.base, st.bits, 0);
    LOGI("calc: %s = %s", st.expr, result);
    snprintf(st.expr, sizeof st.expr, "%s", result);
    st.fresh = 1;
    save();
}

/* a value (from the history, or after a change of base) typed in, in the current base: it
   replaces a value at the end, or follows an operator */
static void use_value(val v, int from, int from_bits)
{
    err = NULL;
    val r;
    const char *e = convert(v, from, from_bits, st.base, st.bits, &r);
    if (e) { err = e; return; }
    char t[80];
    format(t, sizeof t, r, st.base, st.bits, 0);
    if (st.fresh || !st.expr[0] || value_end()) {
        snprintf(st.expr, sizeof st.expr, "%s", t);
        st.fresh = 1;
    } else {
        append(t);
    }
}

/* the base or word size changes: the current value is converted */
static void rebase(int base, int bits)
{
    err = NULL;
    val v;
    int ok = !eval(st.expr, st.base, st.bits, &v);
    int from = st.base, from_bits = st.bits;
    st.base = base;
    st.bits = bits;
    clear();
    if (ok) use_value(v, from, from_bits);
}

/* ------------------------------------------------------------------ the keys */

static const char *const dec_keys[5][5] = {
    { "AC", "(", ")", "DEL", "/" },
    { "7", "8", "9", "^", "*" },
    { "4", "5", "6", "SQRT", "-" },
    { "1", "2", "3", "%", "+" },
    { "+/-", "0", ".", "PI", "=" },
};
/* HEX and BIN; the word size key spans the last row's middle two cells */
static const char *const int_keys[7][5] = {
    { "AC", "(", ")", "DEL", "/" },
    { "D", "E", "F", "MOD", "*" },
    { "A", "B", "C", "AND", "-" },
    { "7", "8", "9", "OR", "+" },
    { "4", "5", "6", "XOR", "<<" },
    { "1", "2", "3", "NOT", ">>" },
    { "+/-", "0", "BITS", NULL, "=" },
};
static int rows(void) { return st.base == DEC ? 5 : 7; }

static const char *key_label(int r, int c)
{
    if (st.base == DEC) return dec_keys[r][c];
    const char *l = int_keys[r][c];
    if (l && !strcmp(l, "BITS")) {
        static char b[16];
        snprintf(b, sizeof b, "%d BIT", (int)st.bits);
        return b;
    }
    return l;
}

/* what a screen reader says for a sign, or NULL */
static const char *spoken(const char *l)
{
    static const char *const say[][2] = { { "AC", "Clear all" }, { "DEL", "Delete" }, { "(", "Left parenthesis" },
        { ")", "Right parenthesis" }, { "/", "Divided by" }, { "*", "Times" }, { "-", "Minus" }, { "+", "Plus" },
        { "^", "To the power of" }, { "SQRT", "Square root" }, { "%", "Percent" }, { "+/-", "Change the sign" },
        { ".", "Point" }, { "=", "Equals" }, { "<<", "Shift left" }, { ">>", "Shift right" }, { "MOD", "Modulo" } };
    for (size_t i = 0; i < sizeof say / sizeof *say; i++) if (!strcmp(l, say[i][0])) return say[i][1];
    return NULL;
}

/* a digit the base does not have: shown, but off */
static int key_off(const char *l)
{
    return l && !l[1] && digit_value(l[0]) >= radix(st.base);
}

static void press(const char *l)
{
    err = NULL;
    if (key_off(l)) return;
    if (!l[1] && digit_value(l[0]) >= 0) type_digit(l[0]);
    else if (!strcmp(l, "AC")) clear();
    else if (!strcmp(l, "DEL")) backspace();
    else if (!strcmp(l, "=")) equals();
    else if (!strcmp(l, "(")) type_open("(");
    else if (!strcmp(l, "SQRT")) type_open("SQRT(");
    else if (!strcmp(l, ")")) type_close();
    else if (!strcmp(l, ".")) type_point();
    else if (!strcmp(l, "%")) type_percent();
    else if (!strcmp(l, "PI")) { if (st.base == DEC) type_open("PI"); }
    else if (!strcmp(l, "+/-")) negate();
    else if (!strcmp(l, "NOT")) apply_not();
    else if (strstr(l, " BIT")) rebase(st.base, st.bits == 64 ? 8 : st.bits * 2);
    else
        for (size_t k = 0; k < COUNT(binops); k++) {    /* "+", or "AND" for " AND " */
            const char *b = binops[k];
            size_t n = strlen(l);
            if (!strcmp(b, l) || (b[0] == ' ' && !strncmp(b + 1, l, n) && !strcmp(b + 1 + n, " ")))
                type_op(b);
        }
}

/* a typed character, as the key it stands for */
static void type_char(int ch)
{
    ch = toupper(ch);
    int ints = st.base != DEC;
    char one[2] = { (char)ch, 0 };
    switch (ch) {
    case '^': press(ints ? "XOR" : "^"); return;
    case '%': press(ints ? "MOD" : "%"); return;
    case '&': press("AND"); return;
    case '|': press("OR"); return;
    case '~': press("NOT"); return;
    case '<': press("<<"); return;
    case '>': press(">>"); return;
    case ',': press("."); return;
    case 'P': press("PI"); return;
    case 'S': press("SQRT"); return;
    case 'E': if (!ints) { err = NULL; type_exponent(); return; } break;
    }
    if (strchr("0123456789ABCDEF+-*/().=", ch)) press(one);
}

/* ------------------------------------------------------------------ layout */

/* the colors, light and dark; INK is also the selected tab's, with BG on it */
typedef struct { uint32_t bg, ink, dim, key, digit, off, accent, red; } palette;
static const palette light = {
    RGB(246, 244, 238), RGB(30, 32, 40), RGB(130, 128, 122), RGB(221, 217, 206),
    RGB(255, 255, 255), RGB(196, 192, 182), RGB(50, 100, 170), RGB(200, 60, 40),
};
static const palette dark = {
    RGB(22, 22, 26), RGB(236, 234, 228), RGB(140, 138, 132), RGB(50, 50, 56),
    RGB(70, 70, 78), RGB(84, 84, 90), RGB(64, 116, 196), RGB(206, 70, 50),
};
static const palette *pal = &light;
#define BG (pal->bg)
#define INK (pal->ink)
#define DIM (pal->dim)
#define KEY (pal->key)
#define DIGIT (pal->digit)
#define OFF (pal->off)
#define ACCENT (pal->accent)
#define RED (pal->red)
#define WHITE RGB(255, 255, 255)

static int small(capk_app *a) { return capk_dp(a, 2.0f); }
static int mid(capk_app *a) { return capk_dp(a, 3.0f); }
static int big(capk_app *a) { return capk_dp(a, 4.5f); }
static int gap(capk_app *a) { return capk_dp(a, 6); }
static int line(int scale) { return CAPK_LINE * scale; }

typedef struct { capk_box tabs, theme, hist, expr, preview, conv, keys; } layout;

static layout lay(capk_app *a)
{
    layout L;
    int m = capk_dp(a, 12), g = gap(a);
    capk_box s = capk_safe(a), ar = { s.x + m, s.y + m / 2, s.w - 2 * m, s.h - m - m / 2 };
    int tab_h = capk_dp(a, 44), wide = ar.w > ar.h * 11 / 10;
    capk_box disp = ar;
    if (wide) {                                     /* keys on the right, the rest left */
        int kw = ar.w / 2 - g / 2;
        L.keys = (capk_box){ ar.x + ar.w - kw, ar.y, kw, ar.h };
        disp.w = ar.w - kw - g;
    } else {
        int kh = rows() * capk_dp(a, 96) + (rows() - 1) * g;    /* keys at most 96 dp high */
        if (kh > ar.h * 11 / 20) kh = ar.h * 11 / 20;
        L.keys = (capk_box){ ar.x, ar.y + ar.h - kh, ar.w, kh };
        disp.h = ar.h - kh - g;
    }
    int tw = CAPK_THEME_W * capk_dp(a, 2.5f) * 3 / 4;     /* the theme button, after the tabs */
    L.tabs = (capk_box){ disp.x, disp.y, disp.w - tw - g, tab_h };
    L.theme = (capk_box){ disp.x + disp.w - tw, disp.y, tw, tab_h };
    int conv_h = 4 * line(small(a)) + line(small(a)) / 2;
    int bottom = disp.y + disp.h;
    L.conv = (capk_box){ disp.x, bottom - conv_h, disp.w, conv_h };
    L.preview = (capk_box){ disp.x, L.conv.y - line(mid(a)) - g, disp.w, line(mid(a)) };
    int eh = 2 * line(big(a));
    L.expr = (capk_box){ disp.x, L.preview.y - eh - 2 * g, disp.w, eh };
    int top = L.tabs.y + L.tabs.h + g;
    L.hist = (capk_box){ disp.x, top, disp.w, L.expr.y - g - top };
    if (L.hist.h < 0) L.hist.h = 0;
    return L;
}

static capk_box key_box(capk_app *a, layout *L, int r, int c)
{
    int g = gap(a), n = rows();
    int h = (L->keys.h - (n - 1) * g) / n;
    capk_box row = { L->keys.x, L->keys.y + r * (h + g), L->keys.w, h };
    capk_box b = capk_cell(row, c, 5, g);
    if (st.base != DEC && r == 6 && c == 2) {        /* the word size: two cells */
        capk_box b2 = capk_cell(row, 3, 5, g);
        b.w = b2.x + b2.w - b.x;
    }
    return b;
}

static int hist_h(capk_app *a) { return 2 * line(small(a)) + gap(a); }

/* the k-th newest history entry, if it fits */
static int hist_box(capk_app *a, layout *L, int k, capk_box *b)
{
    int h = hist_h(a), y = L->hist.y + L->hist.h - (k + 1) * h;
    if (k >= st.nhist || y < L->hist.y) return 0;
    *b = (capk_box){ L->hist.x, y, L->hist.w, h };
    return 1;
}

/* the conversion rows: DEC, HEX, BIN; BIN takes two lines for more than 32 bits */
static capk_box conv_row(capk_app *a, layout *L, int i)
{
    int lh = line(small(a));
    return (capk_box){ L->conv.x, L->conv.y + i * lh + (i ? lh / 4 : 0), L->conv.w,
                       i == 2 ? 2 * lh : lh };
}

/* ------------------------------------------------------------------ drawing */

/* s right-aligned in b, the tail of it if it does not fit (with a < before) */
static void text_tail(capk_canvas *c, capk_box b, int scale, uint32_t color, const char *s)
{
    int room = (b.w + scale) / (6 * scale);
    size_t n = strlen(s);
    if ((int)n <= room || room < 2) { capk_text_right(c, b, scale, color, s); return; }
    char t[EXPR_MAX + 2];
    snprintf(t, sizeof t, "<%s", s + n - (size_t)(room - 1));
    capk_text_right(c, b, scale, color, t);
}

static void draw_expr(capk_app *a, capk_canvas *c, capk_box b)
{
    const char *s = st.expr[0] ? st.expr : "0";
    int sc = capk_text_fit(big(a), mid(a), b.w, s);
    /* lines of `per` characters (one, if it fits), the last ones that fit */
    int per = (b.w + sc) / (6 * sc), n = (int)strlen(s), lines = (n + per - 1) / per;
    int fits = b.h / line(sc);
    for (int i = lines > fits ? lines - fits : 0; i < lines; i++) {
        char t[EXPR_MAX];
        int len = n - i * per < per ? n - i * per : per;
        memcpy(t, s + i * per, (size_t)len);
        t[len] = 0;
        int y = b.y + b.h - (lines - i) * line(sc) + sc * 3;
        capk_text(c, b.x + b.w - capk_text_width(sc, t), y, sc, INK, t);
    }
}

/* v (in the current base) as a value in base i; 0 if it has none there: a fraction in HEX */
static int in_base(val v, int i, val *w)
{
    return !convert(v, st.base, st.bits, i, st.bits, w)
           && !(st.base == DEC && i != DEC && v.d != trunc(v.d));
}

static void draw_conv(capk_app *a, capk_canvas *c, layout *L, int have, val v)
{
    int sc = small(a), lw = 4 * 6 * sc;
    for (int i = 0; i < 3; i++) {
        capk_box r = conv_row(a, L, i);
        capk_text(c, r.x, r.y, sc, i == st.base ? ACCENT : DIM, base_name[i]);
        if (!have) continue;
        capk_box vb = { r.x + lw, r.y, r.w - lw, line(sc) };
        val w;
        char t[100];
        if (!in_base(v, i, &w)) {
            capk_text_right(c, vb, sc, DIM, "-");             /* not a whole number */
            continue;
        }
        format(t, sizeof t, w, i, st.bits, 1);
        if (i == DEC && st.base != DEC) {                 /* exact, not through a double */
            char raw[48];
            snprintf(raw, sizeof raw, "%lld", (long long)v.i);
            grouped(t, sizeof t, raw, DEC);
            if (v.i < 0) {                                /* and as unsigned */
                size_t n = strlen(t);
                uint64_t u = (uint64_t)v.i & mask_of(st.bits);
                snprintf(raw, sizeof raw, "%llu", (unsigned long long)u);
                snprintf(t + n, sizeof t - n, "  (");
                grouped(t + n + 3, sizeof t - n - 4, raw, DEC);
                strcat(t, ")");
            }
        }
        if (i == BIN && strlen(t) > 39) {                /* two lines: the high 32 bits first */
            size_t n = strlen(t);
            char hi[60];
            memcpy(hi, t, n - 40);
            hi[n - 40] = 0;
            capk_text_right(c, vb, capk_text_fit(sc, 1, vb.w, t + n - 39), INK, hi);
            vb.y += line(sc);
            capk_text_right(c, vb, capk_text_fit(sc, 1, vb.w, t + n - 39), INK, t + n - 39);
        } else {
            capk_text_right(c, vb, capk_text_fit(sc, 1, vb.w, t), INK, t);
        }
    }
}

/* the expression is just v, as it would be written: no need to show v again */
static int plain(val v)
{
    char t[80];
    format(t, sizeof t, v, st.base, st.bits, 0);
    return !strcmp(t, st.expr);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    pal = a->dark ? &dark : &light;
    layout L = lay(a);
    capk_clear(c, BG);
    int g = gap(a), ks = capk_dp(a, 2.5f);

    for (int i = 0; i < 3; i++) {
        static const char *const say[] = { "Decimal", "Hexadecimal", "Binary" };
        capk_button(c, capk_cell(L.tabs, i, 3, g), ks, i == st.base ? INK : KEY,
                    i == st.base ? BG : INK, base_name[i]);
        capk_access_is(i == st.base ? CAPK_CHOSEN : 0, say[i]);
    }
    capk_theme_button(c, a, L.theme, ks, KEY, INK);

    for (int k = 0; k < st.nhist; k++) {
        capk_box b;
        if (!hist_box(a, &L, k, &b)) break;
        const entry *h = &st.hist[st.nhist - 1 - k];
        char res[100];
        format(res + 2, sizeof res - 2, h->v, h->base, h->bits, 1);
        res[0] = '=';
        res[1] = ' ';
        capk_box l1 = { b.x, b.y, b.w, line(small(a)) }, l2 = l1;
        l2.y += line(small(a));
        char e[EXPR_MAX + 8];
        snprintf(e, sizeof e, "%s%s", h->base != st.base ? base_name[h->base] : "",
                 h->base != st.base ? ": " : "");
        size_t n = strlen(e);
        snprintf(e + n, sizeof e - n, "%s", h->expr);
        text_tail(c, l1, small(a), DIM, e);
        text_tail(c, l2, small(a), INK, res);
        capk_access(c, b, CAPK_BUTTON, NULL);
    }

    draw_expr(a, c, L.expr);
    val v;
    const char *e = eval(st.expr, st.base, st.bits, &v);
    static val shown;                                    /* the last value: kept while typing */
    static int have;
    if (!e) { shown = v; have = 1; }
    else if (!st.expr[0]) have = 0;
    if (err) {
        capk_text_right(c, L.preview, capk_text_fit(mid(a), 1, L.preview.w, err), RED, err);
    } else if (!e && !st.fresh && !plain(v)) {
        char t[100] = "= ";
        format(t + 2, sizeof t - 2, v, st.base, st.bits, 1);
        text_tail(c, L.preview, capk_text_fit(mid(a), small(a), L.preview.w, t), DIM, t);
    }
    capk_rect(c, L.conv.x, L.conv.y - g / 2, L.conv.w, capk_dp(a, 1), KEY);
    capk_access(c, L.preview, CAPK_TEXT, NULL);
    capk_access_is(CAPK_LIVE, NULL);
    draw_conv(a, c, &L, have, shown);

    for (int r = 0; r < rows(); r++)
        for (int col = 0; col < 5; col++) {
            const char *l = key_label(r, col);
            if (!l) continue;
            int digit = !l[1] && digit_value(l[0]) >= 0;
            uint32_t bg = !strcmp(l, "=") ? ACCENT : !strcmp(l, "AC") ? RED : digit ? DIGIT : KEY;
            uint32_t fg = !strcmp(l, "=") || !strcmp(l, "AC") ? WHITE : key_off(l) ? OFF : INK;
            capk_button(c, key_box(a, &L, r, col), ks, bg, fg, l);
            capk_access_is(0, spoken(l));
        }
}

/* ------------------------------------------------------------------ input */

static void copy(capk_app *a, const char *t)
{
    if (!t[0] || capk_clipboard_set(a, t)) return;
    char m[120];
    snprintf(m, sizeof m, "Copied %s", t);
    capk_toast(a, m);
}

static void paste(capk_app *a)
{
    char *s = capk_clipboard_get(a);
    if (!s) return;
    const char *p = s;
    if (st.base == HEX && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    for (; *p; p++)
        if (*p != ' ' && *p != '_') type_char((unsigned char)*p);
    free(s);
}

/* copy the value shown, as text in base i (raw) */
static void copy_value(capk_app *a, int i)
{
    val v, w;
    char t[80];
    if (eval(st.expr, st.base, st.bits, &v) || !in_base(v, i, &w)) return;
    format(t, sizeof t, w, i, st.bits, 0);
    copy(a, t);
}

static void tap(capk_app *a, float x, float y)
{
    layout L = lay(a);
    if (capk_inside(L.theme, x, y)) { capk_set_theme(a, a->theme + 1); return; }
    for (int i = 0; i < 3; i++)
        if (capk_inside(capk_cell(L.tabs, i, 3, gap(a)), x, y)) {
            if (i != st.base) rebase(i, st.bits);
            return;
        }
    for (int r = 0; r < rows(); r++)
        for (int col = 0; col < 5; col++) {
            const char *l = key_label(r, col);
            if (l && capk_inside(key_box(a, &L, r, col), x, y)) { press(l); return; }
        }
    for (int i = 0; i < 3; i++)
        if (capk_inside(conv_row(a, &L, i), x, y)) { copy_value(a, i); return; }
    if (capk_inside(L.expr, x, y) || capk_inside(L.preview, x, y)) {
        copy_value(a, st.base);
        return;
    }
    for (int k = 0; k < st.nhist; k++) {
        capk_box b;
        if (!hist_box(a, &L, k, &b)) break;
        if (capk_inside(b, x, y)) {
            const entry *h = &st.hist[st.nhist - 1 - k];
            use_value(h->v, h->base, h->bits);
            return;
        }
    }
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 0;
        int code = AKeyEvent_getKeyCode(e), meta = AKeyEvent_getMetaState(e);
        if (meta & AMETA_CTRL_ON) {
            if (code == AKEYCODE_C) copy_value(a, st.base);
            else if (code == AKEYCODE_V) paste(a);
            else return 0;
        } else if (code == AKEYCODE_ENTER || code == AKEYCODE_NUMPAD_ENTER) press("=");
        else if (code == AKEYCODE_DEL) press("DEL");
        else if (code == AKEYCODE_ESCAPE || code == AKEYCODE_FORWARD_DEL) press("AC");
        else if (code == AKEYCODE_TAB)                  /* Shift+Tab: the previous base */
            rebase((st.base + ((meta & AMETA_SHIFT_ON) ? 2 : 1)) % 3, st.bits);
        else {
            int ch = capk_key_char(a, e);
            if (ch <= ' ' || ch >= 127) return 0;
            type_char(ch);
        }
        capk_redraw(a);
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION
        || (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN)
        return 0;
    tap(a, AMotionEvent_getX(e, 0), AMotionEvent_getY(e, 0));
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ start */

static void on_life(int resumed)
{
    if (!resumed) save();
}

void app_init(capk_app *a)
{
    app = a;
    capk_on_lifecycle(on_life);
    capk_load_into(a, "calc.dat", &st, sizeof st);
    /* whatever the file held: values in range, strings ended */
    if (st.magic != MAGIC || st.base < DEC || st.base > BIN
        || (st.bits != 8 && st.bits != 16 && st.bits != 32 && st.bits != 64)
        || st.nhist < 0 || st.nhist > HIST_MAX) {
        memset(&st, 0, sizeof st);
        st.magic = MAGIC;
        st.bits = 64;
    }
    st.expr[EXPR_MAX - 1] = 0;
    for (int i = 0; i < st.nhist; i++) {
        entry *h = &st.hist[i];
        h->expr[EXPR_MAX - 1] = 0;
        if (h->base < DEC || h->base > BIN || h->bits < 8 || h->bits > 64) h->base = DEC;
    }
    LOGI("calc: %s, %d bits, %d in the history", base_name[st.base], (int)st.bits, (int)st.nhist);
}
