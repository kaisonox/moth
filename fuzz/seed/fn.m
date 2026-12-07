global g: u64
percpu n: u64
percpu s: s64
global h = host.later(K, fn(e) {
    if e.v(0) != 3 || e.x == 0 { return }
    n += 1
    s += e.v(1)
    g += e.v(2)
    if e.x == 56 { g ^= 0x100 } else if e.s < 0 { g -= 1 }
})
global q = host.later(1, fn(e) => e.x > 3 && e.s != 0)
host.idle(fn() { n -= 1 })
