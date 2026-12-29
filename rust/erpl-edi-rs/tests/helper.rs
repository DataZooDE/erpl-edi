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
    // macOS has no memory limit (it refuses RLIMIT_AS; user decision 2026-12-16): a template that only needs much
    // memory may finish there within the CPU and wall-clock limits. Everything else ends the same on every platform.
    let memory_only = |n: &str| cfg!(target_os = "macos") && n.starts_with('b') || cfg!(target_os = "macos") &&
        matches!(n, "d_recursion_loop" | "f1_big_table");
    for (name, d, r) in &results {
        // At most 4 helpers run at once, so a call may wait behind CPU-limited ones (10-15 s each) before its own.
        assert!(*d < Duration::from_secs(45), "{name} took {d:?}");
        if memory_only(name) && r.is_ok() {
            continue;
        }
        let e = r.as_ref().err().unwrap_or_else(|| panic!("{name} rendered; it must end in write.template or write.limit"));
        assert!(matches!(e.rule.as_str(), "write.template" | "write.limit"), "{name}: {e:?}");
        assert_eq!(e.status, 1, "{name}");
    }
    let msg = |n: &str| results.iter().find(|(x, _, _)| x == n).unwrap().2.as_ref().err().unwrap().message.clone();
    assert!(msg("a_nested_for").contains("time limit"), "{}", msg("a_nested_for"));
    if !cfg!(target_os = "macos") {
        assert!(msg("b4_str_repeat").contains("memory"), "{}", msg("b4_str_repeat"));
    }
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
        assert!(e.message.contains("cannot run programs") && e.message.contains("SET erpl_edi_helper_dir"), "{}", e.message);
        // The bundled template still works.
        render(&xml_for("en16931"), &json("full.json"), "{}");
    }
}

/// A real noexec mount: re-run this test binary inside an unprivileged user + mount namespace with a noexec tmpfs as
/// helper_dir. Needs unprivileged user namespaces (not available on every CI runner: then this reports it and passes;
/// the permission-bit test above covers the same error path everywhere).
///
/// The inner run is chrooted into a fresh tmpfs: inside a user namespace every directory owned by the real root shows
/// as the overflow uid (65534), which the ancestor check (N3) rightly refuses, so "/" must be one the namespace owns.
/// /usr, /etc, /dev, /proc and the workspace are bind-mounted in; the helper_dir is /h, a noexec tmpfs, mode 0700.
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
    let root = tmp("noexec-root");
    std::fs::create_dir_all(&root).unwrap();
    let probe = std::process::Command::new("unshare").args(["-rm", "true"]).status();
    if !matches!(probe, Ok(s) if s.success()) {
        eprintln!("NOTE: no unprivileged user namespaces here; the real noexec mount test did not run");
        return;
    }
    let exe = std::env::current_exe().unwrap();
    // The workspace (test binary, test data, CARGO_TARGET_TMPDIR) at its own path inside the chroot.
    let ws = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).parent().unwrap().to_path_buf();
    let script = format!(
        r#"set -e
R='{r}'
mount -t tmpfs -o size=16m,mode=0755 tmpfs "$R"
for d in usr lib lib64 bin sbin etc dev proc; do
  if [ -L "/$d" ]; then cp -P "/$d" "$R/"; elif [ -d "/$d" ]; then mkdir "$R/$d"; mount --rbind "/$d" "$R/$d"; fi
done
mkdir -p "$R{ws}"; mount --rbind '{ws}' "$R{ws}"
mkdir "$R/h"; mount -t tmpfs -o noexec,size=128m,mode=0700 tmpfs "$R/h"
exec chroot "$R" '{exe}' --exact a_noexec_mount_is_write_template --nocapture"#,
        r = root.display(),
        ws = ws.display(),
        exe = exe.display()
    );
    let out = std::process::Command::new("unshare")
        .args(["-rm", "sh", "-c", &script])
        .env("ERPL_NOEXEC_DIR", "/h")
        .output()
        .unwrap();
    let log = format!("{}{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
    assert!(out.status.success() && log.contains("1 passed"), "inner run failed:\n{log}");
}

// ------------------------------------------------------------------------------------- helper_dir hardening ----

fn template_err(dir: &std::path::Path) -> Err {
    let e = own(OWN, dir).unwrap_err();
    assert_eq!((e.status, e.rule.as_str(), e.location.as_str()), (1, "write.template", "template"), "{e:?}");
    assert!(e.message.contains(&dir.display().to_string()), "the message names the directory: {}", e.message);
    assert!(e.message.contains("SET erpl_edi_helper_dir = '"), "the message names the setting: {}", e.message);
    e
}

#[test]
#[cfg(unix)]
fn an_unsafe_helper_dir_is_refused() {
    use std::os::unix::fs::PermissionsExt;
    // Pre-created by someone else's mkdir -m 0777 (here: by us, but group/other-writable is the point).
    let dir = helper_dir("mode0777");
    std::fs::create_dir(&dir).unwrap();
    std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o777)).unwrap();
    let e = template_err(&dir);
    assert!(e.message.contains("writable"), "{}", e.message);
    assert_eq!(std::fs::read_dir(&dir).unwrap().count(), 0, "nothing is written into it");
    // Group-writable alone is enough.
    std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o770)).unwrap();
    template_err(&dir);

    // A symbolic link to a private directory: refused (the link could be re-pointed).
    let target = helper_dir("symlink-target");
    std::fs::create_dir(&target).unwrap();
    std::fs::set_permissions(&target, std::fs::Permissions::from_mode(0o700)).unwrap();
    let link = helper_dir("symlink");
    std::os::unix::fs::symlink(&target, &link).unwrap();
    let e = template_err(&link);
    assert!(e.message.contains("symbolic link"), "{}", e.message);
    assert_eq!(std::fs::read_dir(&target).unwrap().count(), 0);

    // Owned by another user (root owns /): refused.
    let e = template_err(std::path::Path::new("/"));
    assert!(e.message.contains("owned by"), "{}", e.message);

    // A regular file is not a directory.
    let file = helper_dir("a-file");
    std::fs::write(&file, b"x").unwrap();
    template_err(&file);

    // N3: a private leaf under a parent anyone can write (not sticky): the parent could swap the leaf. Refused,
    // naming the parent. The same parent with the sticky bit (like /tmp) is fine.
    let parent = helper_dir("open-parent");
    std::fs::create_dir(&parent).unwrap();
    std::fs::set_permissions(&parent, std::fs::Permissions::from_mode(0o777)).unwrap();
    let leaf = parent.join("leaf");
    std::fs::create_dir(&leaf).unwrap();
    std::fs::set_permissions(&leaf, std::fs::Permissions::from_mode(0o700)).unwrap();
    let e = template_err(&leaf);
    assert!(e.message.contains(&format!("{} ", parent.display())) && e.message.contains("writable"), "{}", e.message);
    std::fs::set_permissions(&parent, std::fs::Permissions::from_mode(0o1777)).unwrap();
    own(OWN, &leaf).unwrap_or_else(|e| panic!("{e:?}"));
    std::fs::set_permissions(&parent, std::fs::Permissions::from_mode(0o755)).unwrap();

    // A pre-created private directory of this user works; a missing one is created 0700.
    let ok = helper_dir("mode0700");
    std::fs::create_dir(&ok).unwrap();
    std::fs::set_permissions(&ok, std::fs::Permissions::from_mode(0o700)).unwrap();
    own(OWN, &ok).unwrap_or_else(|e| panic!("{e:?}"));
    let fresh = helper_dir("fresh").join("sub");
    own(OWN, &fresh).unwrap_or_else(|e| panic!("{e:?}"));
    assert_eq!(std::fs::metadata(&fresh).unwrap().permissions().mode() & 0o777, 0o700);
}

#[test]
fn stale_helpers_older_than_7_days_are_removed_when_a_helper_is_written() {
    let dir = helper_dir("stale");
    std::fs::create_dir_all(&dir).unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o700)).unwrap();
    }
    let aged = |name: String, days: u64| {
        let p = dir.join(name);
        let f = std::fs::File::create(&p).unwrap();
        std::io::Write::write_all(&mut &f, b"an old helper").unwrap();
        f.set_modified(std::time::SystemTime::now() - Duration::from_secs(days * 86400)).unwrap();
        p
    };
    let old = aged(format!("erpl-edi-render-{}", "0".repeat(64)), 8);
    let live = aged(format!("erpl-edi-render-{}", "1".repeat(64)), 1); // another version in use: kept
    let old_tmp = aged(".erpl-edi-render-4242-7.tmp".into(), 8);
    let new_tmp = aged(".erpl-edi-render-4243-7.tmp".into(), 0); // another process writing right now: kept
    let unrelated = aged("notes.txt".into(), 30);
    own(OWN, &dir).unwrap();
    assert!(!old.exists() && !old_tmp.exists(), "files older than 7 days are removed");
    assert!(live.exists() && new_tmp.exists() && unrelated.exists(), "recent and unrelated files are kept");

    // Nothing is swept when no helper is written (ours is already there).
    let old2 = aged(format!("erpl-edi-render-{}", "2".repeat(64)), 8);
    own(OWN, &dir).unwrap();
    assert!(old2.exists(), "no sweep without a write");
}

/// N8: the first use from many threads writes the 27 MB helper once (install is serialised per process).
#[test]
fn parallel_first_installs_write_the_helper_once() {
    let dir = helper_dir("first-install");
    let written: Vec<bool> = std::thread::scope(|s| {
        let hs: Vec<_> = (0..8).map(|_| s.spawn(|| erpl_edi_rs::helper::install(&dir).map(|e| e.written))).collect();
        hs.into_iter().map(|h| h.join().unwrap().unwrap_or_else(|e| panic!("{e:?}"))).collect()
    });
    assert_eq!(written.iter().filter(|w| **w).count(), 1, "{written:?}");
    let names: Vec<String> = std::fs::read_dir(&dir).unwrap().map(|e| e.unwrap().file_name().to_string_lossy().to_string()).collect();
    assert_eq!(names.len(), 1, "no leftover temporary files: {names:?}");
}

/// The verified helper is cached per process by (path, device, inode, size, mtime, ctime): an in-place rewrite
/// that keeps the size and resets the mtime is still noticed (ctime), re-verified and replaced.
#[test]
fn a_helper_swapped_after_verification_is_caught() {
    let dir = helper_dir("swap");
    own(OWN, &dir).unwrap();
    let exe = std::fs::read_dir(&dir).unwrap().map(|e| e.unwrap().path()).find(|p| !p.to_string_lossy().ends_with(".tmp")).unwrap();
    let md = std::fs::metadata(&exe).unwrap();
    let len = md.len() as usize;
    // Same inode, same size, same mtime, other bytes.
    let mut fake = b"#!/bin/sh\necho swapped >&2\nexit 0\n".to_vec();
    fake.resize(len, b'\n');
    let f = std::fs::OpenOptions::new().write(true).open(&exe).unwrap();
    std::io::Write::write_all(&mut &f, &fake).unwrap();
    f.set_modified(md.modified().unwrap()).unwrap();
    drop(f);
    let pdf = own(OWN, &dir).unwrap_or_else(|e| panic!("{e:?}"));
    assert_has(&text(&pdf, "swap.pdf", None), "Own template", "after the swap");
    let hash = exe.file_name().unwrap().to_str().unwrap().trim_start_matches("erpl-edi-render-").to_string();
    assert_eq!(erpl_edi_rs::helper::sha256_hex(&std::fs::read(&exe).unwrap()), hash);

    // Replaced by rename (another inode): also re-verified.
    let other = dir.join("other");
    std::fs::write(&other, &fake).unwrap();
    std::fs::rename(&other, &exe).unwrap();
    own(OWN, &dir).unwrap_or_else(|e| panic!("{e:?}"));
    assert_eq!(erpl_edi_rs::helper::sha256_hex(&std::fs::read(&exe).unwrap()), hash);
}

/// F9: at most 4 helpers run at once per process; 16 parallel renders with a template all succeed.
#[test]
fn concurrent_helpers_are_limited_to_four() {
    let dir = helper_dir("parallel");
    own(OWN, &dir).unwrap();
    let results: Vec<_> = std::thread::scope(|s| {
        let hs: Vec<_> = (0..16).map(|_| s.spawn(|| own(OWN, &dir))).collect();
        hs.into_iter().map(|h| h.join().unwrap()).collect()
    });
    for r in &results {
        assert!(r.is_ok(), "{r:?}");
    }
    let peak = erpl_edi_rs::helper::peak_running();
    assert!((1..=4).contains(&peak), "peak of concurrently running helpers: {peak}");
}

/// F9: the helper inherits no file descriptor but stdin, stdout and stderr, not even one the host left without
/// FD_CLOEXEC. Observed from outside: /proc/<helper pid>/fd while a slow template runs. While it loads, the helper opens
/// files of its own (its libraries, /proc/self/maps) and closes them again, so one look proves nothing: the test looks
/// until only stdio is left. An inherited descriptor stays open, and the test fails with its name.
#[test]
#[cfg(target_os = "linux")]
fn the_helper_inherits_only_stdio() {
    use std::os::fd::AsRawFd;
    let dir = helper_dir("fds");
    own(OWN, &dir).unwrap();
    // A host file descriptor without FD_CLOEXEC (as a C++ host may leave one).
    let leak = std::fs::File::open(data_dir().join("full.json")).unwrap();
    unsafe {
        let fd = leak.as_raw_fd();
        let flags = libc::fcntl(fd, libc::F_GETFD);
        assert_eq!(libc::fcntl(fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC), 0);
    }
    let slow = "#let n = 0\n#for i in range(1, 400000000) { n = n + i }\n#n";
    let me = std::process::id().to_string();
    let stdio = ["0", "1", "2"];
    let seen = std::thread::scope(|s| {
        let h = s.spawn(|| own(slow, &dir));
        let t0 = Instant::now();
        let mut seen: Vec<String> = Vec::new(); // the last look; empty: the helper was not seen
        while seen != stdio && t0.elapsed() < Duration::from_secs(10) {
            for e in std::fs::read_dir("/proc").unwrap().flatten() {
                let p = e.path();
                let Ok(exe) = std::fs::read_link(p.join("exe")) else { continue };
                let Ok(stat) = std::fs::read_to_string(p.join("stat")) else { continue };
                let ppid = stat.rsplit(')').next().unwrap().split_whitespace().nth(1).unwrap_or("");
                if ppid == me && exe.to_string_lossy().contains("erpl-edi-render-") {
                    let Ok(fds) = std::fs::read_dir(p.join("fd")) else { continue };
                    let mut now: Vec<String> = fds
                        .flatten()
                        .map(|f| {
                            let fd = f.file_name().to_string_lossy().to_string();
                            match std::fs::read_link(f.path()) {
                                Ok(file) if !stdio.contains(&fd.as_str()) => format!("{fd} -> {}", file.display()),
                                _ => fd,
                            }
                        })
                        .collect();
                    now.sort();
                    if !now.is_empty() {
                        seen = now;
                    }
                }
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        let r = h.join().unwrap();
        assert!(r.is_err(), "the slow template ends in the time limit");
        seen
    });
    drop(leak);
    assert_eq!(seen, stdio, "open files of the helper (empty: it was not seen)");
}
