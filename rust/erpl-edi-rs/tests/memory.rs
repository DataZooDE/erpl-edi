//! Typst's memoisation is evicted after every in-process render (ADR 0007 decision 9): RSS stays flat over many
//! renders. Own test binary so other tests do not disturb the measurement.

mod common;

use common::*;
use serde_json::json;

#[cfg(target_os = "linux")]
fn rss_mb() -> f64 {
    let s = std::fs::read_to_string("/proc/self/statm").unwrap();
    let pages: f64 = s.split_whitespace().nth(1).unwrap().parse().unwrap();
    pages * 4096.0 / (1024.0 * 1024.0)
}

#[test]
#[cfg(target_os = "linux")]
fn rss_stays_flat_over_many_renders() {
    let xml = xml_for("en16931");
    let base = json("full.json");
    let render_n = |n: usize, from: usize| {
        for i in from..from + n {
            let mut inv = base.clone();
            // Different content every time, so nothing is served from the cache.
            inv["number"] = json!(format!("RE-{i}"));
            inv["lines"][0]["item"]["name"] = json!(format!("Beratung {i}"));
            render(&xml, &inv, "{}");
        }
    };
    render_n(30, 0);
    let warm = rss_mb();
    render_n(300, 30);
    let after = rss_mb();
    eprintln!("RSS after 30 renders {warm:.0} MB, after 330 renders {after:.0} MB");
    assert!(after < warm + 60.0, "RSS grew from {warm:.0} MB to {after:.0} MB over 300 renders");
}
