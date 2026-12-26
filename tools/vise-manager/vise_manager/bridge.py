"""Python <-> WebView2 API bridge for VISE Manager.

Wraps the tested backend modules (``runners``, ``updater``, ``self_update``,
``mods``, ``presets``, ``ini_edit``, ``log_tail``, ``bundle``, ``settings``)
into a clean, JSON-serializable, thread-safe API exposed to the Edge WebView2
frontend via ``window.pywebview.api``.
"""

from __future__ import annotations

import base64
import html as html_lib
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import webbrowser
from datetime import datetime
from pathlib import Path
from typing import Any, Callable, Mapping

from . import (
    bundle as bundle_mod,
    hub as hub_mod,
    ini_edit,
    log_tail,
    mods as mods_mod,
    presets as presets_mod,
    runners as runners_mod,
    self_update as self_update_mod,
    settings as settings_mod,
    updater as updater_mod,
)
from .models import (
    APP_NAME,
    APP_VERSION,
    InstalledBundle,
    ReleaseInfo,
    RunnerInstall,
    ViseManagerError,
)
from .self_update import ManagerReleaseInfo
from .settings import ManagerSettings

MAX_ACTIVITY_ENTRIES = 250
MAX_UPLOAD_BYTES = 256 * 1024 * 1024  # 256 MiB safety cap for drag-and-drop uploads

# Guided vise.ini fields exposed in Config -> Guided view.
GUIDED_INI_FIELDS: tuple[dict[str, Any], ...] = (
    {
        "group": "Runtime",
        "section": "vise",
        "key": "log_level",
        "title": "Log verbosity",
        "description": "Controls how much diagnostic output VISE writes to vise.log.",
        "kind": "select",
        "options": ["error", "warn", "info", "debug", "trace"],
        "default": "info",
    },
    {
        "group": "Runtime",
        "section": "vise",
        "key": "tick_hz",
        "title": "Fixed tick rate (Hz)",
        "description": "Script updates per second when game_tick is set to fixed.",
        "kind": "number",
        "min": 1,
        "max": 240,
        "default": "60",
    },
    {
        "group": "Runtime",
        "section": "vise",
        "key": "game_tick",
        "title": "Game tick cadence",
        "description": "Step scripts once per rendered frame or on a fixed timer.",
        "kind": "select",
        "options": ["frame", "fixed"],
        "default": "frame",
    },
    {
        "group": "Runtime",
        "section": "vise",
        "key": "check_updates",
        "title": "In-game update check",
        "description": "Notify inside the game when a newer VISE build is published.",
        "kind": "bool",
        "default": "true",
    },
    {
        "group": "In-Game",
        "section": "vise",
        "key": "enable_overlay",
        "title": "VISE overlay",
        "description": "Enable the in-game VISE overlay and HUD menu.",
        "kind": "bool",
        "default": "true",
    },
    {
        "group": "In-Game",
        "section": "vise",
        "key": "hide_cursor",
        "title": "Hide system cursor",
        "description": "Keep the Windows pointer hidden during active gameplay.",
        "kind": "bool",
        "default": "false",
    },
    {
        "group": "In-Game",
        "section": "vise",
        "key": "auto_skip_intro",
        "title": "Skip intro logos",
        "description": "Jump straight past opening splash screens on launch.",
        "kind": "bool",
        "default": "false",
    },
    {
        "group": "Luau Runtime",
        "section": "vise",
        "key": "enable_luau_watch",
        "title": "Hot-reload scripts",
        "description": "Automatically reload modified .luau scripts while the game runs.",
        "kind": "bool",
        "default": "true",
    },
    {
        "group": "Luau Runtime",
        "section": "luau",
        "key": "max_scripts",
        "title": "Max concurrent scripts",
        "description": "Upper limit on loaded Luau scripts per session.",
        "kind": "number",
        "min": 1,
        "max": 512,
        "default": "64",
    },
)

_SELECTED_SUFFIX_RE = re.compile(r"\s*\(selected\)\s*$", re.IGNORECASE)
_MD_LINK_RE = re.compile(r"\[([^\]]+)\]\(([^)]+)\)")
_MD_CODE_RE = re.compile(r"`([^`]+)`")
_MD_BOLD_RE = re.compile(r"\*\*([^*]+)\*\*")


def _same_path(left: str | Path | None, right: str | Path | None) -> bool:
    if not left or not right:
        return False
    try:
        a = os.path.normcase(str(Path(left).resolve()))
    except OSError:
        a = os.path.normcase(os.path.abspath(str(left)))
    try:
        b = os.path.normcase(str(Path(right).resolve()))
    except OSError:
        b = os.path.normcase(os.path.abspath(str(right)))
    return a == b


def _read_text_preserving(path: Path) -> str:
    with path.open("r", encoding="utf-8", errors="surrogateescape", newline="") as handle:
        return handle.read()


def _atomic_write_text(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    try:
        with tmp.open("w", encoding="utf-8", errors="surrogateescape", newline="") as handle:
            handle.write(text)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp, path)
    except Exception:
        try:
            tmp.unlink()
        except OSError:
            pass
        raise
    return path


def _friendly_error(exc: BaseException) -> str:
    if isinstance(exc, ViseManagerError):
        return str(exc).strip() or exc.__class__.__name__
    text = str(exc).strip()
    return text or exc.__class__.__name__


def _strip_md_inline(text: str) -> str:
    text = _MD_LINK_RE.sub(r"\1", text)
    text = _MD_BOLD_RE.sub(r"\1", text)
    text = _MD_CODE_RE.sub(r"\1", text)
    return text.strip()


def extract_release_highlights(notes: str, max_items: int = 5) -> list[str]:
    """Pull crisp human-readable highlights out of GitHub release markdown.

    Skips markdown download tables, HTML tags, raw headings, and hash lines so
    the Overview card stays clean and readable.
    """
    if not notes:
        return []
    highlights: list[str] = []
    in_code = False
    for raw_line in notes.splitlines():
        line = raw_line.strip()
        if line.startswith("```"):
            in_code = not in_code
            continue
        if in_code or not line:
            continue
        if line.startswith("|") or line.startswith("<") or line.startswith("---"):
            continue
        if line.startswith("#"):
            continue
        if re.match(r"^[-*•]\s+", line):
            cleaned = _strip_md_inline(re.sub(r"^[-*•]\s+", "", line))
            if cleaned and len(cleaned) >= 4:
                highlights.append(cleaned)
        elif not highlights and len(line) >= 12 and not line.lower().startswith("sha256"):
            cleaned = _strip_md_inline(line)
            if cleaned:
                highlights.append(cleaned)
        if len(highlights) >= max_items:
            break
    return highlights


def render_release_notes_html(notes: str) -> str:
    """Render GitHub release markdown safely to clean HTML for the modal."""
    if not notes or not notes.strip():
        return "<p class='rn-empty'>No release notes published for this tag.</p>"

    def inline_fmt(src: str) -> str:
        escaped = html_lib.escape(src)
        escaped = re.sub(
            r"\[([^\]]+)\]\((https?://[^)]+)\)",
            r'<a href="\2" class="rn-link" data-external="\2">\1</a>',
            escaped,
        )
        escaped = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", escaped)
        escaped = re.sub(r"`([^`]+)`", r"<code>\1</code>", escaped)
        return escaped

    parts: list[str] = []
    in_list = False
    in_code = False
    for raw_line in notes.splitlines():
        line = raw_line.strip()
        if line.startswith("```"):
            if in_list:
                parts.append("</ul>")
                in_list = False
            if not in_code:
                parts.append("<pre class='rn-code'><code>")
                in_code = True
            else:
                parts.append("</code></pre>")
                in_code = False
            continue
        if in_code:
            parts.append(html_lib.escape(raw_line) + "\n")
            continue
        if not line:
            if in_list:
                parts.append("</ul>")
                in_list = False
            continue
        # Skip raw download tables (already handled by the app's Update button)
        if line.startswith("|"):
            continue
        if line.startswith("### "):
            if in_list:
                parts.append("</ul>")
                in_list = False
            parts.append(f"<h4>{inline_fmt(line[4:])}</h4>")
        elif line.startswith("## "):
            if in_list:
                parts.append("</ul>")
                in_list = False
            parts.append(f"<h3>{inline_fmt(line[3:])}</h3>")
        elif line.startswith("# "):
            if in_list:
                parts.append("</ul>")
                in_list = False
            parts.append(f"<h2>{inline_fmt(line[2:])}</h2>")
        elif re.match(r"^[-*]\s+", line):
            if not in_list:
                parts.append("<ul>")
                in_list = True
            parts.append(f"<li>{inline_fmt(re.sub(r'^[-*]\s+', '', line))}</li>")
        elif line.startswith("---"):
            if in_list:
                parts.append("</ul>")
                in_list = False
            parts.append("<hr>")
        else:
            if in_list:
                parts.append("</ul>")
                in_list = False
            parts.append(f"<p>{inline_fmt(line)}</p>")

    if in_list:
        parts.append("</ul>")
    if in_code:
        parts.append("</code></pre>")
    return "\n".join(parts) or "<p class='rn-empty'>No release notes published.</p>"


_CORE_PLUGIN_NAMES: frozenset[str] = frozenset(
    {
        "vise-menu.asi",
        "vise-luau.asi",
        "vise-vfs.asi",
        "vise-textures.asi",
        "vise-mnk.asi",
        "vise-console.asi",
    }
)


def _clean_runner_title(label: str) -> tuple[str, bool]:
    is_default = bool(_SELECTED_SUFFIX_RE.search(label))
    clean = _SELECTED_SUFFIX_RE.sub("", label).strip() or label
    return clean, is_default


def _format_size(size: int) -> str:
    if size < 1024:
        return f"{size} B"
    if size < 1024 * 1024:
        return f"{size / 1024:.1f} KB"
    return f"{size / (1024 * 1024):.1f} MB"


class ManagerBridge:
    """Backend controller exposed to the WebView2 UI via ``js_api``."""

    def __init__(
        self,
        *,
        settings: ManagerSettings | None = None,
        persist_settings: bool = True,
        preselect_runner: str | Path | None = None,
        env: Mapping[str, str] | None = None,
        settings_path: Path | None = None,
        work_dir: Path | None = None,
        detect_fn: Callable[[Mapping[str, str] | None], list[RunnerInstall]] | None = None,
        fetch_release_fn: Callable[[], ReleaseInfo] | None = None,
        perform_update_fn: Callable[..., Any] | None = None,
        uninstall_fn: Callable[..., Any] | None = None,
        fetch_manager_release_fn: Callable[[], ManagerReleaseInfo | None] | None = None,
        stage_manager_update_fn: Callable[..., Any] | None = None,
        launch_helper_fn: Callable[[Path], None] | None = None,
        running_processes_fn: Callable[[Path], list[str]] | None = None,
        fetch_hub_fn: Callable[..., dict[str, Any]] | None = None,
        startup_slug: str | None = None,
        download_hub_fn: Callable[..., Path] | None = None,
    ) -> None:
        self._lock = threading.RLock()
        self._window: Any = None
        self._maximized = False
        self._persist_settings = persist_settings
        self._env = env
        self._startup_slug = startup_slug
        self._ui_ready = False
        self._hub_override = (env if env is not None else os.environ).get("VISE_HUB_URL")
        self._settings_path = (
            settings_path
            if settings_path is not None
            else (settings_mod.default_settings_path(env) if env is not None else None)
        )
        self._work_dir = work_dir or settings_mod.updates_work_dir(env)
        self._settings = settings if settings is not None else settings_mod.load_settings(self._settings_path)

        # Injectable backend hooks for deterministic offline tests.
        self._detect_fn = detect_fn or runners_mod.detect_runners
        self._fetch_release_fn = fetch_release_fn or (
            lambda: updater_mod.fetch_latest_release(hub_url=self._hub_url(), on_fallback=self._log)
        )
        self._perform_update_fn = perform_update_fn or updater_mod.perform_update
        self._uninstall_fn = uninstall_fn or updater_mod.uninstall_vise
        self._fetch_manager_release_fn = (
            fetch_manager_release_fn or (
                lambda: self_update_mod.fetch_latest_manager_release(
                    hub_url=self._hub_url(), on_fallback=self._log,
                )
            )
        )
        self._stage_manager_update_fn = (
            stage_manager_update_fn or self_update_mod.stage_manager_update
        )
        self._launch_helper_fn = launch_helper_fn or self_update_mod.launch_self_update_helper
        self._running_processes_fn = (
            running_processes_fn or updater_mod.find_running_runner_processes
        )
        self._fetch_hub_fn = fetch_hub_fn or hub_mod.fetch_hub_catalog
        self._download_hub_fn = download_hub_fn or hub_mod.download_and_verify_mod

        self._installs: list[RunnerInstall] = []
        self._active_id: str | None = None
        self._release: ReleaseInfo | None = None
        self._manager_release: ManagerReleaseInfo | None = None
        self._manager_dismissed = False
        self._busy_label: str = ""
        self._busy_count = 0
        self._activity: list[dict[str, str]] = []
        self._threads: list[threading.Thread] = []

        self._refresh_installs_sync(preselect=preselect_runner)

    # ------------------------------------------------------------------
    # Window attachment & event push
    # ------------------------------------------------------------------

    def attach_window(self, window: Any) -> None:
        self._window = window

    def _emit(self, event: str, payload: Any = None) -> None:
        win = self._window
        if win is None:
            return
        try:
            js = f"window.__viseEvent && window.__viseEvent({json.dumps(event)}, {json.dumps(payload)})"
            win.evaluate_js(js)
        except Exception:
            pass

    def _log(self, message: str, level: str = "info") -> None:
        entry = {
            "time": datetime.now().strftime("%H:%M:%S"),
            "level": level,
            "message": message,
        }
        with self._lock:
            self._activity.append(entry)
            if len(self._activity) > MAX_ACTIVITY_ENTRIES:
                self._activity = self._activity[-MAX_ACTIVITY_ENTRIES:]
        self._emit("activity", entry)

    def _set_busy(self, label: str = "") -> None:
        with self._lock:
            if label:
                self._busy_count += 1
                self._busy_label = label
            else:
                self._busy_count = max(0, self._busy_count - 1)
                if self._busy_count == 0:
                    self._busy_label = ""
            payload = {"busy": self._busy_count > 0, "label": self._busy_label}
        self._emit("busy", payload)

    def _save_settings(self) -> None:
        if not self._persist_settings:
            return
        try:
            settings_mod.save_settings(self._settings, self._settings_path)
        except OSError as exc:
            self._log(f"Could not save settings: {exc}", "warn")

    def _run_bg(self, label: str, fn: Callable[[], None]) -> threading.Thread:
        def runner() -> None:
            self._set_busy(label)
            try:
                fn()
            finally:
                self._set_busy("")
                self._emit("state", self.get_state())

        t = threading.Thread(target=runner, name=f"vise-{label}", daemon=True)
        with self._lock:
            self._threads = [th for th in self._threads if th.is_alive()]
            self._threads.append(t)
        t.start()
        return t

    def wait_for_background(self, timeout: float = 10.0) -> bool:
        """Wait for any background threads (used by tests)."""
        with self._lock:
            threads = list(self._threads)
        for t in threads:
            t.join(timeout=timeout)
        return all(not t.is_alive() for t in threads)

    # ------------------------------------------------------------------
    # Window chrome controls
    # ------------------------------------------------------------------

    def window_minimize(self) -> dict[str, Any]:
        if self._window is not None:
            try:
                self._window.minimize()
            except Exception:
                pass
        return {"ok": True}

    def window_toggle_maximize(self) -> dict[str, Any]:
        if self._window is not None:
            try:
                if self._maximized:
                    self._window.restore()
                    self._maximized = False
                else:
                    self._window.maximize()
                    self._maximized = True
            except Exception:
                pass
        return {"ok": True, "maximized": self._maximized}

    def window_close(self) -> dict[str, Any]:
        if self._window is not None:
            try:
                self._window.destroy()
            except Exception:
                pass
        return {"ok": True}

    def focus_window(self) -> None:
        """Restore and raise the Manager window to the foreground."""
        win = self._window
        if win is not None:
            try:
                win.restore()
            except Exception:
                pass
            try:
                win.show()
            except Exception:
                pass
        if sys.platform == "win32":
            try:
                import ctypes

                user32 = ctypes.windll.user32
                hwnd = user32.FindWindowW(None, APP_NAME)
                if hwnd:
                    SW_RESTORE = 9
                    HWND_TOPMOST = -1
                    HWND_NOTOPMOST = -2
                    SWP_NOMOVE = 0x0002
                    SWP_NOSIZE = 0x0001
                    SWP_SHOWWINDOW = 0x0040
                    if user32.IsIconic(hwnd):
                        user32.ShowWindow(hwnd, SW_RESTORE)
                    user32.SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW)
                    user32.SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW)
                    user32.SetForegroundWindow(hwnd)
            except Exception:
                pass

    def open_external_url(self, url: str) -> dict[str, Any]:
        if isinstance(url, str) and url.startswith(("https://", "http://")):
            try:
                webbrowser.open(url)
                return {"ok": True}
            except Exception as exc:
                return {"ok": False, "error": _friendly_error(exc)}
        return {"ok": False, "error": "Invalid URL"}

    # ------------------------------------------------------------------
    # Runner discovery & serialization
    # ------------------------------------------------------------------

    def _refresh_installs_sync(self, preselect: str | Path | None = None) -> None:
        detected = list(self._detect_fn(self._env))
        seen_paths: list[Path] = [inst.runner_dir for inst in detected]

        for raw_custom in list(self._settings.custom_runners):
            try:
                custom = runners_mod.add_custom_runner(raw_custom)
            except ViseManagerError:
                continue
            if any(_same_path(custom.runner_dir, existing) for existing in seen_paths):
                continue
            detected.append(custom)
            seen_paths.append(custom.runner_dir)

        if preselect:
            try:
                pre_path = Path(preselect)
                if not any(_same_path(pre_path, inst.runner_dir) for inst in detected):
                    custom = runners_mod.add_custom_runner(pre_path)
                    detected.insert(0, custom)
            except ViseManagerError:
                pass

        with self._lock:
            self._installs = detected
            chosen: RunnerInstall | None = None
            if preselect:
                for inst in detected:
                    if _same_path(inst.runner_dir, preselect) or inst.id == str(preselect):
                        chosen = inst
                        break
            if chosen is None and self._active_id:
                for inst in detected:
                    if inst.id == self._active_id:
                        chosen = inst
                        break
            if chosen is None and self._settings.last_runner:
                for inst in detected:
                    if _same_path(inst.runner_dir, self._settings.last_runner):
                        chosen = inst
                        break
            if chosen is None and detected:
                chosen = detected[0]
            self._active_id = chosen.id if chosen else None
            if chosen is not None:
                self._settings.last_runner = str(chosen.runner_dir)

    def _get_install(self, runner_id: str | None = None) -> RunnerInstall | None:
        with self._lock:
            target = runner_id or self._active_id
            for inst in self._installs:
                if inst.id == target:
                    return inst
            return self._installs[0] if self._installs else None

    def _serialize_install(self, install: RunnerInstall) -> dict[str, Any]:
        bundle: InstalledBundle = runners_mod.inspect_install(install.runner_dir)
        title, is_default = _clean_runner_title(install.label)
        release = self._release
        needs_update = False
        update_reason = ""
        if release is not None:
            plan = updater_mod.plan_update(install, bundle, release)
            needs_update = plan.needs_update
            update_reason = plan.reason

        has_proxy_files = (
            (install.runner_dir / "xinput1_4.dll").is_file()
            or (install.runner_dir / "xinput1_4.dll.off").is_file()
        )
        installed = bool(bundle.version or has_proxy_files)
        plugins_all = mods_mod.list_plugins(install.runner_dir)
        user_plugin_count = sum(1 for p in plugins_all if p.name.lower() not in _CORE_PLUGIN_NAMES)
        core_plugin_count = len(plugins_all) - user_plugin_count
        existing_counts = mods_mod.summarize_existing_mods(install.runner_dir)
        loose_asset_count = existing_counts["grouped_loose_assets"]
        asset_count = existing_counts["packages"] + loose_asset_count
        raw_asset_file_count = (
            existing_counts["models"]
            + existing_counts["textures"]
            + existing_counts["anims"]
            + existing_counts["stream"]
            + existing_counts["overrides"]
        )
        is_native_mode = runners_mod.is_native_mode_dir(install.runner_dir)
        launcher_script = runners_mod.find_launcher_script(install.runner_dir)
        native_launcher = launcher_script if is_native_mode else None

        if not installed:
            status = "not_installed"
            status_label = "Not installed"
        elif needs_update and release is not None:
            status = "update_available"
            status_label = f"Update to {release.version}"
        elif bundle.version:
            status = "up_to_date"
            status_label = "Up to date"
        else:
            status = "installed"
            status_label = "Installed"

        return {
            "id": install.id,
            "launcher": install.launcher,
            "title": title,
            "raw_label": install.label,
            "is_default": is_default,
            "is_custom": install.is_custom,
            "is_native_mode": is_native_mode,
            "runner_dir": str(install.runner_dir),
            "runner_exe": str(install.runner_exe) if install.runner_exe else "",
            "has_exe": runners_mod.find_launch_target(
                install.runner_dir,
                install.runner_exe,
                launcher_dir=install.launcher_dir,
                env=self._env,
            )
            is not None,
            "installed": installed,
            "version": bundle.version or "",
            "abi": bundle.abi or "",
            "target_build": bundle.target_build or "1.0.2.1",
            "proxy_enabled": bundle.enabled,
            "has_proxy_files": has_proxy_files,
            "has_ini": bundle.has_ini,
            "has_log": bundle.has_log,
            "plugin_count": bundle.plugin_count,
            "disabled_plugin_count": bundle.disabled_plugin_count,
            "user_plugin_count": user_plugin_count,
            "core_plugin_count": core_plugin_count,
            "script_count": bundle.script_count,
            "disabled_script_count": bundle.disabled_script_count,
            "asset_count": asset_count,
            "loose_asset_count": loose_asset_count,
            "raw_asset_file_count": raw_asset_file_count,
            "model_count": existing_counts["models"],
            "texture_count": existing_counts["textures"],
            "package_count": existing_counts["packages"],
            "override_count": existing_counts["overrides"],
            "legacy_mods_asi_count": existing_counts["legacy_mods_asi"],
            "existing_mod_count": existing_counts["grouped_total"],
            "manifest_error": bundle.error or "",
            "needs_update": needs_update,
            "update_reason": update_reason,
            "status": status,
            "status_label": status_label,
        }

    def _serialize_release(self) -> dict[str, Any] | None:
        rel = self._release
        if rel is None:
            return None
        published = rel.published_at[:10] if rel.published_at else ""
        return {
            "tag": rel.tag,
            "version": rel.version,
            "name": rel.name or f"VISE {rel.tag}",
            "html_url": rel.html_url,
            "published_at": published,
            "asset_name": rel.asset_name,
            "asset_size": rel.asset_size,
            "asset_size_label": _format_size(rel.asset_size) if rel.asset_size else "",
            "highlights": extract_release_highlights(rel.notes),
            "notes_html": render_release_notes_html(rel.notes),
        }

    def _serialize_manager_release(self) -> dict[str, Any] | None:
        mrel = self._manager_release
        if mrel is None or self._manager_dismissed:
            return None
        if not self_update_mod.is_manager_update_available(APP_VERSION, mrel):
            return None
        return {
            "tag": mrel.tag,
            "version": mrel.version,
            "asset_name": mrel.asset_name,
            "asset_size_label": _format_size(mrel.asset_size) if mrel.asset_size else "",
            "html_url": mrel.html_url,
            "is_frozen": self_update_mod.is_frozen_app(),
        }

    def get_state(self) -> dict[str, Any]:
        with self._lock:
            installs_data = [self._serialize_install(inst) for inst in self._installs]
            active_id = self._active_id
            if active_id is None and installs_data:
                active_id = installs_data[0]["id"]
            update_count = sum(1 for item in installs_data if item["needs_update"])
            active_install = self._get_install(active_id)
            conflict_count = 0
            if active_install is not None:
                try:
                    mods_root = active_install.runner_dir / "mods"
                    packages_root = active_install.runner_dir / "packages"
                    if mods_root.is_dir() or packages_root.is_dir():
                        conflict_count = len(
                            presets_mod.detect_patch_conflicts(mods_root, packages_root=packages_root)
                        )
                except Exception:
                    conflict_count = 0
            from .protocol import is_protocol_registered

            return {
                "app": {
                    "name": APP_NAME,
                    "version": APP_VERSION,
                    "frozen": self_update_mod.is_frozen_app(),
                    "protocol_registered": is_protocol_registered(),
                },
                "settings": {**self._settings.to_dict(), "hub_url": self._hub_url()},
                "installs": installs_data,
                "active_id": active_id,
                "update_count": update_count,
                "conflict_count": conflict_count,
                "release": self._serialize_release(),
                "manager_release": self._serialize_manager_release(),
                "busy": self._busy_count > 0,
                "busy_label": self._busy_label,
                "activity": list(self._activity),
            }

    def refresh_runners(self) -> dict[str, Any]:
        self._refresh_installs_sync()
        self._log(f"Detected {len(self._installs)} runner installation(s).")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "state": state}

    def select_runner(self, runner_id: str) -> dict[str, Any]:
        with self._lock:
            target = next((inst for inst in self._installs if inst.id == runner_id), None)
            if target is None:
                return {"ok": False, "error": f"Runner not found: {runner_id}"}
            self._active_id = target.id
            self._settings.last_runner = str(target.runner_dir)
        self._save_settings()
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "state": state}

    def add_custom_runner_path(self, folder_path: str) -> dict[str, Any]:
        try:
            install = runners_mod.add_custom_runner(folder_path)
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}

        path_str = str(install.runner_dir)
        with self._lock:
            if not any(_same_path(existing, path_str) for existing in self._settings.custom_runners):
                self._settings.custom_runners.append(path_str)
            self._settings.last_runner = path_str
        self._save_settings()
        self._refresh_installs_sync(preselect=install.runner_dir)
        self._log(f"Added custom runner folder: {install.runner_dir}")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "state": state, "runner_id": install.id}

    def add_custom_runner_dialog(self) -> dict[str, Any]:
        if self._window is None:
            return {"ok": False, "cancelled": True}
        try:
            import webview

            selected = self._window.create_file_dialog(webview.FileDialog.FOLDER)
        except Exception as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        if not selected:
            return {"ok": False, "cancelled": True}
        folder = selected[0] if isinstance(selected, (list, tuple)) else str(selected)
        return self.add_custom_runner_path(folder)

    def remove_custom_runner(self, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None or not install.is_custom:
            return {"ok": False, "error": "Only custom runner folders can be removed."}
        with self._lock:
            self._settings.custom_runners = [
                p for p in self._settings.custom_runners if not _same_path(p, install.runner_dir)
            ]
            if self._active_id == install.id:
                self._active_id = None
        self._save_settings()
        self._refresh_installs_sync()
        self._log(f"Removed custom runner folder: {install.runner_dir}")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "state": state}

    def open_path(self, target_path: str | None = None) -> dict[str, Any]:
        if not target_path:
            install = self._get_install()
            if install is None:
                return {"ok": False, "error": "No runner selected."}
            target_path = str(install.runner_dir)
        path = Path(target_path)
        if not path.exists():
            return {"ok": False, "error": f"Path does not exist: {path}"}
        try:
            if sys.platform == "win32":
                os.startfile(str(path))  # type: ignore[attr-defined]
            else:
                webbrowser.open(path.as_uri())
            return {"ok": True}
        except OSError as exc:
            return {"ok": False, "error": _friendly_error(exc)}

    def reveal_file(self, file_path: str) -> dict[str, Any]:
        path = Path(file_path)
        if not path.exists():
            return {"ok": False, "error": f"File not found: {path}"}
        try:
            if sys.platform == "win32":
                subprocess.Popen(["explorer", "/select,", str(path)])
            else:
                webbrowser.open(path.parent.as_uri())
            return {"ok": True}
        except OSError as exc:
            return {"ok": False, "error": _friendly_error(exc)}

    @staticmethod
    def _seed_bogdy_game_folder_if_needed(runner_dir: Path) -> None:
        """Seed ``game-folder.txt`` from VIctoryBogdy's ``config.json`` so PLAY.cmd boots without prompting."""
        start_pkg = runner_dir / "scripts" / "START_PACKAGE.cmd"
        folder_file = runner_dir / "game-folder.txt"
        if not start_pkg.is_file() or folder_file.exists():
            return
        for cfg_path in (runner_dir.parent.parent / "config.json", runner_dir.parent / "config.json"):
            try:
                if not cfg_path.is_file():
                    continue
                data = json.loads(cfg_path.read_text(encoding="utf-8-sig"))
                game_dir = str(data.get("game_dir") or "").strip().strip('"')
                if game_dir and (Path(game_dir) / "game_scarlett_master.exe").is_file():
                    folder_file.write_text(game_dir, encoding="utf-8")
                    return
            except Exception:
                continue

    def _find_vodka_gui_launcher(self, runner_dir: Path) -> Path | None:
        env = self._env if self._env is not None else os.environ
        local_app = env.get("LOCALAPPDATA", "")
        candidates: list[Path] = [runner_dir.parent / "VODKA.exe"]
        if local_app:
            candidates.extend(
                [
                    Path(local_app) / "VODKA" / "VODKA.exe",
                    Path(local_app) / "Programs" / "vodka" / "VODKA.exe",
                ]
            )
        for cand in candidates:
            try:
                if cand.is_file() and cand.resolve() != (runner_dir / "vodka.exe").resolve():
                    return cand
            except OSError:
                continue
        return None

    def launch_runner(self, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        host = runners_mod.detect_script_hook_host(install.runner_dir)
        if host is None and install.runner_exe is not None:
            host = runners_mod.detect_script_hook_host(install.runner_exe)
        if host is not None:
            return {"ok": False, "error": runners_mod.script_hook_guidance(host)}

        exe = install.runner_exe if install.runner_exe and install.runner_exe.is_file() else None
        if exe is None:
            exe = runners_mod.find_runner_exe(install.runner_dir)
        target = runners_mod.find_launch_target(
            install.runner_dir,
            exe,
            launcher_dir=install.launcher_dir,
            env=self._env,
        )
        if target is None:
            return {"ok": False, "error": f"No runner executable found in {install.runner_dir}"}

        if target.kind == "script_cmd":
            self._seed_bogdy_game_folder_if_needed(install.runner_dir)
            if sys.platform == "win32":
                cmd = ["cmd.exe", "/c", str(target.path), *target.args]
            else:
                cmd = [str(target.path), *target.args]
        elif target.kind == "script_ps1":
            if sys.platform == "win32":
                cmd = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(target.path), *target.args]
            else:
                cmd = ["pwsh", "-NoProfile", "-File", str(target.path), *target.args]
        else:
            cmd = [str(target.path), *target.args]

        try:
            kwargs: dict[str, Any] = {"cwd": str(target.cwd)}
            if target.env_overrides:
                launch_env = dict(os.environ)
                for key, value in target.env_overrides:
                    if key not in os.environ:
                        launch_env[key] = value
                kwargs["env"] = launch_env
            if sys.platform == "win32":
                kwargs["creationflags"] = getattr(subprocess, "CREATE_NEW_CONSOLE", 0)
            proc = subprocess.Popen(cmd, **kwargs)
            try:
                rc = proc.wait(timeout=0.25)
            except subprocess.TimeoutExpired:
                rc = None
            if rc is not None and rc != 0:
                if target.kind in ("script_cmd", "script_ps1"):
                    return {"ok": False, "error": f"{target.path.name} exited immediately (code {rc})."}
                return {
                    "ok": False,
                    "error": (
                        f"{target.path.name} exited immediately (code {rc}). "
                        "Check your runner settings or launch via its launcher."
                    ),
                }
            self._log(f"Launched {target.path.name}")
            return {"ok": True, "exe": target.path.name}
        except OSError as exc:
            return {"ok": False, "error": _friendly_error(exc)}

    # ------------------------------------------------------------------
    # Updates & Self-Update
    # ------------------------------------------------------------------

    def check_updates(self, *, synchronous: bool = False) -> dict[str, Any]:
        def work() -> None:
            self._log("Checking GitHub for latest VISE release...")
            try:
                release = self._fetch_release_fn()
                with self._lock:
                    self._release = release
                self._log(f"Latest VISE release: v{release.version}")
            except Exception as exc:
                self._log(f"Release check failed: {_friendly_error(exc)}", "error")
                self._emit("toast", {"tone": "error", "message": f"Update check failed: {_friendly_error(exc)}"})

            try:
                mrel = self._fetch_manager_release_fn()
                with self._lock:
                    self._manager_release = mrel
                if mrel and self_update_mod.is_manager_update_available(APP_VERSION, mrel):
                    self._log(f"VISE Manager v{mrel.version} is available.")
            except Exception as exc:
                self._log(f"Manager update check skipped: {_friendly_error(exc)}", "warn")

        if synchronous:
            work()
            state = self.get_state()
            self._emit("state", state)
            return {"ok": True, "state": state}

        self._run_bg("Checking for updates", work)
        return {"ok": True, "started": True}

    def update_runner(
        self,
        runner_id: str | None = None,
        force: bool = False,
        *,
        synchronous: bool = False,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}

        running = self._running_processes_fn(install.runner_dir)
        if running:
            msg = f"Close running runner ({', '.join(running)}) before updating VISE."
            self._log(msg, "warn")
            return {"ok": False, "error": msg}

        result_holder: dict[str, Any] = {"ok": False}

        def work() -> None:
            release = self._release
            if release is None:
                try:
                    self._log("Fetching latest VISE release info...")
                    release = self._fetch_release_fn()
                    with self._lock:
                        self._release = release
                except Exception as exc:
                    err = _friendly_error(exc)
                    result_holder["error"] = err
                    self._log(f"Update failed: {err}", "error")
                    self._emit("toast", {"tone": "error", "message": err})
                    return

            bundle = runners_mod.inspect_install(install.runner_dir)
            plan = updater_mod.plan_update(install, bundle, release)
            if not plan.needs_update and not force:
                msg = f"{_clean_runner_title(install.label)[0]} is already on VISE {release.version}."
                self._log(msg)
                result_holder["ok"] = True
                result_holder["message"] = msg
                self._emit("toast", {"tone": "info", "message": msg})
                return

            res = self._perform_update_fn(
                plan,
                work_dir=self._work_dir,
                progress=lambda line: self._log(line),
                running_processes_fn=self._running_processes_fn,
            )
            if res.ok:
                action = "Reinstalled" if force else ("Installed" if not plan.current_version else "Updated")
                notes: list[str] = []
                if res.migrated_mods:
                    notes.append(f"migrated {len(res.migrated_mods)} mod item(s)")
                if res.parked_conflicts:
                    notes.append(f"parked {len(res.parked_conflicts)} conflict(s)")
                existing_total = int(res.existing_summary.get("total", 0)) if res.existing_summary else 0
                if existing_total > 0 and not res.migrated_mods:
                    notes.append(f"preserved {existing_total} existing mod/asset item(s)")
                suffix = f" ({', '.join(notes)})" if notes else ""
                msg = f"{action} VISE {res.to_version} in {_clean_runner_title(install.label)[0]}{suffix}."
                self._log(msg, "success")
                result_holder["ok"] = True
                result_holder["message"] = msg
                result_holder["migrated_mods"] = list(res.migrated_mods)
                result_holder["parked_conflicts"] = list(res.parked_conflicts)
                result_holder["existing_summary"] = dict(res.existing_summary)
                self._emit("toast", {"tone": "success", "message": msg})
            else:
                err = res.error or "Update failed."
                result_holder["error"] = err
                self._log(f"Update failed: {err}", "error")
                self._emit("toast", {"tone": "error", "message": err})

        if synchronous:
            work()
            state = self.get_state()
            self._emit("state", state)
            result_holder["state"] = state
            return result_holder

        self._run_bg(f"Updating {_clean_runner_title(install.label)[0]}", work)
        return {"ok": True, "started": True}

    def update_all_runners(self, *, synchronous: bool = False) -> dict[str, Any]:
        with self._lock:
            installs = list(self._installs)
        if not installs:
            return {"ok": False, "error": "No runner installations detected."}

        summary_holder: dict[str, Any] = {"ok": True, "updated": 0, "failed": 0}

        def work() -> None:
            release = self._release
            if release is None:
                try:
                    release = self._fetch_release_fn()
                    with self._lock:
                        self._release = release
                except Exception as exc:
                    err = _friendly_error(exc)
                    summary_holder["ok"] = False
                    summary_holder["error"] = err
                    self._log(f"Update All failed: {err}", "error")
                    self._emit("toast", {"tone": "error", "message": err})
                    return

            updated = 0
            failed = 0
            for inst in installs:
                bundle = runners_mod.inspect_install(inst.runner_dir)
                plan = updater_mod.plan_update(inst, bundle, release)
                if not plan.needs_update:
                    continue
                res = self._perform_update_fn(
                    plan,
                    work_dir=self._work_dir,
                    progress=lambda line: self._log(line),
                    running_processes_fn=self._running_processes_fn,
                )
                if res.ok:
                    updated += 1
                else:
                    failed += 1
                    self._log(f"{inst.label}: {res.error}", "error")

            summary_holder["updated"] = updated
            summary_holder["failed"] = failed
            summary_holder["ok"] = failed == 0
            if updated and not failed:
                msg = f"Updated {updated} installation(s) to VISE {release.version}."
                self._log(msg, "success")
                self._emit("toast", {"tone": "success", "message": msg})
            elif failed:
                msg = f"Updated {updated}, {failed} failed. Check Activity for details."
                self._log(msg, "warn")
                self._emit("toast", {"tone": "warn", "message": msg})
            else:
                msg = f"All installations are already on VISE {release.version}."
                self._log(msg)
                self._emit("toast", {"tone": "info", "message": msg})

        if synchronous:
            work()
            state = self.get_state()
            self._emit("state", state)
            summary_holder["state"] = state
            return summary_holder

        self._run_bg("Updating all installations", work)
        return {"ok": True, "started": True}

    def uninstall_runner(
        self,
        runner_id: str | None = None,
        *,
        synchronous: bool = False,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}

        running = self._running_processes_fn(install.runner_dir)
        if running:
            msg = f"Close running runner ({', '.join(running)}) before uninstalling VISE."
            self._log(msg, "warn")
            return {"ok": False, "error": msg}

        result_holder: dict[str, Any] = {"ok": False}

        def work() -> None:
            res = self._uninstall_fn(
                install.runner_dir,
                progress=lambda line: self._log(line),
                running_processes_fn=self._running_processes_fn,
            )
            if res.ok:
                msg = f"Uninstalled VISE from {_clean_runner_title(install.label)[0]} (mods & config preserved)."
                self._log(msg, "success")
                result_holder["ok"] = True
                result_holder["message"] = msg
                self._emit("toast", {"tone": "success", "message": msg})
            else:
                err = res.error or "Uninstall failed."
                result_holder["error"] = err
                self._log(f"Uninstall failed: {err}", "error")
                self._emit("toast", {"tone": "error", "message": err})

        if synchronous:
            work()
            state = self.get_state()
            self._emit("state", state)
            result_holder["state"] = state
            return result_holder

        self._run_bg(f"Uninstalling VISE", work)
        return {"ok": True, "started": True}

    def dismiss_manager_update(self) -> dict[str, Any]:
        with self._lock:
            self._manager_dismissed = True
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "state": state}

    def apply_manager_update(self, *, synchronous: bool = False) -> dict[str, Any]:
        mrel = self._manager_release
        if mrel is None:
            return {"ok": False, "error": "No Manager update available."}
        if not self_update_mod.is_frozen_app():
            self.open_external_url(mrel.html_url or "https://github.com/letilav0/VISE/releases/latest")
            return {"ok": True, "opened_browser": True}

        result_holder: dict[str, Any] = {"ok": False}

        def work() -> None:
            res = self._stage_manager_update_fn(
                mrel,
                work_dir=self._work_dir,
                app_dir=self_update_mod.current_app_dir(),
                progress=lambda line: self._log(line),
            )
            if res.ok and res.helper_script is not None:
                self._log(f"Staged VISE Manager v{mrel.version}. Relaunching...", "success")
                self._launch_helper_fn(res.helper_script)
                result_holder["ok"] = True
                if self._window is not None:
                    try:
                        self._window.destroy()
                    except Exception:
                        pass
            else:
                err = res.error or "Self-update failed."
                result_holder["error"] = err
                self._log(f"Manager update failed: {err}", "error")
                self._emit("toast", {"tone": "error", "message": err})

        if synchronous:
            work()
            return result_holder

        self._run_bg(f"Updating VISE Manager to v{mrel.version}", work)
        return {"ok": True, "started": True}

    # ------------------------------------------------------------------
    # Proxy & Mods
    # ------------------------------------------------------------------

    def set_proxy_enabled(self, enabled: bool, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        try:
            active = mods_mod.set_proxy_enabled(install.runner_dir, bool(enabled))
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"VISE proxy {'enabled' if active else 'disabled'} for {_clean_runner_title(install.label)[0]}.")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "enabled": active, "state": state}

    def get_mods(self, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": True, "plugins": [], "scripts": [], "assets": [], "runner_dir": ""}
        plugins = [
            {
                "name": item.name,
                "kind": "plugin",
                "is_core": item.name.lower() in _CORE_PLUGIN_NAMES,
                "enabled": item.enabled,
                "size": item.size,
                "size_label": _format_size(item.size),
                "path": str(item.path),
            }
            for item in mods_mod.list_plugins(install.runner_dir)
        ]
        scripts = [
            {
                "name": item.name,
                "kind": "script",
                "enabled": item.enabled,
                "size": item.size,
                "size_label": _format_size(item.size),
                "path": str(item.path),
                "relative": item.relative,
            }
            for item in mods_mod.list_scripts(install.runner_dir)
        ]
        assets: list[dict[str, Any]] = []
        for item in mods_mod.list_assets(install.runner_dir):
            asset_entry: dict[str, Any] = {
                "name": item.name,
                "kind": "asset",
                "category": item.category,
                "enabled": item.enabled,
                "size": item.size,
                "size_label": _format_size(item.size),
                "path": str(item.path),
                "relative": item.relative,
                "detail": item.detail,
                "toggleable": item.toggleable,
            }
            if item.category == "package":
                contents = mods_mod.inspect_package_contents(item.path, item.enabled)
                for child in contents.get("children", []):
                    child["size_label"] = _format_size(int(child.get("size", 0)))
                asset_entry["contents"] = contents
            assets.append(asset_entry)
        return {
            "ok": True,
            "runner_id": install.id,
            "runner_dir": str(install.runner_dir),
            "plugins": plugins,
            "scripts": scripts,
            "assets": assets,
        }

    def toggle_asset(
        self,
        category: str,
        relative: str,
        enabled: bool,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        try:
            item = mods_mod.toggle_asset(install.runner_dir, category, relative, bool(enabled))
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"{item.category.capitalize()} {item.name} {'enabled' if item.enabled else 'disabled'}.")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "enabled": item.enabled, "mods": self.get_mods(install.id), "state": state}

    def toggle_asset_group(
        self,
        items: list[Any],
        enabled: bool,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        if not isinstance(items, (list, tuple)) or not items:
            return {"ok": False, "error": "No assets provided for group toggle."}
        pairs: list[tuple[str, str]] = []
        for raw in items:
            if isinstance(raw, (list, tuple)) and len(raw) == 2:
                pairs.append((str(raw[0]), str(raw[1])))
            elif isinstance(raw, Mapping) and "category" in raw and "relative" in raw:
                pairs.append((str(raw["category"]), str(raw["relative"])))
            else:
                return {"ok": False, "error": "Invalid asset item in group toggle."}
        try:
            toggled = mods_mod.toggle_asset_group(install.runner_dir, pairs, bool(enabled))
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"{'Enabled' if enabled else 'Disabled'} {len(toggled)} asset(s).")
        state = self.get_state()
        self._emit("state", state)
        return {
            "ok": True,
            "enabled": bool(enabled),
            "count": len(toggled),
            "mods": self.get_mods(install.id),
            "state": state,
        }

    def toggle_package_subitem(
        self,
        pkg_id: str,
        sub_category: str,
        sub_relative: str,
        enabled: bool,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        try:
            sub = mods_mod.toggle_package_subitem(
                install.runner_dir,
                pkg_id,
                sub_category,
                sub_relative,
                bool(enabled),
            )
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(
            f"Package {sub['pkg_id']} {sub['sub_category']}/{sub['relative']} "
            f"{'enabled' if sub['enabled'] else 'disabled'}."
        )
        state = self.get_state()
        self._emit("state", state)
        return {
            "ok": True,
            "enabled": sub["enabled"],
            "item": sub,
            "mods": self.get_mods(install.id),
            "state": state,
        }

    def toggle_plugin(self, name: str, enabled: bool, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        try:
            item = mods_mod.toggle_plugin(install.runner_dir, name, bool(enabled))
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"Plugin {item.name} {'enabled' if item.enabled else 'disabled'}.")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "enabled": item.enabled, "mods": self.get_mods(install.id), "state": state}

    def toggle_script(self, name: str, enabled: bool, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        try:
            item = mods_mod.toggle_script(install.runner_dir, name, bool(enabled))
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"Script {item.name} {'enabled' if item.enabled else 'disabled'}.")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "enabled": item.enabled, "mods": self.get_mods(install.id), "state": state}

    def install_mod_path(
        self,
        source_path: str,
        overwrite: bool = True,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        skipped: list[str] = []
        try:
            installed = mods_mod.install_mod_file(
                install.runner_dir,
                Path(source_path),
                overwrite=overwrite,
                skipped_out=skipped,
            )
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        skip_note = f" ({len(skipped)} non-runtime skipped)" if skipped else ""
        self._log(
            f"Installed {len(installed)} mod file(s) from {Path(source_path).name}{skip_note}.",
            "success",
        )
        state = self.get_state()
        self._emit("state", state)
        return {
            "ok": True,
            "installed": installed,
            "skipped_files": skipped,
            "skipped_count": len(skipped),
            "mods": self.get_mods(install.id),
            "state": state,
        }

    def install_mod_upload(
        self,
        filename: str,
        content_b64: str,
        overwrite: bool = True,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        """Install a mod dropped into the WebView2 UI from base64 file bytes."""
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        safe_name = Path(filename or "").name
        if not safe_name or safe_name in (".", ".."):
            return {"ok": False, "error": "Invalid dropped filename."}
        try:
            raw = base64.b64decode(content_b64, validate=True)
        except Exception:
            return {"ok": False, "error": "Could not decode dropped file data."}
        if len(raw) > MAX_UPLOAD_BYTES:
            return {"ok": False, "error": "Dropped file exceeds 256 MB limit."}

        upload_root = self._work_dir / "uploads"
        upload_root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=str(upload_root)) as tmpdir:
            staged = Path(tmpdir) / safe_name
            staged.write_bytes(raw)
            return self.install_mod_path(str(staged), overwrite=overwrite, runner_id=install.id)

    def browse_and_install_mod(self, runner_id: str | None = None) -> dict[str, Any]:
        if self._window is None:
            return {"ok": False, "cancelled": True}
        try:
            import webview

            selected = self._window.create_file_dialog(
                webview.FileDialog.OPEN,
                allow_multiple=True,
                file_types=(
                    "VISE Mods (*.asi;*.luau;*.dgtex;*.json;*.zip;*.zft;*.zdr;*.ztd;*.zcd;*.zdd;*.zbn;*.zmap;*.ztyp;*.zmt)",
                    "All Files (*.*)",
                ),
            )
        except Exception as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        if not selected:
            return {"ok": False, "cancelled": True}

        paths = list(selected) if isinstance(selected, (list, tuple)) else [str(selected)]
        all_installed: list[str] = []
        all_skipped: list[str] = []
        errors: list[str] = []
        for path in paths:
            res = self.install_mod_path(path, overwrite=True, runner_id=runner_id)
            if res.get("ok"):
                all_installed.extend(res.get("installed", []))
                all_skipped.extend(res.get("skipped_files", []))
            else:
                errors.append(f"{Path(path).name}: {res.get('error')}")

        state = self.get_state()
        self._emit("state", state)
        return {
            "ok": not errors,
            "installed": all_installed,
            "skipped_files": all_skipped,
            "skipped_count": len(all_skipped),
            "errors": errors,
            "mods": self.get_mods(runner_id),
            "state": state,
        }

    # ------------------------------------------------------------------
    # VISE Mod Hub (vise.website) Browse & 1-Click Verified Install
    # ------------------------------------------------------------------

    def _hub_url(self):
        return hub_mod.normalize_hub_url(self._hub_override or self._settings.hub_url)

    def take_startup_slug(self):
        with self._lock:
            self._ui_ready = True
            slug, self._startup_slug = self._startup_slug, None
            return {"slug": slug}

    def handle_deep_link(self, slug: str) -> None:
        clean = hub_mod.validate_slug(slug)
        with self._lock:
            ready = self._ui_ready
            if not ready:
                self._startup_slug = clean
        self.focus_window()
        if ready:
            self._emit("deep_link", {"slug": clean})

    def register_protocol(self):
        from .app import app_icon_path
        from .protocol import register_protocol_handler
        try:
            register_protocol_handler(icon_path=app_icon_path())
            self._emit("state", self.get_state())
            return {"ok": True}
        except OSError as exc:
            return {"ok": False, "error": str(exc)}

    def get_hub_mod(self, slug):
        try:
            item = hub_mod.fetch_hub_mod(self._hub_url(), slug)
            runner = self._get_install(None)
            record = hub_mod.load_ledger(runner.runner_dir).get(slug) if runner else None
            item["installed"] = bool(record)
            item["update_available"] = bool(record and hub_mod.changed(record, item))
            return {"ok": True, "item": item}
        except Exception as exc:
            return {"ok": False, "error": _friendly_error(exc)}

    def check_hub_updates(self):
        ledger = {}
        try:
            runner = self._get_install(None)
            ledger = hub_mod.load_ledger(runner.runner_dir) if runner else {}
            updates = hub_mod.check_updates(self._hub_url(), ledger)
            return {"ok": True, "updates": updates, "installed": list(ledger.values())}
        except Exception as exc:
            return {"ok": False, "installed": list(ledger.values()), "error": _friendly_error(exc)}

    def uninstall_hub_mod(self, slug, runner_id=None):
        try:
            runner = self._get_install(runner_id)
            if not runner or (runner_id and runner.id != runner_id):
                raise hub_mod.HubError("Select an installation first.")
            hub_mod.uninstall(runner.runner_dir, slug)
            self._emit("state", self.get_state())
            return {"ok": True}
        except Exception as exc:
            return {"ok": False, "error": _friendly_error(exc)}

    def browse_hub_mods(
        self,
        query: str = "",
        category: str = "",
        mod_type: str = "",
        sort: str = "trending",
        page: int = 1,
        limit: int = 24,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        hub_url = self._hub_url()
        try:
            install = self._get_install(runner_id)
            ledger = hub_mod.load_ledger(install.runner_dir) if install else {}
            catalog = self._fetch_hub_fn(
                hub_url,
                query=query,
                category=category,
                mod_type=mod_type,
                sort=sort,
                page=page,
                limit=limit,
            )
        except Exception as exc:
            err = _friendly_error(exc)
            return {
                "ok": False,
                "hub_url": hub_url,
                "error": err,
                "items": [],
                "page": 1,
                "pages": 1,
                "total": 0,
            }

        for item in catalog["items"]:
            record = ledger.get(item["slug"])
            item["installed"] = bool(record)
            item["update_available"] = bool(record and hub_mod.changed(record, item))
        return {"ok": True, **catalog}

    def install_hub_mod(
        self,
        slug: str,
        download_url: str = "",
        expected_sha256: str = "",
        file_name: str = "",
        runner_id: str | None = None,
        *,
        synchronous: bool = False,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None or (runner_id and install.id != runner_id):
            return {"ok": False, "error": "Select a GTA VI installation first."}
        base = self._hub_url()
        result = {"ok": False}

        def work():
            try:
                item = hub_mod.fetch_hub_mod(base, slug)
                # Keep the selected release pinned while deriving its URL from the configured Hub.
                if ((download_url and download_url != item["download_url"])
                        or (file_name and file_name != item["file_name"])
                        or (expected_sha256 and item["sha256"] and expected_sha256.lower() != item["sha256"])):
                    raise hub_mod.HubError("Mod details changed. Refresh the Hub and try again.")
                with tempfile.TemporaryDirectory() as tmpdir:
                    staged = Path(tmpdir) / "package"
                    self._download_hub_fn(
                        item["download_url"],
                        expected_sha256=item["sha256"] or expected_sha256,
                        dest_path=staged,
                    )
                    record = hub_mod.install(install.runner_dir, item, staged)
                installed_files = record.get("files") or []
                skipped_files = record.get("skipped_files") or []
                file_count = len(installed_files)
                skipped_count = len(skipped_files)
                result.update(
                    ok=True,
                    installed=record,
                    slug=slug,
                    file_count=file_count,
                    skipped_files=skipped_files,
                    skipped_count=skipped_count,
                )
                unit = "file" if file_count == 1 else "files"
                detail = f"{file_count} {unit}"
                if skipped_count:
                    detail += f", {skipped_count} skipped"
                msg = f"Installed {item['title']} ({detail})"
                self._log(msg, "success")
                self._emit("toast", {"tone": "success", "message": msg})
                self._emit("hub_installed", record)
            except Exception as exc:
                err = _friendly_error(exc)
                result["error"] = err
                self._log(f"Failed to install {slug}: {err}", "error")
                self._emit("toast", {"tone": "error", "message": err})
                self._emit("hub_install_failed", {"slug": slug, "error": err})

        if synchronous:
            work()
            return result
        self._run_bg(f"Installing {slug}", work)
        return {"ok": True, "started": True, "slug": slug}

    # ------------------------------------------------------------------
    # XML Presets
    # ------------------------------------------------------------------

    def get_presets(self, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": True, "presets": [], "conflicts": [], "mods_dir": ""}
        mods_root = install.runner_dir / "mods"
        packages_root = install.runner_dir / "packages"
        has_any = mods_root.is_dir() or packages_root.is_dir()
        items = presets_mod.scan_presets(mods_root, packages_root=packages_root) if has_any else []
        conflicts = (
            presets_mod.detect_patch_conflicts(mods_root, packages_root=packages_root)
            if has_any
            else []
        )
        return {
            "ok": True,
            "runner_id": install.id,
            "mods_dir": str(mods_root),
            "presets": [
                {
                    "id": p.id,
                    "title": p.title,
                    "description": p.description,
                    "group": p.group,
                    "enabled": p.enabled,
                    "default_enabled": p.default_enabled,
                    "patch_count": len(p.patches),
                    "patches": list(p.patches),
                    "missing_patches": list(p.missing_patches),
                    "relative_dir": p.relative_dir,
                }
                for p in items
            ],
            "conflicts": [
                {
                    "target": c.target,
                    "path": c.path,
                    "field": c.field,
                    "mod_a": c.mod_a,
                    "mod_b": c.mod_b,
                    "detail": c.detail,
                    "source_a": c.source_a,
                    "source_b": c.source_b,
                }
                for c in conflicts
            ],
        }

    def toggle_preset(
        self,
        preset_id: str,
        enabled: bool,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        mods_root = install.runner_dir / "mods"
        packages_root = install.runner_dir / "packages"
        try:
            presets_mod.set_preset_enabled(
                mods_root,
                preset_id,
                bool(enabled),
                packages_root=packages_root,
            )
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"Preset {preset_id} {'enabled' if enabled else 'disabled'}.")
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "data": self.get_presets(install.id), "state": state}

    # ------------------------------------------------------------------
    # Config (vise.ini) & App Preferences
    # ------------------------------------------------------------------

    def get_config(self, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {
                "ok": True,
                "has_runner": False,
                "path": "",
                "exists": False,
                "raw": "",
                "fields": list(GUIDED_INI_FIELDS),
                "values": {},
            }
        ini_path = install.runner_dir / "vise.ini"
        exists = ini_path.is_file()
        raw = ""
        if exists:
            try:
                raw = _read_text_preserving(ini_path)
            except OSError as exc:
                return {"ok": False, "error": _friendly_error(exc)}

        doc = ini_edit.parse_ini(raw)
        values: dict[str, str] = {}
        for field_def in GUIDED_INI_FIELDS:
            sec = field_def["section"]
            key = field_def["key"]
            val = doc.value(sec, key)
            values[f"{sec}.{key}"] = val if val is not None else field_def["default"]

        return {
            "ok": True,
            "has_runner": True,
            "runner_id": install.id,
            "path": str(ini_path),
            "exists": exists,
            "raw": raw.lstrip("\ufeff"),
            "fields": list(GUIDED_INI_FIELDS),
            "values": values,
        }

    def save_config_guided(
        self,
        values: Mapping[str, Any],
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        ini_path = install.runner_dir / "vise.ini"
        raw = _read_text_preserving(ini_path) if ini_path.is_file() else ""
        doc = ini_edit.parse_ini(raw)
        for field_def in GUIDED_INI_FIELDS:
            sec = field_def["section"]
            key = field_def["key"]
            compound = f"{sec}.{key}"
            if compound not in values:
                continue
            val = values[compound]
            if field_def["kind"] == "bool":
                str_val = "true" if bool(val) and str(val).lower() not in ("false", "0", "no", "off") else "false"
            else:
                str_val = str(val).strip()
            existing = doc.value(sec, key)
            if existing is None and str_val == field_def["default"]:
                continue
            if existing != str_val:
                doc.set_value(sec, key, str_val)
        try:
            _atomic_write_text(ini_path, doc.text)
        except OSError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"Saved vise.ini for {_clean_runner_title(install.label)[0]}.", "success")
        return {"ok": True, "config": self.get_config(install.id)}

    def save_config_raw(self, raw_text: str, runner_id: str | None = None) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}
        ini_path = install.runner_dir / "vise.ini"
        existing = _read_text_preserving(ini_path) if ini_path.is_file() else ""
        prefix = "\ufeff" if existing.startswith("\ufeff") and not raw_text.startswith("\ufeff") else ""
        try:
            _atomic_write_text(ini_path, prefix + raw_text)
        except OSError as exc:
            return {"ok": False, "error": _friendly_error(exc)}
        self._log(f"Saved raw vise.ini for {_clean_runner_title(install.label)[0]}.", "success")
        return {"ok": True, "config": self.get_config(install.id)}

    def update_preferences(self, prefs: Mapping[str, Any]) -> dict[str, Any]:
        with self._lock:
            if "theme" in prefs and isinstance(prefs["theme"], str):
                theme = prefs["theme"].strip().lower()
                if theme in settings_mod.THEME_NAMES:
                    self._settings.theme = theme
            if "auto_check_updates" in prefs:
                self._settings.auto_check_updates = bool(prefs["auto_check_updates"])
            if "hub_url" in prefs and isinstance(prefs["hub_url"], str):
                try:
                    self._settings.hub_url = hub_mod.normalize_hub_url(prefs["hub_url"])
                except ViseManagerError as exc:
                    return {"ok": False, "error": _friendly_error(exc)}
        self._save_settings()
        state = self.get_state()
        self._emit("state", state)
        return {"ok": True, "state": state}

    def open_settings_folder(self) -> dict[str, Any]:
        folder = (
            self._settings_path.parent
            if self._settings_path is not None
            else settings_mod.default_settings_path(self._env).parent
        )
        folder.mkdir(parents=True, exist_ok=True)
        return self.open_path(str(folder))

    # ------------------------------------------------------------------
    # Logs & Support Bundle
    # ------------------------------------------------------------------

    def get_logs(self, runner_id: str | None = None, max_lines: int = 2000) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {
                "ok": True,
                "exists": False,
                "path": "",
                "lines": [],
                "summary": {"total": 0, "ERROR": 0, "WARN": 0, "INFO": 0, "DEBUG": 0, "TRACE": 0, "OTHER": 0},
            }
        log_path = install.runner_dir / "vise.log"
        if not log_path.is_file():
            return {
                "ok": True,
                "runner_id": install.id,
                "exists": False,
                "path": str(log_path),
                "lines": [],
                "summary": {"total": 0, "ERROR": 0, "WARN": 0, "INFO": 0, "DEBUG": 0, "TRACE": 0, "OTHER": 0},
            }
        try:
            text = log_path.read_text(encoding="utf-8", errors="replace")
        except OSError as exc:
            return {"ok": False, "error": _friendly_error(exc)}

        raw_lines = text.splitlines()
        total = len(raw_lines)
        start_num = max(1, total - max_lines + 1)
        tail = raw_lines[-max_lines:] if max_lines > 0 else raw_lines
        parsed = [log_tail.parse_log_line(raw, number=start_num + idx) for idx, raw in enumerate(tail)]
        summary = log_tail.log_summary(parsed)
        summary["total"] = total
        return {
            "ok": True,
            "runner_id": install.id,
            "exists": True,
            "path": str(log_path),
            "lines": [
                {
                    "number": line.number,
                    "level": line.level,
                    "plugin": line.plugin,
                    "message": line.message,
                    "raw": line.raw,
                }
                for line in parsed
            ],
            "summary": summary,
        }

    def export_support_bundle(
        self,
        dest_path: str | None = None,
        runner_id: str | None = None,
    ) -> dict[str, Any]:
        install = self._get_install(runner_id)
        if install is None:
            return {"ok": False, "error": "No runner selected."}

        target: Path | None = Path(dest_path) if dest_path else None
        if target is None:
            if self._window is None:
                return {"ok": False, "cancelled": True}
            try:
                import webview

                default_dir = self._settings.export_dir or str(Path.home() / "Desktop")
                default_name = bundle_mod.default_report_name(install.runner_dir)
                chosen = self._window.create_file_dialog(
                    webview.FileDialog.SAVE,
                    directory=default_dir,
                    save_filename=default_name,
                    file_types=("ZIP Archives (*.zip)",),
                )
            except Exception as exc:
                return {"ok": False, "error": _friendly_error(exc)}
            if not chosen:
                return {"ok": False, "cancelled": True}
            raw_chosen = chosen[0] if isinstance(chosen, (list, tuple)) else str(chosen)
            target = Path(raw_chosen)

        try:
            exported = bundle_mod.export_bug_report(install.runner_dir, target)
        except ViseManagerError as exc:
            return {"ok": False, "error": _friendly_error(exc)}

        with self._lock:
            self._settings.export_dir = str(exported.parent)
        self._save_settings()
        self._log(f"Exported sanitized support bundle: {exported.name}", "success")
        return {"ok": True, "path": str(exported), "filename": exported.name}

    def clear_activity(self) -> dict[str, Any]:
        with self._lock:
            self._activity.clear()
        return {"ok": True}
