global seen: u64
global cut: u64
global n: u64
n = 5000000003
let a: u64[4]
let s = 0
for i in 0..8 max 8 { if i < 4 { a[i] = i + 1 } }
for i in 0..4 max 4 { if i != 0 { s += 100 / i } }
for i in 5000000000..n max 4 { s += 1 }
let m = 2
for p in 0..m max 4 { for q in 0..m max 4 { for r in 0..m max 4 {
    for t in 0..m max 4 { for u in 0..m max 4 { s += a[p] } } } } }
host.later(K, fn(e) {
    for i in 0..e.x max 300 { seen += e.v(i) } else { cut += 1 }
    for i in 0..8 max 8 { if i < 6 { seen += e.v(i) } }
    seen += e.v(e.x & 7)
})
return s
