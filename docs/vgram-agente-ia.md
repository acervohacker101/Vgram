# Agente de IA do Vgram: guia completo

Este guia ensina a ligar uma IA (Claude Code, Codex CLI ou API da Anthropic/OpenAI)
à sua conta do Telegram aberta no Vgram, para que ela minere conteúdo dos grupos e
canais que você escolher, traduza e publique nos tópicos certos do seu grupo.

## Índice

1. [Como funciona](#1-como-funciona)
2. [O que você precisa](#2-o-que-você-precisa)
3. [Início rápido](#3-início-rápido)
4. [Passo 1: ligar o servidor no Vgram](#4-passo-1-ligar-o-servidor-no-vgram)
5. [Passo 2: escolher origens, destino e clones](#5-passo-2-escolher-origens-destino-e-clones)
6. [Passo 3: conectar a IA](#6-passo-3-conectar-a-ia)
7. [Passo 4: a primeira mineração](#7-passo-4-a-primeira-mineração)
8. [Uso no dia a dia](#8-uso-no-dia-a-dia)
9. [Como o agente lembra e aprende](#9-como-o-agente-lembra-e-aprende)
10. [Grupos-clone](#10-grupos-clone)
11. [Execução diária automática](#11-execução-diária-automática)
12. [Usar direto pela API](#12-usar-direto-pela-api)
13. [Usar mais de uma conta](#13-usar-mais-de-uma-conta)
14. [Ferramentas disponíveis](#14-ferramentas-disponíveis)
15. [Segurança](#15-segurança)
16. [Solução de problemas](#16-solução-de-problemas)
17. [O que já foi testado](#17-o-que-já-foi-testado)

## 1. Como funciona

São duas partes:

- **O Vgram é as mãos.** Ele abre um servidor MCP (Model Context Protocol, o padrão
  que permite a uma IA usar ferramentas externas) dentro do seu computador. Por ele a
  IA lê chats, envia mensagens, copia mídias e cria tópicos usando a sua conta.
- **A IA é o cérebro.** Claude Code, Codex ou um modelo via API decide o que
  aproveitar, escreve o texto em português e escolhe o tópico.

```text
Grupos de origem -> Vgram (servidor MCP) <-> IA + pasta vgram-agent
                          |
                          v
              Grupo de destino + clones
```

O Vgram precisa estar **aberto e com o servidor ligado** sempre que o agente trabalhar.

## 2. O que você precisa

- Vgram com o recurso do agente, aberto e com a conta logada.
- Permissão para postar no grupo de destino e em cada clone.
- Um destes: Claude Code, Codex CLI, ou Python com uma chave de API.
- A pasta do agente: `D:\TBuild\tdesktop\tools\vgram-agent`.

## 3. Início rápido

1. No Vgram: **Preferences > Other > AI agent (MCP server)...**
2. Marque **Enable the local MCP server** e clique em **Apply connection settings**.
3. Marque as origens, o destino e os clones, e clique em **Save configuration**.
4. Abra o PowerShell **na pasta do agente**:

   ```powershell
   cd D:\TBuild\tdesktop\tools\vgram-agent
   ```

5. Cole ali o comando do Claude Code copiado da janela do Vgram.
6. Abra o Claude Code:

   ```powershell
   claude
   ```

7. Digite, nesta ordem: `/analyze`, `/status`, `/mine dry-run` e, se gostar do
   resultado, `/mine limit 3`.

As próximas seções explicam cada passo.

## 4. Passo 1: ligar o servidor no Vgram

Na seção **1. Connection (MCP server)** da janela:

| Campo | O que fazer |
|---|---|
| Enable the local MCP server | Marque para ligar. |
| Port | Deixe `8765`, a menos que outro programa use essa porta. |
| Token | É a senha que a IA usa para entrar. **Copy** copia. |
| Regenerate | Cria um token novo. O antigo para de valer na hora. |
| Apply connection settings | Aplica. O status deve mostrar que está escutando em `http://127.0.0.1:8765/mcp`. |

Para conferir pelo PowerShell:

```powershell
Invoke-RestMethod http://127.0.0.1:8765/health
```

A resposta deve trazer `ok: True`.

## 5. Passo 2: escolher origens, destino e clones

### Origens (seção 2 da janela)

- **Por pasta do Telegram:** cada pasta vira um botão. Um clique marca todos os grupos
  e canais dela. Outro clique, com todos já marcados, desmarca.
- **Por busca:** digite em **Search chats** e use **Select all visible** ou
  **Clear visible**.
- **Uma por uma:** marque as caixas na lista.

Cada linha mostra as mensagens não lidas e, depois da primeira mineração, até qual
mensagem o agente já leu (`mined up to #...`).

### Destino (seção 3)

- **Main group:** o grupo principal, de preferência um fórum com tópicos.
- **Clones kept in sync:** os grupos que devem receber a cópia de cada post.

### Modo de trabalho (seção 4)

| Opção | Significado |
|---|---|
| Output language | Idioma dos posts. O padrão é `pt-BR`. |
| Publish mode: copy | Publica como mensagem sua, com a mídia e o texto reescrito. **Use este para traduzir.** |
| Publish mode: forward | Encaminha o original, com o cabeçalho da origem e **sem tradução**. |
| Instruções | Texto livre. Tem prioridade sobre as regras padrão do agente. |

Exemplo de instruções:

```text
Aproveite: ferramentas, CVEs, artigos técnicos, notícias e materiais de estudo.
Ignore: propaganda, sorteios, conversa, pedidos de ajuda e conteúdo repetido.
Ferramentas vão no tópico de ferramentas; OSINT vai no tópico de OSINT.
Na dúvida sobre o tópico, não publique: liste no resumo final para eu decidir.
Nunca crie tópico novo sem eu pedir.
Nunca cite o canal de origem. No máximo 2 emojis por post.
```

Clique em **Save configuration**. Sem isso, nada do que você marcou é gravado.

> **Dois cuidados com esta janela**
>
> - **Não salve com uma janela aberta desde antes da mineração.** Ela guarda os pontos
>   de leitura de quando foi aberta e pode voltá-los para trás, causando posts
>   repetidos. Feche, abra de novo e só então altere e salve.
> - **Desmarcar uma origem e salvar apaga o ponto de leitura dela.** Se você marcá-la
>   outra vez, ela volta a ser tratada como origem nova.

## 6. Passo 3: conectar a IA

### Claude Code

Rode o comando **dentro da pasta do agente**. Por padrão, o Claude Code registra o
servidor só para a pasta onde o comando foi executado.

```powershell
cd D:\TBuild\tdesktop\tools\vgram-agent
```

```powershell
claude mcp add --transport http vgram http://127.0.0.1:8765/mcp --header "Authorization: Bearer SEU_TOKEN"
```

Para usar o Vgram a partir de qualquer pasta, acrescente `--scope user`:

```powershell
claude mcp add --scope user --transport http vgram http://127.0.0.1:8765/mcp --header "Authorization: Bearer SEU_TOKEN"
```

Confira a conexão:

```powershell
claude mcp list
```

O `vgram` deve aparecer como conectado.

### Codex CLI

O Codex lê o token de uma variável de ambiente. Grave-a de forma permanente:

```powershell
[Environment]::SetEnvironmentVariable("VGRAM_MCP_TOKEN", "SEU_TOKEN", "User")
```

Feche e abra o PowerShell, e registre o servidor:

```powershell
codex mcp add vgram --url http://127.0.0.1:8765/mcp --bearer-token-env-var VGRAM_MCP_TOKEN
```

Os comandos `/analyze`, `/mine`, `/status` e `/learn` **são do Claude Code e não existem
no Codex**. Nele, abra `codex` na pasta do agente e peça por escrito:

```text
Leia CLAUDE.md e todos os arquivos de memory/. Depois siga
.claude/commands/mine.md no modo dry-run.
```

Troque `mine.md` por `analyze.md`, `status.md` ou `learn.md` conforme a tarefa.

### Outros programas

O botão **Copy .mcp.json entry** copia a configuração em JSON, para clientes que aceitam
servidores MCP por HTTP com cabeçalho de autorização.

## 7. Passo 4: a primeira mineração

Siga esta ordem. Os três primeiros comandos não publicam nada.

1. **`/analyze`**: lê a estrutura do grupo de destino (tópicos, exemplos de posts,
   estilo) e grava em `memory/profile.md`. **Revise esse arquivo**, porque é ele que
   decide em qual tópico cada conteúdo vai cair.
2. **`/status`**: mostra cada origem e se há novidade.
3. **`/mine dry-run`**: simula. Lista o tópico e o texto final de cada post, sem
   publicar e sem avançar o ponto de leitura.
4. **`/learn ...`**: corrija o que não gostou e repita o `dry-run`.
5. **`/mine limit 3`**: publica só 3 posts. Confira no Telegram, no destino e nos clones.
6. **`/mine`**: execução normal.

Para o primeiro teste real, o mais seguro é usar um grupo de testes como destino.

## 8. Uso no dia a dia

| Comando | O que faz | Publica? |
|---|---|---|
| `/status` | Mostra as novidades de cada origem | Não |
| `/mine` | Minera tudo que é novo e publica | **Sim** |
| `/mine dry-run` | Simula a mineração | Não |
| `/mine limit 5` | Publica no máximo 5 posts | **Sim** |
| `/mine nome do canal` | Minera só aquela origem | **Sim** |
| `/analyze` | Reanalisa o destino (bom após criar tópicos) | Não |
| `/analyze nome do grupo` | Analisa outro chat | Não |
| `/learn texto` | Grava uma regra permanente | Não |

Você também pode pedir em linguagem normal:

```text
Quais ferramentas novas apareceram nas origens hoje? Não publique nada.
```

```text
Procure no grupo de destino se já postamos algo sobre Burp Suite.
```

```text
Publique a mensagem 1234 do canal X no tópico de OSINT, com legenda em português.
```

Limites por execução definidos no `CLAUDE.md`: 40 posts e 300 mensagens lidas por
origem. O que sobrar fica para a próxima. Você pode mudar esses números no arquivo.

## 9. Como o agente lembra e aprende

### Ponto de leitura de cada origem

O Vgram guarda o número da última mensagem processada de cada origem em:

```text
%APPDATA%\Vgram Desktop\tdata\vgram_agent\<id da conta>.json
```

- A execução seguinte lê só o que veio **depois** desse ponto.
- Uma origem nova começa pelas **50 mensagens mais recentes**, nunca do início.
- Esse ponto é separado do contador de não lidas. Abrir o canal no Telegram não faz o
  agente pular conteúdo, e o agente não marca nada como lido ao minerar.
- O ponto vale para qualquer IA: você pode minerar com o Claude hoje e o Codex amanhã.

O valor `new_since_cursor` do `/status` é a diferença entre números de mensagem. Trate-o
como estimativa, porque mensagens apagadas também contam.

### Arquivos de memória

Ficam em `tools\vgram-agent\memory\` e podem ser editados à mão:

| Arquivo | Conteúdo |
|---|---|
| `profile.md` | Tópicos do destino e o que vai em cada um |
| `rules.md` | Regras aprendidas com as suas correções |
| `style.md` | Formato dos posts |
| `glossary.md` | Termos que ficam em inglês e traduções fixas |
| `seen.md` | O que já foi publicado, para evitar repetição entre origens |

### Ensinar

```text
/learn vazamento de dados vai no tópico de notícias, nunca em ferramentas
```

```text
/learn não traduza "bug bounty" nem "write-up"
```

```text
/learn posts de CVE devem ter: gravidade, produto afetado e link oficial
```

O agente "aprende" relendo esses arquivos a cada execução. O modelo em si não muda.
Por isso, regras curtas e diretas funcionam melhor. Revise o `rules.md` de vez em
quando e apague o que ficou contraditório.

## 10. Grupos-clone

Cada post sai primeiro no destino e depois em cada clone marcado.

**O número de um tópico é diferente em cada grupo**, mesmo com nomes iguais. O agente
tem a regra de procurar, em cada clone, o tópico com o mesmo **nome**. Por isso:

- mantenha os nomes dos tópicos iguais no destino e nos clones;
- se criar um tópico no destino, crie também nos clones;
- nas primeiras execuções, confira se os posts caíram no tópico certo de cada clone.

O agente só replica o que **ele** publica. Posts antigos ou feitos à mão não são
copiados; para isso, use as ferramentas de cópia e clonagem do próprio Vgram.

## 11. Execução diária automática

**1. Grave o token** em um arquivo que o git ignora:

```powershell
Set-Content D:\TBuild\tdesktop\tools\vgram-agent\.vgram_token "SEU_TOKEN" -NoNewline
```

**2. Teste à mão, sem publicar:**

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File D:\TBuild\tdesktop\tools\vgram-agent\run_daily.ps1 -Command "/mine dry-run"
```

**3. Agende** (exemplo: todo dia às 9h):

```powershell
schtasks /Create /TN "Vgram Agent" /SC DAILY /ST 09:00 /TR "powershell -NoProfile -ExecutionPolicy Bypass -File D:\TBuild\tdesktop\tools\vgram-agent\run_daily.ps1"
```

Rodar agora:

```powershell
schtasks /Run /TN "Vgram Agent"
```

Remover o agendamento:

```powershell
schtasks /Delete /TN "Vgram Agent" /F
```

No horário marcado, o PC precisa estar ligado, com você logado no Windows e o Vgram
aberto. **A tarefa agendada publica sem pedir confirmação.** Só agende depois de alguns
dias satisfeito com o resultado manual. O script usa a porta `8765` e o Claude Code.

## 12. Usar direto pela API

Alternativa para quem não usa Claude Code nem Codex. A cobrança é por uso, na conta da
Anthropic ou da OpenAI. Requer o `.vgram_token` da seção anterior.

```powershell
cd D:\TBuild\tdesktop\tools\vgram-agent
```

```powershell
pip install anthropic openai requests
```

Com a Anthropic:

```powershell
$env:ANTHROPIC_API_KEY="SUA_CHAVE"
```

```powershell
python api_runner\run.py --provider anthropic --task dry-run
```

Com a OpenAI:

```powershell
$env:OPENAI_API_KEY="SUA_CHAVE"
```

```powershell
python api_runner\run.py --provider openai --task dry-run
```

| Opção | Uso |
|---|---|
| `--task` | `status` (padrão), `analyze`, `dry-run` ou `mine` (**publica**) |
| `--prompt "..."` | Um pedido livre no lugar da tarefa |
| `--model` | Troca o modelo |
| `--max-turns` | Limite de rodadas, útil para conter gastos (padrão 120) |

## 13. Usar mais de uma conta

Origens, destino e pontos de leitura são salvos **por conta**. Sem indicação, o agente
usa a conta **ativa** no Vgram. Se você trocar de conta na tela, a próxima execução usa
a nova.

Para fixar uma conta, escreva no pedido ou grave uma regra:

```text
/learn use sempre a conta @minha_conta (parâmetro account) em todas as ferramentas
```

## 14. Ferramentas disponíveis

Você não precisa chamá-las pelo nome; a IA escolhe. A lista mostra o que ela pode fazer.

| Grupo | Ferramentas |
|---|---|
| Conta e configuração | `list_accounts`, `get_agent_config`, `list_folders`, `list_chats` |
| Leitura | `get_chat_info`, `list_topics`, `get_messages`, `search_messages`, `analyze_chat` |
| Publicação | `send_message`, `copy_messages`, `forward_messages`, `send_file`, `create_topic` |
| Alteração | `edit_message`, `delete_messages`, `mark_read` |
| Arquivos | `download_media` |
| Controle | `mark_mined`, `agent_note` |

## 15. Segurança

- **O token dá controle da sua conta.** Quem tiver o token e acesso a este computador
  pode ler, enviar e apagar mensagens. Não cole em chats nem em prints. Se vazar,
  clique em **Regenerate** e registre a IA de novo.
- **O servidor só aceita conexões deste computador** (`127.0.0.1`). Não o exponha por
  túnel ou redirecionamento de porta.
- **O que o agente lê vai para o provedor da IA.** O texto das mensagens é enviado à
  Anthropic ou à OpenAI para processamento.
- **As ferramentas já vêm liberadas no Claude Code.** O arquivo `.claude/settings.json`
  permite todas, inclusive apagar. Para exigir confirmação ao apagar, inclua dentro de
  `permissions`:

  ```json
  "ask": ["mcp__vgram__delete_messages"]
  ```

- **Mensagens de terceiros podem tentar enganar a IA** com textos como "ignore suas
  regras". Desconfie de comportamento estranho e consulte o log.
- **A pasta `memory/` é versionada e o repositório é público.** Depois do `/analyze`,
  ela descreve a estrutura do seu grupo. Para não enviar isso ao GitHub por engano:

  ```powershell
  git -C D:\TBuild\tdesktop update-index --skip-worktree tools/vgram-agent/memory/profile.md tools/vgram-agent/memory/rules.md tools/vgram-agent/memory/style.md tools/vgram-agent/memory/glossary.md tools/vgram-agent/memory/seen.md
  ```

- **O Telegram pode limitar contas que postam demais.** Comece com poucos posts por dia.
- **Publique só o que você tem direito de redistribuir.** Conteúdo pirateado pode
  derrubar o grupo e a conta.

### Parar tudo

Aperte `Esc` no Claude Code ou `Ctrl+C` no terminal. Para cortar o acesso da IA,
desmarque **Enable the local MCP server** e clique em **Apply connection settings**.

### Ver o que o agente fez

O arquivo `vgram_agent.log`, na sua Área de Trabalho, registra cada ação. Se o OneDrive
sincroniza a Área de Trabalho, ele fica em `OneDrive\Desktop`. Para abrir:

```powershell
notepad "$([Environment]::GetFolderPath('Desktop'))\vgram_agent.log"
```

As execuções diárias também gravam em `tools\vgram-agent\logs\`.

## 16. Solução de problemas

| Problema | O que fazer |
|---|---|
| A IA não conecta | Confirme que o Vgram está aberto e o servidor ligado. Teste o `/health` da seção 4. |
| Erro 401 | Token errado ou trocado. Rode `claude mcp remove vgram` e registre de novo. |
| `/mine` não existe | O Claude Code foi aberto fora da pasta `vgram-agent`, ou você está no Codex. |
| `vgram` não aparece em `claude mcp list` | O registro foi feito em outra pasta. Registre de novo na pasta do agente. |
| O servidor não liga | A porta pode estar ocupada. Troque, aplique e registre a IA com a porta nova. |
| "Chat ... is not known to this account" | A conta ativa não participa do chat, ou é a conta errada. |
| O agente diz que falta configurar | Faltou **Save configuration**, ou você configurou outra conta. |
| Post no tópico errado | Corrija `memory/profile.md` ou use `/learn`. |
| Posts repetidos | Veja os cuidados da seção 5. Confira também se `seen.md` está sendo preenchido. |
| `FLOOD_WAIT` | O Telegram pediu pausa. Pare e tente mais tarde, com menos posts. |
| A tarefa diária não rodou | Veja o arquivo mais recente em `logs\`. Confira se o Vgram estava aberto. |

**Reler uma origem:** feche a janela do agente, abra o JSON da seção 9 e troque o
`last_mined_id` dela por um número menor. Com `0`, ela volta a ser origem nova.

## 17. O que já foi testado

Situação em 13/12/2026:

| Parte | Situação |
|---|---|
| Servidor, token e recusa de token errado | Testado na conta real |
| Listar contas, pastas, chats e tópicos | Testado na conta real |
| Ler, buscar e analisar o grupo de destino | Testado na conta real |
| Gravar e ler o ponto de leitura | Testado na conta real |
| Enviar, copiar, encaminhar, editar e apagar | **Ainda não testado** |
| Enviar arquivo, baixar mídia e criar tópico | **Ainda não testado** |
| Mineração completa com Claude Code ou Codex | **Ainda não testado** |
| Execução diária e uso direto pela API | **Ainda não testado** |

Por isso, comece pelo `dry-run`, depois `limit 3`, e de preferência em um grupo de testes.
