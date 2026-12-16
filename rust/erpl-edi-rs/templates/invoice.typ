// erpl_edi bundled invoice template: "DIN 5008 classic" (ADR 0007 decision 4, user decision 2026-12-16).
//
// DIN 5008 form B: left margin 25 mm, right 20 mm; return line at 45 mm, address zone 62.7-90 mm (85 mm wide);
// info block at 125 mm from the left edge; fold marks at 105 and 210 mm, hole mark at 148.5 mm.
//
// All invoice text arrives as data: sys.inputs.view is a JSON string built by erpl-edi-rs, with every label chosen
// and every number and date formatted there. Strings are only ever placed as text, never evaluated as markup.
#let inv = json(bytes(sys.inputs.view))

#let grey = luma(110)
#let light = luma(190)
#let accent = if inv.accent == none { black } else { rgb(inv.accent) }
#let rule-colour = if inv.accent == none { black } else { accent }
#let tm = 12mm
#let at-abs(x, y, body) = place(top + left, dx: x - 25mm, dy: y - tm, body)
#let lines-of(xs) = xs.map(x => [#x]).join(linebreak())
#let opt(x) = if x == none { "" } else { x }

#set document(title: inv.doc_title, author: inv.author)
#set text(font: inv.fonts, size: 9.5pt, lang: inv.lang, hyphenate: false)
#set par(leading: 0.55em, spacing: 0.9em)
#set page(
  paper: "a4",
  margin: (left: 25mm, right: 20mm, top: tm, bottom: 36mm),
  background: context if counter(page).get().first() == 1 {
    let c = luma(120)
    place(top + left, dy: 105mm, line(length: 5mm, stroke: 0.3pt + c))
    place(top + left, dy: 148.5mm, line(length: 8mm, stroke: 0.3pt + c))
    place(top + left, dy: 210mm, line(length: 5mm, stroke: 0.3pt + c))
  },
  footer: context {
    set text(size: 7pt, fill: grey)
    line(length: 100%, stroke: 0.4pt + grey)
    v(1mm)
    grid(columns: (1fr, 1.3fr, 1fr), column-gutter: 4mm,
      ..inv.footer.cols.map(c => lines-of(c)))
    if inv.footer.text != none { v(1mm); align(center, inv.footer.text) }
    align(right, inv.page.page + " " + str(counter(page).get().first()) + " " + inv.page.of + " "
      + str(counter(page).final().first()))
  },
)

// Sender block and logo
#at-abs(25mm, 12mm, block(width: 95mm, {
  set text(size: 8.5pt, fill: grey)
  if inv.seller.name != none { text(weight: "bold", fill: black, inv.seller.name); linebreak() }
  inv.seller.lines.join(", ")
}))
#if inv.logo != none {
  at-abs(140mm, 12mm, box(width: 50mm, height: 22mm, align(right + top, image(inv.logo, width: 50mm, height: 22mm, fit: "contain"))))
}

// Address window (left) and info block (right) share one flow row starting at 45 mm, so the body below starts at
// 100 mm or, when the info block is longer, right below it. Return line 45-50 mm, address zone 62.7-90 mm (85 mm
// wide); the info block starts at 50 mm, 125 mm from the left edge.
#v(45mm - tm)
#grid(columns: (85mm, 15mm, 1fr),
  {
    box(width: 85mm, height: 5mm, clip: true, align(bottom, text(size: 6.5pt, fill: grey, underline(inv.sender_line))))
    v(12.7mm, weak: false)
    box(width: 85mm, height: 27.3mm, clip: true, inset: (top: 2pt), {
      if inv.buyer.name != none { inv.buyer.name; linebreak() }
      lines-of(inv.buyer.lines)
    })
  },
  [],
  {
    v(5mm)
    set text(size: 8pt)
    grid(columns: (auto, 1fr), row-gutter: 1.5mm, column-gutter: 2mm, align: (left, right),
      ..inv.info.map(r => (text(fill: grey, r.at(0)), r.at(1))).flatten())
    if inv.contact.len() > 0 {
      v(2mm)
      line(length: 100%, stroke: 0.3pt + grey)
      v(1mm)
      text(size: 7.5pt, fill: grey, lines-of(inv.contact))
    }
  },
)
#v(10mm)
#text(size: 14pt, weight: "bold", fill: accent, inv.doc_title)
#v(3mm)

#if inv.delivery != none {
  text(size: 8.5pt)[#text(fill: grey, inv.delivery.title): #inv.delivery.lines.join(", ")]
  v(2mm)
}

// Lines. Sub-lines (parent_line_id) are indented by their depth.
#let line-cells(l) = {
  let indent = l.depth * 4mm
  let body = {
    if l.name != none { text(weight: if l.depth == 0 { "regular" } else { "regular" }, l.name) }
    for d in l.details { linebreak(); text(size: 7.5pt, fill: grey, d) }
    for ac in l.acs {
      linebreak()
      text(size: 7.5pt, fill: grey, ac.label + (if ac.amount != none { ": " + ac.amount } else { "" }))
    }
  }
  (
    opt(l.pos),
    pad(left: indent, body),
    opt(l.qty),
    opt(l.unit),
    opt(l.price),
    opt(l.vat),
    opt(l.net),
  )
}

#table(
  columns: (12mm, 1fr, 16mm, 13mm, 21mm, 12mm, 22mm),
  align: (left, left, right, left, right, right, right),
  inset: (x: 2pt, y: 4pt),
  stroke: (x, y) => if y == 0 { (bottom: 0.6pt + rule-colour, top: 0.6pt + rule-colour) } else { (bottom: 0.25pt + light) },
  table.header(..(inv.head.pos, inv.head.desc, inv.head.qty, inv.head.unit, inv.head.price, inv.head.vat,
    inv.head.net + (if inv.currency != "" { " (" + inv.currency + ")" } else { "" })).map(h => text(weight: "bold", size: 8.5pt, h))),
  ..inv.lines.map(line-cells).flatten(),
)

#if inv.allowances != none {
  v(3mm)
  block(breakable: false, {
    set text(size: 8.5pt)
    text(weight: "bold", inv.allowances.title)
    v(1mm)
    table(columns: (1fr, auto, auto), align: (left, right, right), inset: (x: 2pt, y: 3pt),
      stroke: (x, y) => (bottom: 0.25pt + light),
      ..inv.allowances.rows.map(r => (r.label, opt(r.vat), opt(r.amount))).flatten())
  })
}

#v(4mm)
#block(breakable: false, grid(columns: (1fr, 68mm), column-gutter: 8mm,
  {
    set text(size: 8.5pt)
    if inv.vat.rows.len() > 0 {
      text(weight: "bold", inv.vat.title)
      v(1mm)
      table(columns: (1fr, auto, auto), align: (left, right, right), inset: (x: 2pt, y: 3pt),
        stroke: (x, y) => (bottom: if y == 0 { 0.5pt } else { 0.25pt + light }),
        table.header(..inv.vat.head),
        ..inv.vat.rows.map(r => (
          [#r.label#if r.note != none { linebreak(); text(size: 7pt, fill: grey, r.note) }],
          opt(r.basis), opt(r.tax))).flatten())
    }
  },
  {
    set text(size: 9pt)
    grid(columns: (1fr, auto), row-gutter: 2.2mm, align: (left, right),
      ..inv.totals.map(t => {
        let w = if t.strong { "bold" } else { "regular" }
        let cells = (text(weight: w, t.label), text(weight: w, t.value))
        if t.rule { (grid.cell(colspan: 2, line(length: 100%, stroke: 0.6pt + rule-colour)),) + cells } else { cells }
      }).flatten())
  }))

#if inv.payment != none {
  v(6mm)
  block(breakable: false, {
    text(weight: "bold", inv.payment.title)
    v(1mm)
    grid(columns: (auto, auto), column-gutter: 4mm, row-gutter: 1.2mm,
      ..inv.payment.rows.map(r => (text(fill: grey, r.at(0)), text(weight: if r.at(0) == "IBAN" { "bold" } else { "regular" }, r.at(1)))).flatten())
    if inv.payment.terms != none { v(1.5mm); text(fill: grey, inv.payment.terms_label + ": "); inv.payment.terms }
  })
}

#if inv.notes != none {
  v(5mm)
  text(weight: "bold", inv.notes.title)
  for n in inv.notes.items { par(n) }
}

#if inv.attachments != none {
  v(3mm)
  text(weight: "bold", inv.attachments.title)
  for a in inv.attachments.items { linebreak(); a }
}
