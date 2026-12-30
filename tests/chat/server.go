// server: the chat protocol of examples/gchat.gx in Go, for comparison:
// a goroutine per connection, the rooms behind a mutex, a mutex per
// connection for its writes.
//
//	go run server.go -port 7071
package main

import (
	"bufio"
	"flag"
	"fmt"
	"net"
	"os"
	"strings"
	"sync"
)

type conn struct {
	net.Conn
	mu sync.Mutex
}

var (
	mu    sync.Mutex
	rooms = map[string]map[*conn]bool{}
)

func serve(c *conn, ln net.Listener) {
	defer c.Close()
	sc := bufio.NewScanner(c)
	if !sc.Scan() {
		return
	}
	hello := sc.Text()
	if hello == "SHUTDOWN" {
		ln.Close()
		return
	}
	if !strings.HasPrefix(hello, "JOIN ") {
		return
	}
	room := hello[5:]
	mu.Lock()
	if rooms[room] == nil {
		rooms[room] = map[*conn]bool{}
	}
	rooms[room][c] = true
	mu.Unlock()
	defer func() {
		mu.Lock()
		delete(rooms[room], c)
		mu.Unlock()
	}()
	for sc.Scan() {
		msg := []byte(room + " " + sc.Text() + "\n")
		mu.Lock()
		members := make([]*conn, 0, len(rooms[room]))
		for m := range rooms[room] {
			members = append(members, m)
		}
		mu.Unlock()
		for _, m := range members {
			m.mu.Lock()
			m.Write(msg)
			m.mu.Unlock()
		}
	}
}

func main() {
	port := flag.Int("port", 7071, "port")
	flag.Parse()
	ln, err := net.Listen("tcp", fmt.Sprintf(":%d", *port))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	for {
		c, err := ln.Accept()
		if err != nil {
			return
		}
		go serve(&conn{Conn: c}, ln)
	}
}
