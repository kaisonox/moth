global fs: s64
global fu: u64

host.later(1, fn(e) {
    for i in 0..7 max 7 {
        fs += e.b(i)
    }
    for i in 0..e.x & 7 max 6 {
        fu += e.h(i)
    }
    if e.w < 0 && e.q > 4096 {
        fs -= e.w
    }
    return fu ^ e.q
})
