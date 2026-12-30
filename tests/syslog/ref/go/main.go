package main

// A syslog collector: the core of examples/gsyslog in Go, standard library
// only. UDP, Unix datagram and TCP in, RFC 5424 and 3164 parsed, one line out
// per message into one file, a queue bounded in messages and in bytes that
// drops what doesn't fit and counts it, SIGTERM draining the queue. Not here:
// filters, rotation, a sink that recovers (see tests/syslog/ref/README.md).
// Usage, as gsyslog's: -o FILE [-u PORT] [-s PATH] [-t PORT] [-q N] [-Q BYTES]
// [-m BYTES] [-c N] [-T TIME] | -o FILE -F FILE|-

import (
	"bufio"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

type stats struct {
	received, unparsed, written                                atomic.Int64
	droppedQueue, droppedSink, droppedToolong, droppedShutdown atomic.Int64
	tcpRefused, sinkErrors                                     atomic.Int64
	conns, qbytes                                              atomic.Int64
}

type collector struct {
	udp, tcp                 int
	unix, out, from, stamp   string
	qcap, qbytes, max, conns int
	st                       stats
	q                        chan string
	replayFailed             bool // a line over -m ended the replay
}

func (c *collector) now() string {
	if c.stamp != "" {
		return c.stamp
	}
	return time.Now().UTC().Format("2006-01-02T15:04:05Z")
}

// takes a message: parsed, written as a line and queued, or dropped if the
// queue is full (wait: it waits instead, for a replay)
func (c *collector) submit(raw string, wait bool) {
	c.st.received.Add(1)
	e := parse(raw)
	if e.unparsed {
		c.st.unparsed.Add(1)
	}
	line := format(e, c.now())
	if wait {
		c.st.qbytes.Add(int64(len(line)))
		c.q <- line
		return
	}
	if c.st.qbytes.Load()+int64(len(line)) > int64(c.qbytes) {
		c.st.droppedQueue.Add(1)
		return
	}
	c.st.qbytes.Add(int64(len(line)))
	select {
	case c.q <- line:
	default:
		c.st.qbytes.Add(-int64(len(line)))
		c.st.droppedQueue.Add(1)
	}
}

func (c *collector) toolong() {
	c.st.received.Add(1)
	c.st.droppedToolong.Add(1)
}

func (c *collector) datagrams(pc net.PacketConn) {
	buf := make([]byte, c.max+1)
	for {
		n, _, err := pc.ReadFrom(buf)
		if err != nil {
			return // closed
		}
		if n > c.max {
			c.toolong()
			continue
		}
		c.submit(string(buf[:n]), false)
	}
}

func (c *collector) connection(conn net.Conn, wg *sync.WaitGroup) {
	defer wg.Done()
	defer c.st.conns.Add(-1)
	defer conn.Close()
	r := bufio.NewReaderSize(conn, c.max+2)
	for {
		conn.SetReadDeadline(time.Now().Add(60 * time.Second))
		line, err := r.ReadSlice('\n')
		if err == bufio.ErrBufferFull {
			c.toolong()
			// the rest of the line is skipped, and the connection goes on with the next
			for err == bufio.ErrBufferFull {
				_, err = r.ReadSlice('\n')
			}
			if err != nil {
				return
			}
			continue
		}
		content := len(line)
		if err == nil {
			content-- // the newline
		}
		if content > c.max {
			c.toolong()
			if err != nil {
				return
			}
			continue // the whole line, newline included, was read
		}
		if err == nil {
			// as gsyslog's connection reads a line: without its newline and one \r before it
			line = line[:content]
			if content > 0 && line[content-1] == '\r' {
				line = line[:content-1]
			}
			c.submit(string(line), false)
		} else {
			if len(line) > 0 {
				c.submit(string(line), false)
			}
			return
		}
	}
}

func (c *collector) listener(ln net.Listener, wg *sync.WaitGroup) {
	defer wg.Done()
	var conns sync.WaitGroup
	var mu sync.Mutex
	open := map[net.Conn]bool{}
	for {
		conn, err := ln.Accept()
		if err != nil {
			break
		}
		if c.st.conns.Load() >= int64(c.conns) {
			c.st.tcpRefused.Add(1)
			conn.Close()
			continue
		}
		c.st.conns.Add(1)
		mu.Lock()
		open[conn] = true
		mu.Unlock()
		conns.Add(1)
		go c.connection(conn, &conns)
	}
	// stopped: end the connections that are still reading
	mu.Lock()
	for conn := range open {
		conn.SetReadDeadline(time.Unix(1, 0))
	}
	mu.Unlock()
	conns.Wait()
}

// -F: the lines of a file, each waited for
func (c *collector) replay() {
	var in io.Reader = os.Stdin
	if c.from != "-" {
		f, _ := os.Open(c.from)
		defer f.Close()
		in = f
	}
	r := bufio.NewReaderSize(in, 1<<20)
	for {
		line, err := r.ReadSlice('\n')
		if len(line) > c.max+1 || err == bufio.ErrBufferFull { // -m counts the message, not its newline
			fmt.Fprintf(os.Stderr, "gsyslog: %s: after %d lines: a line longer than %d bytes; raise -m\n", c.from, c.st.received.Load(), c.max)
			c.replayFailed = true
			return // a line over the limit ends the replay, as gsyslog's reader does
		}
		if len(line) > 0 {
			c.submit(string(line), true)
		}
		if err != nil {
			return
		}
	}
}

// drains the queue into the file until it is closed and empty, or until stop
func (c *collector) writer(f *os.File, stop <-chan struct{}, done chan<- struct{}) {
	defer close(done)
	w := bufio.NewWriterSize(f, 65536)
	pending := int64(0)
	failed := false
	flush := func() {
		if pending == 0 && w.Buffered() == 0 {
			return
		}
		if failed || w.Flush() != nil {
			if !failed {
				c.st.sinkErrors.Add(1)
			}
			failed = true
			c.st.droppedSink.Add(pending)
		} else {
			c.st.written.Add(pending)
		}
		pending = 0
	}
	tick := time.NewTicker(100 * time.Millisecond)
	defer tick.Stop()
	for {
		select {
		case line, ok := <-c.q:
			if !ok {
				flush()
				return
			}
			c.st.qbytes.Add(-int64(len(line)))
			if failed {
				c.st.droppedSink.Add(1)
				continue
			}
			w.WriteString(line)
			w.WriteByte('\n')
			pending++
		case <-tick.C:
			flush()
		case <-stop:
			c.st.droppedShutdown.Add(int64(len(c.q)))
			flush()
			return
		}
	}
}

func (c *collector) counters() string {
	s := &c.st
	return fmt.Sprintf("gsyslog: received=%d unparsed=%d filtered=0 written=%d dropped_queue=%d dropped_sink=%d dropped_toolong=%d dropped_shutdown=%d tcp_refused=%d rotations=0 sink_errors=%d",
		s.received.Load(), s.unparsed.Load(), s.written.Load(), s.droppedQueue.Load(), s.droppedSink.Load(), s.droppedToolong.Load(), s.droppedShutdown.Load(), s.tcpRefused.Load(), s.sinkErrors.Load())
}

func usage() {
	fmt.Fprintln(os.Stderr, "usage: gsyslog -o FILE [-u PORT] [-s PATH] [-t PORT] [-q N] [-Q BYTES] [-m BYTES] [-c N] [-T TIME]")
	fmt.Fprintln(os.Stderr, "       gsyslog -o FILE -F FILE|-")
	os.Exit(2)
}

func main() {
	c := &collector{udp: -1, tcp: -1, qcap: 4096, qbytes: 16 << 20, max: 8192, conns: 1000}
	flag.IntVar(&c.udp, "u", -1, "")
	flag.IntVar(&c.tcp, "t", -1, "")
	flag.StringVar(&c.unix, "s", "", "")
	flag.StringVar(&c.out, "o", "", "")
	flag.StringVar(&c.from, "F", "", "")
	flag.StringVar(&c.stamp, "T", "", "")
	flag.IntVar(&c.qcap, "q", 4096, "")
	flag.IntVar(&c.qbytes, "Q", 16<<20, "")
	flag.IntVar(&c.max, "m", 8192, "")
	flag.IntVar(&c.conns, "c", 1000, "")
	flag.Usage = usage
	flag.Parse()
	listening := c.udp >= 0 || c.unix != "" || c.tcp >= 0
	if flag.NArg() > 0 || c.out == "" || listening == (c.from != "") ||
		c.udp > 65535 || c.tcp > 65535 || c.qcap < 1 || c.qbytes < 1 || c.max < 1 || c.max > 65535 || c.conns < 1 {
		usage()
	}
	f, err := os.OpenFile(c.out, os.O_WRONLY|os.O_APPEND|os.O_CREATE, 0o666)
	if err != nil {
		fmt.Fprintln(os.Stderr, "gsyslog:", err)
		os.Exit(1)
	}
	if c.from != "" && c.from != "-" {
		if in, err := os.Open(c.from); err != nil {
			fmt.Fprintln(os.Stderr, "gsyslog:", err)
			os.Exit(1)
		} else {
			in.Close()
		}
	}
	c.q = make(chan string, c.qcap)

	var pcs []net.PacketConn
	var lns []net.Listener
	if c.udp >= 0 {
		pc, err := net.ListenPacket("udp", fmt.Sprintf(":%d", c.udp))
		if err != nil {
			fmt.Fprintln(os.Stderr, "gsyslog:", err)
			os.Exit(1)
		}
		fmt.Fprintf(os.Stderr, "gsyslog: udp port %d\n", pc.LocalAddr().(*net.UDPAddr).Port)
		pcs = append(pcs, pc)
	}
	if c.unix != "" {
		if fi, err := os.Lstat(c.unix); err == nil {
			if fi.Mode()&os.ModeSocket == 0 {
				fmt.Fprintf(os.Stderr, "gsyslog: listen on %s: file exists\n", c.unix)
				os.Exit(1)
			}
			os.Remove(c.unix)
		}
		pc, err := net.ListenPacket("unixgram", c.unix)
		if err != nil {
			fmt.Fprintln(os.Stderr, "gsyslog:", err)
			os.Exit(1)
		}
		fmt.Fprintf(os.Stderr, "gsyslog: unix %s\n", c.unix)
		pcs = append(pcs, pc)
	}
	if c.tcp >= 0 {
		ln, err := net.Listen("tcp", fmt.Sprintf(":%d", c.tcp))
		if err != nil {
			fmt.Fprintln(os.Stderr, "gsyslog:", err)
			os.Exit(1)
		}
		fmt.Fprintf(os.Stderr, "gsyslog: tcp port %d\n", ln.Addr().(*net.TCPAddr).Port)
		lns = append(lns, ln)
	}

	stop := make(chan struct{})
	done := make(chan struct{})
	go c.writer(f, stop, done)

	var recv sync.WaitGroup
	if c.from != "" {
		c.replay()
	} else {
		for _, pc := range pcs {
			recv.Add(1)
			go func(pc net.PacketConn) { defer recv.Done(); c.datagrams(pc) }(pc)
		}
		for _, ln := range lns {
			recv.Add(1)
			go c.listener(ln, &recv)
		}
		sig := make(chan os.Signal, 1)
		signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
		<-sig
		for _, pc := range pcs {
			pc.Close()
		}
		for _, ln := range lns {
			ln.Close()
		}
		recv.Wait()
	}
	close(c.q)
	select {
	case <-done:
	case <-time.After(5 * time.Second):
		close(stop)
		<-done
	}
	f.Close()
	fmt.Fprintln(os.Stderr, c.counters())
	if c.replayFailed {
		os.Exit(1)
	}
}
