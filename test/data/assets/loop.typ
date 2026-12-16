// A hostile own template: it never ends. The helper's CPU or wall-clock limit stops it (write.template).
#let x = 0
#while true { x = x + 1 }
