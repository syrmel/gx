// book: the order book of tests/book in Go, written as ptr.gx is (a treap of
// levels per side, a linked list of orders per level, a map from id to
// order), with the garbage collector freeing what is unlinked.
//
//	book [-q] < messages
package main

import (
	"bufio"
	"fmt"
	"os"
)

type Order struct {
	id         int
	buy        bool
	price, qty int
	owner      string
	prev, next *Order
	level      *Level
}

type Level struct {
	price, qty, count int
	head, tail        *Order
	left, right       *Level
	prio              uint64
}

type Book struct {
	bids, asks   *Level
	nbids, nasks int
	orders       map[int]*Order
	rng          uint64
	quiet        bool
	out          *bufio.Writer

	trades, volume, selfs, cancels, misses int
	hash                                   uint64
}

func (b *Book) prio() uint64 {
	b.rng ^= b.rng << 13
	b.rng ^= b.rng >> 7
	b.rng ^= b.rng << 17
	return b.rng
}

func find(n *Level, price int) *Level {
	for n != nil && n.price != price {
		if price < n.price {
			n = n.left
		} else {
			n = n.right
		}
	}
	return n
}

func lowest(n *Level) *Level {
	for n != nil && n.left != nil {
		n = n.left
	}
	return n
}

func highest(n *Level) *Level {
	for n != nil && n.right != nil {
		n = n.right
	}
	return n
}

func insert(r, n *Level) *Level {
	if r == nil {
		return n
	}
	if n.price < r.price {
		l := insert(r.left, n)
		r.left = l
		if l.prio > r.prio {
			r.left = l.right
			l.right = r
			return l
		}
	} else {
		g := insert(r.right, n)
		r.right = g
		if g.prio > r.prio {
			r.right = g.left
			g.left = r
			return g
		}
	}
	return r
}

func merge(a, b *Level) *Level {
	if a == nil {
		return b
	}
	if b == nil {
		return a
	}
	if a.prio > b.prio {
		a.right = merge(a.right, b)
		return a
	}
	b.left = merge(a, b.left)
	return b
}

func remove(r *Level, price int) *Level {
	if r == nil {
		return nil
	}
	if price < r.price {
		r.left = remove(r.left, price)
		return r
	}
	if price > r.price {
		r.right = remove(r.right, price)
		return r
	}
	return merge(r.left, r.right)
}

func (b *Book) unlink(o *Order) {
	l := o.level
	if o.prev == nil {
		l.head = o.next
	} else {
		o.prev.next = o.next
	}
	if o.next == nil {
		l.tail = o.prev
	} else {
		o.next.prev = o.prev
	}
	l.qty -= o.qty
	l.count--
	delete(b.orders, o.id)
	if l.count == 0 {
		if o.buy {
			b.bids = remove(b.bids, l.price)
			b.nbids--
		} else {
			b.asks = remove(b.asks, l.price)
			b.nasks--
		}
	}
}

func (b *Book) rest(id int, buy bool, price, qty int, owner string) {
	side := b.asks
	if buy {
		side = b.bids
	}
	l := find(side, price)
	if l == nil {
		l = &Level{price: price, prio: b.prio()}
		if buy {
			b.bids = insert(b.bids, l)
			b.nbids++
		} else {
			b.asks = insert(b.asks, l)
			b.nasks++
		}
	}
	o := &Order{id: id, buy: buy, price: price, qty: qty, owner: owner, prev: l.tail, level: l}
	if l.tail != nil {
		l.tail.next = o
	} else {
		l.head = o
	}
	l.tail = o
	l.qty += qty
	l.count++
	b.orders[id] = o
}

func mix(h uint64, x int) uint64 { return (h ^ uint64(x)) * 1099511628211 }

func (b *Book) add(id int, buy bool, price, qty int, owner string) {
	for qty > 0 {
		var best *Level
		if buy {
			best = lowest(b.asks)
		} else {
			best = highest(b.bids)
		}
		if best == nil || buy && best.price > price || !buy && best.price < price {
			break
		}
		o := best.head
		t := min(qty, o.qty)
		b.trades++
		b.volume += t
		if o.owner == owner {
			b.selfs++
		}
		b.hash = mix(mix(mix(mix(b.hash, id), o.id), best.price), t)
		if !b.quiet {
			fmt.Fprintf(b.out, "T %d %d %d %d\n", id, o.id, best.price, t)
		}
		qty -= t
		if t == o.qty {
			b.unlink(o)
		} else {
			o.qty -= t
			best.qty -= t
		}
	}
	if qty > 0 {
		b.rest(id, buy, price, qty, owner)
	}
}

func tops(n *Level, desc bool, out []*Level) []*Level {
	if n == nil {
		return out
	}
	first, second := n.left, n.right
	if desc {
		first, second = n.right, n.left
	}
	out = tops(first, desc, out)
	if len(out) < 3 {
		out = append(out, n)
	}
	if len(out) < 3 {
		out = tops(second, desc, out)
	}
	return out
}

// the number starting at byte i of s, and the index past the space after it
func number(s []byte, i int) (int, int) {
	n := 0
	for i < len(s) && s[i] >= '0' && s[i] <= '9' {
		n = n*10 + int(s[i]-'0')
		i++
	}
	return n, i + 1
}

func main() {
	out := bufio.NewWriterSize(os.Stdout, 1<<16)
	defer out.Flush()
	b := &Book{orders: map[int]*Order{}, rng: 2463534242, hash: 14695981039346656037,
		quiet: len(os.Args) > 1 && os.Args[1] == "-q", out: out}
	in := bufio.NewScanner(os.Stdin)
	for in.Scan() {
		s := in.Bytes()
		id, i := number(s, 2)
		if s[0] == 'X' {
			b.cancels++
			if o := b.orders[id]; o != nil {
				b.unlink(o)
			} else {
				b.misses++
			}
			continue
		}
		buy := s[i] == 'B'
		price, j := number(s, i+2)
		qty, k := number(s, j)
		b.add(id, buy, price, qty, string(s[k:]))
	}
	fmt.Fprintf(out, "trades %d volume %d hash %d\n", b.trades, b.volume, b.hash)
	fmt.Fprintf(out, "self_trades %d\n", b.selfs)
	fmt.Fprintf(out, "cancels %d misses %d\n", b.cancels, b.misses)
	fmt.Fprintf(out, "orders %d bid_levels %d ask_levels %d\n", len(b.orders), b.nbids, b.nasks)
	for _, l := range tops(b.bids, true, nil) {
		fmt.Fprintf(out, "bid %d %d %d\n", l.price, l.qty, l.count)
	}
	for _, l := range tops(b.asks, false, nil) {
		fmt.Fprintf(out, "ask %d %d %d\n", l.price, l.qty, l.count)
	}
}
