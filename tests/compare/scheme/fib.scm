; make compare scheme: calls (fib 27)
(define (fib n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))
(display (fib 27)) (newline)
