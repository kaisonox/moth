global n: u64
percpu p: u64
fn reg(q: u64) { for i in 0..q max 300 { host.on(fn(c) { p += q; return c.x - i }) } }
host.later(1, fn(e) {
    let k = e.x
    n += 1
    host.on(fn(a) when a.x == k {
        let j = a.x + n
        let k2 = k
        host.on(fn(b) when b.s != j { n += 10; return b.x / j + k2 })
        return j
    })
    reg(2)
    for i in 0..3 max 3 { host.on(fn(d) { return d.x / (d.v(0) - i) + k }) }
    return k
})
