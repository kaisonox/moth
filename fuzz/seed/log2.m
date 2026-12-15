global lh: u64[6]
percpu ph: u64[4]
let n = 5
for i in 0..n max 40 {
    lh[log2(i * 3) & 3] += 1
}
for i in 0..4 max 4 {
    host.later(i, fn(e) when e.x != 0 { ph[log2(e.x >> i) & 3] += 1; lh[log2(e.s) % 6] += log2(i) })
}
return log2(lh[1] + lh[2])
