// From the Benchmarks Game. Copyright © 2004-2008 Brent Fulgham,
// 2005-2024 Isaac Gouy. Revised BSD licence: see THIRD-PARTY.

// trees N: the binary-trees benchmark, one goroutine. The same lifetimes as
// C's regions and G's pools: each tree's nodes come from a region (chunks of
// 4,096 nodes, 64 KB), and a tree is dropped in one step; clearing keeps the
// chunks for the next tree. The collector (which may use the other cores)
// then has almost nothing to do.
package main

import (
	"fmt"
	"os"
	"strconv"
)

type node struct{ left, right *node }

const chunkNodes = 4096

type region struct {
	chunks [][]node
	cur    int // the chunk being filled
	used   int // nodes taken from it
}

func (r *region) alloc() *node {
	if len(r.chunks) == 0 || r.used == chunkNodes {
		if len(r.chunks) > 0 {
			r.cur++
		}
		if r.cur == len(r.chunks) {
			r.chunks = append(r.chunks, make([]node, chunkNodes))
		}
		r.used = 0
	}
	n := &r.chunks[r.cur][r.used]
	r.used++
	return n
}

// every node gone in one step; the chunks stay for the next tree. They are
// written over, so their old pointers keep nothing alive.
func (r *region) clear() {
	r.cur, r.used = 0, 0
}

func (r *region) make(d int) *node {
	n := r.alloc()
	if d > 0 {
		n.left, n.right = r.make(d-1), r.make(d-1)
	} else {
		n.left, n.right = nil, nil
	}
	return n
}

func (n *node) check() int {
	if n.left == nil {
		return 1
	}
	return 1 + n.left.check() + n.right.check()
}

func main() {
	max := 18
	if len(os.Args) > 1 {
		max, _ = strconv.Atoi(os.Args[1])
	}
	if max < 6 {
		max = 6
	}
	// the stretch tree's region: the collector's to free
	fmt.Printf("stretch tree of depth %d\t check: %d\n", max+1, (&region{}).make(max+1).check())
	long := (&region{}).make(max)
	tmp := &region{}
	for d := 4; d <= max; d += 2 {
		iters := 1 << (max - d + 4)
		sum := 0
		for i := 0; i < iters; i++ {
			sum += tmp.make(d).check()
			tmp.clear()
		}
		fmt.Printf("%d\t trees of depth %d\t check: %d\n", iters, d, sum)
	}
	fmt.Printf("long lived tree of depth %d\t check: %d\n", max, long.check())
}
