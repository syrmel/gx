// upstream: a slow HTTP server for tests/fanout.sh: every answer takes 50 ms.
//
//	go run upstream.go -port 7101
package main

import (
	"flag"
	"fmt"
	"net/http"
	"time"
)

func main() {
	port := flag.Int("port", 7101, "port")
	delay := flag.Duration("delay", 50*time.Millisecond, "how long each answer takes")
	flag.Parse()
	http.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		time.Sleep(*delay)
		fmt.Fprintf(w, "%s", r.URL.Path)
	})
	if err := http.ListenAndServe(fmt.Sprintf("127.0.0.1:%d", *port), nil); err != nil {
		panic(err)
	}
}
