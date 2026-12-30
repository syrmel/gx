// 1brc [-j WORKERS] FILE: the One Billion Row Challenge in Go, for make
// compare. The file is mapped; each of WORKERS goroutines (default 1) scans
// the lines that start in its share into a map of its own (keyed by the
// name's bytes, with pointers to update in place, tenths as integers); main
// merges them. The output is byte-identical to examples/g1brct.gx's.
package main

import (
	"bufio"
	"bytes"
	"flag"
	"fmt"
	"os"
	"sort"
	"syscall"
)

type stat struct {
	min, max int
	sum, n   int64
}

func lineStart(data []byte, p int) int {
	for p > 0 && p < len(data) && data[p-1] != '\n' {
		p++
	}
	return p
}

func work(data []byte) map[string]*stat {
	m := map[string]*stat{}
	for len(data) > 0 {
		semi := bytes.IndexByte(data, ';')
		if semi < 0 {
			break
		}
		name := data[:semi]
		j := semi + 1
		neg := j < len(data) && data[j] == '-'
		if neg {
			j++
		}
		t := 0
		for ; j < len(data) && data[j] != '\n'; j++ {
			if data[j] != '.' {
				t = t*10 + int(data[j]-'0')
			}
		}
		if neg {
			t = -t
		}
		s := m[string(name)] // no allocation for the lookup
		if s == nil {
			s = &stat{min: t, max: t}
			m[string(name)] = s
		}
		if t < s.min {
			s.min = t
		}
		if t > s.max {
			s.max = t
		}
		s.sum += int64(t)
		s.n++
		if j >= len(data) {
			break
		}
		data = data[j+1:]
	}
	return m
}

func tenths(t int64) string {
	a, sign := t, ""
	if t < 0 {
		a, sign = -t, "-"
	}
	return fmt.Sprintf("%s%d.%d", sign, a/10, a%10)
}

// floor(sum / n + 0.5): the mean in tenths, rounded half up
func mean(sum, n int64) int64 {
	num, den := 2*sum+n, 2*n
	q := num / den
	if num%den != 0 && num < 0 {
		q--
	}
	return q
}

func main() {
	workers := flag.Int("j", 1, "workers")
	flag.Parse()
	if flag.NArg() != 1 || *workers < 1 {
		fmt.Fprintln(os.Stderr, "usage: 1brc [-j WORKERS] FILE")
		os.Exit(2)
	}
	f, err := os.Open(flag.Arg(0))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	fi, _ := f.Stat()
	var data []byte
	if fi.Size() > 0 {
		data, err = syscall.Mmap(int(f.Fd()), 0, int(fi.Size()), syscall.PROT_READ, syscall.MAP_PRIVATE)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
	}
	n := *workers
	parts := make([]chan map[string]*stat, n)
	share := len(data) / n
	for i := 0; i < n; i++ {
		lo := lineStart(data, share*i)
		hi := len(data)
		if i < n-1 {
			hi = lineStart(data, share*(i+1))
		}
		parts[i] = make(chan map[string]*stat, 1)
		go func(c chan map[string]*stat, d []byte) { c <- work(d) }(parts[i], data[lo:hi])
	}
	all := map[string]*stat{}
	for _, c := range parts {
		for name, s := range <-c {
			m := all[name]
			if m == nil {
				all[name] = s
				continue
			}
			m.min = min(m.min, s.min)
			m.max = max(m.max, s.max)
			m.sum += s.sum
			m.n += s.n
		}
	}
	names := make([]string, 0, len(all))
	for name := range all {
		names = append(names, name)
	}
	sort.Strings(names)
	w := bufio.NewWriter(os.Stdout)
	defer w.Flush()
	w.WriteString("{")
	for i, name := range names {
		s := all[name]
		if i > 0 {
			w.WriteString(", ")
		}
		fmt.Fprintf(w, "%s=%s/%s/%s", name, tenths(int64(s.min)), tenths(mean(s.sum, s.n)), tenths(int64(s.max)))
	}
	w.WriteString("}\n")
}
