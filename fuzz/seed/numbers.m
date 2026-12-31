global got: u64
let t = [1, -2, K]
got = host.sum(2, t) else 7
host.later(1, fn(e) {
    let a = [e.x, 2, -3]
    let b: s64[4]
    for i in 0..4 max 4 { b[i] = e.v(i) - i }
    b[e.v(0) & 3] += 5
    got += host.sum(e.x, a) else return
    let n = host.sum(e.v(1), b) else { got += 1; return err }
    got += host.sum(0) else 1
    return n + a[2] + b[3]
})
