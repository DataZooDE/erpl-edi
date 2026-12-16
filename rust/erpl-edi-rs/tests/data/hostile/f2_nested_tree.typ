#let f(d) = if d == 0 { [x] } else { block(inset: 1pt, f(d - 1) + f(d - 1)) }
#f(17)
