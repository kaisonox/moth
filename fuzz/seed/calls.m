global g: u64
fn sum(n: u64) -> u64 {
    let s = 0
    for i in 0..n max 8 { s += i }
    return s
}
fn fill(v: u64) -> u64 {
    let t: u8[16]
    for i in 0..v max 16 { t[i] = i + 1 }
    return t[v & 15] + sum(v)
}
fn twice(n: u64) -> u64 { return sum(n) * 2 }
fn walk(a: u64, b: u64, c: u64) -> u64 {
    let s = 0
    for i in 0..3 max 3 { s += fill(a + i) + twice(b) }
    if c > 4 { return s }
    return s + c
}
let t: u8[8]
let k = 2
t[k] = 7
let z = walk(1, 2, 3) + t[k]
host.later(K, fn(e) {
    g += walk(e.x, e.v(0), e.s)
    g += e.x
})
return z + sum(4)
