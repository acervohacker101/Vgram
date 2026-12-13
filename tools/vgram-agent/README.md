# Vgram Agent

> Guia completo, passo a passo: [docs/vgram-agente-ia.md](../../docs/vgram-agente-ia.md)

Projeto do agente de IA que controla a conta Telegram logada no Vgram pelo
servidor MCP embutido. Funciona com **Claude Code**, **Codex CLI**, Claude
Desktop (connector HTTP) ou com o runner Python em `api_runner/` (API
Anthropic ou OpenAI).

## 1. No Vgram

Preferences > Other > **AI agent (MCP server)...**

1. Marque "Enable the local MCP server", confira a porta (8765) e clique
   "Apply connection settings". O status deve ficar "listening on
   http://127.0.0.1:8765/mcp".
2. Em "Sources" marque os grupos/canais a minerar. Clicar no botão de uma
   pasta do Telegram marca todos os chats dela.
3. Escolha o grupo de destino (fórum) e os clones.
4. Idioma (pt-BR), modo (copy) e as instruções livres para o agente.
5. **Save configuration**.

## 2. Conectar o cliente de IA (uma vez)

Rode **nesta pasta** (o registro vale só para a pasta atual; use `--scope user`
para valer em todas). Copie o comando pronto na janela do Vgram, ou:

```powershell
claude mcp add --transport http vgram http://127.0.0.1:8765/mcp --header "Authorization: Bearer SEU_TOKEN"
```

Codex CLI:

```powershell
$env:VGRAM_MCP_TOKEN="SEU_TOKEN"; codex mcp add vgram --url http://127.0.0.1:8765/mcp --bearer-token-env-var VGRAM_MCP_TOKEN
```

Dentro desta pasta o arquivo `.mcp.json` já aponta para o servidor e lê o
token da variável `VGRAM_MCP_TOKEN`. Para não exportar a variável toda vez,
grave o token em `.vgram_token` (arquivo ignorado pelo git) e use `run_daily.ps1`.

## 3. Usar

Abra um terminal nesta pasta e rode `claude`. Comandos (só no Claude Code; no Codex,
peça para ler `CLAUDE.md` e seguir o arquivo em `.claude/commands/`):

| Comando | O que faz |
|---|---|
| `/analyze` | Lê o grupo de destino por completo e grava `memory/profile.md` (faça primeiro). |
| `/status` | Mostra o que há de novo em cada origem, sem publicar. |
| `/mine` | Minera, traduz, publica e salva os cursores. `/mine dry-run` só mostra o que faria. |
| `/learn <correção>` | Grava uma regra permanente em `memory/`. |

## 4. Diariamente (Agendador de Tarefas do Windows)

```powershell
schtasks /Create /TN "Vgram Agent" /SC DAILY /ST 09:00 /TR "powershell -NoProfile -ExecutionPolicy Bypass -File D:\TBuild\tdesktop\tools\vgram-agent\run_daily.ps1"
```

O Vgram precisa estar aberto com o servidor ligado. Logs em `logs\` e no
`Desktop\vgram_agent.log` (auditoria de tudo que o agente fez na conta).

## 5. Integração direta por API (sem Claude Code)

```powershell
pip install anthropic openai requests
$env:ANTHROPIC_API_KEY="..."   # ou OPENAI_API_KEY
python api_runner\run.py --provider anthropic --task mine
python api_runner\run.py --provider openai --model gpt-4.1 --task analyze
```

O runner lê `CLAUDE.md` e `memory/*.md` como sistema, expõe as ferramentas
MCP do Vgram ao modelo e grava as atualizações de memória que o modelo pedir
(ferramenta local `memory_append`).

## Memória

- Cursor por origem (até onde já leu): salvo **pelo Vgram** em
  `%APPDATA%\Vgram Desktop\tdata\vgram_agent\<userId>.json` via `mark_mined`.
  Vale para qualquer cliente de IA.
- Aprendizado (regras, estilo, glossário, perfil do destino, conteúdos já
  vistos): arquivos em `memory/`, editáveis à mão.
