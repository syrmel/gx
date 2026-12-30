#!/usr/bin/env python3
"""jsongen.py ROWS: a deterministic JSON document of ROWS records, like an
API dump (nested objects and arrays, numbers, escapes, null), on stdout.
The same file is read by json.gx and by rust/src/bin/json.rs."""
import sys

rows = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
out = ['{"count":%d,"items":[' % rows]
for i in range(rows):
    if i:
        out.append(",")
    out.append(
        '{"id":%d,"name":"user %d","email":"user%d@example.com","active":%s,'
        '"score":%d.%d,"note":null,"text":"line\\nbreak \\u00e9 \\"q\\"",'
        '"tags":["a%d","b%d","c%d"],'
        '"address":{"street":"%d Main St","city":"Town %d","geo":{"lat":%d.5,"lon":-%d.25}},'
        '"orders":[{"sku":"S%d","qty":%d},{"sku":"S%d","qty":%d}]}'
        % (i, i, i, "true" if i % 3 else "false", i % 1000, i % 10,
           i % 7, i % 11, i % 13, i, i % 97, i % 90, i % 180,
           i % 50, i % 5 + 1, (i + 1) % 50, i % 3 + 1)
    )
out.append("]}\n")
sys.stdout.write("".join(out))
