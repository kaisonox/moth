global hits: u64[3]
host.later(1, fn(e) when e.x in [1, 3, 5] || e.s in [-5] {
    let k = e.v(0) & 7
    if k in [0, 2, e.x] { hits[0] += 1 }
    if !(e.v(1) + k in [20, 21]) { hits[1] += 1 }
    hits[2] += 1
})
let t = 0
for i in 0..10 max 10 { if i * 3 in [0, 9, 27, i] { t += i } }
return t
