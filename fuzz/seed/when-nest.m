global hits: u64

host.later(1, fn(e) when e.x == 0 || e.x == 7 && !(s32(e.v(1)) < 0) {
    hits += 1
})
host.later(2, fn(e) when !(e.x != 0 && e.s == -1) || (e.v(2) & 1 == 1 && e.v(3) > 5) { return 1 })
