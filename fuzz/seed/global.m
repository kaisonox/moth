global n: u64 = 4
global m = n * 7
m |= 8; m &= 0xf; m -= 1
return m
