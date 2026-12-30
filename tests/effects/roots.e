tests/effects/roots.gx:9: line_start: pure
tests/effects/roots.gx:16: twice: pure
tests/effects/roots.gx:18: rec: pure
tests/effects/roots.gx:20: shout: has effects: calls println (line 20)
tests/effects/roots.gx:22: deep: has effects: calls shout (line 22), which calls println (line 20)
tests/effects/roots.gx:24: bump: has effects: writes through mut p (line 24)
tests/effects/roots.gx:26: apply: has effects: calls through a function value (line 26)
tests/effects/roots.gx:28: inc: pure
tests/effects/roots.gx:30: viaknown: pure
tests/effects/roots.gx:32: mk: pure
tests/effects/roots.gx:34: (read-only &P) get: pure
tests/effects/roots.gx:36: (&P) set: has effects: writes through mut p (line 36)
tests/effects/roots.gx:40: usegen: pure
tests/effects/roots.gx:42: main: has effects: calls deep (line 45), which calls shout (line 22), which calls println (line 20)
tests/effects/roots.gx:50: usegen2: has effects: calls show (line 50), which calls println (line 48)
tests/effects/roots.gx:52: worker: has effects: does a channel operation (line 52)
tests/effects/roots.gx:54: tg: has effects: waits at spawn (line 54)
tests/effects/roots.gx:56: viac: has effects: calls C.abs (line 56)
tests/effects/roots.gx:58: readit: has effects: calls read_file (line 58), which calls C.gxio_open (lib/io.gx:466)
tests/effects/roots.gx:60: local_writes: pure
tests/effects/roots.gx:38: max: pure
tests/effects/roots.gx:48: show: has effects: calls println (line 48)
