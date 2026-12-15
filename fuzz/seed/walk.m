global wsum: u64[3]
percpu wlo: u64[2]
global wn: u64

host.later(1, fn(e) {
    let b: s16[12]
    let t = 0
    for x in e.v {
        if x == 0 { continue }
        b[x & 7] = 0 - x
        t += x
    }
    for y in b { if y < -40 { break }
        t ^= y }
    wsum[t & 1] += t
    wlo[t & 1] += 1
})
for p in wsum { wn += p }
for q in wlo { wn += q }
let a: u8[40]
a[3] = 9
let s = 0
for x in a {
    a[39] = x + 1
    s = s * 3 + x
    s ^= s >> 7
    s += s * 5 + s * 9 + s * 17
} else { s = 1 }
return s
