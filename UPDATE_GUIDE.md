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


## Passo extra desde a 7.2.9 - submodulos e tlottie (Rust)

Depois do merge, atualize os submodulos que mudaram e reconfigure o cmake:

```bash
git submodule sync
git submodule update --init --recursive
```

A partir da 7.2.9 o `lib_lottie` depende do **tlottie** (biblioteca Rust) no lugar do `rlottie`.
No Windows o cmake espera `D:\TBuild\Libraries\win64	lottie\out\lib	lottie.lib` e `out\include	lottie.h`.
Para gerar (uma unica vez, ou quando `prepare.py` mudar a revisao):

```bash
git -C D:/TBuild/Libraries/win64/patches fetch && git -C D:/TBuild/Libraries/win64/patches checkout <rev do prepare.py>
git clone https://github.com/dkaraush/tlottie.git D:/TBuild/Libraries/win64/tlottie
git -C D:/TBuild/Libraries/win64/tlottie checkout <rev do prepare.py>
git -C D:/TBuild/Libraries/win64/tlottie apply ../patches/tlottie.patch
cd D:/TBuild/Libraries/win64/tlottie && cargo rustc --lib --release --locked --features c-api --crate-type staticlib --target x86_64-pc-windows-msvc --config "target.x86_64-pc-windows-msvc.rustflags=['-C','target-feature=+crt-static']"
mkdir -p out/lib out/include && cp target/x86_64-pc-windows-msvc/release/tlottie.lib out/lib/ && cp include/tlottie.h out/include/
```

Depois: `cmake -S D:/TBuild/tdesktop -B D:/TBuild/tdesktop/out` e o build normal.
Arquivos do upstream que o Vgram agora tambem toca: `storage/download_manager_mtproto.cpp/.h` (watchdog de downloads).

## Arquivos com maior chance de conflito

Estes são os arquivos do AyuGram que o Vgram modifica. Ao fazer merge, preste atenção especial neles:

| Arquivo | Motivo da modificação no Vgram |
|---------|-------------------------------|
| `Telegram/CMakeLists.txt` | Source files das features Vgram adicionados |
| `Telegram/SourceFiles/apiwrap.cpp` | Callback de AyuForward para clonagem (successCallback via crl::on_main) |
| `Telegram/SourceFiles/api/api_updates.cpp` | Hooks de sync em updateNewChannelMessage e updateEditChannelMessage |
| `Telegram/SourceFiles/window/window_peer_menu.cpp` | Ações de menu: export/import membros, sync group, sync now, verify sync |
| `Telegram/SourceFiles/main/main_session.cpp` | `AyuSync::InstallSyncHooks(this)` no construtor |
| `Telegram/SourceFiles/ayu/ui/context_menu/context_menu.h` | Declarações: AddSyncGroupAction, AddSyncNowAction, AddVerifySyncAction |
| `Telegram/SourceFiles/ayu/ui/context_menu/context_menu.cpp` | Implementação das ações de sync e membros no menu |
| `Telegram/SourceFiles/ayu/features/forward/ayu_forward.cpp/.h` | `forwardMessages` agora tenta `AyuCopy` (sem download); o corpo antigo virou `forwardMessagesLegacy` (baixa 1 mensagem/álbum, envia, apaga na hora) |
| `Telegram/SourceFiles/ayu/features/forward/ayu_sync.cpp` | Timeouts aumentados (forward 10min, espera de envio 90min para arquivos grandes) |
| `Telegram/SourceFiles/ayu/ui/settings/settings_other.cpp` | Backup/Restore de grupos e canais + seção "Vgram VPS worker" (`VgramVps::BuildSettingsSection`) |
| `Telegram/SourceFiles/history/view/controls/history_view_draft_options.cpp` | Botão "Translate & Send..." no painel de forward (chama `AyuCopy`) |
| `Telegram/SourceFiles/history/view/controls/history_view_draft_options.h` | Campo `topicRootId` em `EditDraftOptionsArgs` (tradução vai para o tópico certo) |
| `Telegram/SourceFiles/history/view/controls/history_view_compose_controls.cpp` | Passa `.topicRootId` ao chamar `EditDraftOptions` |
| `Telegram/Resources/langs/lang.strings` | Strings de localização |

### Como resolver conflitos nesses arquivos

- **CMakeLists.txt**: Aceite ambas as mudanças (as do AyuGram E as do Vgram). Os source files do Vgram são adições, não substituições.
- **apiwrap.cpp**: O callback do Vgram fica dentro do fluxo de AyuForward. Mantenha a lógica do Vgram e integre mudanças do AyuGram ao redor.
- **api_updates.cpp**: Os hooks do Vgram ficam APÓS `addNewMessage()`. Se o AyuGram mudar essa região, mantenha ambos.
- **window_peer_menu.cpp**: As chamadas do Vgram são adições ao final de `fillContextActions()` e `fillHistoryActions()`. Geralmente basta manter ambas.
- **main_session.cpp**: A linha `InstallSyncHooks` é uma adição no construtor. Raramente conflita.
- **context_menu.h/cpp**: Arquivos do AyuGram que o Vgram estende. Mantenha as adições do Vgram.
- **settings_other.cpp**: Arquivo do AyuGram onde o Vgram adiciona seção de backup/restore.
- **history_view_draft_options.cpp/.h**: O Vgram adiciona o botão de tradução e o campo `topicRootId` no final da struct de args. Mantenha as adições.
- **history_view_compose_controls.cpp**: Uma única linha `.topicRootId = topicRootId,` na chamada de `EditDraftOptions`. Mantenha.

## Arquivos exclusivos do Vgram (sem conflito)

Estes arquivos são 100% criados pelo Vgram e nunca entram em conflito com o upstream:

### Clonagem de Grupos
- `Telegram/SourceFiles/ayu/features/forward/bulk_forward.h/cpp`

### Cópia sem download / Tradução com mídia e links
- `Telegram/SourceFiles/ayu/features/forward/copy_forward.h/cpp`

### Worker na VPS (cliente HTTP, Preferences, janela de jobs, login por QR)
- `Telegram/SourceFiles/ayu/features/vps/vps_client.h/cpp`
- `Telegram/SourceFiles/ayu/features/vps/vps_ui.h/cpp`
- Projeto do worker (Python): `D:\TBuildgram-worker` (fora do repositório do Vgram; ver `INSTALL.md` lá)

### Export/Import de Membros
- `Telegram/SourceFiles/ayu/features/members/member_tools.h/cpp`

### Sync Groups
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
