global lsum: u64
host.later(1, fn(e) {
    let a: s16[7] = [e.x, -2, 70000, e.v(1) + 1]
    let b = [e.s, 3]
    let k = a[3]
    a = [b[0], k, 5]
    lsum += a[0] + a[1] + a[2] + a[3] + b[1]
})
let c: u8[12] = [1, 2, 3, 4, 5, 6, 7, 8, 9]
let d = [0x123456789, -1, 2]
let t = 0
for i in 0..12 max 12 { t = t * 3 + c[i] }
return t + d[0] + d[1]
