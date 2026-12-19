percpu pl: u64
percpu pa: u64[3]
global seen: u64
global top: u64
for i in 0..3 max 3 {
    host.later(i, fn(e) {
        pl += e.x
        pa[e.x % 3] += 1
        seen += lane(pl) + lane(pa[i]) + lane(pa[e.x % 3])
        if lane(pl) > 10 { top |= 1 }
    })
}
return pl + pa[1]
