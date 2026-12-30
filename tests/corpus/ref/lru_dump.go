// lru_dump: the driver of tests/corpus/lru.sh for the original, groupcache's
// lru.go, built beside it as corpus/lru (tests/corpus/lru/dump.gx does the
// same for the port; see it for the script and the benchmark).
package main

import (
	"bufio"
	"fmt"
	"os"
	"sort"
	"strconv"
	"strings"

	"corpus/lru"
)

var out = bufio.NewWriter(os.Stdout)

func fail(why string) {
	out.Flush()
	fmt.Fprintln(os.Stderr, "dump:", why)
	os.Exit(2)
}

func number(s string) int {
	n, err := strconv.Atoi(s)
	if err != nil {
		fail(err.Error())
	}
	return n
}

func script(path string) {
	text, err := os.ReadFile(path)
	if err != nil {
		fail(err.Error())
	}
	clearing := false
	var held []string
	note := func(key lru.Key, value interface{}) {
		line := fmt.Sprintf("evict %s %s", key, value)
		if clearing {
			held = append(held, line)
		} else {
			fmt.Fprintln(out, line)
		}
	}
	c := lru.New(0)
	for _, line := range strings.Split(string(text), "\n") {
		f := strings.Split(line, "\t")
		switch f[0] {
		case "new":
			c = lru.New(number(f[1]))
		case "cb":
			if f[1] == "on" {
				c.OnEvicted = note
			} else {
				c.OnEvicted = nil
			}
		case "add":
			c.Add(f[1], f[2])
		case "get":
			if v, ok := c.Get(f[1]); ok {
				fmt.Fprintf(out, "hit %s\n", v)
			} else {
				fmt.Fprintln(out, "miss")
			}
		case "remove":
			c.Remove(f[1])
		case "oldest":
			c.RemoveOldest()
		case "len":
			fmt.Fprintf(out, "len %d\n", c.Len())
		case "clear":
			clearing = true
			c.Clear()
			clearing = false
			sort.Strings(held)
			for _, h := range held {
				fmt.Fprintln(out, h)
			}
			held = nil
		case "":
		default:
			fail("unknown operation " + f[0])
		}
	}
}

func bench(ops, size, keys int) {
	base := strings.Repeat("abcdefgh", 1024)
	s := uint64(88172645463325252)
	next := func() uint64 {
		s ^= s << 13
		s ^= s >> 7
		s ^= s << 17
		return s
	}
	evicted, hits, misses, bytes := 0, 0, 0, 0
	c := lru.New(size)
	c.OnEvicted = func(lru.Key, interface{}) { evicted++ }
	for i := 0; i < ops; i++ {
		r := next()
		r2 := next()
		key := "k" + strconv.FormatUint(r%uint64(keys), 10)
		sel := (r >> 32) % 16
		n := int((r2 >> 8) % 257)
		if r2%64 == 0 {
			n = int((r2 >> 8) % 8193)
		}
		// a value of its own, as a cache holds: not a slice of base
		if sel == 0 {
			c.Remove(key)
		} else if sel == 1 {
			c.Add(key, strings.Clone(base[:n]))
		} else if v, ok := c.Get(key); ok {
			hits++
			bytes += len(v.(string))
		} else {
			misses++
			c.Add(key, strings.Clone(base[:n]))
		}
	}
	fmt.Fprintf(out, "hits %d misses %d evicted %d len %d bytes %d\n", hits, misses, evicted, c.Len(), bytes)
}

func main() {
	defer out.Flush()
	switch {
	case len(os.Args) == 5 && os.Args[1] == "bench":
		bench(number(os.Args[2]), number(os.Args[3]), number(os.Args[4]))
	case len(os.Args) == 2:
		script(os.Args[1])
	default:
		fail("usage: dump SCRIPT | dump bench OPS CAP KEYS")
	}
}
