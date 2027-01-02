#!/usr/bin/env python3
"""Deploy Montage report relay (montage-reports) to Dokploy without storing or printing secrets."""

from __future__ import annotations

import argparse
import email.utils
import io
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
import zipfile
from pathlib import Path
from typing import Any

DOKPLOY_BASE_URL = "https://panel.simonlowes.cloud/api"
SOURCE_RELAY_APP_ID = "70_o4GA9GqineZalEXk8Z"
RELAY_APP_NAME = "montage-reports"
RELAY_HOST = "reports.montage.simonlowes.cloud"
RELAY_ALLOWED_ORIGIN = "https://montage.simonlowes.cloud"
RELAY_PORT = 8080
BUNDLE_FILES = ("Dockerfile", "relay.mjs", "reports.mjs")
SOURCE_ENV_KEYS = ("REPORT_TO", "RESEND_API_KEY", "REPORT_FROM")
TARGET_ENV_KEYS = ("PORT", "ALLOWED_ORIGIN", "REPORT_TO", "REPORT_FROM", "RESEND_API_KEY")
TERMINAL_FAILURE_STATUSES = frozenset({"error", "failed", "cancelled"})

_EMAIL_RE = re.compile(r"^[^\s<>@,;:()\[\]\\\"\x00-\x1f\x7f]+@[^\s<>@,;:()\[\]\\\"\x00-\x1f\x7f]+\.[A-Za-z]{2,}$")


class DeployError(RuntimeError):
    pass


def _reject_ctl(value: str, label: str) -> None:
    if any(ch in value for ch in ("\r", "\n", "\x00")):
        raise DeployError(f"{label} contains control characters")


def rewrite_report_from(raw_from: str) -> str:
    candidate = (raw_from or "").strip()
    _reject_ctl(candidate, "REPORT_FROM")
    if "," in candidate or candidate.count("<") > 1 or candidate.count(">") > 1 or candidate.count("@") != 1:
        raise DeployError("REPORT_FROM must contain exactly one email address")
    _, addr = email.utils.parseaddr(candidate)
    addr = addr.strip()
    if not addr or not _EMAIL_RE.fullmatch(addr):
        raise DeployError("REPORT_FROM does not contain a valid email address")
    return f"Montage reports <{addr}>"


def parse_env_lines(env_text: str) -> dict[str, str]:
    parsed: dict[str, str] = {}
    for raw in (env_text or "").replace("\r\n", "\n").split("\n"):
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        if line.startswith("export "):
            line = line[7:].lstrip()
        key, val = line.split("=", 1)
        val = val.strip()
        if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
            val = val[1:-1]
        _reject_ctl(val, key.strip())
        parsed[key.strip()] = val
    return parsed


def extract_relay_env(env_text: str) -> dict[str, str]:
    parsed = parse_env_lines(env_text)
    missing = [k for k in SOURCE_ENV_KEYS if not parsed.get(k)]
    if missing:
        raise DeployError(f"missing env key(s) in source app: {', '.join(missing)}")
    return {
        "PORT": str(RELAY_PORT),
        "ALLOWED_ORIGIN": RELAY_ALLOWED_ORIGIN,
        "REPORT_TO": parsed["REPORT_TO"],
        "REPORT_FROM": rewrite_report_from(parsed["REPORT_FROM"]),
        "RESEND_API_KEY": parsed["RESEND_API_KEY"],
    }


def format_env_block(values: dict[str, str]) -> str:
    return "\n".join(f'{k}="{values[k]}"' if " " in values[k] else f"{k}={values[k]}" for k in TARGET_ENV_KEYS)


def build_drop_zip(reports_dir: Path) -> bytes:
    if not reports_dir.is_dir():
        raise DeployError(f"reports directory not found: {reports_dir}")
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        for name in BUNDLE_FILES:
            p = reports_dir / name
            if not p.is_file():
                raise DeployError(f"missing {p}")
            zf.write(p, arcname=name)
    return buf.getvalue()


def api_key_from_env() -> str:
    return (
        os.environ.get("DOKPLOY_X_API_KEY_TOYS")
        or os.environ.get("DOKPLOY_X_API_KEY")
        or os.environ.get("DOKPLOY_API_KEY")
        or ""
    ).strip()


def dokploy_request(
    method: str,
    endpoint: str,
    key: str,
    params: dict[str, Any] | None = None,
    body: bytes | None = None,
    content_type: str = "application/json",
) -> Any:
    url = f"{DOKPLOY_BASE_URL}/{endpoint}"
    if params:
        url += "?" + urllib.parse.urlencode(params)
    req = urllib.request.Request(url, data=body, method=method)
    req.add_header("x-api-key", key)
    if body is not None:
        req.add_header("content-type", content_type)
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            raw = resp.read().decode("utf-8").strip()
            return json.loads(raw) if raw else {}
    except urllib.error.HTTPError as exc:
        raise DeployError(f"Dokploy {endpoint} failed: HTTP {exc.code}") from exc


def build_multipart(app_id: str, zip_bytes: bytes) -> tuple[bytes, str]:
    boundary = f"----montage-{uuid.uuid4().hex}"
    parts = [
        f'--{boundary}\r\nContent-Disposition: form-data; name="applicationId"\r\n\r\n{app_id}\r\n'.encode(),
        f'--{boundary}\r\nContent-Disposition: form-data; name="zip"; filename="montage-reports.zip"\r\nContent-Type: application/zip\r\n\r\n'.encode(),
        zip_bytes,
        f"\r\n--{boundary}--\r\n".encode(),
    ]
    return b"".join(parts), f"multipart/form-data; boundary={boundary}"


def ensure_domain(key: str, app_id: str, host: str, path: str, port: int) -> str:
    app = dokploy_request("GET", "application.one", key, {"applicationId": app_id})
    for dom in (app or {}).get("domains") or []:
        if dom.get("host") == host and dom.get("path") == path:
            return "existing"
    dokploy_request(
        "POST",
        "domain.create",
        key,
        body=json.dumps({
            "applicationId": app_id,
            "host": host,
            "path": path,
            "port": port,
            "https": True,
            "certificateType": "letsencrypt",
            "stripPath": False,
            "internalPath": "/",
        }).encode(),
    )
    return "created"


def wait_for_deployment(key: str, app_id: str, known_ids: set[str], timeout: float = 300.0, interval: float = 3.0) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        deps = dokploy_request("GET", "deployment.all", key, {"applicationId": app_id})
        if isinstance(deps, list):
            fresh = [d for d in deps if isinstance(d, dict) and d.get("deploymentId") not in known_ids]
            if fresh:
                latest = sorted(fresh, key=lambda d: str(d.get("createdAt") or ""), reverse=True)[0]
                status = str(latest.get("status") or "").strip().lower()
                if status == "done":
                    return str(latest.get("deploymentId"))
                if status in TERMINAL_FAILURE_STATUSES:
                    raise DeployError(f"deployment {latest.get('deploymentId')} ended with status={status}")
        time.sleep(interval)
    raise DeployError(f"timed out waiting for deployment of {app_id}")


def main(argv: list[str] | None = None) -> int:
    default_dir = Path(__file__).resolve().parent.parent / "server" / "reports"
    parser = argparse.ArgumentParser(description="Deploy Montage report relay to Dokploy.")
    parser.add_argument("--dry-run", action="store_true", help="Validate bundle and payloads without network calls.")
    parser.add_argument("--reports-dir", type=Path, default=default_dir)
    parser.add_argument("--project-id", default="", help="Dokploy project ID for live deployment.")
    parser.add_argument("--environment-id", default="", help="Dokploy environment ID for live deployment.")
    args = parser.parse_args(argv)

    zip_bytes = build_drop_zip(args.reports_dir)
    if args.dry_run:
        sample = extract_relay_env("REPORT_TO=placeholder@example.invalid\nRESEND_API_KEY=placeholder\nREPORT_FROM=Toys reports <noreply@example.com>")
        assert sample["REPORT_FROM"] == "Montage reports <noreply@example.com>"
        print(f"Dry-run OK: app={RELAY_APP_NAME} host=https://{RELAY_HOST}/ origin={RELAY_ALLOWED_ORIGIN} bundle_bytes={len(zip_bytes)}")
        return 0

    key = api_key_from_env()
    if not key:
        raise DeployError("missing DOKPLOY_X_API_KEY_TOYS (or DOKPLOY_X_API_KEY / DOKPLOY_API_KEY)")
    if not args.project_id or not args.environment_id:
        raise DeployError("live mode requires --project-id and --environment-id")

    src = dokploy_request("GET", "application.one", key, {"applicationId": SOURCE_RELAY_APP_ID})
    env_block = format_env_block(extract_relay_env((src or {}).get("env", "") if isinstance(src, dict) else ""))
    proj = dokploy_request("GET", "project.one", key, {"projectId": args.project_id})
    app_id = None
    for env_obj in (proj or {}).get("environments", []) if isinstance(proj, dict) else []:
        if env_obj.get("environmentId") == args.environment_id:
            for app in env_obj.get("applications", []):
                if app.get("name") == RELAY_APP_NAME:
                    app_id = app.get("applicationId")
    if not app_id:
        created = dokploy_request("POST", "application.create", key, body=json.dumps({
            "name": RELAY_APP_NAME, "environmentId": args.environment_id,
        }).encode())
        app_id = created["applicationId"] if isinstance(created, dict) else None
    if not app_id:
        raise DeployError("failed to resolve montage-reports applicationId")

    dokploy_request("POST", "application.saveBuildType", key, body=json.dumps({
        "applicationId": app_id,
        "buildType": "dockerfile",
        "dockerfile": "Dockerfile",
        "dockerContextPath": "",
        "dockerBuildStage": "",
        "herokuVersion": "",
        "railpackVersion": "",
    }).encode())
    dokploy_request("POST", "application.saveEnvironment", key, body=json.dumps({
        "applicationId": app_id, "env": env_block, "buildArgs": "", "buildSecrets": "", "createEnvFile": False,
    }).encode())
    dom_state = ensure_domain(key, app_id, RELAY_HOST, "/", RELAY_PORT)
    known = {
        str(d.get("deploymentId"))
        for d in (dokploy_request("GET", "deployment.all", key, {"applicationId": app_id}) or [])
        if isinstance(d, dict) and d.get("deploymentId")
    }
    mp_body, mp_type = build_multipart(app_id, zip_bytes)
    dokploy_request("POST", "application.dropDeployment", key, body=mp_body, content_type=mp_type)
    dep_id = wait_for_deployment(key, app_id, known)
    print(f"Deployed {RELAY_APP_NAME} ({app_id}, domain={dom_state}, deployment={dep_id}) -> https://{RELAY_HOST}/v1/report")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except DeployError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
