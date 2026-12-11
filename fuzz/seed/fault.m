global n: u64
n = 3

host.later(1, fn(e) {
    let y = e.v(e.x + 4)
    return y / (e.x - 1)
})

host.idle(fn() {
    let a: u64[4]
    for i in 0..4 max 4 { a[i] = 100 / (3 - i) }
    return a[0]
})

fn part(v: u64) -> u64 {
    let t = 0
    for i in 0..n max 300 { t += 100 / (i - v) }
    return t
}

return part(n - 1)
