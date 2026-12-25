use std::collections::HashMap;
use std::io;

fn random() -> impl Iterator<Item = i64> {
    std::iter::successors(Some(42i64), |s| Some((s * 1103515245 + 12345) % 2147483648)).skip(1).map(|s| s / 1000)
}

fn words() {
    let mut counts: HashMap<String, u64> = HashMap::new();
    for line in io::stdin().lines() {
        for word in line.unwrap().split_whitespace() {
            *counts.entry(word.to_string()).or_insert(0) += 1;
        }
    }
    println!("{}\n{}", counts.len(), counts.values().max().unwrap());
}

fn sort() {
    let mut a: Vec<i64> = random().take(3_000_000).collect();
    a.sort();
    println!("{}", a.iter().enumerate().map(|(i, x)| x * (i as i64 % 7)).sum::<i64>());
}

const N: usize = 12;
struct Board { cols: [bool; N], up: [bool; 2 * N], down: [bool; 2 * N] }
impl Board {
    fn place(&mut self, r: usize) -> u64 {
        if r == N { return 1; }
        let mut n = 0;
        for c in 0..N {
            if self.cols[c] || self.up[r + c] || self.down[r + N - c] { continue; }
            self.set(r, c, true);
            n += self.place(r + 1);
            self.set(r, c, false);
        }
        n
    }
    fn set(&mut self, r: usize, c: usize, v: bool) {
        self.cols[c] = v;
        self.up[r + c] = v;
        self.down[r + N - c] = v;
    }
}

fn floyd() {
    let n = 400;
    let mut d: Vec<Vec<i32>> = (0..n).map(|i| (0..n).map(|j| ((i * n + j) * 7919 % 1009 + 1) as i32).collect()).collect();
    for k in 0..n {
        for i in 0..n {
            let first = d[i][k];
            for j in 0..n {
                d[i][j] = d[i][j].min(first + d[k][j]);
            }
        }
    }
    println!("{}", d.iter().flatten().sum::<i32>());
}

fn life() {
    let n = 16384;
    let mut a: Vec<bool> = random().take(n).map(|x| x % 3 == 0).collect();
    for _ in 0..400 {
        a = (0..n).map(|i| {
            let at = |i: usize| a[i % n] as u8;
            let (up, down) = (i + n - 128, i + 128);
            let near = at(up - 1) + at(up) + at(up + 1) + at(i + n - 1) + at(i + 1) + at(down - 1) + at(down) + at(down + 1);
            near == 3 || near == 2 && a[i]
        }).collect();
    }
    println!("{}", a.iter().filter(|&&x| x).count());
}

fn lcs() {
    let all: Vec<i32> = random().take(6000).map(|x| (x % 4) as i32).collect();
    let (x, y) = all.split_at(3000);
    let mut d = vec![vec![0u32; y.len() + 1]; x.len() + 1];
    for (i, a) in x.iter().enumerate() {
        for (j, b) in y.iter().enumerate() {
            d[i + 1][j + 1] = if a == b { d[i][j] + 1 } else { d[i][j + 1].max(d[i + 1][j]) };
        }
    }
    println!("{}", d[x.len()][y.len()]);
}

const LIMIT: usize = 600_000;

fn chain(n: usize, lengths: &mut [u32]) -> u32 {
    if n == 1 { return 1; }
    if n < LIMIT && lengths[n] != 0 { return lengths[n]; }
    let len = 1 + chain(if n % 2 == 0 { n / 2 } else { 3 * n + 1 }, lengths);
    if n < LIMIT { lengths[n] = len; }
    len
}

fn sieve() {
    let n = 10_000_000;
    let mut composite = vec![false; n];
    let mut sum = 0;
    for i in 2..n {
        if composite[i] { continue; }
        sum += i;
        for j in (i * i..n).step_by(i) { composite[j] = true; }
    }
    println!("{sum}");
}

/// Random numbers of 64 bits. Each new one takes the place of one that waits, which comes out.
struct Generator { state: u64, waiting: Vec<u64> }

impl Generator {
    fn new() -> Self {
        let mut g = Generator { state: 42, waiting: vec![] };
        g.waiting = (0..1024).map(|_| g.step()).collect();
        g
    }
    fn step(&mut self) -> u64 {
        self.state = self.state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        self.state
    }
    fn number(&mut self) -> u64 {
        let new = self.step();
        std::mem::replace(&mut self.waiting[(new >> 32) as usize % 1024], new)
    }
}

fn pi() {
    let mut g = Generator::new();
    let inside = (0..3_000_000).filter(|_| {
        let (x, y) = (g.number() >> 34, g.number() >> 34);
        x * x + y * y < 1 << 60
    }).count();
    println!("{inside}");
}

fn main() {
    match std::env::args().nth(1).unwrap().as_str() {
        "words" => words(),
        "sort" => sort(),
        "queens" => println!("{}", Board { cols: [false; N], up: [false; 2 * N], down: [false; 2 * N] }.place(0)),
        "floyd" => floyd(),
        "life" => life(),
        "lcs" => lcs(),
        "collatz" => { let mut lengths = vec![0; LIMIT]; println!("{}", (1..LIMIT).map(|i| chain(i, &mut lengths)).max().unwrap()); }
        "sieve" => sieve(),
        "pi" => pi(),
        _ => println!("0"),
    }
}
