global wl: u64[4]
host.later(1, fn(e) {
    let t = 0
    for f in [1, e.x & 3, 3] {
        if f == 2 { continue }
        wl[f] += 1
        t += f
    }
    for y in [e.s, -1, t] { t = t * 3 + y } else { t = 0 }
    wl[0] += t
})
let s = 0
for i in 0..3 max 3 {
    for x in [i, i * 7, 0x100000000] { s = s * 5 + x
        s ^= s >> 3
        s += s * 7 + s * 11 + s * 13 }
}
return s
