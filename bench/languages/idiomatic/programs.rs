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
    let mut d: Vec<Vec<i64>> = (0..n).map(|i| (0..n).map(|j| ((i * n + j) * 7919 % 1009 + 1) as i64).collect()).collect();
    for k in 0..n {
        for i in 0..n {
            for j in 0..n {
                d[i][j] = d[i][j].min(d[i][k] + d[k][j]);
            }
        }
    }
    println!("{}", d.iter().flatten().sum::<i64>());
}

fn life() {
    let n = 16384;
    let mut a: Vec<bool> = random().take(n).map(|x| x % 3 == 0).collect();
    let offsets = [1, 127, 128, 129, n - 1, n - 127, n - 128, n - 129];
    for _ in 0..400 {
        a = (0..n).map(|i| {
            let near = offsets.iter().filter(|&d| a[(i + d) % n]).count();
            near == 3 || near == 2 && a[i]
        }).collect();
    }
    println!("{}", a.iter().filter(|&&x| x).count());
}

fn lcs() {
    let all: Vec<i64> = random().take(6000).map(|x| x % 4).collect();
    let (x, y) = all.split_at(3000);
    let mut d = vec![vec![0u32; y.len() + 1]; x.len() + 1];
    for (i, a) in x.iter().enumerate() {
        for (j, b) in y.iter().enumerate() {
            d[i + 1][j + 1] = if a == b { d[i][j] + 1 } else { d[i][j + 1].max(d[i + 1][j]) };
        }
    }
    println!("{}", d[x.len()][y.len()]);
}

fn chain(n: u64, known: &mut HashMap<u64, u32>) -> u32 {
    if n == 1 { return 1; }
    if let Some(&len) = known.get(&n) { return len; }
    let len = 1 + chain(if n % 2 == 0 { n / 2 } else { 3 * n + 1 }, known);
    known.insert(n, len);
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

fn main() {
    match std::env::args().nth(1).unwrap().as_str() {
        "words" => words(),
        "sort" => sort(),
        "queens" => println!("{}", Board { cols: [false; N], up: [false; 2 * N], down: [false; 2 * N] }.place(0)),
        "floyd" => floyd(),
        "life" => life(),
        "lcs" => lcs(),
        "collatz" => { let mut known = HashMap::new(); println!("{}", (1..600_000).map(|i| chain(i, &mut known)).max().unwrap()); }
        "sieve" => sieve(),
        _ => println!("0"),
    }
}
