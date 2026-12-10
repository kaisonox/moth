global g: u64
percpu n: u64
fn add(a: u64, b: u64) -> u64 { return a + b }
fn large(v: u64) -> bool { return v > 4096 }
fn note(v: u64) { g += v }
fn pick(a: u64, b: u64, c: u64) -> u64 {
    if large(a) { return add(b, c) }
    let t = add(a, b)
    if t == 0 { return 0 }
    return t
}
fn rd(a: u64) -> u64 { return host.read(a) else 0 }
let z = pick(1, 2, 3) + rd(2)
note(z)
host.later(K, fn(e) {
    if large(e.x) { note(1) }
    n += add(e.v(0), 1)
    g += pick(e.x, e.v(1), e.s)
})
host.idle(fn() { note(add(1, 2)) })
return add(g, host.add3(rd(1), rd(9), pick(0, 0, 0)))
