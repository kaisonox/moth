const N = 4
const PORT: u64 = 0x1bb
const MASK = (1 << N) - 1
const LOW = -5000000000
const LOUD = N > 9 || LOW in [PORT, 3 - N] && !(MASK != 15)
global h: u64[N]
percpu q: u64[N]
fn f(a: u64) -> u64 { let t = 0
    for i in 0..N max 9 { t += a & MASK }
    return t }
host.later(N, fn(e) when e.x != PORT && e.v(N - 3) < MASK {
    let a: u16[N] = [N, MASK]
    for i in 0..N max N { a[i] += e.v(i)
        h[i] += 1 }
    if LOUD || e.x in [N, PORT] { return LOW }
    q[N - 1] += f(e.x)
    return a[N - 2] % N
})
let t = 0
while t < 100 max MASK { let N = 30
    for i in 0..N max 40 { t += N } }
