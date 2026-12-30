/* book: the order book of tests/book in C, as a C programmer would write
 * it: orders and price levels in growable arrays, linked by index, freed
 * slots on free lists; each order's owner a strdup'd string, freed with the
 * order; a hash table (open addressing, backward-shift deletion) from order
 * id to order; per side a treap of levels by price, with the priorities and
 * the rules of book.go, so that every trade and the summary agree.
 *
 *   book [-q] < messages      (tests/book/gen.gx's format)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	long id, price, qty;
	int buy;
	char *owner;
	int prev, next, level; /* indexes; 0: none (slot 0 is never used) */
} Order;

typedef struct {
	long price, qty, count;
	int head, tail, left, right; /* free: head is the next free slot */
	uint64_t prio;
} Level;

static Order *orders;
static Level *levels;
static int norders = 1, cap_orders, free_order;
static int nlevels = 1, cap_levels, free_level;
static int bids, asks, nbids, nasks, live;
static uint64_t rng = 2463534242u, hash = 14695981039346656037u;
static long trades, volume, selfs, cancels, misses;
static int quiet;

static void *grow(void *p, int *cap, size_t size)
{
	*cap = *cap ? *cap * 2 : 1024;
	p = realloc(p, (size_t)*cap * size);
	if (!p) {
		perror("book");
		exit(1);
	}
	return p;
}

/* ids: open addressing on id, value an order index (0: empty) */
static long *ids_key;
static int *ids_val;
static size_t ids_cap, ids_n;

static size_t ids_slot(long id)
{
	uint64_t x = (uint64_t)id * 0x9e3779b97f4a7c15u;

	return (size_t)(x >> 32) & (ids_cap - 1);
}

static void ids_put(long id, int v)
{
	size_t i;

	if (2 * (ids_n + 1) > ids_cap) {
		long *k = ids_key;
		int *w = ids_val;
		size_t old = ids_cap, j;

		ids_cap = ids_cap ? ids_cap * 2 : 1024;
		ids_key = malloc(ids_cap * sizeof *ids_key);
		ids_val = calloc(ids_cap, sizeof *ids_val);
		if (!ids_key || !ids_val) {
			perror("book");
			exit(1);
		}
		ids_n = 0;
		for (j = 0; j < old; j++)
			if (w[j])
				ids_put(k[j], w[j]);
		free(k);
		free(w);
	}
	for (i = ids_slot(id); ids_val[i] && ids_key[i] != id; i = (i + 1) & (ids_cap - 1)) {
	}
	if (!ids_val[i])
		ids_n++;
	ids_key[i] = id;
	ids_val[i] = v;
}

static int ids_get(long id)
{
	size_t i;

	if (!ids_cap)
		return 0;
	for (i = ids_slot(id); ids_val[i]; i = (i + 1) & (ids_cap - 1))
		if (ids_key[i] == id)
			return ids_val[i];
	return 0;
}

static void ids_delete(long id)
{
	size_t i = ids_slot(id), j, h;

	while (ids_val[i] && ids_key[i] != id)
		i = (i + 1) & (ids_cap - 1);
	if (!ids_val[i])
		return;
	ids_val[i] = 0;
	ids_n--;
	/* backward shift: entries after the hole that may move into it */
	for (j = (i + 1) & (ids_cap - 1); ids_val[j]; j = (j + 1) & (ids_cap - 1)) {
		h = ids_slot(ids_key[j]);
		if ((j > i && (h <= i || h > j)) || (j < i && h <= i && h > j)) {
			ids_key[i] = ids_key[j];
			ids_val[i] = ids_val[j];
			ids_val[j] = 0;
			i = j;
		}
	}
}

static uint64_t prio(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return rng;
}

static int new_level(long price)
{
	int l = free_level;

	if (l) {
		free_level = levels[l].head;
	} else {
		if (nlevels >= cap_levels)
			levels = grow(levels, &cap_levels, sizeof *levels);
		l = nlevels++;
	}
	levels[l] = (Level){ .price = price, .prio = prio() };
	return l;
}

static int new_order(void)
{
	int o = free_order;

	if (o) {
		free_order = orders[o].next;
	} else {
		if (norders >= cap_orders)
			orders = grow(orders, &cap_orders, sizeof *orders);
		o = norders++;
	}
	return o;
}

static int find(int n, long price)
{
	while (n && levels[n].price != price)
		n = price < levels[n].price ? levels[n].left : levels[n].right;
	return n;
}

static int lowest(int n)
{
	while (n && levels[n].left)
		n = levels[n].left;
	return n;
}

static int highest(int n)
{
	while (n && levels[n].right)
		n = levels[n].right;
	return n;
}

static int insert(int r, int n)
{
	if (!r)
		return n;
	if (levels[n].price < levels[r].price) {
		int l = insert(levels[r].left, n);

		levels[r].left = l;
		if (levels[l].prio > levels[r].prio) {
			levels[r].left = levels[l].right;
			levels[l].right = r;
			return l;
		}
	} else {
		int g = insert(levels[r].right, n);

		levels[r].right = g;
		if (levels[g].prio > levels[r].prio) {
			levels[r].right = levels[g].left;
			levels[g].left = r;
			return g;
		}
	}
	return r;
}

static int merge(int a, int b)
{
	if (!a)
		return b;
	if (!b)
		return a;
	if (levels[a].prio > levels[b].prio) {
		levels[a].right = merge(levels[a].right, b);
		return a;
	}
	levels[b].left = merge(a, levels[b].left);
	return b;
}

static int remove_level(int r, long price)
{
	if (!r)
		return 0;
	if (price < levels[r].price) {
		levels[r].left = remove_level(levels[r].left, price);
		return r;
	}
	if (price > levels[r].price) {
		levels[r].right = remove_level(levels[r].right, price);
		return r;
	}
	return merge(levels[r].left, levels[r].right);
}

static void unlink_order(int o)
{
	Order *x = &orders[o];
	int l = x->level;

	if (!x->prev)
		levels[l].head = x->next;
	else
		orders[x->prev].next = x->next;
	if (!x->next)
		levels[l].tail = x->prev;
	else
		orders[x->next].prev = x->prev;
	levels[l].qty -= x->qty;
	levels[l].count--;
	ids_delete(x->id);
	live--;
	if (!levels[l].count) {
		if (x->buy) {
			bids = remove_level(bids, levels[l].price);
			nbids--;
		} else {
			asks = remove_level(asks, levels[l].price);
			nasks--;
		}
		levels[l].head = free_level;
		free_level = l;
	}
	free(x->owner);
	x->next = free_order;
	free_order = o;
}

static void rest(long id, int buy, long price, long qty, const char *owner, size_t len)
{
	int l = find(buy ? bids : asks, price), o;

	if (!l) {
		l = new_level(price);
		if (buy) {
			bids = insert(bids, l);
			nbids++;
		} else {
			asks = insert(asks, l);
			nasks++;
		}
	}
	o = new_order();
	orders[o] = (Order){ .id = id, .buy = buy, .price = price, .qty = qty, .prev = levels[l].tail, .level = l };
	orders[o].owner = malloc(len + 1);
	if (!orders[o].owner) {
		perror("book");
		exit(1);
	}
	memcpy(orders[o].owner, owner, len);
	orders[o].owner[len] = '\0';
	if (levels[l].tail)
		orders[levels[l].tail].next = o;
	else
		levels[l].head = o;
	levels[l].tail = o;
	levels[l].qty += qty;
	levels[l].count++;
	ids_put(id, o);
	live++;
}

static uint64_t mix(uint64_t h, long x)
{
	return (h ^ (uint64_t)x) * 1099511628211u;
}

static void add(long id, int buy, long price, long qty, const char *owner, size_t len)
{
	while (qty > 0) {
		int best = buy ? lowest(asks) : highest(bids), o;
		long t;

		if (!best || (buy && levels[best].price > price) || (!buy && levels[best].price < price))
			break;
		o = levels[best].head;
		t = qty < orders[o].qty ? qty : orders[o].qty;
		trades++;
		volume += t;
		if (strlen(orders[o].owner) == len && memcmp(orders[o].owner, owner, len) == 0)
			selfs++;
		hash = mix(mix(mix(mix(hash, id), orders[o].id), levels[best].price), t);
		if (!quiet)
			printf("T %ld %ld %ld %ld\n", id, orders[o].id, levels[best].price, t);
		qty -= t;
		if (t == orders[o].qty) {
			unlink_order(o);
		} else {
			orders[o].qty -= t;
			levels[best].qty -= t;
		}
	}
	if (qty > 0)
		rest(id, buy, price, qty, owner, len);
}

static void tops(int n, int desc, int *out, int *k)
{
	if (!n)
		return;
	tops(desc ? levels[n].right : levels[n].left, desc, out, k);
	if (*k < 3)
		out[(*k)++] = n;
	if (*k < 3)
		tops(desc ? levels[n].left : levels[n].right, desc, out, k);
}

/* the number starting at s[*i], and *i past the space after it */
static long number(const char *s, size_t *i)
{
	long n = 0;

	while (s[*i] >= '0' && s[*i] <= '9')
		n = n * 10 + (s[(*i)++] - '0');
	(*i)++;
	return n;
}

int main(int argc, char **argv)
{
	static char line[4096];
	int top[3], k, j;

	quiet = argc > 1 && strcmp(argv[1], "-q") == 0;
	while (fgets(line, sizeof line, stdin)) {
		size_t i = 2, len = strlen(line);
		long id = number(line, &i), price, qty;
		int buy, o;

		if (len && line[len - 1] == '\n')
			line[--len] = '\0';
		if (line[0] == 'X') {
			cancels++;
			if ((o = ids_get(id)))
				unlink_order(o);
			else
				misses++;
			continue;
		}
		buy = line[i] == 'B';
		i += 2;
		price = number(line, &i);
		qty = number(line, &i);
		add(id, buy, price, qty, line + i, len - i);
	}
	printf("trades %ld volume %ld hash %llu\n", trades, volume, (unsigned long long)hash);
	printf("self_trades %ld\n", selfs);
	printf("cancels %ld misses %ld\n", cancels, misses);
	printf("orders %d bid_levels %d ask_levels %d\n", live, nbids, nasks);
	k = 0;
	tops(bids, 1, top, &k);
	for (j = 0; j < k; j++)
		printf("bid %ld %ld %ld\n", levels[top[j]].price, levels[top[j]].qty, levels[top[j]].count);
	k = 0;
	tops(asks, 0, top, &k);
	for (j = 0; j < k; j++)
		printf("ask %ld %ld %ld\n", levels[top[j]].price, levels[top[j]].qty, levels[top[j]].count);
	return 0;
}
