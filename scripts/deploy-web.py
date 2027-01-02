#!/usr/bin/env python3
"""Deploy Montage web preview (montage-web) and report relay (montage-reports) via Dokploy + Cloudflare."""

from __future__ import annotations

import argparse
import email.utils
import io
import json
import os
import re
import secrets
import string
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
CF_BASE_URL = "https://api.cloudflare.com/client/v4"
DEFAULT_ORIGIN_IP = "76.13.255.213"
DOKPLOY_PROJECT_NAME = "Montage"
GITHUB_PROVIDER_ID = "33CUPW2873t6pxRxOw8DN"
SOURCE_RELAY_APP_ID = "70_o4GA9GqineZalEXk8Z"
WEB_HOST = "montage.simonlowes.cloud"
REPORTS_HOST = "reports.montage.simonlowes.cloud"
ZONE_NAME = "simonlowes.cloud"
WEB_APP_NAME = "montage-web"
REPORTS_APP_NAME = "montage-reports"
REPO_OWNER = "simon-lowes"
REPO_NAME = "montage"
BUNDLE_FILES = ("Dockerfile", "relay.mjs", "reports.mjs")
SOURCE_ENV_KEYS = ("REPORT_TO", "RESEND_API_KEY", "REPORT_FROM")
TARGET_ENV_KEYS = ("PORT", "ALLOWED_ORIGIN", "REPORT_TO", "REPORT_FROM", "RESEND_API_KEY")
TERMINAL_FAILURE_STATUSES = frozenset({"error", "failed", "cancelled"})

_EMAIL_RE = re.compile(r"^[^\s<>@,;:()\[\]\\\"\x00-\x1f\x7f]+@[^\s<>@,;:()\[\]\\\"\x00-\x1f\x7f]+\.[A-Za-z]{2,}$")


class DeployError(RuntimeError):
    pass


_BETA_PATH_RE = re.compile(r"^/b/[a-z0-9]{5}$")


def generate_beta_path() -> str:
    alphabet = string.ascii_lowercase + string.digits
    code = "".join(secrets.choice(alphabet) for _ in range(5))
    return f"/b/{code}"


def extract_existing_beta_path(env_text: str) -> str:
    candidate = parse_env_lines(env_text).get("BETA_PATH", "").strip().rstrip("/")
    return candidate if _BETA_PATH_RE.fullmatch(candidate) else ""



def dokploy_key() -> str:
    return (
        os.environ.get("DOKPLOY_X_API_KEY_TOYS")
        or os.environ.get("DOKPLOY_X_API_KEY")
        or os.environ.get("DOKPLOY_API_KEY")
        or ""
    ).strip()


def cf_token() -> str:
    return os.environ.get("CLOUDFLARE_API_TOKEN_TOYS", "").strip()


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
        "PORT": "8080",
        "ALLOWED_ORIGIN": f"https://{WEB_HOST}",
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


def build_multipart(app_id: str, zip_bytes: bytes) -> tuple[bytes, str]:
    boundary = f"----montage-{uuid.uuid4().hex}"
    parts = [
        f'--{boundary}\r\nContent-Disposition: form-data; name="applicationId"\r\n\r\n{app_id}\r\n'.encode(),
        f'--{boundary}\r\nContent-Disposition: form-data; name="zip"; filename="montage-reports.zip"\r\nContent-Type: application/zip\r\n\r\n'.encode(),
        zip_bytes,
        f"\r\n--{boundary}--\r\n".encode(),
    ]
    return b"".join(parts), f"multipart/form-data; boundary={boundary}"


def http_json(url: str, headers: dict[str, str], method: str = "GET", payload: Any = None, raw_body: bytes | None = None, content_type: str = "application/json") -> Any:
    data = raw_body if raw_body is not None else (json.dumps(payload).encode() if payload is not None else None)
    req = urllib.request.Request(url, data=data, method=method)
    for k, v in headers.items():
        req.add_header(k, v)
    if data is not None:
        req.add_header("content-type", content_type)
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            raw = resp.read().decode("utf-8").strip()
            return json.loads(raw) if raw else {}
    except urllib.error.HTTPError as exc:
        raise DeployError(f"{method} {url} failed: HTTP {exc.code}") from exc


def make_payloads(environment_id: str, beta_path: str) -> dict[str, dict[str, Any]]:
    return {
        "create_web": {"name": WEB_APP_NAME, "environmentId": environment_id},
        "github_web": {
            "githubId": GITHUB_PROVIDER_ID,
            "owner": REPO_OWNER,
            "repository": REPO_NAME,
            "branch": "main",
            "buildPath": "/",
            "triggerType": "push",
        },
        "build_web": {
            "buildType": "dockerfile",
            "dockerfile": "Dockerfile.web",
            "dockerContextPath": ".",
            "dockerBuildStage": "",
            "herokuVersion": "24",
            "railpackVersion": "0.2.2",
        },
        "env_web": {
            "env": f"BETA_PATH={beta_path}",
            "buildArgs": "",
            "buildSecrets": "",
            "createEnvFile": False,
        },
        "domain_web": {
            "host": WEB_HOST,
            "path": "/",
            "port": 80,
            "https": True,
            "certificateType": "letsencrypt",
            "stripPath": False,
            "internalPath": "/",
        },
        "create_reports": {"name": REPORTS_APP_NAME, "environmentId": environment_id},
        "build_reports": {
            "buildType": "dockerfile",
            "dockerfile": "Dockerfile",
            "dockerContextPath": "",
            "dockerBuildStage": "",
            "herokuVersion": "",
            "railpackVersion": "",
        },
        "domain_reports": {
            "host": REPORTS_HOST,
            "path": "/",
            "port": 8080,
            "https": True,
            "certificateType": "letsencrypt",
            "stripPath": False,
            "internalPath": "/",
        },
    }


def ensure_dns_record(token: str, zone_id: str, hostname: str, origin_ip: str, proxied: bool) -> str:
    headers = {"authorization": f"Bearer {token}"}
    q = urllib.parse.urlencode({"name": hostname, "type": "A"})
    found = http_json(f"{CF_BASE_URL}/zones/{zone_id}/dns_records?{q}", headers)
    records = found.get("result") or []
    body = {"type": "A", "name": hostname, "content": origin_ip, "proxied": proxied}
    if records:
        rec_id = records[0]["id"]
        http_json(f"{CF_BASE_URL}/zones/{zone_id}/dns_records/{rec_id}", headers, "PUT", body)
        return "updated"
    http_json(f"{CF_BASE_URL}/zones/{zone_id}/dns_records", headers, "POST", body)
    return "created"


def ensure_project_and_env(dk_headers: dict[str, str], project_id: str, env_id: str) -> tuple[str, str]:
    if project_id and env_id:
        return project_id, env_id
    projects = http_json(f"{DOKPLOY_BASE_URL}/project.all", dk_headers)
    for proj in projects if isinstance(projects, list) else []:
        if (project_id and proj.get("projectId") == project_id) or (not project_id and proj.get("name") == DOKPLOY_PROJECT_NAME):
            pid = str(proj["projectId"])
            envs = proj.get("environments") or []
            for e in envs:
                if (env_id and e.get("environmentId") == env_id) or (not env_id and e.get("name") == "production"):
                    return pid, str(e["environmentId"])
            if envs:
                return pid, str(envs[0]["environmentId"])
    created = http_json(
        f"{DOKPLOY_BASE_URL}/project.create",
        dk_headers,
        "POST",
        {"name": DOKPLOY_PROJECT_NAME, "description": "Montage Simple mode web preview and report relay"},
    )
    pid = created.get("project", {}).get("projectId") or created.get("projectId")
    if not pid:
        projects = http_json(f"{DOKPLOY_BASE_URL}/project.all", dk_headers)
        for proj in projects if isinstance(projects, list) else []:
            if proj.get("name") == DOKPLOY_PROJECT_NAME:
                pid = proj.get("projectId")
                break
    if not pid:
        raise DeployError("failed to resolve created Montage projectId")
    proj = http_json(f"{DOKPLOY_BASE_URL}/project.one?{urllib.parse.urlencode({'projectId': pid})}", dk_headers)
    envs = (proj or {}).get("environments") or []
    if not envs:
        raise DeployError("created Montage project has no environments")
    eid = next((str(e["environmentId"]) for e in envs if e.get("name") == "production"), str(envs[0]["environmentId"]))
    return str(pid), eid


def ensure_domain(dk_headers: dict[str, str], app_id: str, domain_payload: dict[str, Any]) -> str:
    app = http_json(f"{DOKPLOY_BASE_URL}/application.one?{urllib.parse.urlencode({'applicationId': app_id})}", dk_headers)
    for dom in (app or {}).get("domains") or []:
        if dom.get("host") == domain_payload["host"] and dom.get("path") == domain_payload["path"]:
            return "existing"
    http_json(f"{DOKPLOY_BASE_URL}/domain.create", dk_headers, "POST", {"applicationId": app_id, **domain_payload})
    return "created"


def list_deployment_ids(dk_headers: dict[str, str], app_id: str) -> set[str]:
    deps = http_json(f"{DOKPLOY_BASE_URL}/deployment.all?{urllib.parse.urlencode({'applicationId': app_id})}", dk_headers)
    return {str(d["deploymentId"]) for d in (deps if isinstance(deps, list) else []) if isinstance(d, dict) and d.get("deploymentId")}


def wait_for_deployment(dk_headers: dict[str, str], app_id: str, known_ids: set[str], label: str, timeout: float = 900.0, interval: float = 5.0) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        deps = http_json(f"{DOKPLOY_BASE_URL}/deployment.all?{urllib.parse.urlencode({'applicationId': app_id})}", dk_headers)
        if isinstance(deps, list):
            fresh = [d for d in deps if isinstance(d, dict) and d.get("deploymentId") not in known_ids]
            if fresh:
                latest = sorted(fresh, key=lambda d: str(d.get("createdAt") or ""), reverse=True)[0]
                status = str(latest.get("status") or "").strip().lower()
                if status == "done":
                    return str(latest.get("deploymentId"))
                if status in TERMINAL_FAILURE_STATUSES:
                    raise DeployError(f"{label} deployment {latest.get('deploymentId')} ended with status={status}")
        time.sleep(interval)
    raise DeployError(f"timed out waiting for {label} deployment")


def main(argv: list[str] | None = None) -> int:
    default_reports = Path(__file__).resolve().parent.parent / "server" / "reports"
    parser = argparse.ArgumentParser(description="Deploy Montage web preview and report relay.")
    parser.add_argument("--dry-run", action="store_true", help="Validate payloads, bundle, and beta path without network calls.")
    parser.add_argument("--project-id", default="", help="Optional existing Dokploy project ID.")
    parser.add_argument("--environment-id", default="", help="Optional existing Dokploy environment ID.")
    parser.add_argument("--origin-ip", default=DEFAULT_ORIGIN_IP, help="VPS IPv4 address for Cloudflare A records.")
    parser.add_argument("--beta-path", default="", help="Optional unlisted beta path (default: reuse existing or random /b/<5chars>).")
    parser.add_argument("--rotate-beta-path", action="store_true", help="Generate a fresh random /b/<5chars> path even if montage-web already exists.")
    parser.add_argument("--reports-dir", type=Path, default=default_reports)
    parser.add_argument("--no-wait", action="store_true", help="Trigger deployments without polling to completion.")
    args = parser.parse_args(argv)

    zip_bytes = build_drop_zip(args.reports_dir)
    if args.dry_run:
        beta_path = args.beta_path or generate_beta_path()
        payloads = make_payloads("dry_run_env", beta_path)
        assert beta_path.startswith("/b/") and len(beta_path) == 8
        sample = extract_relay_env("REPORT_TO=placeholder@example.invalid\nRESEND_API_KEY=placeholder\nREPORT_FROM=Toys reports <noreply@example.com>")
        assert sample["REPORT_FROM"] == "Montage reports <noreply@example.com>"
        print(
            f"Dry-run OK: web=https://{WEB_HOST} (proxied=true) beta_path={beta_path} "
            f"reports=https://{REPORTS_HOST}/v1/report (proxied=false) payloads={len(payloads)} bundle_bytes={len(zip_bytes)}"
        )
        return 0

    dk = dokploy_key()
    cf = cf_token()
    if not dk or not cf:
        raise DeployError("missing DOKPLOY_X_API_KEY_TOYS (or DOKPLOY_X_API_KEY / DOKPLOY_API_KEY) or CLOUDFLARE_API_TOKEN_TOYS")

    dk_headers = {"x-api-key": dk}
    cf_headers = {"authorization": f"Bearer {cf}"}
    zones = http_json(f"{CF_BASE_URL}/zones?{urllib.parse.urlencode({'name': ZONE_NAME})}", cf_headers)
    zone_id = (zones.get("result") or [{}])[0].get("id")
    if not zone_id:
        raise DeployError(f"Cloudflare zone not found: {ZONE_NAME}")
    dns_web = ensure_dns_record(cf, zone_id, WEB_HOST, args.origin_ip, proxied=True)
    # 2-level subdomain is outside Cloudflare Free Universal SSL, so keep DNS-only for Traefik Let's Encrypt.
    dns_rep = ensure_dns_record(cf, zone_id, REPORTS_HOST, args.origin_ip, proxied=False)

    project_id, env_id = ensure_project_and_env(dk_headers, args.project_id, args.environment_id)
    proj = http_json(f"{DOKPLOY_BASE_URL}/project.one?{urllib.parse.urlencode({'projectId': project_id})}", dk_headers)
    existing: dict[str, str] = {}
    for env_obj in (proj or {}).get("environments") or []:
        if env_obj.get("environmentId") == env_id:
            for app in env_obj.get("applications") or []:
                existing[str(app.get("name"))] = str(app.get("applicationId"))

    beta_path = args.beta_path.strip().rstrip("/")
    if not beta_path and not args.rotate_beta_path and existing.get(WEB_APP_NAME):
        web_app = http_json(f"{DOKPLOY_BASE_URL}/application.one?{urllib.parse.urlencode({'applicationId': existing[WEB_APP_NAME]})}", dk_headers)
        beta_path = extract_existing_beta_path((web_app or {}).get("env", "") if isinstance(web_app, dict) else "")
    if not beta_path:
        beta_path = generate_beta_path()
    payloads = make_payloads(env_id, beta_path)

    # 1) montage-reports (drop zip + env copied in memory from existing relay app)
    src_app = http_json(f"{DOKPLOY_BASE_URL}/application.one?{urllib.parse.urlencode({'applicationId': SOURCE_RELAY_APP_ID})}", dk_headers)
    relay_env_block = format_env_block(extract_relay_env((src_app or {}).get("env", "") if isinstance(src_app, dict) else ""))
    rep_id = existing.get(REPORTS_APP_NAME)
    if not rep_id:
        created = http_json(f"{DOKPLOY_BASE_URL}/application.create", dk_headers, "POST", payloads["create_reports"])
        rep_id = str(created.get("applicationId") or "")
    if not rep_id:
        raise DeployError("failed to resolve montage-reports applicationId")
    http_json(f"{DOKPLOY_BASE_URL}/application.saveBuildType", dk_headers, "POST", {"applicationId": rep_id, **payloads["build_reports"]})
    http_json(
        f"{DOKPLOY_BASE_URL}/application.saveEnvironment",
        dk_headers,
        "POST",
        {"applicationId": rep_id, "env": relay_env_block, "buildArgs": "", "buildSecrets": "", "createEnvFile": False},
    )
    dom_rep = ensure_domain(dk_headers, rep_id, payloads["domain_reports"])
    known_rep = list_deployment_ids(dk_headers, rep_id)
    mp_body, mp_type = build_multipart(rep_id, zip_bytes)
    http_json(f"{DOKPLOY_BASE_URL}/application.dropDeployment", dk_headers, "POST", raw_body=mp_body, content_type=mp_type)

    # 2) montage-web (GitHub Dockerfile.web + unlisted BETA_PATH)
    web_id = existing.get(WEB_APP_NAME)
    if not web_id:
        created = http_json(f"{DOKPLOY_BASE_URL}/application.create", dk_headers, "POST", payloads["create_web"])
        web_id = str(created.get("applicationId") or "")
    if not web_id:
        raise DeployError("failed to resolve montage-web applicationId")
    http_json(f"{DOKPLOY_BASE_URL}/application.saveGithubProvider", dk_headers, "POST", {"applicationId": web_id, **payloads["github_web"]})
    http_json(f"{DOKPLOY_BASE_URL}/application.saveBuildType", dk_headers, "POST", {"applicationId": web_id, **payloads["build_web"]})
    http_json(f"{DOKPLOY_BASE_URL}/application.saveEnvironment", dk_headers, "POST", {"applicationId": web_id, **payloads["env_web"]})
    dom_web = ensure_domain(dk_headers, web_id, payloads["domain_web"])
    known_web = list_deployment_ids(dk_headers, web_id)
    http_json(f"{DOKPLOY_BASE_URL}/application.deploy", dk_headers, "POST", {"applicationId": web_id})

    rep_dep = "pending" if args.no_wait else wait_for_deployment(dk_headers, rep_id, known_rep, REPORTS_APP_NAME, timeout=300.0)
    web_dep = "pending" if args.no_wait else wait_for_deployment(dk_headers, web_id, known_web, WEB_APP_NAME, timeout=900.0)

    print(f"projectId={project_id} environmentId={env_id}")
    print(f"montage-reports={rep_id} dns={dns_rep} domain={dom_rep} deployment={rep_dep} health=https://{REPORTS_HOST}/health")
    print(f"montage-web={web_id} dns={dns_web} domain={dom_web} deployment={web_dep} url=https://{WEB_HOST}{beta_path}/")
    print(f"BETA_PATH={beta_path}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except DeployError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
