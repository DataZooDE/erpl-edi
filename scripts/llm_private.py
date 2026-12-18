"""Where the owner's acceptance data may go (ADR 0010, "Acceptance": stored outside the repository, never recorded,
never committed). Shared by scripts/llm_pilot.py and scripts/llm_score.py; stdlib only.

A path is private-safe when its real path (symlinks resolved) lies in no git work tree at all: not this checkout,
not another worktree of the same repository, not any other repository.
"""
import os
import subprocess


def _existing(path):
    p = os.path.realpath(path)
    while not os.path.exists(p):
        parent = os.path.dirname(p)
        if parent == p:
            break
        p = parent
    return p if os.path.isdir(p) else os.path.dirname(p)


def in_git_work_tree(path):
    """True when the real path of path, or of its nearest existing parent, is inside a git work tree."""
    out = subprocess.run(["git", "-C", _existing(path), "rev-parse", "--is-inside-work-tree"],
                         capture_output=True, text=True)
    return out.returncode == 0 and out.stdout.strip() == "true"


def refuse_in_git_work_tree(path, what):
    """The real path, or SystemExit when it lies in a git work tree."""
    if in_git_work_tree(path):
        raise SystemExit(f"FAIL {path}: {what} must lie outside every git work tree (the owner's data is never "
                         f"committed): refused")
    return os.path.realpath(path)
