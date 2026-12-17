# Install the agentic flow for Cline and Claude Code: skills from
# skills-lock.json (.agents/skills + links in .claude/skills), MCP servers
# merged into Cline settings and written to .mcp.json for Claude Code,
# code-review-graph index, Semble warm-up.
# Windows native, no Docker. Safe to re-run.
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root

function Ensure-Tool($cmd, $wingetId) {
    if (Get-Command $cmd -ErrorAction SilentlyContinue) { return }
    Write-Host "Installing $cmd via winget ($wingetId) ..."
    winget install --id $wingetId -e --accept-source-agreements --accept-package-agreements
    $env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" +
                [Environment]::GetEnvironmentVariable("Path", "User")
    if (-not (Get-Command $cmd -ErrorAction SilentlyContinue)) {
        throw "$cmd still not on PATH after install. Restart VS Code and re-run."
    }
}

Ensure-Tool "uv" "astral-sh.uv"
Ensure-Tool "node" "OpenJS.NodeJS.LTS"
Ensure-Tool "python" "Python.Python.3.12"
# Atuin (shell history MCP) — Windows supported, PowerShell included.
if (-not (Get-Command atuin -ErrorAction SilentlyContinue)) {
    Ensure-Tool "atuin" "Atuinsh.Atuin"
}
# blackbox diagnostics MCP comes from the VS Code extension.
if (Get-Command code -ErrorAction SilentlyContinue) {
    code --install-extension akash-cx.blackbox-debug | Out-Null
}

Write-Host "Installing skills from skills-lock.json ..."
# cline reads .agents/skills; claude-code needs the links in .claude/skills
npx --yes skills install --agent cline claude-code
if ($LASTEXITCODE -ne 0) { throw "npx skills install failed" }

Write-Host "Installing MCP servers for Cline and Claude Code ..."
python "$root\.vscode\merge-mcp-settings.py" "$root\.vscode\cline_mcp_settings.json" "$root"
if ($LASTEXITCODE -ne 0) { throw "MCP merge failed" }

Write-Host "Building code-review-graph index ..."
uvx code-review-graph build
Write-Host "Warming Semble ..."
uvx --from "semble[mcp]" semble search "path tracer" .
Write-Host "Agentic flow installed. Restart Cline and Claude Code (or reload VS Code) to pick up skills and MCP servers."
