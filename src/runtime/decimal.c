/* ---- decimal ----
 * A decimal is c / 10^scale, negated if neg: c a 96-bit coefficient (three
 * 32-bit limbs, least significant first), scale 0-28 (C#'s decimal). + - *
 * are exact when the result fits; otherwise its last digits are rounded
 * half-up, and a result too large for 96 bits at scale 0 panics. Division
 * gives 28 significant digits (or scale 28), rounded half-up, without
 * trailing zeros. Wider intermediate values use gxr_big: 32-bit limbs, no
 * __int128, so every C compiler builds it. */
typedef struct { uint32_t c[3]; uint8_t scale, neg; } gxr_dec;
#define GXR_BIG 14
struct gxr_big { uint32_t d[GXR_BIG]; };
static void gxr_big_zero(struct gxr_big *b)
{
	memset(b, 0, sizeof *b);
}
static int gxr_big_is_zero(const struct gxr_big *b)
{
	int i;
	for (i = 0; i < GXR_BIG; i++)
		if (b->d[i])
			return 0;
	return 1;
}
static int gxr_big_fits96(const struct gxr_big *b)
{
	int i;
	for (i = 3; i < GXR_BIG; i++)
		if (b->d[i])
			return 0;
	return 1;
}
static int gxr_big_cmp(const struct gxr_big *a, const struct gxr_big *b)
{
	int i;
	for (i = GXR_BIG - 1; i >= 0; i--)
		if (a->d[i] != b->d[i])
			return a->d[i] < b->d[i] ? -1 : 1;
	return 0;
}
/* b = b * m + add; 1 if it overflowed */
static int gxr_big_muladd(struct gxr_big *b, uint32_t m, uint32_t add)
{
	uint64_t carry = add;
	int i;
	for (i = 0; i < GXR_BIG; i++) {
		uint64_t x = (uint64_t)b->d[i] * m + carry;
		b->d[i] = (uint32_t)x;
		carry = x >> 32;
	}
	return carry != 0;
}
static int gxr_big_mul_pow10(struct gxr_big *b, int k)
{
	int o = 0;
	for (; k >= 9; k -= 9)
		o |= gxr_big_muladd(b, 1000000000u, 0);
	while (k-- > 0)
		o |= gxr_big_muladd(b, 10u, 0);
	return o;
}
/* b /= m; the remainder */
static uint32_t gxr_big_divsmall(struct gxr_big *b, uint32_t m)
{
	uint64_t r = 0;
	int i;
	for (i = GXR_BIG - 1; i >= 0; i--) {
		uint64_t x = r << 32 | b->d[i];
		b->d[i] = (uint32_t)(x / m);
		r = x % m;
	}
	return (uint32_t)r;
}
static void gxr_big_add(struct gxr_big *a, const struct gxr_big *b)
{
	uint64_t carry = 0;
	int i;
	for (i = 0; i < GXR_BIG; i++) {
		uint64_t x = (uint64_t)a->d[i] + b->d[i] + carry;
		a->d[i] = (uint32_t)x;
		carry = x >> 32;
	}
}
/* a -= b, a >= b */
static void gxr_big_sub(struct gxr_big *a, const struct gxr_big *b)
{
	int64_t borrow = 0;
	int i;
	for (i = 0; i < GXR_BIG; i++) {
		int64_t x = (int64_t)a->d[i] - b->d[i] - borrow;
		borrow = x < 0;
		a->d[i] = (uint32_t)(x + (borrow ? (int64_t)1 << 32 : 0));
	}
}
static void gxr_big_mul(struct gxr_big *r, const struct gxr_big *a, const struct gxr_big *b)
{
	struct gxr_big x;
	int i, j;
	gxr_big_zero(&x);
	for (i = 0; i < GXR_BIG; i++) {
		uint64_t carry = 0;
		if (!a->d[i])
			continue;
		for (j = 0; i + j < GXR_BIG; j++) {
			uint64_t t = (uint64_t)a->d[i] * b->d[j] + x.d[i + j] + carry;
			x.d[i + j] = (uint32_t)t;
			carry = t >> 32;
		}
	}
	*r = x;
}
static int gxr_big_bits(const struct gxr_big *b)
{
	int i, n;
	for (i = GXR_BIG - 1; i >= 0; i--)
		if (b->d[i])
			for (n = 31; n >= 0; n--)
				if (b->d[i] >> n & 1)
					return i * 32 + n + 1;
	return 0;
}
/* q = a / b, r = a % b (b not zero): shift and subtract */
static void gxr_big_divmod(const struct gxr_big *a, const struct gxr_big *b, struct gxr_big *q, struct gxr_big *r)
{
	int i, n = gxr_big_bits(a);
	gxr_big_zero(q);
	gxr_big_zero(r);
	for (i = n - 1; i >= 0; i--) {
		gxr_big_muladd(r, 2u, a->d[i / 32] >> (i % 32) & 1);
		if (gxr_big_cmp(r, b) >= 0) {
			gxr_big_sub(r, b);
			q->d[i / 32] |= (uint32_t)1 << (i % 32);
		}
	}
}
static void gxr_big_of(struct gxr_big *b, gxr_dec d)
{
	gxr_big_zero(b);
	b->d[0] = d.c[0];
	b->d[1] = d.c[1];
	b->d[2] = d.c[2];
}
/* the decimal c / 10^scale (neg) into *d: digits beyond scale 28 or 96 bits
 * are rounded off half-up; 0 if it is too large even at scale 0 */
static int gxr_dec_fit(struct gxr_big c, int scale, int neg, gxr_dec *d)
{
	uint32_t dropped = 0;
	int cut = 0;
	while (scale > 28 || !gxr_big_fits96(&c)) {
		if (scale == 0)
			return 0;
		dropped = gxr_big_divsmall(&c, 10u);
		scale--;
		cut = 1;
	}
	if (cut && dropped >= 5) {
		gxr_big_muladd(&c, 1u, 1u);
		if (!gxr_big_fits96(&c)) { /* 99...9 + 1: one digit fewer */
			if (scale == 0)
				return 0;
			gxr_big_divsmall(&c, 10u);
			scale--;
		}
	}
	d->c[0] = c.d[0];
	d->c[1] = c.d[1];
	d->c[2] = c.d[2];
	d->scale = (uint8_t)scale;
	d->neg = (uint8_t)(neg && !gxr_big_is_zero(&c));
	return 1;
}
/* the same, panicking when it doesn't fit */
static gxr_dec gxr_dec_make(struct gxr_big c, int scale, int neg, int line)
{
	gxr_dec d;
	if (!gxr_dec_fit(c, scale, neg, &d))
		gxr_panic(line, "decimal overflow");
	return d;
}
static gxr_dec gxr_dec_from_u64(uint64_t v, int neg)
{
	gxr_dec d;
	d.c[0] = (uint32_t)v;
	d.c[1] = (uint32_t)(v >> 32);
	d.c[2] = 0;
	d.scale = 0;
	d.neg = (uint8_t)(neg && v);
	return d;
}
static gxr_dec gxr_dec_from_i64(int64_t v)
{
	return v < 0 ? gxr_dec_from_u64((uint64_t)0 - (uint64_t)v, 1) : gxr_dec_from_u64((uint64_t)v, 0);
}
/* a and b with the same scale (the larger), as big integers */
static int gxr_dec_align(gxr_dec a, gxr_dec b, struct gxr_big *x, struct gxr_big *y)
{
	int s = a.scale > b.scale ? a.scale : b.scale;
	gxr_big_of(x, a);
	gxr_big_of(y, b);
	gxr_big_mul_pow10(x, s - a.scale);
	gxr_big_mul_pow10(y, s - b.scale);
	return s;
}
static int gxr_dec_cmp(gxr_dec a, gxr_dec b)
{
	struct gxr_big x, y;
	int c;
	if (a.neg != b.neg)
		return a.neg ? -1 : 1;
	gxr_dec_align(a, b, &x, &y);
	c = gxr_big_cmp(&x, &y);
	return a.neg ? -c : c;
}
static gxr_dec gxr_dec_addsub(gxr_dec a, gxr_dec b, int sub, int line)
{
	struct gxr_big x, y;
	int s = gxr_dec_align(a, b, &x, &y), bneg = b.neg ^ sub;
	if (a.neg == bneg) {
		gxr_big_add(&x, &y);
		return gxr_dec_make(x, s, a.neg, line);
	}
	if (gxr_big_cmp(&x, &y) >= 0) {
		gxr_big_sub(&x, &y);
		return gxr_dec_make(x, s, a.neg, line);
	}
	gxr_big_sub(&y, &x);
	return gxr_dec_make(y, s, bneg, line);
}
static gxr_dec gxr_dec_add(gxr_dec a, gxr_dec b, int line)
{
	return gxr_dec_addsub(a, b, 0, line);
}
static gxr_dec gxr_dec_sub(gxr_dec a, gxr_dec b, int line)
{
	return gxr_dec_addsub(a, b, 1, line);
}
static gxr_dec gxr_dec_mul(gxr_dec a, gxr_dec b, int line)
{
	struct gxr_big x, y;
	gxr_big_of(&x, a);
	gxr_big_of(&y, b);
	gxr_big_mul(&x, &x, &y);
	return gxr_dec_make(x, a.scale + b.scale, a.neg != b.neg, line);
}
static gxr_dec gxr_dec_neg(gxr_dec a)
{
	a.neg = (uint8_t)(!a.neg && (a.c[0] || a.c[1] || a.c[2]));
	return a;
}
static gxr_dec gxr_decm_abs(gxr_dec a, int line)
{
	(void)line;
	a.neg = 0;
	return a;
}
static int gxr_dec_digits(const struct gxr_big *b)
{
	struct gxr_big t = *b;
	int n = 0;
	while (!gxr_big_is_zero(&t)) {
		gxr_big_divsmall(&t, 10u);
		n++;
	}
	return n;
}
/* a / b at the given scale, rounded half-up (mode 0) or half-even (1) or
 * truncated (2) */
static gxr_dec gxr_dec_quot(gxr_dec a, gxr_dec b, int scale, int mode, int line)
{
	struct gxr_big n, d, q, r, twice;
	int c;
	gxr_big_of(&d, b);
	if (gxr_big_is_zero(&d))
		gxr_panic(line, "decimal division by zero");
	/* a.c / 10^a.scale / (b.c / 10^b.scale) * 10^scale */
	gxr_big_of(&n, a);
	if (b.scale + scale >= a.scale) {
		if (gxr_big_mul_pow10(&n, b.scale + scale - a.scale))
			gxr_panic(line, "decimal overflow");
	} else {
		gxr_big_mul_pow10(&d, a.scale - b.scale - scale);
	}
	gxr_big_divmod(&n, &d, &q, &r);
	twice = r;
	gxr_big_muladd(&twice, 2u, 0);
	c = gxr_big_cmp(&twice, &d);
	if (!gxr_big_is_zero(&r) && mode != 2 && (c > 0 || (c == 0 && (mode == 0 || (q.d[0] & 1)))))
		gxr_big_muladd(&q, 1u, 1u);
	if (!gxr_big_fits96(&q))
		gxr_panic(line, "decimal overflow");
	return gxr_dec_make(q, scale, a.neg != b.neg, line);
}
/* without trailing zeros in the fraction */
static gxr_dec gxr_dec_strip(gxr_dec d)
{
	struct gxr_big c, t;
	gxr_big_of(&c, d);
	while (d.scale > 0) {
		t = c;
		if (gxr_big_divsmall(&t, 10u))
			break;
		c = t;
		d.scale--;
	}
	d.c[0] = c.d[0];
	d.c[1] = c.d[1];
	d.c[2] = c.d[2];
	return d;
}
/* a / b: 28 significant digits (at most scale 28), half-up, no trailing zeros */
static gxr_dec gxr_dec_div(gxr_dec a, gxr_dec b, int line)
{
	gxr_dec q = gxr_dec_quot(a, b, 0, 2, line); /* the integer part, for its digits */
	struct gxr_big i;
	int scale;
	gxr_big_of(&i, q);
	scale = 28 - gxr_dec_digits(&i);
	if (scale < 0)
		scale = 0;
	q = gxr_dec_quot(a, b, scale, 0, line);
	gxr_big_of(&i, q);
	if (gxr_dec_digits(&i) > 28 && scale > 0) /* rounding carried into a 29th digit */
		q = gxr_dec_quot(a, b, scale - 1, 0, line);
	return gxr_dec_strip(q);
}
/* a.div(b, scale): a / b at scale, rounded half-up */
static gxr_dec gxr_decm_div(gxr_dec a, gxr_dec b, int64_t scale, int line)
{
	if (scale < 0 || scale > 28)
		gxr_panic(line, "a decimal's scale is 0 to 28");
	return gxr_dec_quot(a, b, (int)scale, 0, line);
}
/* d at a smaller scale: rounded half-up (mode 0), half-even (1) or
 * truncated (2); a larger one leaves d as it is */
static gxr_dec gxr_dec_rescale(gxr_dec d, int64_t scale, int mode, int line)
{
	if (scale < 0 || scale > 28)
		gxr_panic(line, "a decimal's scale is 0 to 28");
	if (scale >= d.scale)
		return d;
	return gxr_dec_quot(d, gxr_dec_from_u64(1, 0), (int)scale, mode, line);
}
static gxr_dec gxr_decm_round(gxr_dec d, int64_t scale, int line)
{
	return gxr_dec_rescale(d, scale, 0, line);
}
static gxr_dec gxr_decm_round_even(gxr_dec d, int64_t scale, int line)
{
	return gxr_dec_rescale(d, scale, 1, line);
}
static gxr_dec gxr_decm_trunc(gxr_dec d, int64_t scale, int line)
{
	return gxr_dec_rescale(d, scale, 2, line);
}
static int32_t gxr_decm_scale(gxr_dec d, int line)
{
	(void)line;
	return d.scale;
}
/* the digits of d, with its scale: "-12.50" (buf: at least 64 bytes) */
static size_t gxr_dec_text(gxr_dec d, char *buf)
{
	char digits[40];
	struct gxr_big c;
	size_t n = 0, k = 0, i;
	gxr_big_of(&c, d);
	do
		digits[n++] = (char)('0' + gxr_big_divsmall(&c, 10u));
	while (!gxr_big_is_zero(&c));
	while (n <= d.scale) /* 0.05: zeros before the digits */
		digits[n++] = '0';
	if (d.neg)
		buf[k++] = '-';
	for (i = n; i-- > 0;) {
		buf[k++] = digits[i];
		if (i == d.scale && i > 0)
			buf[k++] = '.';
	}
	buf[k] = '\0';
	return k;
}
static gxr_str gxr_fmt_dec(gxr_dec d, int line)
{
	char buf[64];
	size_t n = gxr_dec_text(d, buf);
	char *p = gxr_alloc(n + 1, line);
	memcpy(p, buf, n + 1);
	return (gxr_str){ p, n };
}
/* ${d:.prec}: rounded half-up to prec places, padded with zeros (in the
 * text: a 28-digit integer still prints with its two places) */
static gxr_str gxr_fmt_dec_fixed(gxr_dec d, int prec, int line)
{
	char buf[96];
	size_t n;
	int z;
	char *p;
	if (prec > 28)
		prec = 28;
	d = gxr_decm_round(d, prec, line);
	n = gxr_dec_text(d, buf);
	if (d.scale < prec && d.scale == 0)
		buf[n++] = '.';
	for (z = d.scale; z < prec; z++)
		buf[n++] = '0';
	p = gxr_alloc(n + 1, line);
	memcpy(p, buf, n);
	p[n] = '\0';
	return (gxr_str){ p, n };
}
/* text to a decimal: [-+]digits[.digits][e[-+]digits]; 0 if it isn't one,
 * or is too large */
static int gxr_dec_parse(const char *s, size_t len, gxr_dec *out, int line)
{
	struct gxr_big c;
	size_t i = 0;
	int neg = 0, scale = 0, digits = 0, exp = 0, eneg = 0, edigits = 0, sig = 0, e = 0;
	uint32_t first_dropped = 0;
	int dropped = 0;
	gxr_big_zero(&c);
	if (i < len && (s[i] == '-' || s[i] == '+'))
		neg = s[i++] == '-';
	for (; i < len && s[i] >= '0' && s[i] <= '9'; i++, digits++)
		if (sig || s[i] != '0') {
			if (sig < 29) {
				gxr_big_muladd(&c, 10u, (uint32_t)(s[i] - '0'));
				sig++;
			} else { /* integer digits beyond 29: keep the magnitude */
				if (!dropped++)
					first_dropped = (uint32_t)(s[i] - '0');
				exp++;
			}
		}
	if (i < len && s[i] == '.') {
		for (i++; i < len && s[i] >= '0' && s[i] <= '9'; i++, digits++) {
			if (sig < 29) {
				gxr_big_muladd(&c, 10u, (uint32_t)(s[i] - '0'));
				if (sig || s[i] != '0')
					sig++;
				scale++;
			} else if (!dropped++) {
				first_dropped = (uint32_t)(s[i] - '0');
			}
		}
	}
	if (!digits)
		return 0;
	if (i < len && (s[i] == 'e' || s[i] == 'E')) {
		i++;
		if (i < len && (s[i] == '-' || s[i] == '+'))
			eneg = s[i++] == '-';
		for (; i < len && s[i] >= '0' && s[i] <= '9'; i++, edigits++)
			if (e < 100000)
				e = e * 10 + (s[i] - '0');
		if (!edigits)
			return 0;
		exp += eneg ? -e : e;
	}
	if (i != len)
		return 0;
	if (dropped && first_dropped >= 5)
		gxr_big_muladd(&c, 1u, 1u);
	(void)line;
	scale -= exp;
	if (scale < 0) {
		if (scale < -60 || gxr_big_mul_pow10(&c, -scale))
			return 0; /* too large */
		scale = 0;
	}
	while (scale > 60) { /* far below the last digit kept: zero */
		gxr_big_divsmall(&c, 10u);
		scale--;
	}
	return gxr_dec_fit(c, scale, neg, out);
}
static gxr_dec gxr_dec_from_f64(double x, int line)
{
	gxr_dec d;
	gxr_str s;
	if (x != x || x > 1e30 || x < -1e30)
		gxr_panic(line, "float to decimal conversion out of range");
	s = gxr_fmt_f64(x, line); /* the shortest text that round-trips */
	if (!gxr_dec_parse(s.ptr, s.len, &d, line))
		gxr_panic(line, "float to decimal conversion out of range");
	return d;
}
static double gxr_dec_to_f64(gxr_dec d)
{
	char buf[64];
	gxr_dec_text(d, buf);
	return strtod(buf, NULL);
}
/* the integer part (towards zero), which must lie in [lo, hi] */
static int64_t gxr_dec_to_int(gxr_dec d, int64_t lo, int64_t hi, int line)
{
	struct gxr_big c;
	uint64_t v;
	int s = d.scale;
	gxr_big_of(&c, d);
	while (s-- > 0)
		gxr_big_divsmall(&c, 10u);
	if (c.d[2] || c.d[3])
		gxr_panic(line, "decimal to integer conversion out of range");
	v = (uint64_t)c.d[1] << 32 | c.d[0];
	if (d.neg ? v > (uint64_t)0 - (uint64_t)lo : v > (uint64_t)hi)
		gxr_panic(line, "decimal to integer conversion out of range");
	return d.neg ? (int64_t)((uint64_t)0 - v) : (int64_t)v;
}
static uint64_t gxr_dec_to_u64(gxr_dec d, uint64_t hi, int line)
{
	struct gxr_big c;
	uint64_t v;
	int s = d.scale;
	gxr_big_of(&c, d);
	while (s-- > 0)
		gxr_big_divsmall(&c, 10u);
	v = (uint64_t)c.d[1] << 32 | c.d[0];
	if (c.d[2] || (d.neg && v) || v > hi)
		gxr_panic(line, "decimal to integer conversion out of range");
	return v;
}
/* equal decimals ("1.0", "1.00") the same: for hashing */
static gxr_dec gxr_dec_key(gxr_dec d)
{
	return gxr_dec_strip(d);
}
