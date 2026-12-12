global seen: u64

host.later(1, fn(e) when e.n == "" || starts(e.n, "\x15") && e.t != "abcde" {
    seen += 1
})
host.later(2, fn(e) {
    if starts(e.t, "\0\0") || e.n == "sh" { return 1 }
    return 2
})
