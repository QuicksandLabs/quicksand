use std::io;

// Rust has no native variadic function for this type; a stack array
// borrowed as a slice expresses the same lifetime and element layout.
#[inline(never)]
fn trim(xs: &[i32]) -> &[i32] {
    &xs[1..]
}

#[inline(never)]
fn sample(i: i32) -> i32 {
    let xs = [i, i + 1, i + 2];
    trim(&xs).iter().copied().sum()
}

fn main() {
    let mut input = String::new();
    io::stdin().read_line(&mut input).unwrap();
    let n: i32 = input.trim().parse().unwrap();
    assert!(n > 0 && n <= 16_000_000);
    let mut total = 0_i64;
    for i in 1..=n {
        total += i64::from(sample(i));
    }
    println!("{total}");
}
