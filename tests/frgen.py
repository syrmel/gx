#!/usr/bin/env python3
"""frgen.py SEED [plain]: one request-shaped G program on stdout, for the false-refusal
measurement (tests/falseref.sh).

The shape is a server's: a loop of requests, each handled in a pool, that
parses its text, builds values and keeps some of them in a state that outlives
the request. What is kept goes there safely (lift, a cell, a map, a slab, or
text that is older than the pool) or not. Everything kept is read after the
loop, so one run reaches every store, and gxc -P reports a store that outlives
its pool even if nothing reads it. The programs carry no marks: tests/markup.sh
writes the ones the messages ask for. The same SEED gives the same program.

The distribution, fixed before the first measurement (2026-11-25):
  - one handler of STMTS = 3 to 6 statements; 3 requests;
  - the handler's body is a function called in the pool, or (INLINE = 0.5)
    written straight into the pool's block;
  - of the values stored: UNSAFE = 0.15 of stores take a value made in the
    request as it is. The others are safe at run time: an owner (map, cell,
    slab) copies what it is given; elsewhere old text, a lift, or (SUBTLE =
    0.35) a shape a checker may not see through: a part of a split of the
    request, a value picked between new and old text on a condition that is
    never true, a field of a local struct holding old text, old text through a
    local list, a slice of old text, a result of a function that was given old
    text;
  - three of the eleven store forms keep nothing: two call an interface whose
    other implementation keeps what it is given, one makes an owner in the
    request.
"plain" is the second distribution, the lower bound: SUBTLE = 0 and no call
through an interface parameter, so what is left is ordinary request code.
Each program says in its first line which shapes it uses."""
import random
import sys

INLINE = 0.5
UNSAFE = 0.15
SUBTLE = 0.35

PRELUDE = '''struct Item {
	text string
	n int
}

struct Rec {
	name string
	tags list[string]
}

struct State {
	names list[string]
	byk map[string]string
	last_s string
	last cell[string]
	words []string
	items list[&Item]
	last_item ?&Item
	recs list[&Rec]
	held slab[Item]
	count int
}

interface Sink {
	fn (mut) put(keep s string)
}

struct Keeper {
	got list[string]
}

fn (mut k &Keeper) put(s string) {
	k.got.push(s)
}

struct Meter {
	total int
}

fn (mut m &Meter) put(s string) {
	m.total += s.len
}

fn field(s string, i int) !string {
	parts := s.split(" ")
	if i >= parts.len {
		return error("no field ${i}")
	}
	return parts[i]
}

fn pick(a string, b string, first bool) string {
	if first {
		return a
	}
	return b
}

fn note(st &State, s string) {
	st.names.push(s)
}

fn measure(st &State, s string) {
	st.count += s.len
}

fn feed(w Sink, s string) {
	w.put(s)
}

fn later(st &State, k string, s string) {
	yield()
	st.byk[k] = s
}
'''


class Gen:
    def __init__(self, seed, plain=False):
        self.r = random.Random(seed)
        self.plain = plain
        self.subtle_p = 0.0 if plain else SUBTLE
        self.n = 0
        self.shapes = set()
        # names in the handler's scope: strings made in the request, strings
        # older than it, pointers to items made in it, []string made in it
        self.made = []
        self.old = ["req"]
        self.items = []
        self.arrays = []
        self.out = []

    def name(self, stem):
        self.n += 1
        return "%s%d" % (stem, self.n)

    def chance(self, p):
        return self.r.random() < p

    def emit(self, line, depth=0):
        self.out.append("\t" * (depth + self.base) + line)

    # values made in the request

    def make_string(self):
        v = self.name("s")
        src = self.r.choice(self.old + self.made)
        form = self.r.choice(["interp", "interp", "upper", "join", "field", "slice"])
        if form == "interp":
            self.emit('%s := "${%s}-%d"' % (v, src, self.n))
        elif form == "upper":
            self.emit('%s := %s + "+%d"' % (v, src, self.n))
        elif form == "join":
            self.emit('%s := %s.split(" ").join(",")' % (v, src))
        elif form == "field" and self.made:
            src = self.r.choice(self.made)
            self.emit('%s := field(%s, 0) or { "none" }' % (v, src))
            self.shapes.add("result")
        elif form == "slice" and self.made:
            src = self.r.choice(self.made)
            self.emit('%s := %s[1..]' % (v, src))
        else:
            self.emit('%s := "n${r}.%d"' % (v, self.n))
        self.made.append(v)
        return v

    def new_value(self):
        return self.r.choice(self.made) if self.made and self.chance(0.7) else self.make_string()

    def old_value(self):
        return self.r.choice(self.old + ['"lit"'])

    def make_item(self):
        v = self.name("it")
        self.emit("%s := &Item{text: %s, n: r}" % (v, self.new_value()))
        self.items.append(v)
        return v

    def make_array(self):
        v = self.name("a")
        self.emit('mut %s := %s.split(" ")' % (v, self.new_value()))
        self.arrays.append(v)
        return v

    # a string expression that is safe to keep as it is, in a shape the
    # checker may not follow
    def subtle(self):
        kind = self.r.choice(["split", "never", "holder", "list", "part", "result"])
        v = self.name("o")
        if kind == "split":
            self.shapes.add("split")
            self.emit('%s := req.split(" ")[0]' % v)
        elif kind == "never":
            self.shapes.add("never")
            self.emit('%s := pick(%s, req, r > 100)' % (v, self.new_value()))
        elif kind == "holder":
            self.shapes.add("holder")
            h = self.name("h")
            self.emit("%s := Pair{old: req, new: %s}" % (h, self.new_value()))
            self.emit("%s := %s.old" % (v, h))
        elif kind == "list":
            self.shapes.add("list")
            lst = self.name("l")
            self.emit("mut %s := list[string]{}" % lst)
            self.emit("%s.push(req)" % lst)
            self.emit("%s := %s[0]" % (v, lst))
        elif kind == "part":
            self.shapes.add("part")
            self.emit("%s := req[1..]" % v)
        else:
            self.shapes.add("result-old")
            self.emit('%s := field(req, 1) or { "none" }' % v)
        return v

    # what a store is given: to an owner (which copies) or to a place that
    # keeps the string itself
    def kept_value(self, copies):
        if self.chance(UNSAFE):
            self.shapes.add("unsafe")
            return self.new_value()
        if copies:
            return self.new_value()
        if self.chance(self.subtle_p):
            return self.subtle()
        if self.chance(0.5):
            self.shapes.add("lift")
            return "lift(%s)" % self.new_value()
        return self.old_value()

    # one store of a string into the state: through where
    def keep_string(self):
        how = self.r.choice(["last_s", "push", "note", "map", "cell", "slab", "task", "sink", "local-sink", "bound", "rec"])
        if self.plain and how == "sink":
            how = "local-sink"
        if how == "bound" and self.chance(0.5):
            how = "bound-measure"
        self.shapes.add(how)
        v = None
        if how not in ("sink", "local-sink", "rec", "bound-measure"):
            v = self.kept_value(how in ("map", "cell", "slab"))
        if how == "last_s":
            self.emit("st.last_s = %s" % v)
        elif how == "push":
            self.emit("st.names.push(%s)" % v)
        elif how == "note":
            self.emit("note(st, %s)" % v)
        elif how == "map":
            self.emit('st.byk["k${r}.%d"] = %s' % (self.n, v))
        elif how == "cell":
            self.emit("st.last[] = %s" % v)
        elif how == "slab":
            self.emit("st.held.add(Item{text: %s, n: r})" % v)
        elif how == "task":
            self.emit("taskgroup {")
            self.emit('spawn later(st, "t${r}.%d", %s)' % (self.n, v), 1)
            self.emit("}")
        elif how == "sink":
            # through a parameter of the interface: the checker looks at every type of it
            m = self.name("m")
            self.emit("mut %s := &Meter{total: 0}" % m)
            self.emit("feed(%s, %s)" % (m, self.new_value()))
            self.emit("st.count += %s.total" % m)
        elif how == "local-sink":
            w = self.name("w")
            self.emit("mut %s := Sink(&Meter{total: 0})" % w)
            self.emit("%s.put(%s)" % (w, self.new_value()))
        elif how == "bound":
            f = self.name("f")
            self.emit("%s := bind(note, st)" % f)
            self.emit("%s(%s)" % (f, v))
        elif how == "bound-measure":
            f = self.name("f")
            self.emit("%s := bind(measure, st)" % f)
            self.emit("%s(%s)" % (f, self.new_value()))
        else:  # an owner made in the request, read and dropped with it
            rec = self.name("rec")
            self.emit("mut %s := &Rec{name: %s, tags: list[string]{}}" % (rec, self.new_value()))
            self.emit("%s.tags.push(%s)" % (rec, self.new_value()))
            self.emit("st.count += %s.tags.len + %s.name.len" % (rec, rec))

    def keep_other(self):
        unsafe = self.chance(UNSAFE)
        how = self.r.choice(["item", "last_item", "words", "rec"])
        self.shapes.add(how)
        if unsafe:
            self.shapes.add("unsafe")
        if how in ("item", "last_item"):
            if unsafe:
                v = self.r.choice(self.items) if self.items else self.make_item()
                self.emit(("st.items.push(%s)" if how == "item" else "st.last_item = %s") % v)
            else:
                # kept by value: the slab copies the strings
                v = self.r.choice(self.items) if self.items else self.make_item()
                self.emit("st.held.add(Item{text: %s.text, n: %s.n})" % (v, v))
        elif how == "words":
            a = self.r.choice(self.arrays) if self.arrays and self.chance(0.7) else self.make_array()
            if unsafe:
                self.emit("st.words = %s" % a)
            elif self.chance(self.subtle_p):
                self.shapes.add("split")
                self.emit('st.words = ["w", req]')
            else:
                self.emit("st.words = lift(%s)" % a)
        else:
            if unsafe:
                rec = self.name("rec")
                self.emit("mut %s := &Rec{name: %s, tags: list[string]{}}" % (rec, self.new_value()))
                self.emit("st.recs.push(%s)" % rec)
            else:
                self.emit("st.count += %s.len" % self.new_value())

    def statement(self):
        x = self.r.random()
        if x < 0.2:
            self.make_string()
        elif x < 0.28:
            self.make_item()
        elif x < 0.33:
            self.make_array()
        elif x < 0.8:
            self.keep_string()
        elif x < 0.95:
            self.keep_other()
        else:
            self.emit("st.count += %s.len" % self.new_value())

    def program(self):
        inline = self.chance(INLINE)
        self.base = 3 if inline else 1
        for _ in range(self.r.randint(3, 6)):
            self.statement()
        body = "\n".join(self.out)
        text = [PRELUDE, "struct Pair {\n\told string\n\tnew string\n}\n"]
        if not inline:
            text.append("fn handle(st &State, req string, r int) {\n%s\n}\n" % body)
        inner = body if inline else "\t\t\thandle(st, req, r)"
        text.append('''fn main() {
	st := &State{names: list[string]{}, byk: map[string]string{}, last_s: "", last: cell(""), words: []string{}, items: list[&Item]{}, last_item: none, recs: list[&Rec]{}, held: slab[Item](), count: 0}
	mut keeper := &Keeper{got: list[string]{}}
	feed(keeper, "start")
	for r, req in ["get alpha beta", "put gamma delta epsilon", "del zeta eta"] {
		pool {
%s
		}
	}
	for x in st.names {
		println(x)
	}
	for k, v in st.byk {
		println("${k}=${v}")
	}
	println(st.last_s)
	println(st.last[])
	for w in st.words {
		println(w)
	}
	for it in st.items {
		println("${it.text} ${it.n}")
	}
	if it := st.last_item {
		println(it.text)
	}
	for rec in st.recs {
		println(rec.name)
		for t in rec.tags {
			println(t)
		}
	}
	for _, it in st.held {
		println("${it.text} ${it.n}")
	}
	println(st.count)
	println(keeper.got.len)
}
''' % inner)
        head = "// frgen: %s %s\n" % ("inline" if inline else "call", " ".join(sorted(self.shapes)))
        return head + "\n".join(text)


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3) or sys.argv[2:] not in ([], ["plain"]):
        sys.exit("usage: frgen.py SEED [plain]")
    sys.stdout.write(Gen(int(sys.argv[1]), len(sys.argv) == 3).program())
