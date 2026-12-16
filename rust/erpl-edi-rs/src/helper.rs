//! Running own templates in the guarded helper process (ADR 0007 decision 5).
//!
//! The helper executable is embedded in this library (build.rs), written once to `helper_dir` as
//! `erpl-edi-render-<sha256>` (atomically: temp file + rename, mode 0700), its hash checked before every start, and
//! started with OS limits that are in force before it reads the request, let alone renders:
//! - Linux/macOS: setrlimit in the child before exec: RLIMIT_AS 1 GiB, RLIMIT_CPU 10 s (hard 12 s), RLIMIT_STACK
//!   256 MiB, RLIMIT_FSIZE = the output cap, RLIMIT_NOFILE 16, RLIMIT_CORE 0.
//! - Windows: a Job Object with a 1 GiB process memory limit, 10 s user-time limit, kill-on-close and
//!   die-on-unhandled-exception, assigned before the request is written (the helper blocks on stdin until then).
//! - Everywhere: a 15 s wall-clock kill from the parent; stdout read up to the output cap, stderr up to 64 KiB.

use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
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

/// The helper's path in `dir`, written if missing or not matching the embedded hash.
pub fn install(dir: &Path) -> Result<PathBuf, Failure> {
    if !available() {
        return Err(template_failure(
            "this build of erpl_edi has no render helper, so own templates cannot run; use the bundled template",
        ));
    }
    let io = |what: &str, e: std::io::Error| template_failure(format!("helper_dir {}: {what}: {e}", dir.display()));
    create_private_dir(dir).map_err(|e| io("cannot create the directory", e))?;
    let path = dir.join(format!("erpl-edi-render-{HELPER_SHA256}{}", std::env::consts::EXE_SUFFIX));
    if let Ok(existing) = std::fs::read(&path) {
        if sha256_hex(&existing) == HELPER_SHA256 {
            return Ok(path);
        }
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
    let tmp = dir.join(format!(".erpl-edi-render-{}-{nanos}.tmp", std::process::id()));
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
    Ok(path)
}

#[cfg(unix)]
fn create_private_dir(dir: &Path) -> std::io::Result<()> {
    use std::os::unix::fs::DirBuilderExt;
    if dir.is_dir() {
        return Ok(());
    }
    std::fs::DirBuilder::new().recursive(true).mode(0o700).create(dir)
}

#[cfg(not(unix))]
fn create_private_dir(dir: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(dir)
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
    // Check the hash right before the start (the file may have been replaced since it was written).
    let on_disk = std::fs::read(&exe).map_err(|e| template_failure(format!("render helper {}: {e}", exe.display())))?;
    if sha256_hex(&on_disk) != HELPER_SHA256 {
        return Err(template_failure(format!("render helper {} was modified; it does not match its SHA-256", exe.display())));
    }
    drop(on_disk);

    let mut cmd = Command::new(&exe);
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

    let (status, timed_out) = wait_with_deadline(&mut child, started + WALL_LIMIT);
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
    Err(template_failure(classify(&status, &err, secs)))
}

/// Names the limit a crashed helper hit: time, memory, stack or crash.
fn classify(status: &std::process::ExitStatus, err: &str, secs: f32) -> String {
    let sig = sys::signal(status);
    let detail = match sig {
        Some(s) => format!("signal {s}"),
        None => format!("exit code {:?}", status.code()),
    };
    if sys::is_cpu_signal(sig) || sys::is_cpu_exit(status) {
        format!("the template exceeded the time limit (CPU {CPU_SECONDS} s; {detail} after {secs:.1} s)")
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
            "helper_dir {} cannot run programs (permission denied; is it on a noexec file system?); choose another \
             helper_dir or use the bundled template",
            dir.display()
        ))
    } else {
        template_failure(format!("the render helper in {} cannot be started: {e}", dir.display()))
    }
}

fn wait_with_deadline(child: &mut Child, deadline: Instant) -> (std::process::ExitStatus, bool) {
    loop {
        match child.try_wait() {
            Ok(Some(s)) => return (s, false),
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
        Ok(s) => (s, killed),
        Err(_) => (sys::failed_status(), killed),
    }
}

#[cfg(unix)]
mod sys {
    use super::*;
    use std::os::unix::process::{CommandExt, ExitStatusExt};

    pub fn limit(cmd: &mut Command, output_cap: u64) {
        unsafe {
            cmd.pre_exec(move || {
                // Only async-signal-safe calls here (we are between fork and exec).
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
        // SIGXCPU at the soft limit; SIGKILL at the hard limit (the wall-clock kill is reported separately).
        matches!(sig, Some(libc::SIGXCPU) | Some(libc::SIGKILL))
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
