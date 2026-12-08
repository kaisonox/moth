global hits: u64
let b: u8[80]
let n = host.cstr(0, b) else 0
if b == "/data/local/tmp/fuzz/a/very/long/path/name/that/runs/past/eight/words" { hits += 1 }
host.later(1, fn(e) {
    let p: u8[24]
    host.cstr(e.x, p) else { hits += 2; return }
    if starts(p, "/data/") && p != "/data/local/tmp/fuzz/a/v" { hits += 4 }
})
