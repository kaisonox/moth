global hits: u64
let b: u8[80]
let n = host.cstr(0, b) else 0
if b == "/data/local/tmp/fuzz/a/very/long/path/name/that/runs/past/eight/words" { hits += 1 }
host.later(1, fn(e) {
    let p: u8[24]
    host.cstr(e.x, p) else { hits += 2; return }
    if starts(p, "/data/") && p != "/data/local/tmp/fuzz/a/v" { hits += 4 }
})

let q: u8[23] = "/data/local/tmp/public"
if starts(q, "/data/") { hits += 8 }
q = "/sys"
if q == "/sys" { hits += 16 }

host.idle(fn() {
    let r: u8[8] = "abcd"
    for i in 0..3 max 3 { let t: u8[16] = "/data/local/tmp"
        if t[i] == r[0] { hits += 32 } }
    return r[3]
})
