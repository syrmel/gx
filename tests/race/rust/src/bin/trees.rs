// From the Benchmarks Game. Copyright © 2004-2008 Brent Fulgham,
// 2005-2024 Isaac Gouy. Revised BSD licence: see THIRD-PARTY.
// trees N: the binary-trees benchmark, one thread. The same lifetimes as
// C's regions, Go's regions and G's pools: each short-lived tree's nodes
// come from a bump arena that is reset for the next tree.
use bumpalo::Bump;

struct Node<'a> {
    left: Option<&'a Node<'a>>,
    right: Option<&'a Node<'a>>,
}

fn make<'a>(arena: &'a Bump, d: u32) -> &'a Node<'a> {
    if d == 0 {
        return arena.alloc(Node { left: None, right: None });
    }
    arena.alloc(Node { left: Some(make(arena, d - 1)), right: Some(make(arena, d - 1)) })
}

fn check(n: &Node) -> u64 {
    match (n.left, n.right) {
        (Some(l), Some(r)) => 1 + check(l) + check(r),
        _ => 1,
    }
}

fn main() {
    let max = std::env::args().nth(1).and_then(|s| s.parse().ok()).unwrap_or(18u32).max(6);
    {
        let a = Bump::new();
        println!("stretch tree of depth {}\t check: {}", max + 1, check(make(&a, max + 1)));
    }
    let long_arena = Bump::new();
    let long_lived = make(&long_arena, max);
    let mut tmp = Bump::new();
    let mut d = 4;
    while d <= max {
        let iters = 1u64 << (max - d + 4);
        let mut sum = 0;
        for _ in 0..iters {
            sum += check(make(&tmp, d));
            tmp.reset();
        }
        println!("{}\t trees of depth {}\t check: {}", iters, d, sum);
        d += 2;
    }
    println!("long lived tree of depth {}\t check: {}", max, check(long_lived));
}
