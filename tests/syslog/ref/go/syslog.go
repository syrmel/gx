package main

// The syslog parser and formatter of examples/gsyslog/syslog.gx, in Go: the
// same rules, so the same output for any bytes (tests/syslog/refcheck.sh
// compares them).

import "strings"

type Entry struct {
	fac, sev                       int
	ts, host, app, pid, msgid, msg string
	unparsed                       bool
}

var facilities = [...]string{"kern", "user", "mail", "daemon", "auth", "syslog", "lpr", "news", "uucp", "cron", "authpriv", "ftp", "ntp", "audit", "alert", "clock", "local0", "local1", "local2", "local3", "local4", "local5", "local6", "local7"}
var severities = [...]string{"emerg", "alert", "crit", "err", "warning", "notice", "info", "debug"}
var months = [...]string{"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"}

const (
	maxHost   = 255
	maxApp    = 48
	maxProcID = 128
	maxMsgID  = 32
	hexDigits = "0123456789abcdef"
)

func rawEntry(raw string) Entry {
	return Entry{fac: 1, sev: 5, msg: raw, unparsed: true}
}

// strips one trailing newline, and a carriage return before it
func chomp(s string) string {
	n := len(s)
	if n > 0 && s[n-1] == '\n' {
		n--
	}
	if n > 0 && s[n-1] == '\r' {
		n--
	}
	return s[:n]
}

func tokenOK(s string, max int) bool {
	if len(s) == 0 || len(s) > max {
		return false
	}
	for i := 0; i < len(s); i++ {
		if s[i] <= 32 || s[i] >= 127 {
			return false
		}
	}
	return true
}

func nilOr(s string) string {
	if s == "-" {
		return ""
	}
	return s
}

// the first space-separated word of s and what follows the space
func word(s string) (head, tail string, ok bool) {
	i := strings.IndexByte(s, ' ')
	if i < 0 {
		return s, "", false
	}
	return s[:i], s[i+1:], true
}

// the length of the structured data at the start of s ("-" or [..][..]), or -1
func sdLen(s string) int {
	if len(s) == 0 {
		return -1
	}
	if s[0] == '-' {
		return 1
	}
	i := 0
	for i < len(s) && s[i] == '[' {
		i++
		for {
			if i >= len(s) {
				return -1
			}
			c := s[i]
			if c == '\\' {
				i += 2
				continue
			}
			if c == ']' {
				i++
				break
			}
			i++
		}
	}
	if i == 0 {
		return -1
	}
	return i
}

func parse5424(pri int, rest string) Entry {
	ts, r1, ok1 := word(rest)
	host, r2, ok2 := word(r1)
	app, r3, ok3 := word(r2)
	pid, r4, ok4 := word(r3)
	msgid, r5, _ := word(r4)
	if !ok1 || !ok2 || !ok3 || !ok4 {
		return rawEntry("")
	}
	if !tokenOK(ts, 40) || !tokenOK(host, maxHost) || !tokenOK(app, maxApp) || !tokenOK(pid, maxProcID) || !tokenOK(msgid, maxMsgID) {
		return rawEntry("")
	}
	n := sdLen(r5)
	if n < 0 {
		return rawEntry("")
	}
	msg := ""
	if n < len(r5) {
		if r5[n] != ' ' {
			return rawEntry("")
		}
		msg = r5[n+1:]
		if strings.HasPrefix(msg, "\xEF\xBB\xBF") {
			msg = msg[3:]
		}
	}
	return Entry{fac: pri / 8, sev: pri % 8, ts: nilOr(ts), host: nilOr(host), app: nilOr(app), pid: nilOr(pid), msgid: nilOr(msgid), msg: msg}
}

func digits(s string, from, n int) bool {
	if from+n > len(s) {
		return false
	}
	for i := from; i < from+n; i++ {
		if s[i] < '0' || s[i] > '9' {
			return false
		}
	}
	return true
}

// "Nov  5 23:10:00" at the start of s
func stamp3164(s string) bool {
	if len(s) < 15 {
		return false
	}
	month := false
	for _, m := range months {
		if strings.HasPrefix(s, m) {
			month = true
		}
	}
	if !month || s[3] != ' ' || s[6] != ' ' || s[9] != ':' || s[12] != ':' {
		return false
	}
	return (s[4] == ' ' || (s[4] >= '0' && s[4] <= '3')) && digits(s, 5, 1) && digits(s, 7, 2) && digits(s, 10, 2) && digits(s, 13, 2)
}

// a first word that is a TAG, not a HOSTNAME: "sshd:" or "sshd[12]:" (glibc's syslog(3) and
// logger send no host). An IPv6 address ("fe80::") has colons inside: it stays a host.
func isTagWord(w string) bool {
	return len(w) >= 2 && w[len(w)-1] == ':' && strings.IndexByte(w[:len(w)-1], ':') < 0
}

func parse3164(pri int, rest string) Entry {
	e := Entry{fac: pri / 8, sev: pri % 8, msg: rest}
	if !stamp3164(rest) {
		return e
	}
	e.ts = rest[:15]
	r := rest[15:]
	if len(r) == 0 || r[0] != ' ' {
		e.msg = r
		return e
	}
	r = r[1:]
	host, after, ok := word(r)
	if !ok {
		e.msg = r
		return e
	}
	if isTagWord(host) {
		after = r // no HOSTNAME: the first word is the TAG
	} else {
		if !tokenOK(host, maxHost) {
			return rawEntry("")
		}
		e.host = host
	}
	i := 0
	for i < len(after) && i <= maxApp && after[i] != ':' && after[i] != '[' && after[i] != ' ' {
		i++
	}
	if i > maxApp || i == len(after) {
		e.msg = after
		return e
	}
	if after[i] == ' ' {
		e.msg = after
		return e
	}
	tag := after[:i]
	j := i
	if after[i] == '[' {
		closeAt := strings.IndexByte(after, ']')
		if closeAt < 0 || closeAt-i-1 > maxProcID || closeAt+1 >= len(after) || after[closeAt+1] != ':' {
			e.msg = after
			return e
		}
		e.pid = after[i+1 : closeAt]
		j = closeAt + 1
	}
	e.app = tag
	m := after[j+1:]
	if len(m) > 0 && m[0] == ' ' {
		m = m[1:]
	}
	e.msg = m
	return e
}

// the message in raw, read as 5424, else as 3164; one that is neither keeps
// all of raw, unparsed
func parse(raw string) Entry {
	s := chomp(raw)
	if len(s) < 3 || s[0] != '<' {
		return rawEntry(s)
	}
	i := 1
	pri := 0
	for i < len(s) && i <= 3 && s[i] >= '0' && s[i] <= '9' {
		pri = pri*10 + int(s[i]-'0')
		i++
	}
	if i >= len(s) || s[i] != '>' || i == 1 || (s[1] == '0' && i > 2) || pri > 191 {
		return rawEntry(s)
	}
	rest := s[i+1:]
	var e Entry
	if strings.HasPrefix(rest, "1 ") {
		e = parse5424(pri, rest[2:])
	} else {
		e = parse3164(pri, rest)
	}
	if e.unparsed {
		return rawEntry(s)
	}
	return e
}

// the length of the UTF-8 sequence at s[i] (a lead byte and its continuation
// bytes, not checked for overlong forms or surrogates), or 0 if there is none
func utf8Len(s string, i int) int {
	c := s[i]
	n := 0
	switch {
	case c >= 0xC2 && c <= 0xDF:
		n = 1
	case c >= 0xE0 && c <= 0xEF:
		n = 2
	case c >= 0xF0 && c <= 0xF4:
		n = 3
	}
	if n == 0 || i+n >= len(s) {
		return 0
	}
	for k := 1; k <= n; k++ {
		if s[i+k]&0xC0 != 0x80 {
			return 0
		}
	}
	return n + 1
}

func hexb(b []byte, c byte) []byte {
	return append(b, '\\', 'x', hexDigits[c>>4], hexDigits[c&15])
}

// s with the bytes that could end or fake a line written as escapes: the
// control bytes, the backslash, and the C1 controls and U+2028/9 as UTF-8 (every
// byte of them), and a byte 0x80 to 0x9F that is no part of a UTF-8 sequence
func esc(b []byte, s string) []byte {
	for i := 0; i < len(s); {
		c := s[i]
		if c >= 0x80 {
			n := utf8Len(s, i)
			if n == 0 {
				if c < 0xA0 {
					b = hexb(b, c)
				} else {
					b = append(b, c)
				}
				i++
				continue
			}
			bad := (c == 0xC2 && s[i+1] < 0xA0) || (c == 0xE2 && s[i+1] == 0x80 && (s[i+2] == 0xA8 || s[i+2] == 0xA9))
			for k := 0; k < n; k++ {
				if bad {
					b = hexb(b, s[i+k])
				} else {
					b = append(b, s[i+k])
				}
			}
			i += n
			continue
		}
		switch {
		case c == '\\':
			b = append(b, '\\', '\\')
		case c == '\n':
			b = append(b, '\\', 'n')
		case c == '\r':
			b = append(b, '\\', 'r')
		case c == '\t':
			b = append(b, '\\', 't')
		case c < 32 || c == 127:
			b = hexb(b, c)
		default:
			b = append(b, c)
		}
		i++
	}
	return b
}

func dash(b []byte, s string) []byte {
	if len(s) == 0 {
		return append(b, '-')
	}
	return esc(b, s)
}

// "TIME HOST FACILITY.SEVERITY APP[PID]: MESSAGE" for e, at time recv
func format(e Entry, recv string) string {
	b := make([]byte, 0, 64+len(e.msg))
	b = esc(b, recv)
	b = append(b, ' ')
	b = dash(b, e.host)
	b = append(b, ' ')
	b = append(b, facilities[e.fac]...)
	b = append(b, '.')
	b = append(b, severities[e.sev]...)
	b = append(b, ' ')
	if e.unparsed {
		b = append(b, "(unparsed)"...)
	} else {
		b = dash(b, e.app)
		if len(e.pid) > 0 {
			b = append(b, '[')
			b = esc(b, e.pid)
			b = append(b, ']')
		}
	}
	b = append(b, ": "...)
	b = esc(b, e.msg)
	return string(b)
}
