// load: a load client for the chat protocol (examples/gchat.gx): n
// connections in rooms of size r, each sending a line a second; it measures
// the latency of each connection's own messages (sent, then received back
// through the room) and how many lines arrive.
//
//	go run load.go -addr 127.0.0.1:7070 -conns 3000 -room 100 -secs 20 -pid PID
package main

import (
	"bufio"
	"flag"
	"fmt"
	"math/rand"
	"net"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

func rss(pid int) string {
	if pid == 0 {
		return "?"
	}
	b, err := os.ReadFile(fmt.Sprintf("/proc/%d/status", pid))
	if err != nil {
		return "?"
	}
	out := []string{}
	for _, l := range strings.Split(string(b), "\n") {
		if strings.HasPrefix(l, "VmRSS:") || strings.HasPrefix(l, "VmHWM:") {
			out = append(out, strings.Join(strings.Fields(l), " "))
		}
	}
	return strings.Join(out, ", ")
}

func main() {
	addr := flag.String("addr", "127.0.0.1:7070", "server")
	conns := flag.Int("conns", 3000, "connections")
	room := flag.Int("room", 100, "connections per room")
	secs := flag.Int("secs", 20, "seconds of sending")
	pid := flag.Int("pid", 0, "server pid, for its memory")
	flag.Parse()

	var mu sync.Mutex
	lat := []time.Duration{}
	var sent, recv, errs int64
	start := time.Now()
	cs := make([]net.Conn, *conns)
	var wg sync.WaitGroup
	for i := 0; i < *conns; i++ {
		c, err := net.Dial("tcp", *addr)
		if err != nil {
			fmt.Fprintf(os.Stderr, "connection %d: %v\n", i, err)
			os.Exit(1)
		}
		cs[i] = c
		fmt.Fprintf(c, "JOIN r%d\n", i / *room)
		wg.Add(1)
		go func(id int, c net.Conn) {
			defer wg.Done()
			sc := bufio.NewScanner(c)
			me := strconv.Itoa(id)
			for sc.Scan() {
				atomic.AddInt64(&recv, 1)
				f := strings.Fields(sc.Text()) // room id sent_ns
				if len(f) == 3 && f[1] == me {
					ns, _ := strconv.ParseInt(f[2], 10, 64)
					d := time.Since(time.Unix(0, ns))
					mu.Lock()
					lat = append(lat, d)
					mu.Unlock()
				}
			}
		}(i, c)
	}
	connected := time.Since(start)
	time.Sleep(time.Second) // every JOIN in
	mid := rss(*pid)
	stop := time.Now().Add(time.Duration(*secs) * time.Second)
	var sg sync.WaitGroup
	for i := 0; i < *conns; i++ {
		sg.Add(1)
		go func(id int, c net.Conn) {
			defer sg.Done()
			time.Sleep(time.Duration(rand.Int63n(int64(time.Second)))) // spread over the second
			t := time.NewTicker(time.Second)
			defer t.Stop()
			for time.Now().Before(stop) {
				if _, err := fmt.Fprintf(c, "%d %d\n", id, time.Now().UnixNano()); err != nil {
					atomic.AddInt64(&errs, 1)
					return
				}
				atomic.AddInt64(&sent, 1)
				<-t.C
			}
		}(i, cs[i])
	}
	sg.Wait()
	time.Sleep(2 * time.Second) // what is in flight
	end := rss(*pid)
	for _, c := range cs {
		c.Close()
	}
	wg.Wait()
	sort.Slice(lat, func(a, b int) bool { return lat[a] < lat[b] })
	q := func(p float64) time.Duration {
		if len(lat) == 0 {
			return 0
		}
		return lat[int(p*float64(len(lat)-1))].Round(10 * time.Microsecond)
	}
	fmt.Printf("connections %d (connected in %v), rooms of %d, %d s\n", *conns, connected.Round(time.Millisecond), *room, *secs)
	fmt.Printf("sent %d, received %d (expected ~%d), write errors %d\n", sent, recv, sent*int64(*room), errs)
	fmt.Printf("own-message latency: p50 %v  p90 %v  p99 %v  max %v  (n=%d)\n", q(0.5), q(0.9), q(0.99), q(1), len(lat))
	fmt.Printf("server memory: after joining: %s; at the end: %s\n", mid, end)
	if s, err := net.Dial("tcp", *addr); err == nil {
		fmt.Fprintf(s, "SHUTDOWN\n")
		s.Close()
	}
}
