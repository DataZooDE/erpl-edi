// The smallest own template: the invoice arrives as data (sys.inputs.view), never as markup.
#let inv = json(bytes(sys.inputs.view))
#set text(font: inv.fonts)
#set page(paper: "a4")
= #inv.title #inv.number
#for line in inv.lines [
  - #line.name: #line.net
]
