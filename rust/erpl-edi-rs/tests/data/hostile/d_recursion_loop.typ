#let f(n) = if n == 0 { 0 } else { f(n - 1) + 1 }
#let t = 0
#for i in range(1000000) { t += f(75) }
#t
