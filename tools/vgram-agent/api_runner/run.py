#!/usr/bin/env python3
"""Vgram agent runner for direct API integration (Anthropic or OpenAI).

Talks to the Vgram MCP server over HTTP, exposes its tools to the model and
runs the agent loop until the model stops calling tools. Memory files in
../memory are loaded into the system prompt; the model can append to them
through the local tool `memory_append`.

Usage:
  python run.py --provider anthropic --task mine
  python run.py --provider openai --model gpt-4.1 --task analyze
  python run.py --provider anthropic --prompt "liste as origens com conteudo novo"
"""
import argparse
import json
import os
import sys
import time
from pathlib import Path

import requests

ROOT = Path(__file__).resolve().parent.parent
MEMORY = ROOT / "memory"
LOGS = ROOT / "logs"

TASKS = {
    "mine": "Execute o fluxo padrao /mine descrito nas instrucoes. Ao final, resuma o que foi publicado.",
    "analyze": "Execute o fluxo /analyze: analise por completo o grupo de destino e grave o perfil com memory_append em profile.md (substitua o conteudo anterior).",
    "status": "Execute /status: mostre o estado das origens sem publicar nada.",
    "dry-run": "Execute /mine em modo dry-run: liste o que publicaria (topico, texto final, ids) sem publicar e sem chamar mark_mined.",
}


class VgramMcp:
    def __init__(self, url, token):
        self.url = url
        self.headers = {
            "Authorization": f"Bearer {token}",
            "Content-Type": "application/json",
            "Accept": "application/json",
        }
        self._id = 0

    def call(self, method, params=None, timeout=900):
        self._id += 1
        body = {"jsonrpc": "2.0", "id": self._id, "method": method, "params": params or {}}
        response = requests.post(self.url, headers=self.headers, json=body, timeout=timeout)
        response.raise_for_status()
        data = response.json()
        if "error" in data:
            raise RuntimeError(f"{method}: {data['error']}")
        return data["result"]

    def initialize(self):
        self.call("initialize", {
            "protocolVersion": "2025-06-18",
            "capabilities": {},
            "clientInfo": {"name": "vgram-agent-runner", "version": "1.0"},
        })

    def tools(self):
        return self.call("tools/list")["tools"]

    def run_tool(self, name, arguments):
        result = self.call("tools/call", {"name": name, "arguments": arguments})
        text = "\n".join(c.get("text", "") for c in result.get("content", []) if c.get("type") == "text")
        return text, bool(result.get("isError"))


def load_memory():
    parts = [(ROOT / "CLAUDE.md").read_text(encoding="utf-8")]
    for path in sorted(MEMORY.glob("*.md")):
        parts.append(f"\n\n===== memory/{path.name} =====\n" + path.read_text(encoding="utf-8"))
    parts.append(
        "\n\nVoce esta rodando pelo runner de API: nao existem comandos /mine etc.; "
        "siga as instrucoes equivalentes. Para gravar memoria use a ferramenta "
        "memory_append(file, text, replace). Nao use nenhuma outra forma de escrita em disco."
    )
    return "".join(parts)


MEMORY_TOOL = {
    "name": "memory_append",
    "description": "Appends text to one of the memory files (rules.md, style.md, glossary.md, seen.md, profile.md). With replace=true the whole file is replaced.",
    "input_schema": {
        "type": "object",
        "required": ["file", "text"],
        "properties": {
            "file": {"type": "string", "enum": ["rules.md", "style.md", "glossary.md", "seen.md", "profile.md"]},
            "text": {"type": "string"},
            "replace": {"type": "boolean", "default": False},
        },
    },
}


def memory_append(args):
    path = MEMORY / args["file"]
    if args.get("replace"):
        path.write_text(args["text"].rstrip() + "\n", encoding="utf-8")
    else:
        with path.open("a", encoding="utf-8") as handle:
            handle.write(("\n" if path.stat().st_size else "") + args["text"].rstrip() + "\n")
    return json.dumps({"ok": True, "file": str(path)})


def log(line):
    LOGS.mkdir(exist_ok=True)
    stamp = time.strftime("%Y-%m-%d %H:%M:%S")
    with (LOGS / "api_runner.log").open("a", encoding="utf-8") as handle:
        handle.write(f"{stamp} {line}\n")
    print(line, flush=True)


def execute(mcp, name, arguments):
    if name == "memory_append":
        return memory_append(arguments), False
    text, is_error = mcp.run_tool(name, arguments)
    return text[:60000], is_error


def run_anthropic(mcp, tools, system, prompt, model, max_turns):
    import anthropic

    client = anthropic.Anthropic()
    anthropic_tools = [
        {"name": t["name"], "description": t["description"], "input_schema": t["inputSchema"]}
        for t in tools
    ] + [MEMORY_TOOL]
    messages = [{"role": "user", "content": prompt}]
    for _ in range(max_turns):
        response = client.messages.create(
            model=model,
            max_tokens=8000,
            system=system,
            tools=anthropic_tools,
            messages=messages,
        )
        messages.append({"role": "assistant", "content": response.content})
        tool_uses = [b for b in response.content if b.type == "tool_use"]
        for block in response.content:
            if block.type == "text" and block.text.strip():
                log(f"[model] {block.text.strip()}")
        if not tool_uses:
            return
        results = []
        for use in tool_uses:
            log(f"[tool] {use.name} {json.dumps(use.input, ensure_ascii=False)[:300]}")
            text, is_error = execute(mcp, use.name, use.input)
            results.append({
                "type": "tool_result",
                "tool_use_id": use.id,
                "content": text,
                "is_error": is_error,
            })
        messages.append({"role": "user", "content": results})
    log("max turns reached")


def run_openai(mcp, tools, system, prompt, model, max_turns):
    from openai import OpenAI

    client = OpenAI()
    openai_tools = [
        {"type": "function", "function": {"name": t["name"], "description": t["description"], "parameters": t["inputSchema"]}}
        for t in tools
    ] + [{"type": "function", "function": {"name": MEMORY_TOOL["name"], "description": MEMORY_TOOL["description"], "parameters": MEMORY_TOOL["input_schema"]}}]
    messages = [{"role": "system", "content": system}, {"role": "user", "content": prompt}]
    for _ in range(max_turns):
        response = client.chat.completions.create(model=model, messages=messages, tools=openai_tools)
        message = response.choices[0].message
        messages.append(message)
        if message.content and message.content.strip():
            log(f"[model] {message.content.strip()}")
        if not message.tool_calls:
            return
        for call in message.tool_calls:
            arguments = json.loads(call.function.arguments or "{}")
            log(f"[tool] {call.function.name} {json.dumps(arguments, ensure_ascii=False)[:300]}")
            text, is_error = execute(mcp, call.function.name, arguments)
            if is_error:
                text = "ERROR: " + text
            messages.append({"role": "tool", "tool_call_id": call.id, "content": text})
    log("max turns reached")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--provider", choices=["anthropic", "openai"], default="anthropic")
    parser.add_argument("--model", default=None)
    parser.add_argument("--task", choices=sorted(TASKS), default=None)
    parser.add_argument("--prompt", default=None)
    parser.add_argument("--url", default=os.environ.get("VGRAM_MCP_URL", "http://127.0.0.1:8765/mcp"))
    parser.add_argument("--token", default=os.environ.get("VGRAM_MCP_TOKEN"))
    parser.add_argument("--max-turns", type=int, default=120)
    args = parser.parse_args()

    token = args.token
    if not token and (ROOT / ".vgram_token").exists():
        token = (ROOT / ".vgram_token").read_text(encoding="utf-8").strip()
    if not token:
        sys.exit("Set VGRAM_MCP_TOKEN (Vgram > Preferences > Other > AI agent) or create .vgram_token")
    prompt = args.prompt or TASKS[args.task or "status"]
    model = args.model or ("claude-sonnet-5-5" if args.provider == "anthropic" else "gpt-4.1")

    mcp = VgramMcp(args.url, token)
    try:
        mcp.initialize()
    except Exception as error:
        sys.exit(f"Vgram MCP server not reachable at {args.url}: {error}")
    tools = mcp.tools()
    log(f"connected: {len(tools)} tools; provider={args.provider} model={model}")
    system = load_memory()
    if args.provider == "anthropic":
        run_anthropic(mcp, tools, system, prompt, model, args.max_turns)
    else:
        run_openai(mcp, tools, system, prompt, model, args.max_turns)


if __name__ == "__main__":
    main()
