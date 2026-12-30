tests/wait/dgram.gx:5: take: may wait: calls recv (line 6), which calls recv_max (lib/net.gx:1360), which waits at wait_read_for (lib/net.gx:1395)
tests/wait/dgram.gx:10: give: may wait: calls send_to (line 11), which calls sent (lib/net.gx:1433), which waits at wait_write_for (lib/net.gx:1456)
tests/wait/dgram.gx:14: shut: may wait: calls close (line 15), which calls gxnet_close (lib/net.gx:1510), which waits at its waits declaration (lib/net.gx:451)
tests/wait/dgram.gx:18: main: may wait: calls shut (line 22), which calls close (line 15), which calls gxnet_close (lib/net.gx:1510), which waits at its waits declaration (lib/net.gx:451)
