tests/wait/lib.gx:5: greet: may wait: calls write (line 6), which calls gxnet_send (lib/net.gx:666), which waits at its waits declaration (lib/net.gx:450)
tests/wait/lib.gx:9: read_one: may wait: calls line (line 10), which calls line_max (lib/net.gx:787), which calls more (lib/net.gx:756), which calls fill (lib/net.gx:743), which waits at wait_read_for (lib/net.gx:716)
tests/wait/lib.gx:13: shut: may wait: calls close (line 14), which calls gxnet_close (lib/net.gx:692), which waits at its waits declaration (lib/net.gx:451)
tests/wait/lib.gx:17: main: may wait: calls greet (line 19), which calls write (line 6), which calls gxnet_send (lib/net.gx:666), which waits at its waits declaration (lib/net.gx:450)
