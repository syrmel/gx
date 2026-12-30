; calls in tail position run in constant stack: 100,000 iterations
(define (count-down n) (if (= n 0) 'done (count-down (- n 1))))
(display (count-down 100000)) (newline)
(define (sum-to n) (let loop ((i 0) (acc 0)) (if (> i n) acc (loop (+ i 1) (+ acc i)))))
(display (sum-to 100000)) (newline)
; mutual recursion in tail position, through cond and and/or
(define (ev? n) (cond ((= n 0) #t) (else (od? (- n 1)))))
(define (od? n) (and (not (= n 0)) (ev? (- n 1))))
(display (list (ev? 10001) (od? 10001))) (newline)
; when, unless and begin in tail position
(define (spin n) (when (> n 0) (begin (spin (- n 1)))))
(spin 50000)
(display "spun") (newline)
