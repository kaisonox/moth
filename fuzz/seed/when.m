global hits: u64
global big: u64

host.later(1, fn(e) when (e.x == 0 || e.x == 7) && s32(e.v(1)) >= 0 {
    hits += 1
})
host.later(2, fn(e) when (e.h(0) & 0xff) == 0 && e.b(2) <= 0 && e.s != -1 { return e.q })
host.later(3, fn(e) when e.w < 100 || u8(e.v(5)) == 3 {
    for i in 0..6 max 6 {
        big += e.v(i)
    }
    return big
})
