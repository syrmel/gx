//! te: a tiny recursive descent parser and evaluation engine for math
//! expressions. A port to Rust of tinyexpr's tinyexpr.c (codeplea/tinyexpr
//! ba2e32b), SPDX-License-Identifier: Zlib, Copyright (c) 2015-2026 Lewis Van
//! Winkle (<http://CodePlea.com>). This is an altered version of that
//! software, not the original; the licence's notice is in THIRD-PARTY. The
//! counterpart of tests/corpus/tinyexpr/te.gx.
//!
//! The original's compile-time options are fields of [`Options`]; its
//! closures are `dyn Fn`; `te_free` is the arena's reset.

use bumpalo::collections::Vec as BumpVec;
use bumpalo::Bump;
use std::cell::Cell;

const MAX_DEPTH: u32 = 512;

#[derive(Clone, Copy, Default)]
pub struct Options {
    /// `TE_POW_FROM_RIGHT`: a^b^c = a^(b^c), -a^b = -(a^b)
    pub pow_from_right: bool,
    /// `TE_NAT_LOG`: log is the natural logarithm
    pub nat_log: bool,
}

/// A function of the expression language, by its number of arguments
#[derive(Clone, Copy)]
pub enum Func<'a> {
    F0(&'a dyn Fn() -> f64),
    F1(&'a dyn Fn(f64) -> f64),
    F2(&'a dyn Fn(f64, f64) -> f64),
    F3(&'a dyn Fn(f64, f64, f64) -> f64),
    F4(&'a dyn Fn(f64, f64, f64, f64) -> f64),
    F5(&'a dyn Fn(f64, f64, f64, f64, f64) -> f64),
    F6(&'a dyn Fn(f64, f64, f64, f64, f64, f64) -> f64),
    F7(&'a dyn Fn(f64, f64, f64, f64, f64, f64, f64) -> f64),
}

impl Func<'_> {
    #[must_use]
    pub fn arity(self) -> usize {
        match self {
            Func::F0(_) => 0,
            Func::F1(_) => 1,
            Func::F2(_) => 2,
            Func::F3(_) => 3,
            Func::F4(_) => 4,
            Func::F5(_) => 5,
            Func::F6(_) => 6,
            Func::F7(_) => 7,
        }
    }
}

/// What a name stands for: a variable the host may change between
/// evaluations, or a function (pure: may be folded when compiling)
#[derive(Clone, Copy)]
pub enum Binding<'a> {
    Var(&'a Cell<f64>),
    Func { f: Func<'a>, pure: bool },
}

#[derive(Clone, Copy)]
pub struct Variable<'a> {
    pub name: &'a str,
    pub to: Binding<'a>,
}

/// A node of the syntax tree, its arguments side by side in the arena
pub enum Expr<'a> {
    Constant(f64),
    Bound(&'a Cell<f64>),
    Call {
        f: Func<'a>,
        args: &'a mut [Expr<'a>],
        pure: bool,
    },
}

/// A binary operator's precedence, lowest first; `None` for tokens that are
/// never one (e.g. unary "!")
#[derive(Clone, Copy, PartialEq, Eq)]
enum Prec {
    None,
    List,
    Or,
    And,
    Eq,
    Rel,
    Sum,
    Term,
    Pow,
}

impl Prec {
    fn tighter(self) -> Prec {
        match self {
            Prec::None => Prec::List,
            Prec::List => Prec::Or,
            Prec::Or => Prec::And,
            Prec::And => Prec::Eq,
            Prec::Eq => Prec::Rel,
            Prec::Rel => Prec::Sum,
            Prec::Sum => Prec::Term,
            Prec::Term | Prec::Pow => Prec::Pow,
        }
    }
}

/// The operators that have to be told apart
#[derive(Clone, Copy, PartialEq, Eq)]
enum Op {
    Add,
    Sub,
    Not,
    Pow,
    Other,
}

#[derive(Clone, Copy)]
enum Token<'a> {
    Error,
    End,
    Separator,
    Open,
    Close,
    Number(f64),
    Variable(&'a Cell<f64>),
    Function { f: Func<'a>, pure: bool },
    Infix { f: Func<'a>, op: Op, prec: Prec },
}

fn truth(b: bool) -> f64 {
    f64::from(u8::from(b))
}

#[allow(
    clippy::cast_precision_loss,
    clippy::cast_possible_truncation,
    clippy::cast_sign_loss
)] // the original's conversions
mod math {
    pub fn fac(a: f64) -> f64 {
        if a.is_nan() || a < 0.0 {
            return f64::NAN;
        }
        if a > f64::from(u32::MAX) {
            return f64::INFINITY;
        }
        let mut result: u64 = 1;
        for i in 1..=u64::from(a as u32) {
            let Some(next) = result.checked_mul(i) else {
                return f64::INFINITY;
            };
            result = next;
        }
        result as f64
    }

    fn gcd(mut a: u64, mut b: u64) -> u64 {
        while b != 0 {
            (a, b) = (b, a % b);
        }
        a
    }

    pub fn ncr(n: f64, r: f64) -> f64 {
        if n.is_nan() || r.is_nan() || n < 0.0 || r < 0.0 || n < r {
            return f64::NAN;
        }
        if n > f64::from(u32::MAX) || r > f64::from(u32::MAX) {
            return f64::INFINITY;
        }
        let (un, mut ur) = (u64::from(n as u32), u64::from(r as u32));
        let mut result: u64 = 1;
        if ur > un / 2 {
            ur = un - ur;
        }
        for i in 1..=ur {
            // result * m / i is an exact integer, so reduce by gcd(result, i)
            // first and the remaining divisor of i must divide m
            let mut m = un - ur + i;
            let g = gcd(result, i);
            result /= g;
            m /= i / g;
            let Some(next) = result.checked_mul(m) else {
                return f64::INFINITY;
            };
            result = next;
        }
        result as f64
    }

    pub fn npr(n: f64, r: f64) -> f64 {
        ncr(n, r) * fac(r)
    }
}

/// The built-in functions, all pure
fn builtin(name: &[u8], opts: Options) -> Option<Binding<'static>> {
    use Func::{F0, F1, F2};
    let f = match name {
        b"abs" => F1(&f64::abs),
        b"acos" => F1(&f64::acos),
        b"asin" => F1(&f64::asin),
        b"atan" => F1(&f64::atan),
        b"atan2" => F2(&f64::atan2),
        b"ceil" => F1(&f64::ceil),
        b"cos" => F1(&f64::cos),
        b"cosh" => F1(&f64::cosh),
        b"e" => F0(&|| std::f64::consts::E),
        b"exp" => F1(&f64::exp),
        b"fac" => F1(&math::fac),
        b"floor" => F1(&f64::floor),
        b"ln" => F1(&f64::ln),
        b"log" if opts.nat_log => F1(&f64::ln),
        b"log" | b"log10" => F1(&f64::log10),
        b"ncr" => F2(&math::ncr),
        b"npr" => F2(&math::npr),
        b"pi" => F0(&|| std::f64::consts::PI),
        b"pow" => F2(&f64::powf),
        b"sin" => F1(&f64::sin),
        b"sinh" => F1(&f64::sinh),
        b"sqrt" => F1(&f64::sqrt),
        b"tan" => F1(&f64::tan),
        b"tanh" => F1(&f64::tanh),
        _ => return None,
    };
    Some(Binding::Func { f, pure: true })
}

/// Powers of ten up to 1e22 are exact doubles, so dividing by one gives a
/// correctly rounded literal where multiplying by pow(10, -n) was an ulp off
const EXACT_POW10: [f64; 23] = [
    1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16,
    1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
];

struct Parser<'s, 'a> {
    text: &'s [u8],
    next: usize,
    token: Token<'a>,
    lookup: &'s [Variable<'a>],
    opts: Options,
    applied_unary: bool,
    depth: u32,
    arena: &'a Bump,
}

impl<'a> Parser<'_, 'a> {
    fn at(&self, i: usize) -> u8 {
        self.text.get(i).copied().unwrap_or(0)
    }

    /// A decimal or hex constant, parsed by hand so that the result doesn't
    /// depend on `LC_NUMERIC`
    fn number(&mut self) -> Token<'a> {
        let mut p = self.next;
        let mut value = 0.0_f64;

        if self.at(p) == b'0'
            && matches!(self.at(p + 1), b'x' | b'X')
            && self.at(p + 2).is_ascii_hexdigit()
        {
            p += 2;
            while let Some(d) = char::from(self.at(p)).to_digit(16) {
                value = value * 16.0 + f64::from(d);
                p += 1;
            }
        } else {
            let mut exponent = 0_i64;
            let mut digits = 0_usize;
            while self.at(p).is_ascii_digit() {
                value = value * 10.0 + f64::from(self.at(p) - b'0');
                p += 1;
                digits += 1;
            }
            if self.at(p) == b'.' {
                p += 1;
                while self.at(p).is_ascii_digit() {
                    value = value * 10.0 + f64::from(self.at(p) - b'0');
                    p += 1;
                    digits += 1;
                    exponent -= 1;
                }
            }
            if digits == 0 {
                // a lone '.' is not a number
                return Token::Error;
            }
            if matches!(self.at(p), b'e' | b'E') {
                // only consume the exponent if digits follow it, so that "1e"
                // still parses as the number 1 then the variable e
                let mut ep = p + 1;
                let mut sign = 1;
                let mut e = 0_i64;
                match self.at(ep) {
                    b'+' => ep += 1,
                    b'-' => {
                        sign = -1;
                        ep += 1;
                    }
                    _ => {}
                }
                if self.at(ep).is_ascii_digit() {
                    while self.at(ep).is_ascii_digit() {
                        if e < 100_000_000 {
                            e = e * 10 + i64::from(self.at(ep) - b'0');
                        }
                        ep += 1;
                    }
                    exponent += sign * e;
                    p = ep;
                }
            }
            // the zero check keeps a huge exponent from producing 0 * inf
            if exponent != 0 && value != 0.0 {
                match usize::try_from(-exponent)
                    .ok()
                    .and_then(|i| EXACT_POW10.get(i))
                {
                    Some(power) if exponent < 0 => value /= power,
                    #[allow(clippy::cast_precision_loss)] // below 2^53
                    _ => value *= 10.0_f64.powf(exponent as f64),
                }
            }
        }
        self.next = p;
        Token::Number(value)
    }

    fn accept(&mut self, c: u8) -> bool {
        let found = self.at(self.next) == c;
        if found {
            self.next += 1;
        }
        found
    }

    fn name(&mut self) -> Token<'a> {
        let start = self.next;
        while self.at(self.next).is_ascii_alphanumeric() || self.at(self.next) == b'_' {
            self.next += 1;
        }
        let name = &self.text[start..self.next];
        let found = self
            .lookup
            .iter()
            .find(|v| v.name.as_bytes() == name)
            .map(|v| v.to)
            .or_else(|| builtin(name, self.opts));
        match found {
            Some(Binding::Var(v)) => Token::Variable(v),
            Some(Binding::Func { f, pure }) => Token::Function { f, pure },
            None => Token::Error,
        }
    }

    fn advance(&mut self) {
        let infix = |f: &'static dyn Fn(f64, f64) -> f64, op, prec| Token::Infix {
            f: Func::F2(f),
            op,
            prec,
        };
        self.token = loop {
            let first = self.at(self.next);
            if first == 0 {
                break Token::End;
            }
            if first.is_ascii_digit() || first == b'.' {
                break self.number();
            }
            if first.is_ascii_alphabetic() {
                break self.name();
            }
            self.next += 1;
            break match first {
                b'+' => infix(&|a, b| a + b, Op::Add, Prec::Sum),
                b'-' => infix(&|a, b| a - b, Op::Sub, Prec::Sum),
                b'*' => infix(&|a, b| a * b, Op::Other, Prec::Term),
                b'/' => infix(&|a, b| a / b, Op::Other, Prec::Term),
                b'^' => infix(&f64::powf, Op::Pow, Prec::Pow),
                b'%' => infix(&|a, b| a % b, Op::Other, Prec::Term),
                b'!' => {
                    if self.accept(b'=') {
                        #[allow(clippy::float_cmp)] // the language's !=
                        infix(&|a, b| truth(a != b), Op::Other, Prec::Eq)
                    } else {
                        Token::Infix {
                            f: Func::F1(&|a| truth(a == 0.0)),
                            op: Op::Not,
                            prec: Prec::None,
                        }
                    }
                }
                #[allow(clippy::float_cmp)] // the language's ==
                b'=' if self.accept(b'=') => infix(&|a, b| truth(a == b), Op::Other, Prec::Eq),
                b'<' if self.accept(b'=') => infix(&|a, b| truth(a <= b), Op::Other, Prec::Rel),
                b'<' => infix(&|a, b| truth(a < b), Op::Other, Prec::Rel),
                b'>' if self.accept(b'=') => infix(&|a, b| truth(a >= b), Op::Other, Prec::Rel),
                b'>' => infix(&|a, b| truth(a > b), Op::Other, Prec::Rel),
                b'&' if self.accept(b'&') => {
                    infix(&|a, b| truth(a != 0.0 && b != 0.0), Op::Other, Prec::And)
                }
                b'|' if self.accept(b'|') => {
                    infix(&|a, b| truth(a != 0.0 || b != 0.0), Op::Other, Prec::Or)
                }
                b'(' => Token::Open,
                b')' => Token::Close,
                b',' => Token::Separator,
                b' ' | b'\t' | b'\n' | b'\r' => continue,
                _ => Token::Error,
            };
        };
    }

    fn call1(&self, f: Func<'a>, a: Expr<'a>) -> Expr<'a> {
        Expr::Call {
            f,
            args: self.arena.alloc([a]),
            pure: true,
        }
    }

    fn call2(&self, f: Func<'a>, a: Expr<'a>, b: Expr<'a>) -> Expr<'a> {
        Expr::Call {
            f,
            args: self.arena.alloc([a, b]),
            pure: true,
        }
    }

    fn close(&mut self) {
        if matches!(self.token, Token::Close) {
            self.advance();
        } else {
            self.token = Token::Error;
        }
    }

    /// `<base> = <constant> | <variable> | <function-0> {"(" ")"} |
    /// <function-1> <power> | <function-X> "(" <expr> {"," <expr>} ")" |
    /// "(" <list> ")"`
    fn base(&mut self) -> Option<Expr<'a>> {
        Some(match self.token {
            Token::Number(value) => {
                self.advance();
                Expr::Constant(value)
            }
            Token::Variable(v) => {
                self.advance();
                Expr::Bound(v)
            }
            Token::Function { f, pure } => {
                let n = f.arity();
                let mut args = BumpVec::with_capacity_in(n, self.arena);
                self.advance();
                if n == 1 {
                    args.push(self.power()?);
                } else if matches!(self.token, Token::Open) {
                    self.advance();
                    while args.len() < n {
                        args.push(self.binary(Prec::Or)?);
                        if args.len() < n {
                            if !matches!(self.token, Token::Separator) {
                                break;
                            }
                            self.advance();
                        }
                    }
                    if args.len() == n {
                        self.close();
                    } else {
                        self.token = Token::Error;
                    }
                } else if n != 0 {
                    // parentheses are optional only on a 0-arity function
                    self.token = Token::Error;
                }
                Expr::Call {
                    f,
                    args: args.into_bump_slice_mut(),
                    pure,
                }
            }
            Token::Open => {
                self.advance();
                let inner = self.binary(Prec::List)?;
                self.close();
                inner
            }
            _ => {
                self.token = Token::Error;
                Expr::Constant(f64::NAN)
            }
        })
    }

    /// `<power> = {("-" | "+" | "!")} <base>`
    fn power(&mut self) -> Option<Expr<'a>> {
        let mut negative = false;
        let mut logical = 0;
        // a sign after a "!" is dropped, since !(-x) == !x
        while let Token::Infix {
            op: op @ (Op::Add | Op::Sub | Op::Not),
            ..
        } = self.token
        {
            if op == Op::Not {
                logical = if logical == 1 { 2 } else { 1 };
            } else if logical == 0 && op == Op::Sub {
                negative = !negative;
            }
            self.advance();
        }
        let unary: Option<&'static dyn Fn(f64) -> f64> = match (negative, logical) {
            (false, 0) => None,
            (false, 1) => Some(&|a| truth(a == 0.0)),
            (false, _) => Some(&|a| truth(a != 0.0)),
            (true, 0) => Some(&|a: f64| -a),
            // the original negates the comparison's int, so false stays +0
            (true, 1) => Some(&|a| if a == 0.0 { -1.0 } else { 0.0 }),
            (true, _) => Some(&|a| if a == 0.0 { 0.0 } else { -1.0 }),
        };

        if self.depth >= MAX_DEPTH {
            self.token = Token::Error;
            return None;
        }
        self.depth += 1;
        let parsed = self.base();
        self.depth -= 1;
        let mut result = parsed?;
        if let Some(f) = unary {
            result = self.call1(Func::F1(f), result);
        }
        // distinguishes "-1" from "(-1)" for factor(), which must only hoist
        // unary operators actually written to the left of a "^". Set last so
        // nested parsing inside base() can't clobber it
        self.applied_unary = unary.is_some();
        Some(result)
    }

    /// `<factor> = <power> {"^" <power>}`, right to left
    fn factor_from_right(&mut self) -> Option<Expr<'a>> {
        let mut result = self.power()?;

        // a unary operator written before the chain applies to all of it
        let mut left = None;
        if self.applied_unary {
            result = match result {
                Expr::Call {
                    f: f @ Func::F1(_),
                    args,
                    pure: true,
                } => {
                    left = Some(f);
                    std::mem::replace(&mut args[0], Expr::Constant(0.0))
                }
                other => other,
            };
        }

        // where the next exponent inserts, to make "^" go right to left. A
        // unary operator on an exponent applies to the whole chain after it,
        // so the slot moves inside the unary node. `path` holds the argument
        // numbers from the root to the slot
        let mut path = BumpVec::new_in(self.arena);
        let mut first = true;
        while matches!(self.token, Token::Infix { op: Op::Pow, .. }) {
            self.advance();
            let exponent = self.power()?;
            let unary = self.applied_unary;
            let pow = Func::F2(&f64::powf);
            if first {
                result = self.call2(pow, result, exponent);
                path.push(1);
                if unary {
                    path.push(0);
                }
                first = false;
            } else {
                let mut slot = &mut result;
                for &i in &path {
                    let Expr::Call { args, .. } = slot else {
                        return None;
                    };
                    slot = &mut args[i];
                }
                let base = std::mem::replace(slot, Expr::Constant(0.0));
                *slot = self.call2(pow, base, exponent);
                path.push(1);
                if unary {
                    path.push(0);
                }
            }
        }

        if let Some(f) = left {
            result = self.call1(f, result);
        }
        Some(result)
    }

    fn operand(&mut self, prec: Prec) -> Option<Expr<'a>> {
        match prec {
            Prec::Pow => self.power(),
            Prec::Term if self.opts.pow_from_right => self.factor_from_right(),
            Prec::Term => self.binary(Prec::Pow),
            _ => self.binary(prec.tighter()),
        }
    }

    /// One precedence level of left-associative binary operators:
    /// ```text
    /// <list> = <or> {"," <or>}          <or>  = <and> {"||" <and>}
    /// <and>  = <eq> {"&&" <eq>}         <eq>  = <rel> {("==" | "!=") <rel>}
    /// <rel>  = <sum> {("<" | "<=" | ">" | ">=") <sum>}
    /// <sum>  = <term> {("+" | "-") <term>}
    /// <term> = <factor> {("*" | "/" | "%") <factor>}
    /// <pow>  = <power> {"^" <power>}    (only without pow_from_right)
    /// ```
    fn binary(&mut self, prec: Prec) -> Option<Expr<'a>> {
        let mut result = self.operand(prec)?;
        loop {
            let f = match self.token {
                Token::Infix { f, prec: p, .. } if p == prec => f,
                Token::Separator if prec == Prec::List => Func::F2(&|_, b| b),
                _ => return Some(result),
            };
            self.advance();
            let right = self.operand(prec)?;
            result = self.call2(f, result, right);
        }
    }
}

/// The value of the tree
#[must_use]
pub fn eval(n: &Expr) -> f64 {
    match n {
        Expr::Constant(value) => *value,
        Expr::Bound(v) => v.get(),
        Expr::Call { f, args, .. } => apply(*f, args),
    }
}

/// The function on its arguments' values, evaluated in order
fn apply(f: Func, a: &[Expr]) -> f64 {
    let v = |i: usize| eval(&a[i]);
    match f {
        Func::F0(f) => f(),
        Func::F1(f) => f(v(0)),
        Func::F2(f) => f(v(0), v(1)),
        Func::F3(f) => f(v(0), v(1), v(2)),
        Func::F4(f) => f(v(0), v(1), v(2), v(3)),
        Func::F5(f) => f(v(0), v(1), v(2), v(3), v(4)),
        Func::F6(f) => f(v(0), v(1), v(2), v(3), v(4), v(5)),
        Func::F7(f) => f(v(0), v(1), v(2), v(3), v(4), v(5), v(6)),
    }
}

/// Folds what only pure functions and constants make; constants and variables
/// are left as they are
fn optimize(n: &mut Expr) {
    let Expr::Call {
        args, pure: true, ..
    } = n
    else {
        return;
    };
    let mut known = true;
    for a in args.iter_mut() {
        optimize(a);
        known &= matches!(a, Expr::Constant(_));
    }
    if known {
        *n = Expr::Constant(eval(n));
    }
}

/// Parses the expression into a tree in `arena`.
///
/// # Errors
/// The position of the error as the original's `*error`: 1-based, -1 when no
/// tree could be built.
pub fn compile<'a>(
    expression: &[u8],
    variables: &[Variable<'a>],
    opts: Options,
    arena: &'a Bump,
) -> Result<Expr<'a>, isize> {
    let mut parser = Parser {
        text: expression,
        next: 0,
        token: Token::End,
        lookup: variables,
        opts,
        applied_unary: false,
        depth: 0,
        arena,
    };
    parser.advance();
    let mut root = parser.binary(Prec::List).ok_or(-1_isize)?;
    if !matches!(parser.token, Token::End) {
        return Err(parser.next.max(1).cast_signed());
    }
    optimize(&mut root);
    Ok(root)
}
