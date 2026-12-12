#!/usr/bin/env python3
"""Cases for edi::Decimal, computed by Python's decimal (independent of our code). Rewrites test/data/golden/decimal.csv.

Columns: a, b, sum, difference, product, quotient of a/b rounded to 2 places (empty for b = 0), a rounded to 2 places,
comparison of a with b (-1, 0, 1). Rounding is half away from zero, as invoices round.
"""
import csv, decimal, pathlib, random

decimal.getcontext().prec = 200
D, UP = decimal.Decimal, decimal.ROUND_HALF_UP
CENT = D("0.01")
EDGE = ["0", "0.00", "-0", "1", "-1", "0.005", "-0.005", "0.0049999999", "1.005", "2.675", "-2.675", "999999999", "1000000000",
        "0.999", "9.995", "-9.995", "99999999999999999999999999.9999999999", "0.0000000001", "123456789.987654321", "19", "3", "7"]


def text(d):
    s = format(d, "f")
    if "." in s:
        s = s.rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def main():
    rnd = random.Random(16931)
    num = lambda: ("-" if rnd.random() < .3 else "") + str(rnd.randrange(10 ** rnd.randrange(1, 27))) + (  # noqa: E731
        "." + "".join(rnd.choice("0123456789") for _ in range(rnd.randrange(1, 11))) if rnd.random() < .8 else "")
    pairs = [(a, b) for a in EDGE for b in EDGE] + [(num(), num()) for _ in range(1500)]
    out = pathlib.Path(__file__).resolve().parent.parent / "test/data/golden/decimal.csv"
    with out.open("w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow("a b sum difference product quotient2 a_round2 compare".split())
        for a, b in pairs:
            x, y = D(a), D(b)
            q = "" if y == 0 else text((x / y).quantize(CENT, UP))
            w.writerow([a, b, text(x + y), text(x - y), text(x * y), q, text(x.quantize(CENT, UP)), (x > y) - (x < y)])
    print(f"wrote {len(pairs)} cases to {out}")


main()
