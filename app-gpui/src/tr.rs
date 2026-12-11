//! The catalogue, which is `uicore`'s.
//!
//! Strings are marked here exactly as they are in the C++ layers, so one
//! extraction (`tools/extract-messages.py`) and one `.po` per language cover the
//! whole program: `tr("…")`, `trn("one", "many", n)`, and `trf("… %s …", &[…])`
//! for a sentence with holes in it. The first argument must be a literal — the
//! extractor reads the source, not the running program.

use crate::ffi::ffi;

/// The translation of `msgid`, or `msgid` itself when the language has none.
pub fn tr(msgid: &str) -> String {
    ffi::tr(msgid)
}

/// The plural form `n` takes in the current language.
pub fn trn(singular: &str, plural: &str, n: usize) -> String {
    ffi::trn(singular, plural, n)
}

/// `tr`, then each `%s`, `%d`, `%u` or `%zu` replaced by the next argument, in
/// order. `%%` is a percent sign. The same holes `uicore`'s `trf` fills, so a
/// msgid can move between the layers without its translations noticing.
pub fn trf(msgid: &str, args: &[&dyn std::fmt::Display]) -> String {
    fill(&tr(msgid), args)
}

/// `trn`, with the holes filled the same way.
pub fn trnf(singular: &str, plural: &str, n: usize, args: &[&dyn std::fmt::Display]) -> String {
    fill(&trn(singular, plural, n), args)
}

pub(crate) fn fill(format: &str, args: &[&dyn std::fmt::Display]) -> String {
    let mut out = String::with_capacity(format.len() + 16);
    let mut next = args.iter();
    let mut chars = format.chars().peekable();
    while let Some(c) = chars.next() {
        if c != '%' {
            out.push(c);
            continue;
        }
        match chars.peek().copied() {
            Some('%') => {
                chars.next();
                out.push('%');
            }
            Some('s' | 'd' | 'u' | 'i') => {
                chars.next();
                push_arg(&mut out, next.next());
            }
            Some('z' | 'l') => {
                // %zu, %ld, %lld, %lu, %llu: length modifiers, then the kind.
                while matches!(chars.peek(), Some('z' | 'l')) {
                    chars.next();
                }
                if matches!(chars.peek(), Some('u' | 'd' | 'i')) {
                    chars.next();
                }
                push_arg(&mut out, next.next());
            }
            _ => out.push('%'),
        }
    }
    out
}

fn push_arg(out: &mut String, arg: Option<&&dyn std::fmt::Display>) {
    use std::fmt::Write as _;
    if let Some(arg) = arg {
        let _ = write!(out, "{arg}");
    }
}
