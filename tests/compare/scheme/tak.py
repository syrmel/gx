# make compare scheme: calls in argument position (tak 24 16 8)
def tak(x, y, z): return z if not y < x else tak(tak(x - 1, y, z), tak(y - 1, z, x), tak(z - 1, x, y))
print(tak(24, 16, 8))
