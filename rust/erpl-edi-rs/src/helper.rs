//! Running own templates in the guarded helper process (ADR 0007 decision 5).
//!
//! The helper executable is embedded in this library (build.rs), written once to `helper_dir` as
//! `erpl-edi-render-<sha256>` (atomically: temp file + rename, mode 0700), its hash checked before every start, and
//! started with OS limits that are in force before it reads the request, let alone renders:
//! - Linux/macOS: setrlimit in the child before exec: RLIMIT_AS 1 GiB (not on macOS, which refuses it), RLIMIT_CPU 10 s (hard 12 s), RLIMIT_STACK
//!   256 MiB, RLIMIT_FSIZE = the output cap, RLIMIT_NOFILE 16, RLIMIT_CORE 0.
//! - Windows: a Job Object with a 1 GiB process memory limit, 10 s user-time limit, kill-on-close and
//!   die-on-unhandled-exception, assigned before the request is written (the helper blocks on stdin until then).
//! - Everywhere: a 15 s wall-clock kill from the parent; stdout read up to the output cap, stderr up to 64 KiB.

use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Condvar, Mutex};
use std::time::{Duration, Instant};

use erpl_edi_render::frame::{self, Request};
use sha2::{Digest, Sha256};

use crate::Failure;

static HELPER_ZST: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/helper.zst"));
static HELPER_SHA256: &str = include_str!(concat!(env!("OUT_DIR"), "/helper.sha256"));

pub const MEMORY_LIMIT: u64 = 1024 * 1024 * 1024;
pub const CPU_SECONDS: u64 = 10;
pub const STACK_LIMIT: u64 = 256 * 1024 * 1024;
pub const WALL_LIMIT: Duration = Duration::from_secs(15);
const STDERR_CAP: usize = 64 * 1024;
/// How a user chooses the helper directory (the DuckDB setting of the C++ side).
pub const SET_HELPER_DIR: &str = "SET erpl_edi_helper_dir = '<a directory only you can write>'";

/// What the helper produced.
pub enum Outcome {
    Pdf(Vec<u8>),
    /// krilla's PDF/A refusal: (text, message).
    Glyph(String, String),
}

fn template_failure(msg: impl Into<String>) -> Failure {
    Failure::template(msg)
}

/// Whether this build carries a helper.
pub fn available() -> bool {
    !HELPER_ZST.is_empty()
}

pub fn sha256_hex(b: &[u8]) -> String {
    Sha256::digest(b).iter().map(|x| format!("{x:02x}")).collect()
}

/// Helpers running at once in this process (F9): each may use 1 GiB and 10 s of CPU.
pub const MAX_HELPERS: usize = 4;
static SLOTS: Mutex<usize> = Mutex::new(0);
static FREED: Condvar = Condvar::new();
static PEAK: AtomicUsize = AtomicUsize::new(0);

/// A running-helper slot of the counting semaphore; released on drop.
struct Slot;

fn acquire() -> Slot {
    let mut n = SLOTS.lock().unwrap_or_else(|e| e.into_inner());
    while *n >= MAX_HELPERS {
        n = FREED.wait(n).unwrap_or_else(|e| e.into_inner());
    }
    *n += 1;
    PEAK.fetch_max(*n, Ordering::SeqCst);
    Slot
}

impl Drop for Slot {
    fn drop(&mut self) {
        let mut n = SLOTS.lock().unwrap_or_else(|e| e.into_inner());
        *n -= 1;
        FREED.notify_one();
    }
}

/// The most helpers that ran at once in this process (tests).
#[doc(hidden)]
pub fn peak_running() -> usize {
    PEAK.load(Ordering::SeqCst)
}

/// Identity of a verified helper file: re-hashed when anything differs (a new inode, size, mtime or ctime: ctime
/// cannot be set back by a user, so an in-place rewrite is noticed even with the old size and mtime).
#[derive(Debug, Clone, PartialEq, Eq)]
struct Stamp {
    path: PathBuf,
    id: (u64, u64, u64, i64, i64, i64, i64),
}

impl Stamp {
    #[cfg(unix)]
    fn of(path: &Path, md: &std::fs::Metadata) -> Stamp {
        use std::os::unix::fs::MetadataExt;
        Stamp { path: path.to_path_buf(), id: (md.dev(), md.ino(), md.size(), md.mtime(), md.mtime_nsec(), md.ctime(), md.ctime_nsec()) }
    }
    #[cfg(windows)]
    fn of(path: &Path, md: &std::fs::Metadata) -> Stamp {
        use std::os::windows::fs::MetadataExt;
        Stamp {
            path: path.to_path_buf(),
            id: (0, 0, md.file_size(), md.last_write_time() as i64, 0, md.creation_time() as i64, md.file_attributes() as i64),
        }
    }
}

/// Helpers verified in this process, so a row does not re-hash 27 MB (F9).
static VERIFIED: Mutex<Vec<Stamp>> = Mutex::new(Vec::new());

/// The verified helper: its path and the open file that was hashed (Linux executes this very file).
pub struct Exe {
    pub path: PathBuf,
    /// Whether this call wrote the helper (tests).
    #[doc(hidden)]
    pub written: bool,
    file: std::fs::File,
}

fn helper_name() -> String {
    format!("erpl-edi-render-{HELPER_SHA256}{}", std::env::consts::EXE_SUFFIX)
}

/// The helper in `dir`: the directory checked (private to this user), the helper written if missing or not matching
/// the embedded hash, then opened and verified.
pub fn install(dir: &Path) -> Result<Exe, Failure> {
    if !available() {
        return Err(template_failure(
            "this build of erpl_edi has no render helper, so own templates cannot run; use the bundled template",
        ));
    }
    if dir.as_os_str().is_empty() {
        return Err(template_failure(format!(
            "no helper directory: own templates run in a helper program written to a private directory; {SET_HELPER_DIR}"
        )));
    }
    if !dir.is_absolute() {
        return Err(Failure::usage(format!("helper_dir {} is not an absolute path; {SET_HELPER_DIR}", dir.display())));
    }
    private_dir(dir)?;
    // One install at a time per process: concurrent first uses do not each write 27 MB (N8).
    let _installing = INSTALL.lock().unwrap_or_else(|e| e.into_inner());
    let io = |what: &str, e: std::io::Error| template_failure(format!("helper_dir {}: {what}: {e}", dir.display()));
    let path = dir.join(helper_name());
    if let Some(file) = open_verified(&path).map_err(|e| io("cannot read the render helper", e))? {
        return Ok(Exe { path, file, written: false });
    }
    let mut bytes = Vec::new();
    ruzstd::decoding::StreamingDecoder::new(HELPER_ZST)
        .map_err(|e| Failure::internal(format!("embedded helper: {e}")))?
        .read_to_end(&mut bytes)
        .map_err(|e| Failure::internal(format!("embedded helper: {e}")))?;
    if sha256_hex(&bytes) != HELPER_SHA256 {
        return Err(Failure::internal("embedded helper does not match its recorded SHA-256"));
    }
    let nanos = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_nanos()).unwrap_or(0);
    let seq = TMP_SEQ.fetch_add(1, Ordering::SeqCst);
    let tmp = dir.join(format!(".erpl-edi-render-{}-{nanos}-{seq}.tmp", std::process::id()));
    let write = || -> std::io::Result<()> {
        let mut f = open_private(&tmp)?;
        f.write_all(&bytes)?;
        f.sync_all()?;
        drop(f);
        std::fs::rename(&tmp, &path)
    };
    if let Err(e) = write() {
        let _ = std::fs::remove_file(&tmp);
        return Err(io("cannot write the render helper", e));
    }
    remove_stale(dir);
    // Another process may rename its (identical) copy over ours while we verify: the replaced inode's ctime changes
    // when it is unlinked, so verification fails once. Re-open the path a few times before giving up.
    for _ in 0..3 {
        if let Some(file) = open_verified(&path).map_err(|e| io("cannot read the render helper", e))? {
            return Ok(Exe { path, file, written: true });
        }
    }
    Err(template_failure(format!(
        "render helper {} does not match its SHA-256 right after it was written; is helper_dir shared?",
        path.display()
    )))
}

/// Opens the helper and checks its SHA-256 from the open file (not the path again), unless this very file
/// (same stamp) was verified before. None when it is missing or does not match.
fn open_verified(path: &Path) -> std::io::Result<Option<std::fs::File>> {
    let mut opts = std::fs::OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.custom_flags(libc::O_NOFOLLOW); // std opens with O_CLOEXEC
    }
    let mut file = match opts.open(path) {
        Ok(f) => f,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        #[cfg(unix)]
        Err(e) if e.raw_os_error() == Some(libc::ELOOP) => return Ok(None), // a symlink: replaced by the rename
        Err(e) => return Err(e),
    };
    let md = file.metadata()?;
    if !md.is_file() {
        return Ok(None);
    }
    let stamp = Stamp::of(path, &md);
    // Windows: no cache, the helper is hashed before every start (std exposes no file index there, so a Stamp
    // could be forged by a same-size rewrite with restored times; N3).
    if cfg!(not(windows)) && VERIFIED.lock().unwrap_or_else(|e| e.into_inner()).contains(&stamp) {
        return Ok(Some(file));
    }
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 256 * 1024];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
    }
    let hex: String = h.finalize().iter().map(|x| format!("{x:02x}")).collect();
    // Changed while it was read: not verified.
    if hex != HELPER_SHA256 || Stamp::of(path, &file.metadata()?) != stamp {
        return Ok(None);
    }
    let mut v = VERIFIED.lock().unwrap_or_else(|e| e.into_inner());
    v.retain(|s| s.path != stamp.path);
    if v.len() >= 16 {
        v.remove(0);
    }
    v.push(stamp);
    Ok(Some(file))
}

static INSTALL: Mutex<()> = Mutex::new(());
static TMP_SEQ: AtomicUsize = AtomicUsize::new(0);
/// Helpers of other versions (and temporary files) unused for this long are deleted.
const STALE_AGE: Duration = Duration::from_secs(7 * 24 * 3600);

/// Best effort, only after a new helper was written: helpers of other erpl_edi versions (27 MB each) and leftover
/// temporary files in `dir` that were not modified for 7 days. Younger ones may belong to another erpl_edi version
/// or process that runs right now (N2).
fn remove_stale(dir: &Path) {
    let ours = helper_name();
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    let now = std::time::SystemTime::now();
    for e in entries.flatten() {
        let name = e.file_name().to_string_lossy().to_string();
        let hash = name.strip_prefix("erpl-edi-render-").map(|r| r.strip_suffix(std::env::consts::EXE_SUFFIX).unwrap_or(r));
        let helper = name != ours && hash.is_some_and(|h| h.len() == 64 && h.bytes().all(|b| b.is_ascii_hexdigit()));
        let tmp = name.starts_with(".erpl-edi-render-") && name.ends_with(".tmp");
        if !(helper || tmp) {
            continue;
        }
        let Ok(md) = e.path().symlink_metadata() else { continue };
        let old = md.modified().ok().and_then(|m| now.duration_since(m).ok()).is_some_and(|age| age > STALE_AGE);
        if md.is_file() && old {
            let _ = std::fs::remove_file(e.path());
        }
    }
}

fn dir_failure(dir: &Path, why: impl std::fmt::Display) -> Failure {
    template_failure(format!(
        "helper_dir {} {why}; the render helper must live in a directory private to this user: {SET_HELPER_DIR}",
        dir.display()
    ))
}

/// The helper directory must be this user's own: not a symbolic link, owned by the effective user, not writable by
/// group or others (otherwise another local user could swap the helper). Created 0700 if missing; its parents are
/// created if needed but not checked.
#[cfg(unix)]
fn private_dir(dir: &Path) -> Result<(), Failure> {
    use std::os::unix::fs::{DirBuilderExt, MetadataExt};
    let md = match std::fs::symlink_metadata(dir) {
        Ok(m) => m,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            if let Some(parent) = dir.parent().filter(|p| !p.as_os_str().is_empty()) {
                std::fs::create_dir_all(parent).map_err(|e| dir_failure(dir, format_args!("cannot be created: {e}")))?;
            }
            match std::fs::DirBuilder::new().mode(0o700).create(dir) {
                Ok(()) => {}
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
                Err(e) => return Err(dir_failure(dir, format_args!("cannot be created: {e}"))),
            }
            std::fs::symlink_metadata(dir).map_err(|e| dir_failure(dir, format_args!("cannot be read: {e}")))?
        }
        Err(e) => return Err(dir_failure(dir, format_args!("cannot be read: {e}"))),
    };
    if md.file_type().is_symlink() {
        return Err(dir_failure(dir, "is a symbolic link"));
    }
    if !md.is_dir() {
        return Err(dir_failure(dir, "is not a directory"));
    }
    let euid = unsafe { libc::geteuid() };
    if md.uid() != euid {
        return Err(dir_failure(dir, format_args!("is owned by uid {}, not by this user (uid {euid})", md.uid())));
    }
    if md.mode() & 0o022 != 0 {
        return Err(dir_failure(
            dir,
            format_args!("is writable by group or others (mode {:o}); chmod 700 it or choose another", md.mode() & 0o7777),
        ));
    }
    safe_ancestors(dir, euid)
}

/// Every ancestor of the helper directory, as written and after resolving symbolic links, must be owned by root or
/// this user and not writable by group or others unless sticky (like /tmp): otherwise its other writers could
/// rename the private directory away and put their own in its place (N3). A symbolic link on the way must be owned
/// by root or this user too.
#[cfg(unix)]
fn safe_ancestors(dir: &Path, euid: u32) -> Result<(), Failure> {
    use std::os::unix::fs::MetadataExt;
    let check = |p: &Path| -> Result<(), Failure> {
        let md = std::fs::symlink_metadata(p)
            .map_err(|e| dir_failure(dir, format_args!("has a parent {} that cannot be read: {e}", p.display())))?;
        if md.uid() != 0 && md.uid() != euid {
            return Err(dir_failure(
                dir,
                format_args!("has a parent {} owned by uid {}, neither root nor this user (uid {euid})", p.display(), md.uid()),
            ));
        }
        if !md.file_type().is_symlink() && md.mode() & 0o022 != 0 && md.mode() & 0o1000 == 0 {
            return Err(dir_failure(
                dir,
                format_args!(
                    "has a parent {} writable by group or others without the sticky bit (mode {:o})",
                    p.display(),
                    md.mode() & 0o7777
                ),
            ));
        }
        Ok(())
    };
    let Some(parent) = dir.parent().filter(|p| !p.as_os_str().is_empty()) else { return Ok(()) };
    for p in parent.ancestors() {
        check(p)?;
    }
    let real = std::fs::canonicalize(parent)
        .map_err(|e| dir_failure(dir, format_args!("has a parent {} that cannot be resolved: {e}", parent.display())))?;
    if real != parent {
        for p in real.ancestors() {
            check(p)?;
        }
    }
    Ok(())
}

/// Windows: the per-user %LOCALAPPDATA% directory is private by its ACL; refuse a symbolic link or junction.
#[cfg(windows)]
fn private_dir(dir: &Path) -> Result<(), Failure> {
    use std::os::windows::fs::MetadataExt;
    const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x400;
    if !dir.exists() && std::fs::symlink_metadata(dir).is_err() {
        std::fs::create_dir_all(dir).map_err(|e| dir_failure(dir, format_args!("cannot be created: {e}")))?;
    }
    let md = std::fs::symlink_metadata(dir).map_err(|e| dir_failure(dir, format_args!("cannot be read: {e}")))?;
    if md.file_type().is_symlink() || md.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT != 0 {
        return Err(dir_failure(dir, "is a symbolic link or junction"));
    }
    if !md.is_dir() {
        return Err(dir_failure(dir, "is not a directory"));
    }
    Ok(())
}

#[cfg(unix)]
fn open_private(p: &Path) -> std::io::Result<std::fs::File> {
    use std::os::unix::fs::OpenOptionsExt;
    std::fs::OpenOptions::new().write(true).create_new(true).mode(0o700).open(p)
}

#[cfg(not(unix))]
fn open_private(p: &Path) -> std::io::Result<std::fs::File> {
    std::fs::OpenOptions::new().write(true).create_new(true).open(p)
}

/// Reads at most `cap` bytes; returns (bytes, whether more was available).
fn read_capped(mut r: impl Read, cap: usize) -> (Vec<u8>, bool) {
    let mut out = Vec::new();
    let _ = r.by_ref().take(cap as u64).read_to_end(&mut out);
    let mut probe = [0u8; 1];
    let more = matches!(r.read(&mut probe), Ok(n) if n > 0);
    // Drain the rest so the child does not block on a full pipe before the kill.
    if more {
        let _ = std::io::copy(&mut r, &mut std::io::sink());
    }
    (out, more)
}

/// Renders a request in the helper. `output_cap` bounds the PDF.
pub fn render(dir: &Path, req: &Request, output_cap: u64) -> Result<Outcome, Failure> {
    let exe = install(dir)?;
    // At most MAX_HELPERS at once; the wall-clock limit starts when this one runs.
    let _slot = acquire();
    let mut cmd = Command::new(sys::program(&exe));
    cmd.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped()).env_clear().current_dir(dir);
    // Keep glibc from reserving 64 MiB of address space per thread arena under RLIMIT_AS.
    cmd.env("MALLOC_ARENA_MAX", "2");
    // Windows system DLLs expect SystemRoot even in an otherwise empty environment.
    #[cfg(windows)]
    if let Some(v) = std::env::var_os("SystemRoot") {
        cmd.env("SystemRoot", v);
    }
    sys::limit(&mut cmd, output_cap);
    let started = Instant::now();
    let mut child = cmd.spawn().map_err(|e| spawn_failure(dir, e))?;
    // Held until the function returns, after the helper has been waited for (Windows: closing it kills the job).
    let _job = sys::contain(&child).map_err(|e| {
        let _ = child.kill();
        let _ = child.wait();
        Failure::internal(format!("cannot limit the render helper: {e}"))
    })?;

    let mut stdin = child.stdin.take().expect("piped stdin");
    let mut req_bytes = Vec::new();
    req.write_to(&mut req_bytes).map_err(|e| Failure::internal(e.to_string()))?;
    let writer = std::thread::spawn(move || {
        sys::without_sigpipe(|| {
            let _ = stdin.write_all(&req_bytes);
        });
        drop(stdin);
    });
    let stdout = child.stdout.take().expect("piped stdout");
    let stderr = child.stderr.take().expect("piped stderr");
    let cap = output_cap as usize;
    let out_t = std::thread::spawn(move || read_capped(stdout, cap));
    let err_t = std::thread::spawn(move || read_capped(stderr, STDERR_CAP));

    let (status, timed_out, cpu) = sys::wait(&mut child, started + WALL_LIMIT);
    let _ = writer.join();
    let (pdf, too_big) = out_t.join().unwrap_or_default();
    let (err, _) = err_t.join().unwrap_or_default();
    let err = String::from_utf8_lossy(&err).trim().to_string();
    let secs = started.elapsed().as_secs_f32();

    if timed_out {
        return Err(template_failure(format!(
            "the template exceeded the time limit (wall clock {} s); the helper was stopped after {secs:.1} s",
            WALL_LIMIT.as_secs()
        )));
    }
    if too_big {
        return Err(Failure::limit("template", format!("the template produced more than the output limit of {} MB", output_cap / (1024 * 1024))));
    }
    match status.code() {
        Some(0) => return Ok(Outcome::Pdf(pdf)),
        Some(frame::EXIT_TEMPLATE) | Some(frame::EXIT_EXPORT) => {
            return Err(template_failure(format!("the template failed: {err}")))
        }
        Some(frame::EXIT_GLYPH) => {
            let (text, msg) = err.split_once('\t').unwrap_or(("", &err));
            return Ok(Outcome::Glyph(text.to_string(), msg.to_string()));
        }
        Some(frame::EXIT_REQUEST) => return Err(Failure::internal(format!("render helper rejected the request: {err}"))),
        _ => {}
    }
    Err(template_failure(classify(&status, &err, secs, cpu)))
}

/// Names the limit a crashed helper hit: time, memory, stack or crash. `cpu`: the child's CPU seconds (user +
/// system, from wait4) where known.
fn classify(status: &std::process::ExitStatus, err: &str, secs: f32, cpu: Option<f64>) -> String {
    let sig = sys::signal(status);
    let detail = match sig {
        Some(s) => format!("signal {s}"),
        None => format!("exit code {:?}", status.code()),
    };
    // SIGKILL is the hard CPU limit only when the CPU time is there; otherwise the OOM killer, a cgroup or a person.
    let near_cpu_limit = cpu.is_some_and(|c| c >= CPU_SECONDS as f64 * 0.9);
    if sys::is_cpu_signal(sig) || sys::is_cpu_exit(status) || (sys::is_kill(sig) && near_cpu_limit) {
        format!("the template exceeded the time limit (CPU {CPU_SECONDS} s; {detail} after {secs:.1} s)")
    } else if sys::is_kill(sig) {
        format!(
            "the render helper was killed (memory or wall-clock limit, or by the system; {detail} after {secs:.1} s{})",
            cpu.map(|c| format!(", {c:.1} s CPU")).unwrap_or_default()
        )
    } else if err.contains("overflowed its stack") {
        format!("the template exceeded the stack limit (nesting too deep; {detail})")
    } else if err.contains("memory allocation of") || err.contains("out of memory") || sys::is_memory_exit(status) {
        format!("the template exceeded the memory limit of {} MiB ({detail})", MEMORY_LIMIT / (1024 * 1024))
    } else {
        let tail: String = err.chars().rev().take(300).collect::<Vec<_>>().into_iter().rev().collect();
        format!("the render helper crashed ({detail}){}", if tail.is_empty() { String::new() } else { format!(": {tail}") })
    }
}

fn spawn_failure(dir: &Path, e: std::io::Error) -> Failure {
    if e.kind() == std::io::ErrorKind::PermissionDenied {
        template_failure(format!(
            "helper_dir {} cannot run programs (permission denied; is it on a noexec file system?); {SET_HELPER_DIR}, \
             or use the bundled template",
            dir.display()
        ))
    } else {
        template_failure(format!("the render helper in {} cannot be started: {e}", dir.display()))
    }
}

#[cfg(unix)]
mod sys {
    use super::*;
    use std::os::unix::process::{CommandExt, ExitStatusExt};

    /// What to execute: on Linux the verified open file itself (/proc/self/fd/N; the kernel opens it before the
    /// close-on-exec descriptor goes away), so the path cannot be swapped between the hash and the exec. Elsewhere
    /// (or without /proc) the path in the private directory.
    pub fn program(exe: &Exe) -> PathBuf {
        #[cfg(target_os = "linux")]
        {
            use std::os::fd::AsRawFd;
            if Path::new("/proc/self/fd").is_dir() {
                return PathBuf::from(format!("/proc/self/fd/{}", exe.file.as_raw_fd()));
            }
        }
        let _ = &exe.file;
        exe.path.clone()
    }

    /// Marks every inherited descriptor above stderr close-on-exec (F9): the helper starts with stdin, stdout and
    /// stderr only. Marking instead of closing keeps std's exec-error pipe working until the exec. Linux: one
    /// close_range(CLOSE_RANGE_CLOEXEC) call (5.11+); otherwise a loop up to the soft NOFILE limit (at most 2^20).
    /// Async-signal-safe.
    unsafe fn cloexec_all() {
        #[cfg(target_os = "linux")]
        if libc::syscall(libc::SYS_close_range, 3u32, u32::MAX, libc::CLOSE_RANGE_CLOEXEC) == 0 {
            return;
        }
        cloexec_loop();
    }

    /// The fallback: every fd below the HARD NOFILE limit (a descriptor opened while the soft limit was higher may
    /// lie above the current soft one; N9), at most 2^20. Async-signal-safe (getrlimit, fcntl).
    pub(super) unsafe fn cloexec_loop() {
        let mut lim = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
        let max = if libc::getrlimit(libc::RLIMIT_NOFILE, &mut lim) == 0 && lim.rlim_max != libc::RLIM_INFINITY {
            #[allow(clippy::unnecessary_cast)] // rlim_t is u32 on 32-bit Linux
            let hard = lim.rlim_max as u64;
            hard.min(1 << 20) as i32
        } else {
            1 << 20
        };
        for fd in 3..max {
            let flags = libc::fcntl(fd, libc::F_GETFD);
            if flags >= 0 && flags & libc::FD_CLOEXEC == 0 {
                libc::fcntl(fd, libc::F_SETFD, flags | libc::FD_CLOEXEC);
            }
        }
    }

    pub fn limit(cmd: &mut Command, output_cap: u64) {
        unsafe {
            cmd.pre_exec(move || {
                // Only async-signal-safe calls here (we are between fork and exec).
                cloexec_all();
                // Limits only ever go down: a host hard limit below ours (macOS caps RLIMIT_STACK at 64 MiB, a
                // container may cap more) is kept instead of failing the start.
                let set = |res, soft: u64, hard: u64| {
                    let mut cur = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
                    let (mut soft, mut hard) = (soft as libc::rlim_t, hard as libc::rlim_t);
                    if libc::getrlimit(res, &mut cur) == 0 && cur.rlim_max != libc::RLIM_INFINITY {
                        hard = hard.min(cur.rlim_max);
                        soft = soft.min(hard);
                    }
                    let r = libc::rlimit { rlim_cur: soft, rlim_max: hard };
                    if libc::setrlimit(res, &r) != 0 {
                        return Err(std::io::Error::last_os_error());
                    }
                    Ok(())
                };
                set(libc::RLIMIT_CORE, 0, 0)?;
                // macOS refuses RLIMIT_AS with EINVAL (measured on macOS 15, arm64) and would not enforce it anyway:
                // there the CPU and wall-clock limits stop a template (user decision 2026-12-16, guide 07).
                #[cfg(not(target_os = "macos"))]
                set(libc::RLIMIT_AS, MEMORY_LIMIT, MEMORY_LIMIT)?;
                set(libc::RLIMIT_CPU, CPU_SECONDS, CPU_SECONDS + 2)?;
                set(libc::RLIMIT_STACK, STACK_LIMIT, STACK_LIMIT)?;
                set(libc::RLIMIT_FSIZE, output_cap, output_cap)?;
                set(libc::RLIMIT_NOFILE, 16, 16)?;
                Ok(())
            });
        }
    }

    pub struct Job;
    pub fn contain(_c: &Child) -> std::io::Result<Job> {
        Ok(Job)
    }

    /// Writing to a pipe whose reader died raises SIGPIPE, which would kill the host process (DuckDB does not
    /// ignore it). Block it on this thread, so the write returns EPIPE, and consume a pending one before returning.
    pub fn without_sigpipe(f: impl FnOnce()) {
        unsafe {
            let mut set: libc::sigset_t = std::mem::zeroed();
            libc::sigemptyset(&mut set);
            libc::sigaddset(&mut set, libc::SIGPIPE);
            let mut old: libc::sigset_t = std::mem::zeroed();
            libc::pthread_sigmask(libc::SIG_BLOCK, &set, &mut old);
            f();
            let mut pending: libc::sigset_t = std::mem::zeroed();
            libc::sigpending(&mut pending);
            if libc::sigismember(&pending, libc::SIGPIPE) == 1 {
                let mut sig = 0;
                libc::sigwait(&set, &mut sig);
            }
            libc::pthread_sigmask(libc::SIG_SETMASK, &old, std::ptr::null_mut());
        }
    }

    pub fn signal(s: &std::process::ExitStatus) -> Option<i32> {
        s.signal()
    }
    pub fn is_cpu_signal(sig: Option<i32>) -> bool {
        // SIGXCPU at the soft limit (SIGKILL at the hard one: see classify).
        sig == Some(libc::SIGXCPU)
    }
    pub fn is_kill(sig: Option<i32>) -> bool {
        sig == Some(libc::SIGKILL)
    }

    /// Waits for the child with wait4 (for its CPU time), killing it at the deadline: (status, killed, CPU s).
    pub fn wait(child: &mut Child, deadline: Instant) -> (std::process::ExitStatus, bool, Option<f64>) {
        let pid = child.id() as libc::pid_t;
        let mut killed = false;
        loop {
            let mut status = 0;
            let mut ru: libc::rusage = unsafe { std::mem::zeroed() };
            let flags = if killed { 0 } else { libc::WNOHANG };
            let r = unsafe { libc::wait4(pid, &mut status, flags, &mut ru) };
            if r == pid {
                let t = |v: libc::timeval| v.tv_sec as f64 + v.tv_usec as f64 / 1e6;
                return (std::process::ExitStatus::from_raw(status), killed, Some(t(ru.ru_utime) + t(ru.ru_stime)));
            }
            if r < 0 {
                if std::io::Error::last_os_error().raw_os_error() == Some(libc::EINTR) {
                    continue;
                }
                return (failed_status(), killed, None);
            }
            if !killed && Instant::now() >= deadline {
                let _ = child.kill(); // not reaped yet, so the pid is still the child's
                killed = true;
                continue;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
    }
    pub fn is_cpu_exit(_s: &std::process::ExitStatus) -> bool {
        false
    }
    pub fn is_memory_exit(_s: &std::process::ExitStatus) -> bool {
        false
    }
    pub fn failed_status() -> std::process::ExitStatus {
        std::process::ExitStatus::from_raw(255 << 8)
    }
}

#[cfg(windows)]
mod sys {
    use super::*;
    use std::os::windows::io::AsRawHandle;
    use std::os::windows::process::ExitStatusExt;
    use windows_sys::Win32::Foundation::{CloseHandle, HANDLE};
    use windows_sys::Win32::System::JobObjects::{
        AssignProcessToJobObject, CreateJobObjectW, JobObjectExtendedLimitInformation, SetInformationJobObject,
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION,
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, JOB_OBJECT_LIMIT_PROCESS_MEMORY, JOB_OBJECT_LIMIT_PROCESS_TIME,
    };

    pub fn limit(_cmd: &mut Command, _output_cap: u64) {}

    /// The job handle; closing it kills the helper if it still runs (kill-on-close).
    pub struct Job(HANDLE);
    impl Drop for Job {
        fn drop(&mut self) {
            unsafe {
                CloseHandle(self.0);
            }
        }
    }

    pub fn contain(c: &Child) -> std::io::Result<Job> {
        unsafe {
            let job = CreateJobObjectW(std::ptr::null(), std::ptr::null());
            if job.is_null() {
                return Err(std::io::Error::last_os_error());
            }
            let job = Job(job);
            let mut info: JOBOBJECT_EXTENDED_LIMIT_INFORMATION = std::mem::zeroed();
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY
                | JOB_OBJECT_LIMIT_PROCESS_TIME
                | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
                | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
            // 100-ns units.
            info.BasicLimitInformation.PerProcessUserTimeLimit = (CPU_SECONDS * 10_000_000) as i64;
            info.ProcessMemoryLimit = MEMORY_LIMIT as usize;
            if SetInformationJobObject(
                job.0,
                JobObjectExtendedLimitInformation,
                &info as *const _ as *const _,
                std::mem::size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32,
            ) == 0
            {
                return Err(std::io::Error::last_os_error());
            }
            if AssignProcessToJobObject(job.0, c.as_raw_handle() as HANDLE) == 0 {
                return Err(std::io::Error::last_os_error());
            }
            Ok(job)
        }
    }

    pub fn without_sigpipe(f: impl FnOnce()) {
        f()
    }
    pub fn signal(_s: &std::process::ExitStatus) -> Option<i32> {
        None
    }
    pub fn is_cpu_signal(_sig: Option<i32>) -> bool {
        false
    }
    pub fn is_kill(_sig: Option<i32>) -> bool {
        false
    }

    pub fn program(exe: &Exe) -> PathBuf {
        let _ = &exe.file;
        exe.path.clone()
    }

    pub fn wait(child: &mut Child, deadline: Instant) -> (std::process::ExitStatus, bool, Option<f64>) {
        loop {
            match child.try_wait() {
                Ok(Some(s)) => return (s, false, None),
                Ok(None) => {}
                Err(_) => break,
            }
            if Instant::now() >= deadline {
                let _ = child.kill();
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        let killed = Instant::now() >= deadline;
        match child.wait() {
            Ok(s) => (s, killed, None),
            Err(_) => (failed_status(), killed, None),
        }
    }
    /// A job that hits its per-process time limit terminates the process with ERROR_NOT_ENOUGH_QUOTA (1816).
    pub fn is_cpu_exit(s: &std::process::ExitStatus) -> bool {
        s.code() == Some(1816)
    }
    pub fn is_memory_exit(s: &std::process::ExitStatus) -> bool {
        // STATUS_NO_MEMORY
        s.code().map(|c| c as u32) == Some(0xC000_0017)
    }
    pub fn failed_status() -> std::process::ExitStatus {
        std::process::ExitStatus::from_raw(1)
    }
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use std::os::unix::process::ExitStatusExt;

    /// The fallback loop reaches a descriptor above the soft NOFILE limit (below the hard one).
    #[test]
    fn cloexec_fallback_reaches_up_to_the_hard_limit() {
        unsafe {
            let mut lim = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
            assert_eq!(libc::getrlimit(libc::RLIMIT_NOFILE, &mut lim), 0);
            let fd = libc::open(c"/dev/null".as_ptr(), libc::O_RDONLY); // without O_CLOEXEC
            assert!(fd >= 0);
            #[allow(clippy::unnecessary_cast)]
            let hard = (lim.rlim_max as u64).min(1 << 20) as i32;
            let high = (hard - 1).min(4000);
            if high <= fd || libc::dup2(fd, high) != high {
                libc::close(fd);
                return; // no room above: nothing to show here
            }
            libc::close(fd);
            // Lower the soft limit below the descriptor, as a host may do after opening it.
            let low = libc::rlimit { rlim_cur: 64, rlim_max: lim.rlim_max };
            assert_eq!(libc::setrlimit(libc::RLIMIT_NOFILE, &low), 0);
            sys::cloexec_loop();
            let flags = libc::fcntl(high, libc::F_GETFD);
            libc::setrlimit(libc::RLIMIT_NOFILE, &lim);
            libc::close(high);
            assert!(flags >= 0 && flags & libc::FD_CLOEXEC != 0, "fd {high} above the soft limit was not marked");
        }
    }

    #[test]
    fn sigkill_is_the_cpu_limit_only_near_ten_cpu_seconds() {
        let kill = std::process::ExitStatus::from_raw(libc::SIGKILL);
        let m = classify(&kill, "", 11.9, Some(11.8));
        assert!(m.contains("time limit") && m.contains("CPU 10 s"), "{m}");
        for cpu in [Some(0.4), Some(7.0), None] {
            let m = classify(&kill, "", 3.0, cpu);
            assert!(m.contains("killed (memory or wall-clock limit, or by the system") && !m.contains("time limit"), "{m}");
        }
        let xcpu = std::process::ExitStatus::from_raw(libc::SIGXCPU);
        assert!(classify(&xcpu, "", 10.1, Some(10.0)).contains("time limit"));
        let abrt = std::process::ExitStatus::from_raw(libc::SIGABRT);
        assert!(classify(&abrt, "memory allocation of 40000000000 bytes failed", 0.2, Some(0.1)).contains("memory limit"));
    }
}
