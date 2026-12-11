//! Where the interface's own complaints go: standard error.
//!
//! GPUI and the component library report through the `log` crate and say
//! nothing at all unless something is listening. Warnings and errors are
//! printed; the rest is noise at this distance. Errors are also counted, which
//! is how the self-test fails on one it did not cause on purpose.

use std::sync::atomic::{AtomicUsize, Ordering};

use log::{Level, LevelFilter, Log, Metadata, Record};

static ERRORS: AtomicUsize = AtomicUsize::new(0);

struct Stderr;

impl Log for Stderr {
    fn enabled(&self, metadata: &Metadata) -> bool {
        metadata.level() <= Level::Warn
    }

    fn log(&self, record: &Record) {
        if !self.enabled(record.metadata()) {
            return;
        }
        if record.level() == Level::Error {
            ERRORS.fetch_add(1, Ordering::Relaxed);
        }
        eprintln!("xpcog: {}: {}: {}", record.level(), record.target(), record.args());
    }

    fn flush(&self) {}
}

pub fn install() {
    // Refused if something installed one first, which is fine: then that one
    // is listening.
    if log::set_logger(&Stderr).is_ok() {
        log::set_max_level(LevelFilter::Warn);
    }
}

/// How many errors have been logged since start-up.
#[cfg_attr(not(feature = "selftest"), allow(dead_code))]
pub fn errors() -> usize {
    ERRORS.load(Ordering::Relaxed)
}
