// From the Benchmarks Game. Copyright © 2004-2008 Brent Fulgham,
// 2005-2024 Isaac Gouy. Revised BSD licence: see THIRD-PARTY.

// spectral N: the spectral-norm benchmark, one goroutine.
package main

import (
	"fmt"
	"math"
	"os"
	"strconv"
)

func a(i, j int) float64 {
	return 1.0 / float64((i+j)*(i+j+1)/2+i+1)
}

func times(v, out []float64, transpose bool) {
	for i := range out {
		s := 0.0
		for j := range v {
			if transpose {
				s += a(j, i) * v[j]
			} else {
				s += a(i, j) * v[j]
			}
		}
		out[i] = s
	}
}

func timesATA(v, out, tmp []float64) {
	times(v, tmp, false)
	times(tmp, out, true)
}

func main() {
	n := 100
	if len(os.Args) > 1 {
		n, _ = strconv.Atoi(os.Args[1])
	}
	u, v, tmp := make([]float64, n), make([]float64, n), make([]float64, n)
	for i := range u {
		u[i] = 1
	}
	for i := 0; i < 10; i++ {
		timesATA(u, v, tmp)
		timesATA(v, u, tmp)
	}
	var vbv, vv float64
	for i := range v {
		vbv += u[i] * v[i]
		vv += v[i] * v[i]
	}
	fmt.Printf("%.9f\n", math.Sqrt(vbv/vv))
}
