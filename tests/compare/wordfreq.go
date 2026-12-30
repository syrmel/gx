// wordfreq FILE: how many different words FILE has (split on spaces and
// newlines), then the 10 most common, by count then by bytes. One
// goroutine, the file read whole, a map[string]*int: counts[string(b)]++
// would allocate the key's string for every word (twice the time); a
// lookup by string(b) allocates nothing, so only a new word's key is copied.
package main

import (
	"fmt"
	"os"
	"sort"
)

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: wordfreq FILE")
		os.Exit(2)
	}
	data, err := os.ReadFile(os.Args[1])
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	counts := map[string]*int{}
	for p := 0; p < len(data); {
		for p < len(data) && (data[p] == ' ' || data[p] == '\n') {
			p++
		}
		if p == len(data) {
			break
		}
		w := p
		for p < len(data) && data[p] != ' ' && data[p] != '\n' {
			p++
		}
		if c := counts[string(data[w:p])]; c != nil {
			*c++
		} else {
			n := 1
			counts[string(data[w:p])] = &n
		}
	}
	type entry struct {
		w string
		n int
	}
	list := make([]entry, 0, len(counts))
	for w, n := range counts {
		list = append(list, entry{w, *n})
	}
	sort.Slice(list, func(a, b int) bool {
		if list[a].n != list[b].n {
			return list[a].n > list[b].n
		}
		return list[a].w < list[b].w
	})
	fmt.Printf("%d different words\n", len(list))
	for i := 0; i < len(list) && i < 10; i++ {
		fmt.Printf("%d %s\n", list[i].n, list[i].w)
	}
}
