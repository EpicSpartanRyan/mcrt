#!/usr/bin/env python3
"""Merge mcrt MCP servers into Cline settings (Windows native).

Resolves {{HOME}}, {{WORKSPACE}} and {{BLACKBOX_MCP}} placeholders in
.vscode/cline_mcp_settings.json, then adds servers missing from
~/.cline/data/settings/cline_mcp_settings.json. Never overwrites or
removes an existing server. blackbox is dropped with a warning when
the akash-cx.blackbox-debug extension is not installed.

Usage: python merge-mcp-settings.py <repo-cline_mcp_settings.json> <workspace>
"""
import json, sys
from pathlib import Path

def find_blackbox():
    ext = Path.home() / ".vscode" / "extensions"
    hits = sorted(ext.glob("akash-cx.blackbox-debug*/**/blackbox-mcp.js")) if ext.exists() else []
    legacy = Path.home() / ".blackbox" / "blackbox-mcp.js"
    if legacy.exists():
        hits.append(legacy)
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

def main():
    if len(sys.argv) != 3:
        print(f"usage: {sys.argv[0]} <repo-cline_mcp_settings.json> <workspace>",
              file=sys.stderr)
        return 2
    src, workspace = Path(sys.argv[1]), sys.argv[2]
    servers = json.loads(src.read_text(encoding="utf-8")).get("mcpServers", {})
    blackbox = find_blackbox()
    if blackbox is None and "blackbox" in servers:
        print("WARN: blackbox-debug extension not found, skipping blackbox MCP. "
              "Install akash-cx.blackbox-debug and re-run.")
        del servers["blackbox"]
    servers = resolve(servers, {"HOME": str(Path.home()), "WORKSPACE": workspace,
                                "BLACKBOX_MCP": blackbox or ""})
    dest = Path.home() / ".cline" / "data" / "settings" / "cline_mcp_settings.json"
    dest.parent.mkdir(parents=True, exist_ok=True)
    current = json.loads(dest.read_text(encoding="utf-8")) if dest.exists() else {}
    current_servers = current.setdefault("mcpServers", {})
    added = [n for n in servers if n not in current_servers]
    for name in added:
        current_servers[name] = servers[name]
    dest.write_text(json.dumps(current, indent=2) + "\n", encoding="utf-8")
    print(f"Added MCP servers to {dest}: {', '.join(added)}" if added
          else f"All repo MCP servers already present in {dest}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
