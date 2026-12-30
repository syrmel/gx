// load: a load client for outyet (make compare): the repository it polls (a
// listener of its own on -upstream that answers 404, so the server never stops
// polling) and conns kept-alive connections asking for the page, n requests in
// all. It prints the time they took, the p99 latency, and the server's memory
// (/proc/PID/status) after a tenth of the requests, at the end, and at its
// peak.
//
//	go run load.go -addr 127.0.0.1:7080 -upstream 127.0.0.1:7081 -n 1000000 -pid PID
package main

import (
	"bufio"
	"flag"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// memory in kB: the field of /proc/pid/status
func memory(pid int, field string) int {
	b, err := os.ReadFile(fmt.Sprintf("/proc/%d/status", pid))
	if err != nil {
		fail("%v", err)
	}
	for _, l := range strings.Split(string(b), "\n") {
		if f := strings.Fields(l); len(f) > 1 && f[0] == field+":" {
			n, _ := strconv.Atoi(f[1])
			return n
		}
	}
	fail("no %s for process %d", field, pid)
	return 0
}

func fail(format string, a ...any) {
	fmt.Fprintf(os.Stderr, "load: "+format+"\n", a...)
	os.Exit(1)
}

func main() {
	addr := flag.String("addr", "127.0.0.1:7080", "server")
	upstream := flag.String("upstream", "127.0.0.1:7081", "where the polled repository listens")
	conns := flag.Int("conns", 64, "connections")
	n := flag.Int("n", 1000000, "requests in all")
	pid := flag.Int("pid", 0, "server pid, for its memory")
	flag.Parse()

	ln, err := net.Listen("tcp", *upstream)
	if err != nil {
		fail("%v", err)
	}
	var polls int64
	go http.Serve(ln, http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		atomic.AddInt64(&polls, 1)
		w.WriteHeader(http.StatusNotFound)
	}))

	cs := make([]net.Conn, *conns)
	for i := range cs {
		if cs[i], err = net.Dial("tcp", *addr); err != nil {
			fail("connection %d: %v", i, err)
		}
	}
	var done int64
	var early int64
	var mu sync.Mutex
	lat := make([]time.Duration, 0, *n)
	var wg sync.WaitGroup
	start := time.Now()
	for i, c := range cs {
		share := *n / *conns
		if i < *n%*conns {
			share++
		}
		wg.Add(1)
		go func(c net.Conn, share int) {
			defer wg.Done()
			r := bufio.NewReader(c)
			mine := make([]time.Duration, 0, share)
			for k := 0; k < share; k++ {
				t := time.Now()
				if _, err := io.WriteString(c, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"); err != nil {
					fail("write: %v", err)
				}
				resp, err := http.ReadResponse(r, nil)
				if err != nil {
					fail("read: %v", err)
				}
				body, err := io.ReadAll(resp.Body)
				resp.Body.Close()
				if err != nil || resp.StatusCode != 200 || !strings.Contains(string(body), "No. :-(") {
					fail("a wrong reply: %d %q %v", resp.StatusCode, body, err)
				}
				mine = append(mine, time.Since(t))
				if atomic.AddInt64(&done, 1) == int64(*n/10) {
					atomic.StoreInt64(&early, int64(memory(*pid, "VmRSS")))
				}
			}
			mu.Lock()
			lat = append(lat, mine...)
			mu.Unlock()
		}(c, share)
	}
	wg.Wait()
	took := time.Since(start)
	sort.Slice(lat, func(i, j int) bool { return lat[i] < lat[j] })
	fmt.Printf("ms %d p99us %d polls %d early %d end %d peak %d\n", took.Milliseconds(),
		lat[len(lat)*99/100].Microseconds(), atomic.LoadInt64(&polls), early,
		memory(*pid, "VmRSS"), memory(*pid, "VmHWM"))
}
