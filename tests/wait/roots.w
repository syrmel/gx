tests/wait/roots.gx:11: (&Buf) put: never waits
tests/wait/roots.gx:15: pure: never waits
tests/wait/roots.gx:19: rec: never waits
tests/wait/roots.gx:26: nap: may wait: waits at sleep (line 27)
tests/wait/roots.gx:30: rec_nap: may wait: calls nap (line 34), which waits at sleep (line 27)
tests/wait/roots.gx:38: chain: may wait: calls nap (line 39), which waits at sleep (line 27)
tests/wait/roots.gx:42: talk: may wait: waits at a channel operation (line 43)
tests/wait/roots.gx:46: poll: never waits
tests/wait/roots.gx:55: wait_sel: may wait: waits at a select without default (line 56)
tests/wait/roots.gx:63: via_value: may wait: waits at a call through a function value (line 64)
tests/wait/roots.gx:67: via_iface: may wait: waits at a call through an interface (line 68)
tests/wait/roots.gx:71: group: may wait: waits at spawn (line 73)
tests/wait/roots.gx:81: main: may wait: calls via_value (line 82), which waits at a call through a function value (line 64)
tests/wait/roots.gx:77: first: never waits
