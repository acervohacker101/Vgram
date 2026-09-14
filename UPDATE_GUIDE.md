# Vgram - Guia de Atualização com AyuGram Upstream

Vgram é um fork do [AyuGram Desktop](https://github.com/AyuGram/AyuGramDesktop).
Este guia explica como manter o Vgram atualizado quando saem novas versões do AyuGram.

## Configuração dos Remotes

```
origin   → https://github.com/acervohacker101/Vgram.git   (seu repo)
upstream → https://github.com/AyuGram/AyuGramDesktop.git  (AyuGram original)
```

Para verificar:
```bash
git remote -v
```

Se `upstream` não existir:
```bash
git remote add upstream https://github.com/AyuGram/AyuGramDesktop.git
```

## Atualizando com o AyuGram

### Passo 1 - Buscar novidades do upstream
```bash
git fetch upstream
```

### Passo 2 - Merge no seu branch
```bash
git checkout dev
git merge upstream/dev
```

### Passo 3 - Resolver conflitos (se houver)

Conflitos acontecem quando o AyuGram alterou as **mesmas linhas** que você modificou.
O Git marca esses trechos no arquivo:

```
<<<<<<< HEAD
(seu código Vgram)
=======
(código novo do AyuGram)
>>>>>>> upstream/dev
```

Para resolver:
1. Abra cada arquivo com conflito
2. Escolha qual versão manter (ou combine as duas)
3. Remova os marcadores `<<<<<<<`, `=======`, `>>>>>>>`
4. `git add <arquivo>`

### Passo 4 - Commitar e push
```bash
git commit -m "merge: update from AyuGram upstream"
git push origin dev
```

## Arquivos com maior chance de conflito

Estes são os arquivos que o Vgram modifica e que o AyuGram também pode atualizar:

| Arquivo | Motivo |
|---------|--------|
| `Telegram/CMakeLists.txt` | Novos source files adicionados |
| `Telegram/SourceFiles/apiwrap.cpp` | Callback de AyuForward |
| `Telegram/SourceFiles/api/api_updates.cpp` | Hooks de sync |
| `Telegram/SourceFiles/window/window_peer_menu.cpp` | Menu de contexto |
| `Telegram/SourceFiles/main/main_session.cpp` | InstallSyncHooks |
| `Telegram/Resources/langs/lang.strings` | Strings de localização |

## Arquivos exclusivos do Vgram (sem conflito)

Estes arquivos são 100% novos e nunca entram em conflito:

- `Telegram/SourceFiles/ayu/features/forward/bulk_forward.h/cpp`
- `Telegram/SourceFiles/ayu/features/members/member_tools.h/cpp`
- `Telegram/SourceFiles/ayu/features/sync/sync_manager.h/cpp`
- `Telegram/SourceFiles/ayu/features/sync/sync_hooks.h/cpp`

## Dicas

- **Sempre faça backup antes**: `git stash` ou crie um branch `git checkout -b backup-antes-merge`
- **Teste o build após merge**: garanta que compila sem erros
- **Merge frequente**: quanto mais tempo sem merge, mais conflitos acumulam
- **Não renomeie a estrutura interna `ayu/`**: mantemos os mesmos diretórios e namespaces do AyuGram para minimizar conflitos

## Atualizar submodules

Se o AyuGram atualizou submodules:
```bash
git submodule update --init --recursive
```

## Revertendo um merge problemático

Se algo deu errado após o merge e antes de commitar:
```bash
git merge --abort
```

Se já commitou:
```bash
git revert -m 1 HEAD
```
