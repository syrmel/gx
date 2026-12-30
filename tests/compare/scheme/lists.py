# make compare scheme: lists built and walked (map, filter, fold over 1,000, 300 times)
from functools import reduce
def go(k):
    acc = 0
    for _ in range(k):
        acc += reduce(lambda a, x: a + x, [x * 2 for x in range(1, 1001) if x % 2 == 1], 0)
    return acc
print(go(300))
