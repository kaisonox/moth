let s = 0
for i in 0..40 max 40 {
    s += i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i + i - 7 / (i - 3)
}
fn pick(x: u64) -> u64 {
    let b = x == 5
    if b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || b || x == 9 { return 1 }
    return 0
}
return s + pick(s & 15)
