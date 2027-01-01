#!/usr/bin/env python3
"""Deploy Montage web preview (montage-web) and report relay (montage-reports) via Dokploy + Cloudflare."""

from __future__ import annotations

import argparse
import json
import os
import secrets
import string
import sys
import urllib.error
import urllib.parse
import urllib.request

DOKPLOY_BASE_URL = "https://panel.simonlowes.cloud/api"
CF_BASE_URL = "https://api.cloudflare.com/client/v4"
WEB_HOST = "montage.simonlowes.cloud"
REPORTS_HOST = "reports.montage.simonlowes.cloud"
ZONE_NAME = "simonlowes.cloud"
WEB_APP_NAME = "montage-web"
REPORTS_APP_NAME = "montage-reports"
REPO_URL = "https://github.com/simon-lowes/montage.git"


class DeployError(RuntimeError):
    pass


def generate_beta_path() -> str:
    alphabet = string.ascii_lowercase + string.digits
    code = "".join(secrets.choice(alphabet) for _ in range(5))
    return f"/b/{code}"


def dokploy_key() -> str:
    return (os.environ.get("DOKPLOY_API_KEY") or os.environ.get("DOKPLOY_X_API_KEY") or "").strip()


def cf_token() -> str:
    return os.environ.get("CLOUDFLARE_API_TOKEN_TOYS", "").strip()


def http_json(url: str, headers: dict[str, str], method: str = "GET", payload: dict | None = None) -> dict:
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(url, data=data, method=method)
    for k, v in headers.items():
        req.add_header(k, v)
    if data is not None:
        req.add_header("content-type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            raw = resp.read().decode("utf-8").strip()
            return json.loads(raw) if raw else {}
    except urllib.error.HTTPError as exc:
        raise DeployError(f"{method} {url} failed: HTTP {exc.code}") from exc


def make_web_payloads(environment_id: str, beta_path: str) -> dict[str, dict]:
    return {
        "create_web": {"name": WEB_APP_NAME, "environmentId": environment_id},
        "update_web": {
            "buildType": "dockerfile",
            "dockerfile": "Dockerfile.web",
            "customGitUrl": REPO_URL,
            "customGitBranch": "main",
        },
        "env_web": {"env": f"BETA_PATH={beta_path}", "createEnvFile": False},
        "domain_web": {
            "host": WEB_HOST, "path": "/", "port": 80,
            "https": True, "certificateType": "letsencrypt",
        },
        "create_reports": {"name": REPORTS_APP_NAME, "environmentId": environment_id},
        "update_reports": {
            "buildType": "dockerfile",
            "dockerfile": "server/reports/Dockerfile",
            "customGitUrl": REPO_URL,
            "customGitBranch": "main",
        },
        "domain_reports": {
            "host": REPORTS_HOST, "path": "/v1/report", "port": 8080,
            "https": True, "certificateType": "letsencrypt", "stripPath": False, "internalPath": "/",
        },
    }


def ensure_dns_record(token: str, zone_id: str, hostname: str, origin_ip: str) -> str:
    headers = {"authorization": f"Bearer {token}"}
    q = urllib.parse.urlencode({"name": hostname, "type": "A"})
    found = http_json(f"{CF_BASE_URL}/zones/{zone_id}/dns_records?{q}", headers)
    records = found.get("result") or []
    body = {"type": "A", "name": hostname, "content": origin_ip, "proxied": True}
    if records:
        rec_id = records[0]["id"]
        http_json(f"{CF_BASE_URL}/zones/{zone_id}/dns_records/{rec_id}", headers, "PUT", body)
        return "updated"
    http_json(f"{CF_BASE_URL}/zones/{zone_id}/dns_records", headers, "POST", body)
    return "created"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Deploy Montage web preview and report relay.")
    parser.add_argument("--dry-run", action="store_true", help="Validate payloads and beta path without network calls.")
    parser.add_argument("--project-id", default="", help="Dokploy project ID.")
    parser.add_argument("--environment-id", default="", help="Dokploy environment ID.")
    parser.add_argument("--origin-ip", default="", help="VPS IPv4 address for Cloudflare A records.")
    parser.add_argument("--beta-path", default="", help="Optional unlisted beta path (default: random /b/<5chars>).")
    args = parser.parse_args(argv)

    beta_path = args.beta_path or generate_beta_path()
    if args.dry_run:
        payloads = make_web_payloads("dry_run_env", beta_path)
        assert len(beta_path) == 8 and beta_path.startswith("/b/")
        print(f"Dry-run OK: web=https://{WEB_HOST} beta_path={beta_path} reports=https://{REPORTS_HOST}/v1/report payloads={len(payloads)}")
        return 0

    dk = dokploy_key()
    cf = cf_token()
    if not dk or not cf:
        raise DeployError("missing DOKPLOY_API_KEY or CLOUDFLARE_API_TOKEN_TOYS")
    if not args.project_id or not args.environment_id or not args.origin_ip:
        raise DeployError("live mode requires --project-id, --environment-id, and --origin-ip")

    dk_headers = {"x-api-key": dk}
    cf_headers = {"authorization": f"Bearer {cf}"}
    zones = http_json(f"{CF_BASE_URL}/zones?{urllib.parse.urlencode({'name': ZONE_NAME})}", cf_headers)
    zone_id = (zones.get("result") or [{}])[0].get("id")
    if not zone_id:
        raise DeployError(f"Cloudflare zone not found: {ZONE_NAME}")
    dns_web = ensure_dns_record(cf, zone_id, WEB_HOST, args.origin_ip)
    dns_rep = ensure_dns_record(cf, zone_id, REPORTS_HOST, args.origin_ip)

    payloads = make_web_payloads(args.environment_id, beta_path)
    proj = http_json(f"{DOKPLOY_BASE_URL}/project.one?{urllib.parse.urlencode({'projectId': args.project_id})}", dk_headers)
    existing = {}
    for env_obj in proj.get("environments", []):
        if env_obj.get("environmentId") == args.environment_id:
            for app in env_obj.get("applications", []):
                existing[app.get("name")] = app.get("applicationId")

    def upsert(name: str, create_p: dict, update_p: dict, domain_p: dict, env_p: dict | None = None) -> str:
        app_id = existing.get(name)
        if not app_id:
            res = http_json(f"{DOKPLOY_BASE_URL}/application.create", dk_headers, "POST", create_p)
            app_id = res.get("applicationId")
        if not app_id:
            raise DeployError(f"failed to resolve applicationId for {name}")
        http_json(f"{DOKPLOY_BASE_URL}/application.update", dk_headers, "POST", {"applicationId": app_id, **update_p})
        if env_p:
            http_json(f"{DOKPLOY_BASE_URL}/application.saveEnvironment", dk_headers, "POST", {"applicationId": app_id, **env_p})
        http_json(f"{DOKPLOY_BASE_URL}/domain.create", dk_headers, "POST", {"applicationId": app_id, **domain_p})
        return app_id

    web_id = upsert(WEB_APP_NAME, payloads["create_web"], payloads["update_web"], payloads["domain_web"], payloads["env_web"])
    rep_id = upsert(REPORTS_APP_NAME, payloads["create_reports"], payloads["update_reports"], payloads["domain_reports"])
    print(f"Configured {WEB_APP_NAME}={web_id} dns={dns_web} url=https://{WEB_HOST}{beta_path}/")
    print(f"Configured {REPORTS_APP_NAME}={rep_id} dns={dns_rep} url=https://{REPORTS_HOST}/v1/report")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except DeployError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
