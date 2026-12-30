; gscheme only: the heap is collected between any two steps (phase 2), not
; only between top-level forms: one long form making garbage all along
; stays small, its peak the same for 10 times the work
(define (churn n peak) (if (= n 0) peak (begin (list n n n) (churn (- n 1) (max peak (heap-size))))))
(define small (churn 5000 0))
(define big (churn 50000 0))
(display (list (< small 30000) (< big 30000))) (newline)
