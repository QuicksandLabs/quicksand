use std::io::{self, BufRead};

fn next(seed: i32) -> i32 {
    seed.wrapping_mul(1664525).wrapping_add(1013904223)
}

fn main() {
    let stdin = io::stdin();
    let mut input = stdin.lock().lines();
    let mut read = || input.next().unwrap().unwrap().parse::<i32>().unwrap();
    let task = read();
    let count = read() as usize;
    let mut seed = read();
    if task == 0 {
        let mut mix = 0;
        for _ in 0..count {
            seed = next(seed);
            mix ^= seed;
        }
        println!("{}", mix);
        return;
    }
    let mut items = Vec::new();
    for _ in 0..count {
        seed = next(seed);
        items.push(seed);
    }
    match task {
        1 => println!("{}", items.iter().copied().fold(0, i32::wrapping_add)),
        2 => {
            let mut copied = items.clone();
            copied.extend_from_slice(&items);
            println!("{}", copied.iter().copied().fold(0, i32::wrapping_add));
        }
        3 => {
            items.sort_unstable();
            println!("{} {} {}", items[0], items[count / 2], items[count - 1]);
        }
        _ => {
            let mut checksum = 0i32;
            for _ in 0..16 {
                for &x in &items {
                    checksum = checksum.wrapping_add(x);
                }
            }
            println!("{}", checksum);
        }
    }
}
