// server: examples/gfan.gx in Go, for comparison: each request asks the
// upstream two questions at once and answers with both replies, or 502
// if either failed.
//
//	go run server.go -port 7102 -upstream 7101
package main

import (
	"flag"
	"fmt"
	"io"
	"net/http"
	"sync"
)

func main() {
	port := flag.Int("port", 7102, "port")
	up := flag.Int("upstream", 7101, "upstream port (127.0.0.1)")
	flag.Parse()
	client := &http.Client{Transport: &http.Transport{MaxIdleConns: 4096, MaxIdleConnsPerHost: 4096}}
	ask := func(path string) (string, error) {
		r, err := client.Get(fmt.Sprintf("http://127.0.0.1:%d%s", *up, path))
		if err != nil {
			return "", err
		}
		defer r.Body.Close()
		b, err := io.ReadAll(r.Body)
		return string(b), err
	}
	http.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		var a, b string
		var ea, eb error
		var wg sync.WaitGroup
		wg.Add(2)
		go func() { defer wg.Done(); a, ea = ask("/a" + r.URL.Path) }()
		go func() { defer wg.Done(); b, eb = ask("/b" + r.URL.Path) }()
		wg.Wait()
		if ea != nil || eb != nil {
			if ea == nil {
				ea = eb
			}
			http.Error(w, "upstream: "+ea.Error(), http.StatusBadGateway)
			return
		}
		fmt.Fprintf(w, "%s %s\n", a, b)
	})
	if err := http.ListenAndServe(fmt.Sprintf(":%d", *port), nil); err != nil {
		panic(err)
	}
}
