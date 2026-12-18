#!/usr/bin/env python3
"""Install mcrt's MCP servers for Cline and Claude Code (Windows native).

Source of truth: .vscode/cline_mcp_settings.json, with {{HOME}}, {{WORKSPACE}}
and {{BLACKBOX_MCP}} placeholders. This script resolves them and then:

- Cline: adds the servers missing from its settings file. It writes the CLI
  file (~/.cline/data/settings/cline_mcp_settings.json) and, when the VS Code
  extension's storage folder exists, the extension's file too. Existing
  servers are never overwritten or removed.
- Claude Code: writes <workspace>/.mcp.json (project scope, gitignored because
  it holds machine paths), converted to Claude Code's format: Cline-only keys
  (autoApprove, disabled, timeout) are dropped, and streamableHttp becomes
  "type": "http". Pre-approvals live in the committed .claude/settings.json.

blackbox is dropped with a warning when the akash-cx.blackbox-debug extension
is not installed.

Usage: python merge-mcp-settings.py <repo-cline_mcp_settings.json> <workspace>
"""
import json, os, shutil, sys
from pathlib import Path

CLINE_ONLY_KEYS = ("autoApprove", "disabled", "timeout")

def find_blackbox():
    ext = Path.home() / ".vscode" / "extensions"
    hits = sorted(ext.glob("akash-cx.blackbox-debug*/**/blackbox-mcp.js")) if ext.exists() else []
    legacy = Path.home() / ".blackbox" / "blackbox-mcp.js"
    if legacy.exists():
        hits.append(legacy)
    return str(hits[-1]) if hits else None

def find_winget_exe(name, package_id):
    """Full path of a CLI installed by winget, even when it is not on PATH yet.

    winget installs portable (zip) packages such as Atuin under
    %LOCALAPPDATA%\\Microsoft\\WinGet and only adds a Links folder to the
    user PATH, which editors and terminals opened before the install don't
    see. Writing the absolute path into the MCP config avoids depending on
    PATH at all."""
    found = shutil.which(name)
    if found:
        return found
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        return None
    winget = Path(local) / "Microsoft" / "WinGet"
    link = winget / "Links" / f"{name}.exe"
    if link.exists():
        return str(link)
    hits = sorted((winget / "Packages").glob(f"{package_id}_*/**/{name}.exe"))
    return str(hits[-1]) if hits else None

def resolve(node, mapping):
    if isinstance(node, str):
        for key, value in mapping.items():
            node = node.replace("{{" + key + "}}", value)
        return node
    if isinstance(node, list):
        return [resolve(x, mapping) for x in node]
    if isinstance(node, dict):
        return {k: resolve(v, mapping) for k, v in node.items()}
    return node

def cline_settings_files():
    files = [Path(os.environ.get("CLINE_MCP_SETTINGS_PATH") or
                  Path.home() / ".cline" / "data" / "settings" / "cline_mcp_settings.json")]
    appdata = os.environ.get("APPDATA")
    if appdata:
        ext_storage = Path(appdata) / "Code" / "User" / "globalStorage" / "saoudrizwan.claude-dev"
        if ext_storage.exists():
            files.append(ext_storage / "settings" / "cline_mcp_settings.json")
    return files

def merge_into_cline(dest, servers):
    dest.parent.mkdir(parents=True, exist_ok=True)
    current = json.loads(dest.read_text(encoding="utf-8")) if dest.exists() else {}
    current_servers = current.setdefault("mcpServers", {})
    added = [n for n in servers if n not in current_servers]
    for name in added:
        current_servers[name] = servers[name]
    dest.write_text(json.dumps(current, indent=2) + "\n", encoding="utf-8")
    print(f"Cline: added {', '.join(added)} to {dest}" if added
          else f"Cline: all repo MCP servers already present in {dest}")

def to_claude_code(servers):
    out = {}
    for name, cfg in servers.items():
        if cfg.get("disabled"):
            continue
        c = {k: v for k, v in cfg.items() if k not in CLINE_ONLY_KEYS}
        if c.get("type") in ("streamableHttp", "sse"):
            c["type"] = "http" if c["type"] == "streamableHttp" else "sse"
        out[name] = c
    return {"mcpServers": out}

def main():
    if len(sys.argv) != 3:
        print(f"usage: {sys.argv[0]} <repo-cline_mcp_settings.json> <workspace>", file=sys.stderr)
        return 2
    src, workspace = Path(sys.argv[1]), sys.argv[2]
    servers = json.loads(src.read_text(encoding="utf-8")).get("mcpServers", {})
    blackbox = find_blackbox()
    if blackbox is None and "blackbox" in servers:
        print("WARN: blackbox-debug extension not found, skipping blackbox MCP. "
              "Install akash-cx.blackbox-debug and re-run.")
        del servers["blackbox"]
    if "atuin" in servers:
        atuin = find_winget_exe("atuin", "Atuinsh.Atuin")
        if atuin:
            servers["atuin"]["command"] = atuin
        else:
            print("WARN: atuin not found (winget install -e Atuinsh.Atuin); its MCP server will fail to start.")
    servers = resolve(servers, {"HOME": str(Path.home()), "WORKSPACE": workspace,
                                "BLACKBOX_MCP": blackbox or ""})
    for dest in cline_settings_files():
        merge_into_cline(dest, servers)
    mcp_json = Path(workspace) / ".mcp.json"
    mcp_json.write_text(json.dumps(to_claude_code(servers), indent=2) + "\n", encoding="utf-8")
    print(f"Claude Code: wrote {mcp_json} ({', '.join(to_claude_code(servers)['mcpServers'])})")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
