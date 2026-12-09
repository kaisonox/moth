global g: u64
let t: u8[64]
let n = 40
let s = 0
for i in 0..n max 200 {
    if i > 30 { break }
    t[i & 63] = i + 1
    for j in 0..i max 100 { s += t[j & 63] }
} else {
    s += 1000
}
let k = 0
while k < 90 max 120 { k += 7 } else { k = 0 }
fn find(x: u64) -> u64 {
    for i in 0..300 max 300 { if i * i >= x { return i } }
    return 999
}
host.later(K, fn(e) {
    for i in 0..e.x max 500 { g += e.v(1) }
    g += find(e.x)
})
return s + k + find(50)
