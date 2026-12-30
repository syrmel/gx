//! lru: an LRU cache. A port to Rust of golang/groupcache's `lru/lru.go`
//! (2c02b82), Copyright 2013 Google Inc., under the Apache License, Version
//! 2.0. Changed from the original: translated to Rust; keys and values are
//! strings, as in the G port; Go's `container/list` is the part of it the
//! cache uses, written here over a vector of entries linked by index. Not
//! safe for concurrent access.

use std::collections::HashMap;
use std::mem;

/// Called when an entry is purged from the cache
pub type Evicted = Box<dyn FnMut(&str, &str)>;

/// an entry, and its place in the list; a free one waits to be used again
struct Entry {
    key: String,
    value: String,
    prev: Option<usize>,
    next: Option<usize>,
}

pub struct Cache {
    /// the maximum number of entries before one is evicted; zero: no limit
    max_entries: i64,
    pub on_evicted: Option<Evicted>,
    entries: Vec<Entry>,
    free: Vec<usize>,
    /// the list, `front` the most recently used
    front: Option<usize>,
    back: Option<usize>,
    index: HashMap<String, usize>,
}

impl Cache {
    #[must_use]
    pub fn new(max_entries: i64) -> Self {
        Self {
            max_entries,
            on_evicted: None,
            entries: Vec::new(),
            free: Vec::new(),
            front: None,
            back: None,
            index: HashMap::new(),
        }
    }

    /// Adds a value to the cache
    pub fn add(&mut self, key: &str, value: &str) {
        if let Some(&i) = self.index.get(key) {
            self.move_to_front(i);
            value.clone_into(&mut self.entries[i].value);
            return;
        }
        let entry = Entry {
            key: key.to_owned(),
            value: value.to_owned(),
            prev: None,
            next: None,
        };
        let i = if let Some(i) = self.free.pop() {
            self.entries[i] = entry;
            i
        } else {
            self.entries.push(entry);
            self.entries.len() - 1
        };
        self.push_front(i);
        self.index.insert(key.to_owned(), i);
        // a negative limit keeps nothing, as the original's comparison does
        if self.max_entries != 0
            && i64::try_from(self.len()).is_ok_and(|len| len > self.max_entries)
        {
            self.remove_oldest();
        }
    }

    /// Looks up a key's value
    pub fn get(&mut self, key: &str) -> Option<&str> {
        let i = *self.index.get(key)?;
        self.move_to_front(i);
        Some(&self.entries[i].value)
    }

    /// Removes the key
    pub fn remove(&mut self, key: &str) {
        if let Some(&i) = self.index.get(key) {
            self.remove_element(i);
        }
    }

    /// Removes the oldest entry
    pub fn remove_oldest(&mut self) {
        if let Some(i) = self.back {
            self.remove_element(i);
        }
    }

    fn remove_element(&mut self, i: usize) {
        self.unlink(i);
        let key = mem::take(&mut self.entries[i].key);
        let value = mem::take(&mut self.entries[i].value);
        self.free.push(i);
        self.index.remove(&key);
        if let Some(f) = &mut self.on_evicted {
            f(&key, &value);
        }
    }

    /// The number of entries
    #[must_use]
    pub fn len(&self) -> usize {
        self.index.len()
    }

    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.index.is_empty()
    }

    /// Purges all entries
    pub fn clear(&mut self) {
        if let Some(f) = &mut self.on_evicted {
            for &i in self.index.values() {
                f(&self.entries[i].key, &self.entries[i].value);
            }
        }
        self.entries.clear();
        self.free.clear();
        self.front = None;
        self.back = None;
        self.index.clear();
    }

    /// `i`, which is in no list, at the front
    fn push_front(&mut self, i: usize) {
        self.entries[i].prev = None;
        self.entries[i].next = self.front;
        match self.front {
            Some(f) => self.entries[f].prev = Some(i),
            None => self.back = Some(i),
        }
        self.front = Some(i);
    }

    /// `i` taken out of the list
    fn unlink(&mut self, i: usize) {
        let Entry { prev, next, .. } = self.entries[i];
        match prev {
            Some(p) => self.entries[p].next = next,
            None => self.front = next,
        }
        match next {
            Some(n) => self.entries[n].prev = prev,
            None => self.back = prev,
        }
    }

    fn move_to_front(&mut self, i: usize) {
        if self.front != Some(i) {
            self.unlink(i);
            self.push_front(i);
        }
    }
}
