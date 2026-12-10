global lost: u64
global a = host.read(2) else 0
global b: u64 = host.read(3) else { lost += 1; return err }
host.later(1, fn(e) {
    let v = host.read(e.x) else {
        if err == 1 { lost += 1; return } else { return }
    }
    lost += v
})
host.later(2, fn(e) { return host.add3(host.read(e.x) else 1, a, b) })
