global g: u64
global last: s64
let base = 100
let neg = -7
let on = true
let h = host.idle(fn() { g += base })
let h2 = h
for i in 0..3 max 3 {
    let j = i * 10 + base
    host.later(i, fn(e) { if on && h == h2 { g += j + i + e.x } })
}
let n = 4
for i in 0..n max 6 {
    let w = i + 1
    host.later(K, fn(e) { last = neg * w + i; g ^= w << i })
}
base = 5
host.later(2, fn(e) { g += base / (e.x & 3) })
