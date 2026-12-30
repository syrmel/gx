//! microtar: a tar library. A port to Rust of rxi/microtar's src/microtar.c
//! and src/microtar.h (tests/corpus/SOURCES), in the original's order, the
//! counterpart of tests/corpus/microtar/tar.gx. The original's function
//! pointers and `void *` stream are a type parameter: anything that reads,
//! writes and seeks. A failure is a code of the original's.
//!
//! Copyright (c) 2017 rxi
//!
//! Permission is hereby granted, free of charge, to any person obtaining a copy
//! of this software and associated documentation files (the "Software"), to
//! deal in the Software without restriction, including without limitation the
//! rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
//! sell copies of the Software, and to permit persons to whom the Software is
//! furnished to do so, subject to the following conditions:
//!
//! The above copyright notice and this permission notice shall be included in
//! all copies or substantial portions of the Software.
//!
//! THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//! IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//! FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//! AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//!

// every fallible function fails with one of the original's codes, above
#![allow(clippy::missing_errors_doc)]

use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;

/// a failure is one of the original's codes
pub type Result<T> = std::result::Result<T, i32>;

pub const ESUCCESS: i32 = 0;
pub const EFAILURE: i32 = -1;
pub const EOPENFAIL: i32 = -2;
pub const EREADFAIL: i32 = -3;
pub const EWRITEFAIL: i32 = -4;
pub const ESEEKFAIL: i32 = -5;
pub const EBADCHKSUM: i32 = -6;
pub const ENULLRECORD: i32 = -7;
pub const ENOTFOUND: i32 = -8;

pub const TREG: u32 = b'0' as u32;
pub const TDIR: u32 = b'5' as u32;

#[derive(Clone, Default, Debug)]
pub struct Header {
    pub mode: u32,
    pub owner: u32,
    pub size: u32,
    pub mtime: u32,
    pub kind: u32,
    pub name: Vec<u8>,
    pub linkname: Vec<u8>,
}

pub struct Tar<S> {
    stream: S,
    pub pos: u32,
    pub remaining_data: u32,
    pub last_header: u32,
}

/// the raw header: 512 bytes, and where its fields start
const RAW: usize = 512;
const RAW32: u32 = 512;
const NAME: usize = 0;
const MODE: usize = 100;
const OWNER: usize = 108;
const SIZE: usize = 124;
const MTIME: usize = 136;
const CHECKSUM: usize = 148;
const TYPE: usize = 156;
const LINKNAME: usize = 157;
/// a name's room in the original's header, its NUL included
const TEXT: usize = 100;

fn round_up(n: u32, incr: u32) -> u32 {
    n.wrapping_add((incr - n % incr) % incr)
}

fn checksum(rh: &[u8]) -> u32 {
    256 + rh[..CHECKSUM]
        .iter()
        .chain(&rh[TYPE..RAW])
        .map(|&b| u32::from(b))
        .sum::<u32>()
}

/// sscanf's "%o" into an unsigned: white space, a sign, octal digits; none
/// if there is no digit. Too large for 64 bits gives all ones, as glibc does.
fn octal(rh: &[u8], off: usize) -> Option<u32> {
    let mut rest = &rh[off..];
    while let [c, tail @ ..] = rest {
        if !c.is_ascii_whitespace() && *c != 0x0b {
            break;
        }
        rest = tail;
    }
    let neg = matches!(rest, [b'-', ..]);
    if let [b'+' | b'-', tail @ ..] = rest {
        rest = tail;
    }
    let mut v = 0_u64;
    let mut over = false;
    let mut digits = 0;
    for &c in rest.iter().take_while(|c| (b'0'..=b'7').contains(c)) {
        over |= v >> 61 != 0;
        v = v << 3 | u64::from(c - b'0');
        digits += 1;
    }
    if digits == 0 {
        return None;
    }
    let v = if neg { v.wrapping_neg() } else { v };
    // the low 32 bits, or all ones past 64 bits
    #[allow(clippy::cast_possible_truncation)]
    Some(if over { u32::MAX } else { v as u32 })
}

/// the string at off, up to its NUL
fn text(rh: &[u8], off: usize) -> Result<Vec<u8>> {
    let s = &rh[off..];
    match s.iter().position(|&b| b == 0) {
        Some(n) if n < TEXT => Ok(s[..n].to_vec()),
        _ => Err(EFAILURE),
    }
}

fn raw_to_header(h: &mut Header, rh: &[u8]) -> Result<()> {
    // If the checksum starts with a null byte we assume the record is NULL
    if rh[CHECKSUM] == 0 {
        return Err(ENULLRECORD);
    }

    // Build and compare checksum
    if checksum(rh) != octal(rh, CHECKSUM).unwrap_or(0) {
        return Err(EBADCHKSUM);
    }

    // Load raw header into header struct; a field without digits is left
    for (field, off) in [
        (&mut h.mode, MODE),
        (&mut h.owner, OWNER),
        (&mut h.size, SIZE),
        (&mut h.mtime, MTIME),
    ] {
        if let Some(v) = octal(rh, off) {
            *field = v;
        }
    }
    // the original's char is signed here (x86)
    h.kind = i32::from(i8::from_ne_bytes([rh[TYPE]])).cast_unsigned();
    h.name = text(rh, NAME)?;
    h.linkname = text(rh, LINKNAME)?;
    Ok(())
}

fn put(rh: &mut [u8], off: usize, s: &[u8]) {
    rh[off..off + s.len()].copy_from_slice(s);
    rh[off + s.len()] = 0;
}

fn header_to_raw(rh: &mut [u8], h: &Header) -> Result<()> {
    if h.name.len() >= TEXT || h.linkname.len() >= TEXT {
        return Err(EFAILURE);
    }

    // Load header into raw header
    put(rh, MODE, format!("{:o}", h.mode).as_bytes());
    put(rh, OWNER, format!("{:o}", h.owner).as_bytes());
    put(rh, SIZE, format!("{:o}", h.size).as_bytes());
    put(rh, MTIME, format!("{:o}", h.mtime).as_bytes());
    rh[TYPE] = if h.kind == 0 { TREG } else { h.kind }.to_le_bytes()[0];
    put(rh, NAME, &h.name);
    put(rh, LINKNAME, &h.linkname);

    // Calculate and write checksum
    put(rh, CHECKSUM, format!("{:06o}", checksum(rh)).as_bytes());
    rh[CHECKSUM + 7] = b' ';
    Ok(())
}

#[must_use]
pub fn strerror(err: i32) -> &'static str {
    match err {
        ESUCCESS => "success",
        EFAILURE => "failure",
        EOPENFAIL => "could not open",
        EREADFAIL => "could not read",
        EWRITEFAIL => "could not write",
        ESEEKFAIL => "could not seek",
        EBADCHKSUM => "bad checksum",
        ENULLRECORD => "null record",
        ENOTFOUND => "file not found",
        _ => "unknown error",
    }
}

impl Tar<File> {
    /// Opens a file; the mode is searched for "a", then "w", then "r", and a
    /// mode with none of them fails
    pub fn open(filename: &str, mode: &str) -> Result<Self> {
        let path = Path::new(filename);
        let file = if mode.contains('a') {
            OpenOptions::new().append(true).create(true).open(path)
        } else if mode.contains('w') {
            OpenOptions::new()
                .write(true)
                .create(true)
                .truncate(true)
                .open(path)
        } else if mode.contains('r') {
            File::open(path)
        } else {
            return Err(EOPENFAIL);
        }
        .map_err(|_| EOPENFAIL)?;
        let mut tar = Self::new(file);

        // Read first header to check it is valid if mode is `r`
        if !mode.contains('a') && !mode.contains('w') {
            tar.read_header(&mut Header::default())?;
        }
        Ok(tar)
    }
}

impl<S: Read + Write + Seek> Tar<S> {
    pub fn new(stream: S) -> Self {
        Self {
            stream,
            pos: 0,
            remaining_data: 0,
            last_header: 0,
        }
    }

    fn tread(&mut self, data: &mut [u8]) -> Result<()> {
        self.pos = self.pos.wrapping_add(wrap(data.len()));
        self.stream.read_exact(data).map_err(|_| EREADFAIL)
    }

    fn twrite(&mut self, data: &[u8]) -> Result<()> {
        self.pos = self.pos.wrapping_add(wrap(data.len()));
        self.stream.write_all(data).map_err(|_| EWRITEFAIL)
    }

    /// A byte at a time, as the original does: where a write fails, the
    /// position counts the bytes tried
    fn write_null_bytes(&mut self, n: usize) -> Result<()> {
        (0..n).try_for_each(|_| self.twrite(&[0]))
    }

    pub fn close(self) -> Result<()> {
        drop(self.stream);
        Ok(())
    }

    pub fn seek(&mut self, pos: u32) -> Result<()> {
        self.pos = pos;
        self.stream
            .seek(SeekFrom::Start(u64::from(pos)))
            .map(drop)
            .map_err(|_| ESEEKFAIL)
    }

    pub fn rewind(&mut self) -> Result<()> {
        self.remaining_data = 0;
        self.last_header = 0;
        self.seek(0)
    }

    #[allow(clippy::should_implement_trait)] // the original's name
    pub fn next(&mut self) -> Result<()> {
        // Load header
        let mut h = Header::default();
        self.read_header(&mut h)?;
        // Seek to next record
        let n = round_up(h.size, 512).wrapping_add(RAW32);
        self.seek(self.pos.wrapping_add(n))
    }

    /// Reads headers from the start until one is called `name`. A field a
    /// header leaves unset keeps what the one before had, as in the original.
    pub fn find(&mut self, name: &[u8], h: &mut Header) -> Result<()> {
        // Start at beginning
        self.rewind()?;
        // Iterate all files until we hit an error or find the file
        let mut found = Header::default();
        loop {
            self.read_header(&mut found).map_err(
                |e| {
                    if e == ENULLRECORD {
                        ENOTFOUND
                    } else {
                        e
                    }
                },
            )?;
            if found.name == name {
                *h = found;
                return Ok(());
            }
            let _ = self.next();
        }
    }

    pub fn read_header(&mut self, h: &mut Header) -> Result<()> {
        // Save header position
        self.last_header = self.pos;
        // Read raw header
        let mut rh = [0; RAW];
        self.tread(&mut rh)?;
        // Seek back to start of header
        self.seek(self.last_header)?;
        // Load raw header into header struct and return
        raw_to_header(h, &rh)
    }

    pub fn read_data(&mut self, ptr: &mut [u8]) -> Result<()> {
        // If we have no remaining data then this is the first read, we get
        // the size, set the remaining data and seek to the beginning of the
        // data
        if self.remaining_data == 0 {
            let mut h = Header::default();
            // Read header
            self.read_header(&mut h)?;
            // Seek past header and init remaining data
            self.seek(self.pos.wrapping_add(RAW32))?;
            self.remaining_data = h.size;
        }
        // Read data
        self.tread(ptr)?;
        self.remaining_data = self.remaining_data.wrapping_sub(wrap(ptr.len()));
        // If there is no remaining data we've finished reading and seek back
        // to the header
        if self.remaining_data == 0 {
            self.seek(self.last_header)?;
        }
        Ok(())
    }

    pub fn write_header(&mut self, h: &Header) -> Result<()> {
        // Build raw header and write
        let mut rh = [0; RAW];
        header_to_raw(&mut rh, h)?;
        self.remaining_data = h.size;
        self.twrite(&rh)
    }

    pub fn write_file_header(&mut self, name: &[u8], size: u32) -> Result<()> {
        self.write_header(&Header {
            mode: 0o664,
            size,
            kind: TREG,
            name: name.to_vec(),
            ..Header::default()
        })
    }

    pub fn write_dir_header(&mut self, name: &[u8]) -> Result<()> {
        self.write_header(&Header {
            mode: 0o775,
            kind: TDIR,
            name: name.to_vec(),
            ..Header::default()
        })
    }

    pub fn write_data(&mut self, data: &[u8]) -> Result<()> {
        // Write data
        self.twrite(data)?;
        self.remaining_data = self.remaining_data.wrapping_sub(wrap(data.len()));
        // Write padding if we've written all the data for this file
        if self.remaining_data == 0 {
            let pad = round_up(self.pos, 512).wrapping_sub(self.pos);
            self.write_null_bytes(pad as usize)?;
        }
        Ok(())
    }

    pub fn finalize(&mut self) -> Result<()> {
        // Write two NULL records
        self.write_null_bytes(RAW * 2)
    }
}

/// a length as the original's `unsigned` counts it
#[allow(clippy::cast_possible_truncation)] // wraps, as C's does
fn wrap(n: usize) -> u32 {
    n as u32
}
