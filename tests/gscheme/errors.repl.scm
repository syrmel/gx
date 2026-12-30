; gscheme only: error messages; run as a REPL (stdin), which goes on after each
(car '())
(cdr 5)
undefined-thing
(set! also-undefined 1)
(1 2 3)
("not a procedure")
((lambda (x y) x) 1)
((lambda (x) x) 1 2)
(define (f a b . c) a)
(f 1)
(+ 1 "two")
(quotient 1 0)
(* 3037000500 3037000500)
(- (- 0 9223372036854775807) 2)
(substring "abc" 2 5)
(error "custom failure:" 42 "str" 'sym)
(apply + 1 2)
(length '(1 2 . 3))
(let ((x)) x)
()
'after-errors
(define ok 1)
ok
