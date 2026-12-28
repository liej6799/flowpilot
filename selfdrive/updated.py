#!/usr/bin/env python3
import json
import os
import re
import datetime
import ssl
import subprocess
import urllib.request
import urllib.error
import shutil
import signal
import fcntl
import time
import threading
from collections import defaultdict
from pathlib import Path
from typing import Any, Dict, List, Union, Optional

try:
  import psutil
except ImportError:
  psutil = None

from openpilot.common.basedir import BASEDIR
from openpilot.common.params import Params
from openpilot.common.time import system_time_valid
from openpilot.system.hardware import AGNOS, EON, HARDWARE
from openpilot.system.swaglog import cloudlog
from openpilot.selfdrive.controls.lib.alertmanager import set_offroad_alert
from openpilot.system.version import (
  get_build_info,
  get_commit,
  get_commit_date,
  get_normalized_origin,
  get_release_tag,
  get_short_branch,
  get_version,
  is_tested_branch,
)

ANDROID = "ANDROID_DATA" in os.environ
DEFAULT_GITHUB_REPO = "liej6799/flowpilot"
DEFAULT_RELEASE_BRANCH = "release-legacy"

LOCK_FILE = os.getenv("UPDATER_LOCK_FILE", "/tmp/safe_staging_overlay.lock")
STAGING_ROOT = os.getenv("UPDATER_STAGING_ROOT", "/data/safe_staging")

NEOSUPDATE_DIR = os.getenv("UPDATER_NEOSUPDATE_DIR", "/data/neoupdate")

OVERLAY_UPPER = os.path.join(STAGING_ROOT, "upper")
OVERLAY_METADATA = os.path.join(STAGING_ROOT, "metadata")
OVERLAY_MERGED = os.path.join(STAGING_ROOT, "merged")
FINALIZED = os.path.join(STAGING_ROOT, "finalized")

OVERLAY_INIT = Path(os.path.join(BASEDIR, ".overlay_init"))

DAYS_NO_CONNECTIVITY_MAX = 14     # do not allow to engage after this many days
DAYS_NO_CONNECTIVITY_PROMPT = 10  # send an offroad prompt after this many days

class WaitTimeHelper:
  def __init__(self):
    self.ready_event = threading.Event()
    self.only_check_for_update = False
    signal.signal(signal.SIGHUP, self.update_now)
    signal.signal(signal.SIGUSR1, self.check_now)

  def update_now(self, signum: int, frame) -> None:
    cloudlog.info("caught SIGHUP, attempting to downloading update")
    self.only_check_for_update = False
    self.ready_event.set()

  def check_now(self, signum: int, frame) -> None:
    cloudlog.info("caught SIGUSR1, checking for updates")
    self.only_check_for_update = True
    self.ready_event.set()

  def sleep(self, t: float) -> None:
    self.ready_event.wait(timeout=t)


def run(cmd: List[str], cwd: Optional[str] = None) -> str:
  return subprocess.check_output(cmd, cwd=cwd, stderr=subprocess.STDOUT, encoding='utf8')


def set_consistent_flag(consistent: bool) -> None:
  os.sync()
  consistent_file = Path(os.path.join(FINALIZED, ".overlay_consistent"))
  if consistent:
    consistent_file.touch()
  elif not consistent:
    consistent_file.unlink(missing_ok=True)
  os.sync()

def parse_release_notes(basedir: str) -> bytes:
  try:
    with open(os.path.join(basedir, "RELEASES.md"), "rb") as f:
      r = f.read().split(b'\n\n', 1)[0]  # Slice latest release notes
    try:
      from markdown_it import MarkdownIt
      return bytes(MarkdownIt().render(r.decode("utf-8")), encoding="utf-8")
    except Exception:
      return r + b"\n"
  except FileNotFoundError:
    pass
  except Exception:
    cloudlog.exception("failed to parse release notes")
  return b""

def setup_git_options(cwd: str) -> None:
  # We sync FS object atimes (which NEOS doesn't use) and mtimes, but ctimes
  # are outside user control. Make sure Git is set up to ignore system ctimes,
  # because they change when we make hard links during finalize. Otherwise,
  # there is a lot of unnecessary churn. This appears to be a common need on
  # OSX as well: https://www.git-tower.com/blog/make-git-rebase-safe-on-osx/

  # We are using copytree to copy the directory, which also changes
  # inode numbers. Ignore those changes too.

  # Set protocol to the new version (default after git 2.26) to reduce data
  # usage on git fetch --dry-run from about 400KB to 18KB.
  git_cfg = [
    ("core.trustctime", "false"),
    ("core.checkStat", "minimal"),
    ("protocol.version", "2"),
    ("gc.auto", "0"),
    ("gc.autoDetach", "false"),
  ]
  for option, value in git_cfg:
    run(["git", "config", option, value], cwd)


def dismount_overlay() -> None:
  if os.path.ismount(OVERLAY_MERGED):
    cloudlog.info("unmounting existing overlay")
    args = ["umount", "-l", OVERLAY_MERGED]
    if AGNOS:
      args = ["sudo"] + args
    run(args)


def init_overlay() -> None:

  # Re-create the overlay if BASEDIR/.git has changed since we created the overlay
  if OVERLAY_INIT.is_file() and os.path.ismount(OVERLAY_MERGED):
    git_dir_path = os.path.join(BASEDIR, ".git")
    new_files = run(["find", git_dir_path, "-newer", str(OVERLAY_INIT)])
    if not len(new_files.splitlines()):
      # A valid overlay already exists
      return
    else:
      cloudlog.info(".git directory changed, recreating overlay")

  cloudlog.info("preparing new safe staging area")

  params = Params()
  params.put_bool("UpdateAvailable", False)
  set_consistent_flag(False)
  dismount_overlay()
  if AGNOS:
    run(["sudo", "rm", "-rf", STAGING_ROOT])
  if os.path.isdir(STAGING_ROOT):
    shutil.rmtree(STAGING_ROOT)

  for dirname in [STAGING_ROOT, OVERLAY_UPPER, OVERLAY_METADATA, OVERLAY_MERGED]:
    os.mkdir(dirname, 0o755)

  if os.lstat(BASEDIR).st_dev != os.lstat(OVERLAY_MERGED).st_dev:
    raise RuntimeError("base and overlay merge directories are on different filesystems; not valid for overlay FS!")

  # Leave a timestamped canary in BASEDIR to check at startup. The device clock
  # should be correct by the time we get here. If the init file disappears, or
  # critical mtimes in BASEDIR are newer than .overlay_init, continue.sh can
  # assume that BASEDIR has used for local development or otherwise modified,
  # and skips the update activation attempt.
  consistent_file = Path(os.path.join(BASEDIR, ".overlay_consistent"))
  if consistent_file.is_file():
    consistent_file.unlink()
  OVERLAY_INIT.touch()

  os.sync()
  overlay_opts = f"lowerdir={BASEDIR},upperdir={OVERLAY_UPPER},workdir={OVERLAY_METADATA}"

  mount_cmd = ["mount", "-t", "overlay", "-o", overlay_opts, "none", OVERLAY_MERGED]
  if AGNOS:
    run(["sudo"] + mount_cmd)
    run(["sudo", "chmod", "755", os.path.join(OVERLAY_METADATA, "work")])
  else:
    run(mount_cmd)

  git_diff = run(["git", "diff"], OVERLAY_MERGED)
  params.put("GitDiff", git_diff)
  cloudlog.info(f"git diff output:\n{git_diff}")


def finalize_update() -> None:
  """Take the current OverlayFS merged view and finalize a copy outside of
  OverlayFS, ready to be swapped-in at BASEDIR. Copy using shutil.copytree"""

  # Remove the update ready flag and any old updates
  cloudlog.info("creating finalized version of the overlay")
  set_consistent_flag(False)

  # Copy the merged overlay view and set the update ready flag
  if os.path.exists(FINALIZED):
    shutil.rmtree(FINALIZED)
  shutil.copytree(OVERLAY_MERGED, FINALIZED, symlinks=True)

  run(["git", "reset", "--hard"], FINALIZED)
  run(["git", "submodule", "foreach", "--recursive", "git", "reset", "--hard"], FINALIZED)

  cloudlog.info("Starting git cleanup in finalized update")
  t = time.monotonic()
  try:
    run(["git", "gc"], FINALIZED)
    run(["git", "lfs", "prune"], FINALIZED)
    cloudlog.event("Done git cleanup", duration=time.monotonic() - t)
  except subprocess.CalledProcessError:
    cloudlog.exception(f"Failed git cleanup, took {time.monotonic() - t:.3f} s")

  set_consistent_flag(True)
  cloudlog.info("done finalizing overlay")


def handle_agnos_update() -> None:
  from openpilot.system.hardware.tici.agnos import flash_agnos_update, get_target_slot_number

  cur_version = HARDWARE.get_os_version()
  updated_version = run(["bash", "-c", r"unset AGNOS_VERSION && source launch_env.sh && \
                          echo -n $AGNOS_VERSION"], OVERLAY_MERGED).strip()

  cloudlog.info(f"AGNOS version check: {cur_version} vs {updated_version}")
  if cur_version == updated_version:
    return

  # prevent an openpilot getting swapped in with a mismatched or partially downloaded agnos
  set_consistent_flag(False)

  cloudlog.info(f"Beginning background installation for AGNOS {updated_version}")
  set_offroad_alert("Offroad_NeosUpdate", True)

  manifest_path = os.path.join(OVERLAY_MERGED, "system/hardware/tici/agnos.json")
  target_slot_number = get_target_slot_number()
  flash_agnos_update(manifest_path, target_slot_number, cloudlog)
  set_offroad_alert("Offroad_NeosUpdate", False)


def handle_neos_update() -> None:
  from openpilot.system.hardware.eon.neos import download_neos_update

  cur_neos = HARDWARE.get_os_version()
  updated_neos = run(["bash", "-c", r"unset REQUIRED_NEOS_VERSION && source launch_env.sh && \
                       echo -n $REQUIRED_NEOS_VERSION"], OVERLAY_MERGED).strip()

  cloudlog.info(f"NEOS version check: {cur_neos} vs {updated_neos}")
  if cur_neos == updated_neos:
    return

  cloudlog.info(f"Beginning background download for NEOS {updated_neos}")
  set_offroad_alert("Offroad_NeosUpdate", True)

  manifest_path = os.path.join(OVERLAY_MERGED, "system/hardware/eon/neos.json")
  download_neos_update(manifest_path, cloudlog)
  set_offroad_alert("Offroad_NeosUpdate", False)

class Updater:
  def __init__(self):
    self.params = Params()
    self.branches = defaultdict(lambda: '')
    self._has_internet: bool = False

  @property
  def has_internet(self) -> bool:
    return self._has_internet

  @property
  def target_branch(self) -> str:
    b: Union[str, None] = self.params.get("UpdaterTargetBranch", encoding='utf-8')
    if b is None:
      b = self.get_branch(BASEDIR)
      self.params.put("UpdaterTargetBranch", b)
    return b

  @property
  def update_ready(self) -> bool:
    consistent_file = Path(os.path.join(FINALIZED, ".overlay_consistent"))
    if consistent_file.is_file():
      hash_mismatch = self.get_commit_hash(BASEDIR) != self.branches[self.target_branch]
      branch_mismatch = self.get_branch(BASEDIR) != self.target_branch
      on_target_branch = self.get_branch(FINALIZED) == self.target_branch
      return ((hash_mismatch or branch_mismatch) and on_target_branch)
    return False

  @property
  def update_available(self) -> bool:
    if os.path.isdir(OVERLAY_MERGED):
      hash_mismatch = self.get_commit_hash(OVERLAY_MERGED) != self.branches[self.target_branch]
      branch_mismatch = self.get_branch(OVERLAY_MERGED) != self.target_branch
      return hash_mismatch or branch_mismatch
    return False

  def get_branch(self, path: str) -> str:
    return run(["git", "rev-parse", "--abbrev-ref", "HEAD"], path).rstrip()

  def get_commit_hash(self, path: str = OVERLAY_MERGED) -> str:
    return run(["git", "rev-parse", "HEAD"], path).rstrip()

  def set_params(self, update_success: bool, failed_count: int, exception: Optional[str]) -> None:
    self.params.put("UpdateFailedCount", str(failed_count))

    self.params.put_bool("UpdaterFetchAvailable", self.update_available)
    self.params.put("UpdaterAvailableBranches", ','.join(self.branches.keys()))

    last_update = datetime.datetime.utcnow()
    if update_success:
      t = last_update.isoformat()
      self.params.put("LastUpdateTime", t.encode('utf8'))
    else:
      try:
        t = self.params.get("LastUpdateTime", encoding='utf8')
        last_update = datetime.datetime.fromisoformat(t)
      except (TypeError, ValueError):
        pass

    if exception is None:
      self.params.remove("LastUpdateException")
    else:
      self.params.put("LastUpdateException", exception)

    # Write out current and new version info
    def get_description(basedir: str) -> str:
      if not os.path.exists(basedir):
        return ""

      version = ""
      branch = ""
      commit = ""
      commit_date = ""
      try:
        branch = self.get_branch(basedir)
        commit = self.get_commit_hash(basedir)[:7]
        with open(os.path.join(basedir, "common", "version.h")) as f:
          version = f.read().split('"')[1]

        commit_unix_ts = run(["git", "show", "-s", "--format=%ct", "HEAD"], basedir).rstrip()
        dt = datetime.datetime.fromtimestamp(int(commit_unix_ts))
        commit_date = dt.strftime("%b %d")
      except Exception:
        cloudlog.exception("updater.get_description")
      return f"{version} / {branch} / {commit} / {commit_date}"
    self.params.put("UpdaterCurrentDescription", get_description(BASEDIR))
    self.params.put("UpdaterCurrentReleaseNotes", parse_release_notes(BASEDIR))
    self.params.put("UpdaterNewDescription", get_description(FINALIZED))
    self.params.put("UpdaterNewReleaseNotes", parse_release_notes(FINALIZED))
    self.params.put_bool("UpdateAvailable", self.update_ready)

    # Handle user prompt
    for alert in ("Offroad_UpdateFailed", "Offroad_ConnectivityNeeded", "Offroad_ConnectivityNeededPrompt"):
      set_offroad_alert(alert, False)

    now = datetime.datetime.utcnow()
    dt = now - last_update
    if failed_count > 15 and exception is not None and self.has_internet:
      if is_tested_branch():
        extra_text = "Ensure the software is correctly installed. Uninstall and re-install if this error persists."
      else:
        extra_text = exception
      set_offroad_alert("Offroad_UpdateFailed", True, extra_text=extra_text)
    elif failed_count > 0:
      if dt.days > DAYS_NO_CONNECTIVITY_MAX:
        set_offroad_alert("Offroad_ConnectivityNeeded", True)
      elif dt.days > DAYS_NO_CONNECTIVITY_PROMPT:
        remaining = max(DAYS_NO_CONNECTIVITY_MAX - dt.days, 1)
        set_offroad_alert("Offroad_ConnectivityNeededPrompt", True, extra_text=f"{remaining} day{'' if remaining == 1 else 's'}.")

  def check_for_update(self) -> None:
    cloudlog.info("checking for updates")

    excluded_branches = ('release2', 'release2-staging', 'dashcam', 'dashcam-staging')

    try:
      run(["git", "ls-remote", "origin", "HEAD"], OVERLAY_MERGED)
      self._has_internet = True
    except subprocess.CalledProcessError:
      self._has_internet = False

    setup_git_options(OVERLAY_MERGED)
    output = run(["git", "ls-remote", "--heads"], OVERLAY_MERGED)

    self.branches = defaultdict(lambda: None)
    for line in output.split('\n'):
      ls_remotes_re = r'(?P<commit_sha>\b[0-9a-f]{5,40}\b)(\s+)(refs\/heads\/)(?P<branch_name>.*$)'
      x = re.fullmatch(ls_remotes_re, line.strip())
      if x is not None and x.group('branch_name') not in excluded_branches:
        self.branches[x.group('branch_name')] = x.group('commit_sha')

    cur_branch = self.get_branch(OVERLAY_MERGED)
    cur_commit = self.get_commit_hash(OVERLAY_MERGED)
    new_branch = self.target_branch
    new_commit = self.branches[new_branch]
    if (cur_branch, cur_commit) != (new_branch, new_commit):
      cloudlog.info(f"update available, {cur_branch} ({str(cur_commit)[:7]}) -> {new_branch} ({str(new_commit)[:7]})")
    else:
      cloudlog.info(f"up to date on {cur_branch} ({str(cur_commit)[:7]})")

  def fetch_update(self) -> None:
    cloudlog.info("attempting git fetch inside staging overlay")

    self.params.put("UpdaterState", "downloading...")

    # TODO: cleanly interrupt this and invalidate old update
    set_consistent_flag(False)
    self.params.put_bool("UpdateAvailable", False)

    setup_git_options(OVERLAY_MERGED)

    branch = self.target_branch
    git_fetch_output = run(["git", "fetch", "origin", branch], OVERLAY_MERGED)
    cloudlog.info("git fetch success: %s", git_fetch_output)

    cloudlog.info("git reset in progress")
    cmds = [
      ["git", "checkout", "--force", "--no-recurse-submodules", "-B", branch, "FETCH_HEAD"],
      ["git", "reset", "--hard"],
      ["git", "clean", "-xdff"],
      ["git", "submodule", "sync"],
      ["git", "submodule", "update", "--init", "--recursive"],
      ["git", "submodule", "foreach", "--recursive", "git", "reset", "--hard"],
    ]
    r = [run(cmd, OVERLAY_MERGED) for cmd in cmds]
    cloudlog.info("git reset success: %s", '\n'.join(r))

    if EON and not os.path.isfile("/ONEPLUS"):
      handle_neos_update()
    elif AGNOS:
      handle_agnos_update()

    # Create the finalized, ready-to-swap update
    self.params.put("UpdaterState", "finalizing update...")
    finalize_update()
    cloudlog.info("finalize success!")


def _make_ssl_context() -> ssl.SSLContext:
  # Android names system CA files using OpenSSL's legacy MD5 subject_hash_old,
  # whereas Python's OpenSSL 1.1 capath lookup expects SHA-1 subject_hash.
  # Load the PEM certificates directly into memory via cadata instead of capath.
  certs: List[str] = []
  for cadir in ("/apex/com.android.conscrypt/cacerts", "/system/etc/security/cacerts"):
    if not os.path.isdir(cadir):
      continue
    try:
      for entry in os.listdir(cadir):
        fpath = os.path.join(cadir, entry)
        if not os.path.isfile(fpath):
          continue
        try:
          with open(fpath, "r", encoding="ascii", errors="ignore") as f:
            certs.extend(re.findall(r"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----", f.read(), re.S))
        except OSError:
          continue
    except OSError:
      continue
    if certs:
      break

  if certs:
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.verify_mode = ssl.CERT_REQUIRED
    ctx.check_hostname = True
    ctx.load_verify_locations(cadata="\n".join(certs))
    return ctx

  try:
    import certifi
    return ssl.create_default_context(cafile=certifi.where())
  except Exception:
    return ssl.create_default_context()


def _github_repo_slug() -> str:
  info = get_build_info()
  if info.get("repo"):
    return info["repo"]
  norm = get_normalized_origin()
  if norm.startswith("github.com/"):
    parts = norm.split("/")
    if len(parts) >= 3:
      return f"{parts[1]}/{parts[2]}"
  return DEFAULT_GITHUB_REPO


def _extract_short_commit(tag: str, body: str) -> str:
  m = re.search(r'-([0-9a-f]{7,40})$', tag.strip())
  if m:
    return m.group(1)[:7]
  m = re.search(r'(?i)\bcommit[:\s]+`?([0-9a-f]{7,40})`?', body or "")
  if m:
    return m.group(1)[:7]
  return ""


def _format_iso_date(iso_str: str) -> str:
  if not iso_str:
    return ""
  try:
    dt = datetime.datetime.fromisoformat(iso_str.replace("Z", "+00:00"))
    return dt.strftime("%b %d")
  except Exception:
    return ""


class AndroidUpdater:
  def __init__(self):
    self.params = Params()
    self.repo = _github_repo_slug()
    self.updates_dir = os.getenv(
      "UPDATER_ANDROID_DIR",
      os.path.join(os.path.dirname(os.path.abspath(BASEDIR)), "updates"),
    )
    self.apk_path = os.path.join(self.updates_dir, "flowpilot-update.apk")
    self.meta_path = os.path.join(self.updates_dir, "flowpilot-update.json")
    self.ssl_ctx = _make_ssl_context()
    self.available_branches: List[str] = [DEFAULT_RELEASE_BRANCH]
    self.latest_release: Optional[Dict[str, Any]] = None
    self._has_internet: bool = False

  @property
  def target_branch(self) -> str:
    b = self.params.get("UpdaterTargetBranch", encoding="utf-8")
    if not b:
      b = get_short_branch() or DEFAULT_RELEASE_BRANCH
      if b not in (DEFAULT_RELEASE_BRANCH,):
        b = DEFAULT_RELEASE_BRANCH
      self.params.put("UpdaterTargetBranch", b)
    return b

  def _current_description(self) -> str:
    version = get_version()
    branch = get_short_branch() or DEFAULT_RELEASE_BRANCH
    commit = (get_commit() or "")[:7]
    commit_date = ""
    raw_date = (get_commit_date() or "").strip("'\" ")
    if raw_date:
      try:
        ts = int(raw_date.split()[0])
        commit_date = datetime.datetime.fromtimestamp(ts).strftime("%b %d")
      except Exception:
        pass
    parts = [p for p in (version, branch, commit, commit_date) if p]
    return " / ".join(parts)

  def _current_release_notes(self) -> bytes:
    info = get_build_info()
    tag = info.get("release_tag", "")
    notes = info.get("notes", "")
    lines = []
    if tag:
      lines.append(f"Build: {tag}")
    if notes:
      lines.append(notes)
    if not lines:
      return parse_release_notes(BASEDIR)
    return ("\n".join(lines) + "\n").encode("utf-8")

  def _is_release_newer(self, rel: Optional[Dict[str, Any]]) -> bool:
    if not rel:
      return False
    local_tag = get_release_tag()
    local_commit = (get_commit() or "").lower()
    remote_tag = rel.get("tag_name", "")
    remote_commit = rel.get("commit", "").lower()

    if local_tag and remote_tag == local_tag:
      return False
    if local_commit and remote_commit and local_commit.startswith(remote_commit[:7]):
      return False
    return True

  def _is_downloaded(self, rel: Optional[Dict[str, Any]]) -> bool:
    if not rel or not os.path.isfile(self.apk_path) or not os.path.isfile(self.meta_path):
      return False
    try:
      with open(self.meta_path, "r", encoding="utf-8") as f:
        meta = json.load(f)
      expected_size = int(rel.get("apk_size", 0))
      actual_size = os.path.getsize(self.apk_path)
      if meta.get("tag_name") != rel.get("tag_name"):
        return False
      if expected_size > 0 and actual_size != expected_size:
        return False
      return actual_size > 0
    except Exception:
      return False

  @property
  def update_available(self) -> bool:
    return self._is_release_newer(self.latest_release)

  @property
  def update_ready(self) -> bool:
    return self.update_available and self._is_downloaded(self.latest_release)

  def _new_description(self) -> str:
    if not self.latest_release:
      return ""
    rel = self.latest_release
    parts = [p for p in (rel.get("version"), rel.get("branch"), rel.get("commit"), rel.get("date")) if p]
    return " / ".join(parts) if parts else rel.get("name") or rel.get("tag_name", "")

  def _new_release_notes(self) -> bytes:
    if not self.latest_release:
      return b""
    body = (self.latest_release.get("body") or self.latest_release.get("name") or "").strip()
    return (body + "\n").encode("utf-8") if body else b""

  def set_params(self, update_success: bool, failed_count: int, exception: Optional[str]) -> None:
    self.params.put("UpdateFailedCount", str(failed_count))
    self.params.put_bool("UpdaterFetchAvailable", self.update_available)
    self.params.put("UpdaterAvailableBranches", ",".join(self.available_branches))

    if update_success:
      self.params.put("LastUpdateTime", datetime.datetime.utcnow().isoformat().encode("utf8"))

    if exception is None:
      self.params.remove("LastUpdateException")
    else:
      self.params.put("LastUpdateException", exception)

    self.params.put("UpdaterCurrentDescription", self._current_description())
    self.params.put("UpdaterCurrentReleaseNotes", self._current_release_notes())
    self.params.put("UpdaterNewDescription", self._new_description())
    self.params.put("UpdaterNewReleaseNotes", self._new_release_notes())
    ready = self.update_ready
    self.params.put_bool("UpdateAvailable", ready)
    if ready:
      self.params.put("UpdaterApkPath", self.apk_path)

  def _pick_apk_asset(self, assets: List[Dict[str, Any]]) -> Optional[Dict[str, Any]]:
    apks = [a for a in assets if str(a.get("name", "")).lower().endswith(".apk")]
    if not apks:
      return None
    for a in apks:
      if "release" in str(a.get("name", "")).lower():
        return a
    return apks[0]

  def check_for_update(self) -> None:
    url = f"https://api.github.com/repos/{self.repo}/releases?per_page=20"
    req = urllib.request.Request(
      url,
      headers={
        "Accept": "application/vnd.github+json",
        "User-Agent": "flowpilot-android-updater",
      },
    )
    with urllib.request.urlopen(req, timeout=20, context=self.ssl_ctx) as resp:
      releases = json.loads(resp.read().decode("utf-8"))
    self._has_internet = True
    # GitHub's /releases list can order same-day tags lexicographically instead of chronologically;
    # always sort by published_at/created_at descending so the truly newest release wins.
    releases.sort(
      key=lambda r: str(r.get("published_at") or r.get("created_at") or ""),
      reverse=True,
    )

    branches: List[str] = [DEFAULT_RELEASE_BRANCH]
    target = self.target_branch
    matched: Optional[Dict[str, Any]] = None
    fallback: Optional[Dict[str, Any]] = None

    for rel in releases:
      if rel.get("draft"):
        continue
      asset = self._pick_apk_asset(rel.get("assets") or [])
      if not asset:
        continue

      tag = str(rel.get("tag_name") or "")
      branch = str(rel.get("target_commitish") or "")
      if branch and len(branch) != 40 and branch not in branches:
        branches.append(branch)

      info = {
        "tag_name": tag,
        "name": str(rel.get("name") or tag),
        "body": str(rel.get("body") or ""),
        "branch": branch if (branch and len(branch) != 40) else target,
        "commit": _extract_short_commit(tag, str(rel.get("body") or "")),
        "date": _format_iso_date(str(rel.get("published_at") or rel.get("created_at") or "")),
        "version": get_version(),
        "apk_url": str(asset.get("browser_download_url") or ""),
        "apk_name": str(asset.get("name") or "android-release.apk"),
        "apk_size": int(asset.get("size") or 0),
      }
      ver_match = re.search(r'\bv?(\d+\.\d+\.\d+(?:\.\d+)?)\b', info["name"])
      if ver_match:
        info["version"] = ver_match.group(1)

      if fallback is None:
        fallback = info
      if matched is None and (
        branch == target
        or tag == target
        or tag.startswith(f"{target}-")
      ):
        matched = info

    self.available_branches = branches
    self.latest_release = matched or (fallback if target == DEFAULT_RELEASE_BRANCH else None)
    if self.latest_release:
      msg = (
        f"[updated] latest={self.latest_release['tag_name']} "
        f"newer={self.update_available} ready={self.update_ready}"
      )
      print(msg, flush=True)
      cloudlog.info(msg)
    else:
      msg = f"[updated] no APK releases found for branch {target}"
      print(msg, flush=True)
      cloudlog.info(msg)

  def fetch_update(self) -> None:
    if not self.latest_release:
      self.check_for_update()
    if not self.latest_release or not self.latest_release.get("apk_url"):
      raise RuntimeError("No downloadable APK release found")

    if self._is_downloaded(self.latest_release):
      self.params.put("UpdaterApkPath", self.apk_path)
      self.params.put_bool("UpdateAvailable", True)
      return

    os.makedirs(self.updates_dir, exist_ok=True)
    tmp_path = self.apk_path + ".tmp"
    apk_url = self.latest_release["apk_url"]
    expected_size = int(self.latest_release.get("apk_size") or 0)

    self.params.put("UpdaterState", "downloading... 0%")
    self.params.put_bool("UpdateAvailable", False)

    req = urllib.request.Request(
      apk_url,
      headers={"User-Agent": "flowpilot-android-updater"},
    )
    downloaded = 0
    last_pct = -1
    with urllib.request.urlopen(req, timeout=60, context=self.ssl_ctx) as resp:
      total = expected_size or int(resp.headers.get("Content-Length") or 0)
      with open(tmp_path, "wb") as f:
        while True:
          chunk = resp.read(128 * 1024)
          if not chunk:
            break
          f.write(chunk)
          downloaded += len(chunk)
          if total > 0:
            pct = min(99, int(downloaded * 100 / total))
            if pct >= last_pct + 2:
              last_pct = pct
              self.params.put("UpdaterState", f"downloading... {pct}%")

    if expected_size > 0 and downloaded != expected_size:
      os.unlink(tmp_path)
      raise RuntimeError(f"APK size mismatch: got {downloaded}, expected {expected_size}")

    with open(tmp_path, "rb") as f:
      if f.read(4) != b"PK\x03\x04":
        os.unlink(tmp_path)
        raise RuntimeError("Downloaded file is not a valid APK archive")

    os.replace(tmp_path, self.apk_path)
    with open(self.meta_path, "w", encoding="utf-8") as f:
      json.dump(
        {
          "tag_name": self.latest_release.get("tag_name", ""),
          "apk_name": self.latest_release.get("apk_name", ""),
          "size": downloaded,
        },
        f,
      )
    self.params.put("UpdaterApkPath", self.apk_path)
    self.params.put_bool("UpdateAvailable", True)
    cloudlog.info(f"android updater: downloaded {self.apk_path} ({downloaded} bytes)")


def main_android() -> None:
  params = Params()
  updater = AndroidUpdater()
  update_failed_count = 0
  exception: Optional[str] = None

  lock_path = os.path.join(BASEDIR, ".updater.lock")
  lock_fd = open(lock_path, "w")
  try:
    fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
  except OSError as e:
    raise RuntimeError("couldn't get updater lock; is another instance running?") from e

  if not params.get("InstallDate"):
    params.put("InstallDate", datetime.datetime.utcnow().isoformat().encode("utf8"))

  wait_helper = WaitTimeHelper()
  wait_helper.only_check_for_update = True

  # Publish current version info right away so Settings -> Software shows version immediately
  params.put("UpdaterState", "idle")
  updater.set_params(False, 0, None)

  while True:
    wait_helper.ready_event.clear()
    req = (params.get("UpdaterRequest", encoding="utf-8") or "").strip().lower()
    if req:
      params.remove("UpdaterRequest")
      if req == "download":
        wait_helper.only_check_for_update = False
      elif req == "check":
        wait_helper.only_check_for_update = True

    try:
      update_failed_count += 1
      params.put("UpdaterState", "checking...")
      updater.check_for_update()

      if not wait_helper.only_check_for_update and updater.update_available:
        updater.fetch_update()

      update_failed_count = 0
      exception = None
    except Exception as e:
      print(f"[updated] check/download failed: {e}", flush=True)
      cloudlog.warning(f"android updater check/download failed: {e}")
      exception = str(e)

    try:
      params.put("UpdaterState", "idle")
      updater.set_params(update_failed_count == 0, update_failed_count, exception)
    except Exception:
      cloudlog.exception("android updater failed setting params")

    wait_helper.only_check_for_update = True
    sleep_s = 10 * 60 if update_failed_count > 0 else 6 * 60 * 60
    deadline = time.monotonic() + sleep_s
    while time.monotonic() < deadline:
      if wait_helper.ready_event.is_set():
        break
      pending = (params.get("UpdaterRequest", encoding="utf-8") or "").strip().lower()
      if pending in ("check", "download"):
        break
      wait_helper.sleep(0.5)


def main() -> None:
  if ANDROID:
    main_android()
    return

  params = Params()

  updater = Updater()
  update_failed_count = 0  # TODO: Load from param?
  exception = None

  if params.get_bool("DisableUpdates"):
    updater.set_params(False, update_failed_count, exception)
    cloudlog.warning("updates are disabled by the DisableUpdates param")
    exit(0)

  ov_lock_fd = open(LOCK_FILE, 'w')
  try:
    fcntl.flock(ov_lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
  except OSError as e:
    raise RuntimeError("couldn't get overlay lock; is another instance running?") from e

  # Set low io priority
  proc = psutil.Process()
  if psutil.LINUX:
    proc.ionice(psutil.IOPRIO_CLASS_BE, value=7)

  # Check if we just performed an update
  if Path(os.path.join(STAGING_ROOT, "old_openpilot")).is_dir():
    cloudlog.event("update installed")

  if not params.get("InstallDate"):
    t = datetime.datetime.utcnow().isoformat()
    params.put("InstallDate", t.encode('utf8'))

  # updater = Updater()
  # update_failed_count = 0 # TODO: Load from param?

  # no fetch on the first time
  wait_helper = WaitTimeHelper()
  wait_helper.only_check_for_update = True

  # invalidate old finalized update
  set_consistent_flag(False)

  # Run the update loop
  while True:
    wait_helper.ready_event.clear()

    # Attempt an update
    # exception = None
    try:
      # TODO: reuse overlay from previous updated instance if it looks clean
      init_overlay()

      # ensure we have some params written soon after startup
      updater.set_params(False, update_failed_count, exception)

      if not system_time_valid():
        wait_helper.sleep(60)
        continue

      update_failed_count += 1

      # check for update
      params.put("UpdaterState", "checking...")
      updater.check_for_update()

      # download update
      if wait_helper.only_check_for_update:
        cloudlog.info("skipping fetch this cycle")
      else:
        updater.fetch_update()
      update_failed_count = 0
    except subprocess.CalledProcessError as e:
      cloudlog.event(
        "update process failed",
        cmd=e.cmd,
        output=e.output,
        returncode=e.returncode
      )
      exception = f"command failed: {e.cmd}\n{e.output}"
      OVERLAY_INIT.unlink(missing_ok=True)
    except Exception as e:
      cloudlog.exception("uncaught updated exception, shouldn't happen")
      exception = str(e)
      OVERLAY_INIT.unlink(missing_ok=True)

    try:
      params.put("UpdaterState", "idle")
      update_successful = (update_failed_count == 0)
      updater.set_params(update_successful, update_failed_count, exception)
    except Exception:
      cloudlog.exception("uncaught updated exception while setting params, shouldn't happen")

    # infrequent attempts if we successfully updated recently
    wait_helper.only_check_for_update = False
    wait_helper.sleep(5*60 if update_failed_count > 0 else 1.5*60*60)


if __name__ == "__main__":
  main()
