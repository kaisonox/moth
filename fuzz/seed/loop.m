global sum: u64
global cut: u64
fn tri(n: u64) -> u64 {
    let s = 0
    for i in 0..n max 8 { s += i }
    return s
}
let t = 0
for i in 0..4 max 4 { t += tri(i) }
for i in 0..100 max 3 { t += 1 } else { cut += 1 }
let n = 0
while n < 100 max 6 { n += 1; if n == 4 { break } } else { cut += 2 }
for i in 0..12 max 16 {
    let v = host.read(i) else continue
    if v > 15 { break }
    sum += v
}
host.later(K, fn(e) {
    for i in 0..e.x max 4 { sum += e.v(i) } else { cut += 4 }
    for j in 0..2 max 2 { for k in 0..2 max 2 { sum += j * k } }
})
return t + n
