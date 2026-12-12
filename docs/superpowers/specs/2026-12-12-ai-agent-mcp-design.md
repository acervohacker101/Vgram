# Vgram: agente de IA com controle da conta (servidor MCP embutido)

Data: 2026-12-12. Status: em implementação (pedido do usuário: "analise profundamente e desenvolva").

## Objetivo

Permitir que um agente de IA (Claude Code CLI, Codex CLI ou qualquer modelo via API
Anthropic/OpenAI) controle por completo uma conta logada no Vgram, para:

1. Minerar conteúdo novo em grupos e canais de origem escolhidos pelo usuário
   (seleção individual ou por pastas do Telegram).
2. Organizar, traduzir para português e publicar no tópico certo do grupo de
   destino (fórum com +2 mil membros, vários tópicos de cibersegurança) e nos
   grupos-clone sincronizados.
3. Lembrar até onde já minerou em cada origem (sem duplicar), aprender com as
   correções do usuário e rodar diariamente ou sob demanda.
4. Analisar por completo a estrutura e o conteúdo do grupo de destino para
   entender o padrão (tópicos, estilo, formato) antes de publicar.

## Decisões de arquitetura

| Questão | Decisão | Por quê |
|---|---|---|
| Onde fica a "mão" | **Servidor MCP dentro do Vgram** (HTTP local, `http://127.0.0.1:<porta>/mcp`, token Bearer) | Usa a conta já logada, sem API id/hash nem sessão separada; qualquer cliente MCP (Claude Code, Codex, Claude Desktop, runner Python) conecta. |
| Onde fica o "cérebro" | **Fora do Vgram**: Claude Code ou Codex CLI com um projeto `vgram-agent` (CLAUDE.md, comandos, memória). Opção extra: runner Python que fala com a API Anthropic ou OpenAI e usa as mesmas ferramentas MCP | Esses clientes já têm loop de agente, memória, agendamento e permissões maduros; reescrever isso em C++ seria frágil. |
| Memória do ponto de leitura | **No Vgram** (arquivo JSON por conta: `vgram_agent/<userId>.json`), via ferramentas `get_sources` / `mark_mined` | Independe de qual cliente de IA está em uso; sobrevive a trocas de agente. |
| Memória de aprendizado | Arquivos Markdown no projeto do agente (`memory/`), editados pelo próprio agente após correções do usuário, mais a memória automática do Claude Code | Texto legível e editável pelo usuário. |
| Modo de publicação | Configurável: `copy` (reenvia como mensagem própria, mídia inclusa, texto novo em pt-BR) ou `forward` (encaminhamento nativo) | O grupo é monetizado; o padrão atual do usuário é republicar sem cabeçalho de origem. Padrão: `copy`. |
| Seleção de origens | Caixa no Vgram com busca, "Select all visible", contador **e botões de pasta do Telegram** (clicar na pasta marca todos os chats dela) | Pedido explícito: selecionar rápido todos os grupos de uma pasta. |
| Segurança | Só `127.0.0.1`, token aleatório de 32 bytes gerado no Vgram, exigido em todo pedido; servidor desligado por padrão | Qualquer processo local poderia mandar mensagens pela conta sem isso. |

## Componentes

### 1. Servidor MCP (`ayu/features/agent/mcp_server.*`)

- `QTcpServer` em `127.0.0.1:porta` (padrão 8765), ligado em `AyuInfra::init` quando
  `mcpEnabled` está ativo; `Start/Stop` ao mudar a configuração.
- HTTP/1.1 mínimo: `POST /mcp` com JSON-RPC 2.0 (transporte MCP "Streamable HTTP",
  resposta `application/json`, sem SSE); `GET /health`; outros → 404/405.
  Notificações JSON-RPC (sem `id`) respondem `202`.
- Métodos: `initialize` (protocolVersion `2025-06-18`, `capabilities.tools`,
  `serverInfo {name: "vgram", version}`), `ping`, `tools/list`, `tools/call`.
  Métodos desconhecidos → erro `-32601`.
- Cada `tools/call` roda numa thread de trabalho (`crl::async`), serializada por
  um mutex global; usa os helpers síncronos já existentes (`SendSync`,
  `LoadMessageBatch`, `CopyItemsSync`, latch). A resposta volta para a thread
  principal e é escrita no socket (QPointer protege contra socket fechado).
- Timeout por chamada: 10 min (cópia de mídia grande); erros vêm como
  `isError: true` com texto legível.

### 2. Ferramentas MCP (`ayu/features/agent/mcp_tools.*`)

Identificação de chat: `chat_id` no formato Bot API (`-100<id>` para canais e
supergrupos, `-<id>` para grupos básicos, `<id>` para usuários). Conta:
parâmetro opcional `account` (telefone ou user id); padrão = conta ativa.

| Ferramenta | Função |
|---|---|
| `list_accounts` | Contas logadas: user id, nome, telefone, ativa. |
| `get_agent_config` | Configuração salva na janela do Vgram: origens (com cursor, última msg, não lidas, novas desde o cursor), destino, clones, idioma, modo, instruções livres. |
| `list_folders` | Pastas do Telegram com os chats de cada uma. |
| `list_chats` | Grupos/canais/usuários da conta (filtro por tipo, texto e pasta): id, título, @, tipo, fórum, membros, não lidas, última msg. |
| `get_chat_info` | Detalhes de um chat (descrição, membros, se é fórum, tópicos). |
| `list_topics` | Tópicos de um fórum (id, título, nº aproximado de msgs). |
| `get_messages` | Mensagens de um chat (ou tópico) com `after_id` / `before_id` / `limit` (≤100): id, data, autor, texto + entidades, mídia (tipo, nome, tamanho, mime, duração), links, reply, encaminhado de, views. |
| `search_messages` | Busca por texto em um chat. |
| `analyze_chat` | Estrutura completa de um chat: descrição, tópicos com contagem, amostra de N mensagens recentes por tópico, mensagens fixadas. Base para o "perfil" do destino. |
| `send_message` | Envia texto (Markdown do Telegram opcional) em um chat/tópico, com `reply_to`. |
| `copy_messages` | Republica mensagens de origem no destino como próprias (mídia reenviada por referência/relay), com `caption` nova (texto já traduzido pelo agente) ou `translate_to` (tradutor do Vgram) e `drop_captions`. |
| `forward_messages` | Encaminhamento nativo (`drop_author` opcional). |
| `download_media` | Baixa a mídia de uma mensagem para uma pasta e devolve o caminho. |
| `send_file` | Envia um arquivo local com legenda. |
| `edit_message`, `delete_messages` | Edita/apaga mensagens próprias. |
| `mark_read` | Marca o chat como lido. |
| `create_topic` | Cria tópico em um fórum. |
| `mark_mined` | Grava o cursor (último id minerado) de uma origem e a data da execução. |
| `agent_note` | Acrescenta uma linha ao log do agente (`Desktop/vgram_agent.log`) para auditoria. |

### 3. Configuração e cursores (`ayu/features/agent/agent_config.*`)

Arquivo `<pasta de dados do Vgram>/vgram_agent/<userId>.json`:

```json
{
  "language": "pt-BR",
  "mode": "copy",
  "instructions": "texto livre do usuário",
  "destination": { "chat_id": -100123, "title": "..." },
  "clones": [ { "chat_id": -100456, "title": "..." } ],
  "sources": [
    { "chat_id": -100789, "title": "...", "last_mined_id": 5120,
      "last_run_at": "2026-12-12T09:00:00Z" }
  ]
}
```

`get_sources`/`get_agent_config` calculam para cada origem: `last_message_id`
(último id conhecido), `unread_count` (contador do Telegram) e
`new_since_cursor` (estimativa = last_message_id − last_mined_id). Cursor zero
significa "nunca minerado": o agente lê só as últimas N mensagens (padrão 50),
nunca o histórico inteiro.

### 4. Janela "AI Agent" no Vgram (`ayu/features/agent/agent_ui.*`)

Vgram Preferences > Other > **"AI agent (MCP)..."** abre uma janela com:

1. **Conexão**: toggle "Enable MCP server", porta, token (botão Copy / Regenerate),
   status (listening / stopped), e os comandos prontos para colar:
   - Claude Code: `claude mcp add --transport http vgram http://127.0.0.1:8765/mcp --header "Authorization: Bearer <token>"`
   - Codex CLI: `codex mcp add vgram --url http://127.0.0.1:8765/mcp --bearer-token-env-var VGRAM_MCP_TOKEN`
2. **Origens** (chats que o agente minera): lista com busca, "Select all visible",
   contador e uma fileira de botões, um por pasta do Telegram ("+ Pasta X"),
   que marca todos os grupos/canais daquela pasta.
3. **Destino**: seletor do grupo-fórum principal; **Clones**: lista com checkbox.
4. **Opções**: idioma de saída (padrão pt-BR), modo (copy/forward), instruções
   livres para o agente.
5. Save. Tudo vai para o JSON acima e para `AyuSettings` (enable/porta/token).

### 5. Projeto do agente (`tools/vgram-agent/`)

- `CLAUDE.md`: papel, regras, fluxo de mineração, formato de post, uso das
  ferramentas, como registrar aprendizado.
- `.mcp.json`: servidor `vgram` (HTTP, token via `${VGRAM_MCP_TOKEN}`).
- `.claude/settings.json`: permite `mcp__vgram__*` sem perguntar.
- `.claude/commands/mine.md` (minerar tudo novo), `analyze.md` (perfil do
  destino), `learn.md` (gravar correção), `status.md` (resumo das origens).
- `memory/profile.md` (estrutura do destino, gerado por `/analyze`),
  `memory/rules.md` (regras aprendidas), `memory/glossary.md` (termos técnicos
  que ficam em inglês), `memory/style.md` (formato de post).
- `run_daily.ps1`: executa `claude -p "/mine"` com log; instruções para o
  Agendador de Tarefas do Windows.
- `api_runner/run.py`: loop de agente em Python para API Anthropic ou OpenAI
  (mesmas ferramentas MCP via HTTP), para quem prefere a integração direta.

## Fluxo de mineração (o que o agente faz em `/mine`)

1. `get_agent_config` → origens com `new_since_cursor > 0`.
2. Para cada origem: `get_messages(after_id = last_mined_id, limit = 100)`;
   se cursor 0, `limit = 50` só das recentes.
3. Agrupa por assunto, descarta ruído (conversa, spam, duplicados já vistos no
   `memory/seen.md`), decide o tópico de destino pelo `memory/profile.md`.
4. Traduz/reescreve em pt-BR no estilo de `memory/style.md`; publica com
   `copy_messages` (mídia + legenda nova) ou `send_message` (texto); repete nos
   clones.
5. `mark_mined(chat_id, maior id lido)` por origem; `agent_note` com o resumo.
6. Correções do usuário no chat do Claude → `/learn` grava em `memory/rules.md`.

## Fora de escopo nesta versão

- SSE/streaming no transporte MCP (respostas JSON simples bastam).
- Agendamento dentro do Vgram (fica no Agendador do Windows / cron do Claude).
- Acesso remoto (só localhost; para outra máquina, usar túnel SSH).

## Arquivos

- Novos: `Telegram/SourceFiles/ayu/features/agent/{mcp_server,mcp_tools,agent_config,agent_ui}.{h,cpp}`, `tools/vgram-agent/**`.
- Alterados: `ayu/ayu_settings.{h,cpp}` (`mcpEnabled`, `mcpPort`, `mcpToken`),
  `ayu/ayu_infra.cpp` (start do servidor), `ayu/ui/settings/settings_other.cpp`
  (botão), `Telegram/CMakeLists.txt`, `DEVELOPMENT_STATUS.md`.
