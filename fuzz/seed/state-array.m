percpu hist: u64[4]
global last: s64[3]

host.later(1, fn(e) {
    hist[e.x & 3] += 1
    last[e.v(1) & 1] -= 1
    for i in 0..3 max 3 { last[i] |= e.s & 1 }
})
let t = 0
for i in 0..4 max 4 { t += hist[i] }
let n = 3
for j in 0..n max 40 { t += last[j] }
return t
