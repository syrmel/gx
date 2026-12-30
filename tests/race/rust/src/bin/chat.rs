// chat [-t THREADS] [PORT]: the chat protocol of examples/gchat.gx, built as
// tests/compare/chat.c is. A client sends "JOIN room"; then every line it
// sends goes to everyone in the room (itself included) as "room line". A
// client whose first line is SHUTDOWN stops the server. Default port 7073.
//
// Each thread has a listener on the port (SO_REUSEPORT) and an epoll of its
// own; the rooms are shared, each behind a mutex, and each connection's output
// behind one of its own. A line is appended to every member's buffer; whoever
// makes a buffer non-empty flushes it at the end of its epoll round.
use std::collections::HashMap;
use std::io::{ErrorKind, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::sync::{Arc, Mutex};

#[repr(C)]
#[cfg_attr(target_arch = "x86_64", repr(packed))]
#[derive(Clone, Copy)]
struct Event {
    events: u32,
    data: u64,
}

#[repr(C)]
struct SockAddrIn {
    family: u16,
    port: u16,
    addr: u32,
    zero: [u8; 8],
}

extern "C" {
    fn socket(domain: i32, kind: i32, protocol: i32) -> i32;
    fn setsockopt(fd: i32, level: i32, name: i32, value: *const i32, len: u32) -> i32;
    fn bind(fd: i32, addr: *const SockAddrIn, len: u32) -> i32;
    fn listen(fd: i32, backlog: i32) -> i32;
    fn epoll_create1(flags: i32) -> i32;
    fn epoll_ctl(ep: i32, op: i32, fd: i32, event: *mut Event) -> i32;
    fn epoll_wait(ep: i32, events: *mut Event, max: i32, timeout: i32) -> i32;
}
// Linux, the generic values
const AF_INET: i32 = 2;
const SOCK_STREAM: i32 = 1;
const SOCK_NONBLOCK: i32 = 0o4000;
const SOL_SOCKET: i32 = 1;
const SO_REUSEADDR: i32 = 2;
const SO_REUSEPORT: i32 = 15;
const EPOLL_CTL_ADD: i32 = 1;
const EPOLL_CTL_MOD: i32 = 3;
const EPOLLIN: u32 = 1;
const EPOLLOUT: u32 = 4;
const EPOLLERR: u32 = 8;
const EPOLLHUP: u32 = 16;

const LINE: usize = 4096;
const LISTENER: u64 = u64::MAX;

struct Out {
    buf: Vec<u8>,
    dead: bool,
    watching: bool,
}

// what other threads touch of a connection
struct Conn {
    sock: TcpStream,
    ep: i32,
    out: Mutex<Out>,
}

struct Room {
    name: Vec<u8>,
    members: Mutex<Vec<Arc<Conn>>>,
}

// what only the owner touches
struct Owned {
    conn: Arc<Conn>,
    room: Option<Arc<Room>>,
    input: Box<[u8; LINE]>,
    len: usize,
}

type Rooms = Mutex<HashMap<Vec<u8>, Arc<Room>>>;

fn die(what: &str) -> ! {
    eprintln!("chat: {}: {}", what, std::io::Error::last_os_error());
    std::process::exit(1);
}

fn watch(ep: i32, op: i32, fd: i32, events: u32, data: u64) {
    let mut ev = Event { events, data };
    // SAFETY: ev is a valid event for the duration of the call
    if unsafe { epoll_ctl(ep, op, fd, &mut ev) } != 0 {
        die("epoll_ctl");
    }
}

// write what c holds; EPOLLOUT on while some is left. Any thread.
fn flush(c: &Conn) {
    let mut o = c.out.lock().unwrap();
    if o.dead {
        return;
    }
    if !o.buf.is_empty() {
        match (&c.sock).write(&o.buf) {
            Ok(n) => {
                o.buf.drain(..n);
            }
            Err(e) if e.kind() == ErrorKind::WouldBlock || e.kind() == ErrorKind::Interrupted => {}
            Err(_) => {
                o.dead = true; // the owner drops it when it reads the error
                o.buf.clear();
                return;
            }
        }
    }
    if o.buf.is_empty() == o.watching {
        o.watching = !o.buf.is_empty();
        let events = EPOLLIN | if o.watching { EPOLLOUT } else { 0 };
        let fd = c.sock.as_raw_fd();
        watch(c.ep, EPOLL_CTL_MOD, fd, events, fd as u64);
    }
}

fn deliver(dirty: &mut Vec<Arc<Conn>>, msg: &mut Vec<u8>, room: &Room, line: &[u8]) {
    msg.clear();
    msg.extend_from_slice(&room.name);
    msg.push(b' ');
    msg.extend_from_slice(line);
    msg.push(b'\n');
    for m in room.members.lock().unwrap().iter() {
        let mut o = m.out.lock().unwrap();
        if !o.dead {
            if o.buf.is_empty() && !o.watching {
                dirty.push(Arc::clone(m)); // we flush it
            }
            o.buf.extend_from_slice(msg);
        }
    }
}

fn join(rooms: &Rooms, name: &[u8], c: &Arc<Conn>) -> Arc<Room> {
    let room = Arc::clone(rooms.lock().unwrap().entry(name.to_vec()).or_insert_with(|| {
        Arc::new(Room { name: name.to_vec(), members: Mutex::new(Vec::new()) })
    }));
    room.members.lock().unwrap().push(Arc::clone(c));
    room
}

// the owner takes c out of its room; the socket closes with the last Arc
fn drop_conn(o: Owned) {
    if let Some(room) = &o.room {
        let mut m = room.members.lock().unwrap();
        if let Some(i) = m.iter().position(|x| Arc::ptr_eq(x, &o.conn)) {
            m.swap_remove(i);
        }
    }
    let mut out = o.conn.out.lock().unwrap();
    out.dead = true;
    out.buf = Vec::new();
    let _ = o.conn.sock.shutdown(std::net::Shutdown::Both);
}

// read what c sent and act on its whole lines; false: drop it
fn readable(c: &mut Owned, rooms: &Rooms, dirty: &mut Vec<Arc<Conn>>, msg: &mut Vec<u8>) -> bool {
    match (&c.conn.sock).read(&mut c.input[c.len..]) {
        Ok(0) => return false,
        Ok(n) => c.len += n,
        Err(e) => return e.kind() == ErrorKind::WouldBlock || e.kind() == ErrorKind::Interrupted,
    }
    let mut p = 0;
    while let Some(nl) = c.input[p..c.len].iter().position(|&b| b == b'\n') {
        let line = &c.input[p..p + nl];
        match &c.room {
            Some(room) => deliver(dirty, msg, room, line),
            None if line == b"SHUTDOWN" => std::process::exit(0),
            None if line.len() > 5 && line.starts_with(b"JOIN ") => {
                c.room = Some(join(rooms, &line[5..], &c.conn));
            }
            None => return false,
        }
        p += nl + 1;
    }
    if p == 0 && c.len == LINE {
        return false; // a line too long
    }
    c.input.copy_within(p..c.len, 0);
    c.len -= p;
    true
}

fn listener(port: u16) -> TcpListener {
    // SAFETY: plain socket calls on a descriptor this function owns until it
    // hands it to the TcpListener; the pointers outlive their calls
    unsafe {
        let fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        if fd < 0 {
            die("socket");
        }
        let owned = OwnedFd::from_raw_fd(fd);
        let one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, 4);
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, 4);
        let a = SockAddrIn { family: AF_INET as u16, port: port.to_be(), addr: 0, zero: [0; 8] };
        if bind(fd, &a, std::mem::size_of::<SockAddrIn>() as u32) != 0 || listen(fd, 4096) != 0 {
            die("listen");
        }
        TcpListener::from(owned)
    }
}

fn serve(port: u16, rooms: &Rooms) {
    let ln = listener(port);
    // SAFETY: no pointers
    let ep = unsafe { epoll_create1(0) };
    if ep < 0 {
        die("epoll_create1");
    }
    watch(ep, EPOLL_CTL_ADD, ln.as_raw_fd(), EPOLLIN, LISTENER);
    let mut conns: HashMap<u64, Owned> = HashMap::new();
    let mut events = [Event { events: 0, data: 0 }; 256];
    let mut dirty: Vec<Arc<Conn>> = Vec::new();
    let mut msg = Vec::new();
    loop {
        // SAFETY: events has room for the number passed
        let n = unsafe { epoll_wait(ep, events.as_mut_ptr(), events.len() as i32, -1) };
        for ev in events.iter().take(n.max(0) as usize) {
            let (what, data) = (ev.events, ev.data);
            if data == LISTENER {
                while let Ok((sock, _)) = ln.accept() {
                    if sock.set_nonblocking(true).is_err() {
                        continue;
                    }
                    let _ = sock.set_nodelay(true);
                    let fd = sock.as_raw_fd();
                    let out = Out { buf: Vec::new(), dead: false, watching: false };
                    let conn = Arc::new(Conn { sock, ep, out: Mutex::new(out) });
                    watch(ep, EPOLL_CTL_ADD, fd, EPOLLIN, fd as u64);
                    let owned = Owned { conn, room: None, input: Box::new([0; LINE]), len: 0 };
                    conns.insert(fd as u64, owned);
                }
                continue;
            }
            let Some(c) = conns.get_mut(&data) else { continue };
            if what & (EPOLLIN | EPOLLHUP | EPOLLERR) != 0 && !readable(c, rooms, &mut dirty, &mut msg) {
                if let Some(c) = conns.remove(&data) {
                    drop_conn(c);
                }
                continue;
            }
            if what & EPOLLOUT != 0 {
                flush(&c.conn);
            }
        }
        for c in dirty.drain(..) {
            flush(&c);
        }
    }
}

fn usage() -> ! {
    eprintln!("usage: chat [-t THREADS] [PORT]");
    std::process::exit(2);
}

fn main() {
    let mut args: Vec<String> = std::env::args().skip(1).collect();
    let mut threads: usize = 1;
    if args.len() > 1 && args[0] == "-t" {
        threads = args[1].parse().unwrap_or(0);
        args.drain(..2);
    }
    let port: u16 = match args.as_slice() {
        [] => 7073,
        [p] => p.parse().unwrap_or(0),
        _ => usage(),
    };
    if threads < 1 || port == 0 {
        usage();
    }
    let rooms: Rooms = Mutex::new(HashMap::new());
    std::thread::scope(|s| {
        for _ in 0..threads {
            s.spawn(|| serve(port, &rooms));
        }
    });
}
