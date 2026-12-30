; recursion that isn't in tail position goes as deep as memory allows: the
; continuations are heap objects (phase 2), not C stack
(define (build n) (if (= n 0) '() (cons n (build (- n 1)))))
(define l (build 50000))
(display (length l)) (newline)
(define (sum l) (if (null? l) 0 (+ (car l) (sum (cdr l)))))
(display (sum l)) (newline)
(define (depth n) (if (= n 0) 0 (+ 1 (depth (- n 1)))))
(display (depth 100000)) (newline)
