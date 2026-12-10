let h: u64[4]
let b: u8[8]
let w: s16[4]
let s = 0
let i = 0

fn bucket(v: u64) -> u64 { return v % 4 }

while i < 8 max 8 {
    b[i] = i * 3
    i += 1
}
for v in 0..12 max 12 {
    h[bucket(v)] += v
}
for j in 0..4 max 4 {
    s = s * 10 + h[j]
}
w[0] = 0 - 7
w[3] = b[7]
if w[0] < 0 {
    s += w[3]
}
return s + b[2]
