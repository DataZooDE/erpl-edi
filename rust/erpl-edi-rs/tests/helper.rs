//! Own templates through the guarded helper process (ADR 0007 decision 5), end to end through the C ABI.

mod common;

use std::path::PathBuf;
use std::time::{Duration, Instant};

use common::*;
use serde_json::json;

fn helper_dir(name: &str) -> PathBuf {
    let d = tmp(&format!("helper-{name}"));
    let _ = std::fs::remove_dir_all(&d);
    d
}

fn opts(dir: &std::path::Path) -> String {
    json!({"helper_dir": dir.to_str().unwrap()}).to_string()
}

const OWN: &str = r#"#let inv = json(bytes(sys.inputs.view))
#set text(font: inv.fonts, size: 10pt)
= Own template #inv.title
#inv.number for #inv.buyer.name
#for l in inv.lines [ - #l.name: #l.net \ ]
#for t in inv.totals [ #t.label #t.value \ ]
"#;

fn own(template: &str, dir: &std::path::Path) -> Result<Vec<u8>, Err> {
    call(&xml_for("en16931"), &data("full.json"), &opts(dir), template.as_bytes(), b"")
}

#[test]
fn own_template_renders_in_the_helper_and_is_packaged() {
    let dir = helper_dir("own");
    let pdf = own(OWN, &dir).unwrap_or_else(|e| panic!("{e:?}"));
    let t = text(&pdf, "own.pdf", None);
    for n in ["Own template Rechnung", "RE-2026-0412 for Müller Maschinenbau AG", "Beratung Softwarearchitektur: 1.440,00", "Zahlbetrag 2.268,50 EUR"] {
        assert_has(&t, n, "own template");
    }
    let att = attachments(&pdf, "own.pdf");
    assert_eq!(att.len(), 1);
    assert_eq!(att[0].0, "factur-x.xml");
    assert!(att[0].1 == xml_for("en16931"));

    // The helper sits in helper_dir under its hash, private to the user.
    let files: Vec<_> = std::fs::read_dir(&dir).unwrap().map(|e| e.unwrap().path()).collect();
    assert_eq!(files.len(), 1, "{files:?}");
    let name = files[0].file_name().unwrap().to_str().unwrap().to_string();
    assert!(name.starts_with("erpl-edi-render-") && name.len() == "erpl-edi-render-".len() + 64, "{name}");
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(std::fs::metadata(&files[0]).unwrap().permissions().mode() & 0o777, 0o700);
        assert_eq!(std::fs::metadata(&dir).unwrap().permissions().mode() & 0o777, 0o700);
    }
    // Same input, same bytes, also through the helper.
    assert!(own(OWN, &dir).unwrap() == pdf);
}

#[test]
fn a_tampered_helper_is_replaced_before_it_runs() {
    let dir = helper_dir("tamper");
    own(OWN, &dir).unwrap();
    let exe = std::fs::read_dir(&dir).unwrap().next().unwrap().unwrap().path();
    std::fs::write(&exe, b"#!/bin/sh\necho owned > /dev/stderr\nexit 0\n").unwrap();
    let pdf = own(OWN, &dir).unwrap_or_else(|e| panic!("{e:?}"));
    assert_has(&text(&pdf, "tamper.pdf", None), "Own template", "after tamper");
    let name = exe.file_name().unwrap().to_str().unwrap();
    let hash = name.trim_start_matches("erpl-edi-render-");
    assert_eq!(erpl_edi_rs::helper::sha256_hex(&std::fs::read(&exe).unwrap()), hash);
}

#[test]
fn templates_cannot_read_files_load_packages_or_attach() {
    let dir = helper_dir("access");
    for t in [
        "#read(\"/etc/passwd\")",
        "#image(\"/etc/hostname\")",
        "#import \"@preview/cetz:0.3.0\": *",
        "#include \"other.typ\"",
        "#json(\"/proc/self/environ\")",
    ] {
        let e = own(t, &dir).unwrap_err();
        assert_eq!((e.status, e.rule.as_str(), e.location.as_str()), (1, "write.template", "template"), "{t}: {e:?}");
        assert!(e.message.contains("line 1"), "{t}: {}", e.message);
    }
    let attach = "#pdf.attach(\"/a.xml\", bytes(\"<x/>\"), relationship: \"data\", mime-type: \"text/xml\", description: \"x\")\nhello";
    let e = own(attach, &dir).unwrap_err();
    assert_eq!(e.rule, "write.template");
    assert!(e.message.contains("exactly one"), "{}", e.message);
}

#[test]
fn template_size_and_glyph_backstop() {
    let dir = helper_dir("size");
    let big = format!("// {}\nok", "x".repeat(256 * 1024));
    let e = own(&big, &dir).unwrap_err();
    assert_eq!((e.rule.as_str(), e.location.as_str()), ("write.limit", "template"));
    assert!(e.message.contains("256 KB"));
    // A CJK literal in the template: the helper gets the CJK font.
    own("#set text(font: (\"Noto Sans\", \"Noto Sans CJK SC\"))\n株式会社", &dir).unwrap_or_else(|e| panic!("{e:?}"));
    // Hebrew in the template source: refused up front (Typst would drop it silently without a covering font).
    let e = own("= Title\nשלום", &dir).unwrap_err();
    assert_eq!((e.rule.as_str(), e.location.as_str()), ("write.value", "template"), "{e:?}");
    assert!(e.message.contains("U+05E9") && e.message.contains("line 2"), "{}", e.message);
    // Hebrew only in Typst comments is not displayed, so the template renders.
    own("// שלום\n/* עברית /* nested */ */\n#set text(font: \"Noto Sans\")\nHello // ok", &dir).unwrap_or_else(|e| panic!("{e:?}"));
    // A character built at run time is invisible to that check: krilla's PDF/A refusal is the backstop.
    let e = own("#set text(font: \"Noto Sans\")\n#str.from-unicode(0x05D0)", &dir).unwrap_err();
    assert_eq!((e.rule.as_str(), e.location.as_str()), ("write.value", "template"), "{e:?}");
    assert!(e.message.contains("U+05D0"), "{}", e.message);
}

#[test]
fn hostile_templates_end_in_write_template_and_the_process_carries_on() {
    let dir = helper_dir("hostile");
    // Install once so the parallel runs do not all write it.
    own(OWN, &dir).unwrap();
    let mut files: Vec<PathBuf> = std::fs::read_dir(data_dir().join("hostile")).unwrap().map(|e| e.unwrap().path()).collect();
    files.sort();
    let started = Instant::now();
    let results: Vec<(String, Duration, Result<Vec<u8>, Err>)> = std::thread::scope(|s| {
        let handles: Vec<_> = files
            .iter()
            .map(|f| {
                let dir = dir.clone();
                s.spawn(move || {
                    let src = std::fs::read_to_string(f).unwrap();
                    let t0 = Instant::now();
                    let r = own(&src, &dir);
                    (f.file_stem().unwrap().to_string_lossy().to_string(), t0.elapsed(), r)
                })
            })
            .collect();
        handles.into_iter().map(|h| h.join().unwrap()).collect()
    });
    eprintln!("hostile templates (all in parallel), total {:?}:", started.elapsed());
    for (name, d, r) in &results {
        match r {
            Ok(pdf) => eprintln!("  {name:24} {d:>8.1?}  OK ({} bytes)", pdf.len()),
            Err(e) => eprintln!("  {name:24} {d:>8.1?}  {} {}: {}", e.rule, e.location, e.message.chars().take(140).collect::<String>()),
        }
    }
    for (name, d, r) in &results {
        let e = r.as_ref().err().unwrap_or_else(|| panic!("{name} rendered; it must end in write.template or write.limit"));
        assert!(matches!(e.rule.as_str(), "write.template" | "write.limit"), "{name}: {e:?}");
        assert_eq!(e.status, 1, "{name}");
        assert!(*d < Duration::from_secs(20), "{name} took {d:?}");
    }
    let msg = |n: &str| results.iter().find(|(x, _, _)| x == n).unwrap().2.as_ref().err().unwrap().message.clone();
    assert!(msg("a_nested_for").contains("time limit"), "{}", msg("a_nested_for"));
    assert!(msg("b4_str_repeat").contains("memory"), "{}", msg("b4_str_repeat"));
    assert!(msg("h_parse_nesting").contains("256 KB"));
    assert!(msg("c_20000_pages").contains("pages"), "{}", msg("c_20000_pages"));

    // The host process is unharmed: both paths still render.
    own(OWN, &dir).unwrap();
    render(&xml_for("en16931"), &json("full.json"), "{}");
}

#[test]
fn a_helper_dir_without_exec_permission_is_write_template() {
    // The helper file exists with the right hash but without the execute bit: exec fails with EACCES, exactly as on
    // a noexec mount.
    let dir = helper_dir("noexec-bit");
    own(OWN, &dir).unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let exe = std::fs::read_dir(&dir).unwrap().next().unwrap().unwrap().path();
        std::fs::set_permissions(&exe, std::fs::Permissions::from_mode(0o600)).unwrap();
        let e = own(OWN, &dir).unwrap_err();
        assert_eq!((e.rule.as_str(), e.location.as_str()), ("write.template", "template"), "{e:?}");
        assert!(e.message.contains("cannot run programs"), "{}", e.message);
        // The bundled template still works.
        render(&xml_for("en16931"), &json("full.json"), "{}");
    }
}

/// A real noexec mount: re-run this test binary inside an unprivileged user + mount namespace with a noexec tmpfs as
/// helper_dir. Needs unprivileged user namespaces (not available on every CI runner: then this reports it and passes;
/// the permission-bit test above covers the same error path everywhere).
#[test]
#[cfg(target_os = "linux")]
fn a_noexec_mount_is_write_template() {
    if let Ok(dir) = std::env::var("ERPL_NOEXEC_DIR") {
        let e = own(OWN, std::path::Path::new(&dir)).unwrap_err();
        assert_eq!(e.rule, "write.template", "{e:?}");
        assert!(e.message.contains("cannot run programs"), "{}", e.message);
        render(&xml_for("en16931"), &json("full.json"), "{}");
        return;
    }
    let mnt = tmp("noexec-mnt");
    std::fs::create_dir_all(&mnt).unwrap();
    let probe = std::process::Command::new("unshare").args(["-rm", "true"]).status();
    if !matches!(probe, Ok(s) if s.success()) {
        eprintln!("NOTE: no unprivileged user namespaces here; the real noexec mount test did not run");
        return;
    }
    let exe = std::env::current_exe().unwrap();
    let script = format!(
        "mount -t tmpfs -o noexec,size=128m tmpfs '{m}' && exec '{exe}' --exact a_noexec_mount_is_write_template --nocapture",
        m = mnt.display(),
        exe = exe.display()
    );
    let out = std::process::Command::new("unshare")
        .args(["-rm", "sh", "-c", &script])
        .env("ERPL_NOEXEC_DIR", &mnt)
        .output()
        .unwrap();
    let log = format!("{}{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
    assert!(out.status.success() && log.contains("1 passed"), "inner run failed:\n{log}");
}
