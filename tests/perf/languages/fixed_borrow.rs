use std::io;

#[inline(never)]
fn inspect(values: &[i32; 5]) -> i32 {
    values[0] + values.iter().copied().sum::<i32>()
        + values.iter().filter(|&&v| v == values[2]).count() as i32
}

#[inline(never)]
fn sample(index: i32) -> i32 {
    let base = index & 255;
    let values = [base, base + 1, base + 2, base + 3, base + 4];
    inspect(&values)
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
