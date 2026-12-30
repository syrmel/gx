"""ref.py [-q] < messages: the reference order book for tests/book.

Price-time priority: an incoming order trades against the best opposite
level while it crosses, oldest order first, at the resting order's price;
what is left rests at its limit. A cancel of an id that isn't resting (it
traded away, or never was) is a miss. Prints each trade as
"T taker maker price qty" (not with -q), then the summary every version of
the book must print identically:

    trades N volume V hash H        H: FNV-1a over taker, maker, price, qty
    self_trades N                   trades between orders of one owner
    cancels N misses M
    orders N bid_levels L ask_levels L
    bid P Q C                       the best 3 levels: price, quantity, orders
    ask P Q C
"""
import bisect
import sys

M64 = (1 << 64) - 1


def main():
    quiet = sys.argv[1:] == ["-q"]
    out = sys.stdout
    bids, asks = {}, {}  # price -> {id: qty}, in arrival order
    bid_px, ask_px = [], []  # sorted prices with a level
    orders = {}  # id -> (buy, price, owner)
    trades = volume = selfs = cancels = misses = 0
    h = 14695981039346656037
    for line in sys.stdin:
        f = line.split()
        if f[0] == "X":
            oid = int(f[1])
            cancels += 1
            o = orders.pop(oid, None)
            if o is None:
                misses += 1
                continue
            book, px = (bids, bid_px) if o[0] else (asks, ask_px)
            lvl = book[o[1]]
            del lvl[oid]
            if not lvl:
                del book[o[1]]
                px.remove(o[1])
            continue
        oid, buy, price, qty, owner = int(f[1]), f[2] == "B", int(f[3]), int(f[4]), f[5]
        book, px = (asks, ask_px) if buy else (bids, bid_px)
        while qty > 0 and px:
            best = px[0] if buy else px[-1]
            if (best > price) if buy else (best < price):
                break
            lvl = book[best]
            maker = next(iter(lvl))
            t = min(qty, lvl[maker])
            trades += 1
            volume += t
            if orders[maker][2] == owner:
                selfs += 1
            for x in (oid, maker, best, t):
                h = ((h ^ x) * 1099511628211) & M64
            if not quiet:
                out.write(f"T {oid} {maker} {best} {t}\n")
            qty -= t
            if lvl[maker] == t:
                del lvl[maker]
                del orders[maker]
                if not lvl:
                    del book[best]
                    px.pop(0 if buy else -1)
            else:
                lvl[maker] -= t
        if qty > 0:
            book, px = (bids, bid_px) if buy else (asks, ask_px)
            if price not in book:
                book[price] = {}
                bisect.insort(px, price)
            book[price][oid] = qty
            orders[oid] = (buy, price, owner)
    out.write(f"trades {trades} volume {volume} hash {h}\n")
    out.write(f"self_trades {selfs}\n")
    out.write(f"cancels {cancels} misses {misses}\n")
    out.write(f"orders {len(orders)} bid_levels {len(bids)} ask_levels {len(asks)}\n")
    for p in reversed(bid_px[-3:]):
        out.write(f"bid {p} {sum(bids[p].values())} {len(bids[p])}\n")
    for p in ask_px[:3]:
        out.write(f"ask {p} {sum(asks[p].values())} {len(asks[p])}\n")


main()
