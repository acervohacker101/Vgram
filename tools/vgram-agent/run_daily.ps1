# Vgram agent: daily mining run for Windows Task Scheduler.
# Requires: Vgram open with the MCP server enabled, Claude Code CLI installed,
# and the token exported (see README.md). Logs go to .\logs\.
param(
    [string]$Command = "/mine",
    [string]$Token = $env:VGRAM_MCP_TOKEN
)
$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot
if (-not $Token) {
    $tokenFile = Join-Path $PSScriptRoot ".vgram_token"
    if (Test-Path $tokenFile) { $Token = (Get-Content $tokenFile -Raw).Trim() }
}
if (-not $Token) { throw "VGRAM_MCP_TOKEN not set and .vgram_token missing." }
$env:VGRAM_MCP_TOKEN = $Token

try {
    $health = Invoke-RestMethod -Uri "http://127.0.0.1:8765/health" -TimeoutSec 5
} catch {
    throw "Vgram MCP server is not reachable on 127.0.0.1:8765. Open Vgram and enable it in Preferences > Other > AI agent."
}

New-Item -ItemType Directory -Force -Path (Join-Path $PSScriptRoot "logs") | Out-Null
$stamp = Get-Date -Format "yyyy-MM-dd_HH-mm"
$log = Join-Path $PSScriptRoot "logs\run_$stamp.log"
"[$stamp] starting: $Command" | Out-File $log -Encoding utf8

# --permission-mode acceptEdits lets the agent update memory/ files;
# mcp__vgram__* is already allowed by .claude/settings.json.
# Windows PowerShell turns redirected stderr lines into errors, so "Stop"
# would abort the run on the first warning; Tee-Object would write UTF-16.
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
$ErrorActionPreference = "Continue"
& claude -p $Command --permission-mode acceptEdits --output-format text 2>&1 |
    ForEach-Object {
        $line = "$_"
        $line
        $line | Out-File $log -Append -Encoding utf8
    }
$code = $LASTEXITCODE
"[$(Get-Date -Format 'yyyy-MM-dd_HH-mm')] finished, exit code $code" | Out-File $log -Append -Encoding utf8
exit $code
