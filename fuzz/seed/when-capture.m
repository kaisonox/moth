global g: u64
let z = 0
let lo = -3
let want = K
host.later(1, fn(e) when (e.x == z && e.s > lo) || e.x == want || e.v(1) != z { g += 1 })
for i in 0..2 max 2 {
    host.later(i, fn(e) when e.x == i || u8(e.v(0)) == z { g += 4 })
}
let n = 2
for i in 0..n max 2 {
    let j = i * 2
    host.later(K, fn(e) when e.x != j && !(e.s < lo) { g ^= 1 << j })
}
want = 0
