# Vgram Custom Features - Development Status

**Data**: 2026-10-17
**Base**: Vgram Desktop sobre AyuGram Desktop **7.2.9** (fork do Telegram Desktop 7.2.9, layer 229)
**Build**: `D:\TBuild\tdesktop\out\Debug\Vgram.exe`
**Comando de build**:
```
"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build D:\TBuild\tdesktop\out --config Debug --target Telegram
```

---

## 1. CLONAGEM DE GRUPOS (FUNCIONAL)

### Arquivos modificados/criados:
- `Telegram/SourceFiles/ayu/features/forward/bulk_forward.h` - Header da API publica
- `Telegram/SourceFiles/ayu/features/forward/bulk_forward.cpp` - Implementacao completa (~2000 linhas)
- `Telegram/SourceFiles/ayu/features/forward/ayu_sync.cpp` - Timeout aumentado para 10min (linha 446)

### Como funciona:
1. Clique direito em qualquer grupo/canal -> "Duplicate group/channel..."
2. Caixa de setup abre com enumeracao automatica de topicos/mensagens
3. Checkbox "Hide sender name" para remover nomes dos remetentes
4. Checkbox "Translate content to:" com campo de idioma (en, pt, es, fr, etc.)
5. Ao clicar "Clone", abre janela de progresso **nao-modal** (minimizavel)
6. Apos concluir, roda **verificacao automatica** comparando source vs dest

### Problemas corrigidos:
- **Mensagens desapareciam da memoria** entre load e forward. Fix: re-carrega cada batch do servidor imediatamente antes de forward (`LoadAndForwardMessages`)
- **Topicos com emoji falhavam** com `PREMIUM_ACCOUNT_REQUIRED`. Fix: `CreateTopicSync` tenta com emoji, se falha retenta sem (`CreateTopicSyncInner`)
- **Batch size reduzido** de 100 para 50 mensagens
- **Delay entre batches**: 1.5s para evitar FLOOD_WAIT
- **Retry automatico**: ate 3 tentativas por batch com 3s entre retries
- **Pause/Continue**: usuario pode pausar a clonagem
- **Forward travava em grupos noForwards** (timeout 10min): Fix em `ForwardItemsWithRetry` — detecta `isFullAyuForwardNeeded`/`isAyuForwardNeeded` e chama `AyuForward::forwardMessages()` diretamente sem latch (2026-08-27)
- **Batch inteiro baixado por 1 item restrito**: Fix — separa itens normais (forward MTP rapido) dos restritos (AyuForward download+reupload). Apenas os restritos sao baixados (2026-08-27)
- **Callback de AyuForward nunca chamado**: Fix em `apiwrap.cpp` — `successCallback` agora e chamado via `crl::on_main` apos `AyuForward::forwardMessages()` e `intelligentForward()` completarem (2026-08-27)

### Traducao na clonagem (2026-08-27):
- Checkbox "Translate content to:" na caixa de setup
- Campo de texto para codigo do idioma (en, pt, es, fr, de, ru, zh, ja, ko, etc.)
- Traduz cada mensagem via `MTPmessages_TranslateText` (API nativa Telegram)
- Envia como nova mensagem (nao forward) com texto traduzido
- Mensagens sem texto (midia pura) sao skippadas no modo traducao
- Rate limiting de 500ms entre mensagens traduzidas

### Arquitetura da clonagem:
```
ShowDuplicateGroupBox (GenericBox - setup)
  -> EnumerateGroupContents (conta topicos e mensagens)
  -> CloneProgressWindow (QWidget nao-modal, minimizavel)
     -> DuplicateGroupImpl (thread async)
        -> CreateChannelSync (cria grupo destino)
        -> CreateTopicSync (cria cada topico)
        -> LoadAndForwardMessages (load + forward combinados)
           -> LoadMessageBatch (MTPmessages_Search)
           -> ForwardItemsWithRetry (forward com retry + split normal/ayu)
              -> Normal: MTP forward direto (rapido)
              -> AyuForward: download + re-upload (para noForwards)
           -> [Se translateLang] TranslateTextSync + SendTextMessageSync
        -> VerifyClone (enumera dest e compara com source)
```

### Log de clonagem:
- Arquivo: `Desktop/vgram_clone.log`
- Registra: cada batch carregado, cada forward (sucesso/falha), cada topico criado, verificacao final
- Agora registra tambem: "Using AyuForward (peer noForwards)" e "Normal forward: N items" / "AyuForward: N restricted items"
- Funcoes: `CloneLogOpen()`, `CloneLog()`, `CloneLogClose()`

### Verificacao pos-clone:
- Compara contagem de topicos e mensagens source vs dest
- Mostra % de completude na janela de progresso
- Barra fica verde (100%), amarela (90%+) ou vermelha (<90%)
- Lista topicos faltando e diferencas por topico

---

## 2. EXPORT/IMPORT DE MEMBROS (FUNCIONAL)

### Arquivos criados:
- `Telegram/SourceFiles/ayu/features/members/member_tools.h`
- `Telegram/SourceFiles/ayu/features/members/member_tools.cpp`

### Funcionalidades:
- **Export**: Clique direito -> "Export members to CSV..." -> salva CSV com id, username, first_name, last_name, phone, joined_date
- **Import**: Clique direito -> "Add all members to my group..." -> escolhe grupo destino -> adiciona membros com rate limiting

### Rate limiting do import:
- 35-65s delay aleatorio entre cada adicao
- Pausa de 5min a cada 10 usuarios
- Limite de 40 usuarios/dia
- Tratamento de FLOOD_WAIT (espera + 50% buffer)
- Tratamento de PEER_FLOOD (pausa 24h)

---

## 3. SYNC GROUPS (FUNCIONAL)

### Arquivos criados:
- `Telegram/SourceFiles/ayu/features/sync/sync_manager.h` - Gerenciador de sync groups
- `Telegram/SourceFiles/ayu/features/sync/sync_manager.cpp` - Implementacao com persistencia JSON + buildTopicMappings
- `Telegram/SourceFiles/ayu/features/sync/sync_hooks.h` - Hooks e UI
- `Telegram/SourceFiles/ayu/features/sync/sync_hooks.cpp` - Implementacao completa (~700 linhas)

### Arquivos modificados:
- `Telegram/SourceFiles/main/main_session.cpp` - `AyuSync::InstallSyncHooks(this)` no construtor
- `Telegram/SourceFiles/api/api_updates.cpp` - Hooks em `updateNewChannelMessage` e `updateEditChannelMessage`
- `Telegram/SourceFiles/ayu/ui/context_menu/context_menu.h` - `AddSyncGroupAction`, `AddSyncNowAction`, `AddVerifySyncAction`
- `Telegram/SourceFiles/ayu/ui/context_menu/context_menu.cpp` - Implementacao das acoes
- `Telegram/SourceFiles/window/window_peer_menu.cpp` - Chamadas de todas as sync actions
- `Telegram/CMakeLists.txt` - Adicionados sync_manager.h/cpp e sync_hooks.h/cpp

### Funcionalidades:
1. **Criar sync groups**: Menu contexto -> "Add to sync group..." -> criar novo ou juntar existente
2. **Gerenciar sync groups**: Menu contexto -> "Manage sync group..." -> ver peers, remover do sync
3. **Sync now**: Menu contexto -> "Sync now..." -> forward de mensagens proprias para outros peers
   - Confirm box com preview
   - SyncProgressWindow (nao-modal) com barra de progresso e ETA
   - Agrupa mensagens por topico e usa `buildTopicMappings()` para mapear topicos por titulo
   - Seta `action.replyTo.topicRootId` para o topico correto no destino
4. **Verify sync**: Menu contexto -> "Verify sync..." -> enumera topicos e mensagens de todos os peers
   - SyncProgressWindow mostra comparacao
   - Lista diferencas de topicos (presentes/ausentes)
   - Barra verde (tudo ok) ou amarela (diferencas)
5. **Sync automatico de topicos**: Ao criar topico num grupo sincronizado, cria automaticamente nos outros
   - Guard `gSyncInProgress` previne loop infinito
   - SyncProgressWindow mostra progresso da criacao
   - Retry sem emoji em caso de PREMIUM_ACCOUNT_REQUIRED
   - Reconstroi `buildTopicMappings()` apos criar
6. **Sync de edicao**: Ao editar mensagem, edita nos outros peers (precisa message ID mapping)
   - Hook em `updateEditChannelMessage`
   - Usa `findMappedMessage()` para achar mensagem correspondente
   - Edita via `MTPmessages_EditMessage` (11 parametros)
7. **Notificacao ao enviar**: Toast "Synced group: N other group(s)" ao enviar mensagem num grupo sincronizado
8. **Persistencia**: JSON em `%AppData%/vgram_sync.json`
   - Sync groups, topic mappings, message mappings (LRU 10000/grupo), last synced IDs
9. **Inicializacao**: `InstallSyncHooks` chamado em `main_session.cpp` carrega do disco ao reiniciar

### Correcoes aplicadas (2026-08-26):
- Hook `OnSelfMessageSent` movido para APOS `addNewMessage()` — item sempre existe no data layer
- `buildTopicMappings()` implementado — carrega topicos via MTP e mapeia por titulo
- `OnTopicCreated` com guard `gSyncInProgress` — previne loop de criacao infinita
- `OnMessageEdited` com guard `gSyncInProgress` — edita nos peers mapeados
- `InstallSyncHooks` chamado em `main_session.cpp`

---

## 4. FORWARD DE GRUPO FECHADO SEM DISCO + CLEANUP IMEDIATO (2026-09-17)

### Arquivos modificados:
- `Telegram/SourceFiles/ayu/features/forward/ayu_forward.cpp/.h`

### O que faz:
- `AyuForward::forwardMessages` (usado pelo forward normal de conteudo restrito, via `apiwrap.cpp`) agora chama `AyuCopy::CopyItemsSync`:
  por referencia -> relay em memoria -> so entao disco. Rich messages e monoforum continuam no caminho antigo.
- O caminho antigo virou `forwardMessagesLegacy` e foi reescrito: nao baixa mais o lote inteiro antes.
  Baixa UMA mensagem (ou um album), envia, e apaga imediatamente com `QFile::remove` (delecao permanente, nao passa pela Lixeira).
- So apaga arquivos criados pelo proprio forward (`birthTime >= inicio do download`). O cleanup antigo
  ("apaga tudo da pasta de download modificado nos ultimos 10 min") foi REMOVIDO - ele podia apagar downloads do usuario.

---

## 5. TRADUCAO NO FORWARD (2026-08-27)

### Arquivo modificado:
- `Telegram/SourceFiles/history/view/controls/history_view_draft_options.cpp`

### Como funciona:
1. No painel de "Forward Message" (ao encaminhar qualquer mensagem), botao **"Translate & Send..."**
2. Ao clicar, abre dialogo com **20 idiomas** para escolher:
   - English, Portugues, Espanol, Francais, Deutsch, Italiano, Russkiy, Zhongwen, Nihongo, Hangugeo, Arabiya, Hindi, Turkce, Polski, Nederlands, Ukrainska, Bahasa Indonesia, Thai, Tieng Viet, Svenska
3. Ao selecionar idioma:
   - Traduz texto de cada mensagem via `MTPmessages_TranslateText` (API nativa Telegram)
   - Envia como nova mensagem no chat atual (texto traduzido)
   - Fecha o painel de forward
4. Mensagens sem texto sao ignoradas

### Includes adicionados:
- `api/api_common.h`, `api/api_sending.h`, `apiwrap.h`, `ayu/utils/telegram_helpers.h`

---

## 6. BACKUP/RESTORE DE GRUPOS E CANAIS (2026-08-27)

### Arquivo modificado:
- `Telegram/SourceFiles/ayu/ui/settings/settings_other.cpp`

### Localizacao na UI:
Settings -> AyuGram Preferences -> Other

### Funcionalidades:

#### Backup ("Backup Groups & Channels"):
1. Enumera todos os grupos e canais que a conta faz parte
2. Usa `session->data().enumerateGroups()` e `enumerateBroadcasts()`
3. Categoriza: `public_group`, `private_group`, `public_channel`, `private_channel`
4. Para publicos: extrai link `t.me/username`
5. Para privados: busca admins/donos via `MTPchannels_GetParticipants` com filtro `channelParticipantsAdmins`
6. Salva CSV com colunas: `type,title,username,invite_link,id,members,admin_usernames`
7. Admin usernames separados por `;` na coluna `admin_usernames`
8. Mostra contagem no toast ao finalizar

#### Import ("Import Backup"):
1. Le arquivo CSV exportado
2. Para cada entrada:
   - **Publicos** (tem username): resolve via `MTPcontacts_ResolveUsername` + join via `MTPchannels_JoinChannel` (automatico)
   - **Privados com invite link**: join via `MTPmessages_ImportChatInvite` (automatico)
   - **Privados sem link MAS com admins**: envia mensagem automatica para cada admin:
     > "Hi! I previously had access to the group "[NOME]". Could you please send me an invite link so I can rejoin? Thank you!"
3. Rate limiting: 3s entre joins, 5s entre mensagens a admins
4. Confirm box antes de iniciar com contagem de grupos
5. Toast com resultado: "Joined: X | Failed: Y"

### Includes adicionados:
- `api/api_common.h`, `apiwrap.h`, `ayu/utils/telegram_helpers.h`
- `data/data_channel.h`, `data/data_chat.h`, `data/data_session.h`, `data/data_user.h`
- `history/history.h`, `main/main_session.h`
- `<QFileDialog>`

---

## 6.1. COPIA SEM DOWNLOAD + TRADUCAO COM MIDIA/LINKS/TOPICO (2026-09-17)

### Arquivos criados:
- `Telegram/SourceFiles/ayu/features/forward/copy_forward.h`
- `Telegram/SourceFiles/ayu/features/forward/copy_forward.cpp` (namespace `AyuCopy`)

### Arquivos modificados:
- `bulk_forward.cpp` - modo traducao e itens restritos agora usam `AyuCopy::CopyItemsSync`; seletor de idioma em lista
- `history_view_draft_options.cpp/.h` - "Translate & Send..." usa `AyuCopy::CopyItemsAsync`; novo campo `topicRootId` nos args
- `history_view_compose_controls.cpp` - passa `.topicRootId` para `EditDraftOptions`

### O que o AyuCopy faz (por mensagem ou album):
1. Tira um snapshot dos itens na main thread (texto+entidades, foto/documento, groupId, spoiler).
2. Se ha idioma: traduz texto/legenda preservando entidades:
   - Texto vira HTML plano `<a i=N>trecho</a>` (formato do translateHtml do Google); N indexa uma tabela de segmentos -> entidades.
   - Entidades "atomicas" (Url, mention, hashtag, code, pre, custom emoji...) sao restauradas do texto ORIGINAL, nunca traduzidas.
   - Fallback: `MTPmessages_TranslateText` com entidades. Se tudo falhar, envia o texto original.
   - Rede de seguranca: qualquer URL do original que sumiu da traducao e anexada no final (`EnsureLinksKept`).
3. Envio com MTP cru (`messages.sendMessage` / `sendMedia` / `sendMultiMedia`), com `reply_to.top_msg_id` montado na mao
   -> nao depende de `forumTopicFor()` (que cai em General quando o topico nao esta carregado localmente). Era essa a causa de "vai para o General".
4. Midia, em 3 niveis:
   - a) por referencia (`inputMediaPhoto`/`inputMediaDocument` com id+access_hash+file_reference): ZERO download. Em FILE_REFERENCE_* refaz `requestMessageData` e tenta de novo.
   - b) se o servidor recusar (ex. `CHAT_FORWARDS_RESTRICTED`): **relay em memoria** (`Relay`): baixa partes de 128KB via `Media::Streaming::LoaderMtproto` e sobe na hora como partes de 512KB (`upload.saveBigFilePart`/`saveFilePart`) nas sessoes de upload 8..11. Buffer maximo ~6MB de RAM, nada toca o disco. Albuns: `messages.uploadMedia` por item + `sendMultiMedia`.
   - c) ultimo recurso: caminho antigo (`AyuSync::forwardMessagesSync`, que baixa em disco) - so para tipos nao suportados (poll, geo, ttl...) ou se o relay falhar.
5. Legenda traduzida maior que o limite -> envia midia sem legenda + texto em mensagem separada. Texto > limite -> `CutPart`.

### Log:
- `vgram_clone.log` registra "by-reference send refused: ERRO", "relay: streaming X (N bytes) in memory" e o resumo "Copy: N sent, N failed, N streamed in memory".

## 6.2. MODO VPS + PROGRESSO POR BYTES (2026-09-17)

### Arquivos criados:
- `Telegram/SourceFiles/ayu/features/vps/vps_client.h/.cpp` - config (`%AppData%/vgram_vps.json`: enabled/url/token), cliente HTTP JSON (QNAM), `SubmitClone`/`SubmitForward`, `DescribeJob`
- `Telegram/SourceFiles/ayu/features/vps/vps_ui.h/.cpp` - secao em Preferences > Other, login por QR (`/auth/qr` + `MTPauth_AcceptLoginToken`), caixa de senha 2FA, janela "VPS jobs" (QTableWidget, poll 2s, pause/resume/cancel/delete/log)
- Worker Python (Telethon + aiohttp): `D:\TBuildgram-worker\` - `INSTALL.md` explica deploy (`deploy.py`), nginx 8443, systemd, API

### Arquivos modificados:
- `settings_other.cpp` - chama `VgramVps::BuildSettingsSection(builder, ayu)`
- `bulk_forward.cpp` - se `VgramVps::Active()`, o botao Clone envia o job para a VPS; `DuplicateState.file` + `BuildProgressText` mostram arquivo em transito
- `ayu_forward.cpp/.h` - se VPS ativa, `forwardMessages` cria job `forward` (por peer de origem) e nao faz nada local; `ForwardState` ganhou `fileName/fileDone/fileTotal/fileSpeed` e `stateName()` mostra "arquivo: X / Y (Z%) - N/s" na barra inferior
- `copy_forward.cpp/.h` - `CopyOptions.fileProgress` + `FileProgress`; `Relay` reporta a cada 250ms; `FormatBytes`

### Como funciona:
- Toggle "Use VPS for cloning and restricted forwards" desligado = tudo local (comportamento anterior).
- Ligado + URL + token: Duplicate group e forwards de conteudo restrito viram jobs no worker. Janela "VPS jobs" abre automaticamente.
- Login: o Vgram pede token QR ao worker e aceita com a propria sessao (sem telefone/codigo). 2FA -> caixa de senha.
- Worker: fila sequencial, checkpoints (dest criado, topicos mapeados, ultimo id por topico) -> retoma apos restart. Estrategia por mensagem igual a local (forward rapido -> referencia -> relay em memoria -> forward simples).

## 7. MENU DE CONTEXTO

### Arquivo: `Telegram/SourceFiles/ayu/ui/context_menu/context_menu.cpp`

Acoes adicionadas ao menu de clique direito em grupos/canais:
- "Export members to CSV..." -> `AyuMemberTools::ShowExportMembersBox`
- "Add all members to my group..." -> `AyuMemberTools::ShowImportMembersBox`
- "Add to sync group..." / "Manage sync group..." -> `AyuSync::ShowManageSyncGroupBox`
- "Sync now..." (so aparece se grupo esta sincronizado) -> `AyuSync::ShowSyncNowBox`
- "Verify sync..." (so aparece se grupo esta sincronizado) -> `AyuSync::ShowVerifySyncBox`

### Arquivo: `Telegram/SourceFiles/window/window_peer_menu.cpp`
Chamadas adicionadas em `fillContextActions()` e `fillHistoryActions()`:
```cpp
AyuUi::AddExportMembersAction(_peer, _controller, _addAction);
AyuUi::AddImportMembersAction(_peer, _controller, _addAction);
AyuUi::AddSyncGroupAction(_peer, _controller, _addAction);
AyuUi::AddSyncNowAction(_peer, _controller, _addAction);
AyuUi::AddVerifySyncAction(_peer, _controller, _addAction);
```

---

## 8. PERSISTENCIA DO SYNC

### Arquivo de config: `%AppData%/vgram_sync.json`

Estrutura JSON:
```json
{
  "groups": [
    {
      "id": "uuid",
      "name": "Meus Backups",
      "peers": ["123456789", "987654321"]
    }
  ],
  "topicMaps": {
    "uuid": [
      {
        "title": "General",
        "entries": [
          { "peer": "123456789", "rootId": "1" },
          { "peer": "987654321", "rootId": "1" }
        ]
      }
    ]
  },
  "msgMaps": {},
  "lastSynced": {
    "uuid": {
      "123456789": "54321"
    }
  }
}
```

---

## 9. PROBLEMAS CONHECIDOS DA PLATAFORMA

### MTP Flag types
- `base::flags<Flag>` NAO suporta `|=` em raw enum. Usar `flags = flags | Flag::f_xxx`
- Declarar flags como `auto flags = base::flags<Flag>()` (nao `auto flags = Flag()`)
- Incluir `base/flags.h`

### Qt 5 vs 6
- `QTextStream::setEncoding()` e Qt 6 only. Usar condicional:
  ```cpp
  #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    out.setEncoding(QStringConverter::Utf8);
  #else
    out.setCodec("UTF-8");
  #endif
  ```

### History::peer
- `item->history()->peer` e um MEMBRO, nao funcao. Usar sem `()`.

### session->data().userLoaded()
- `userLoaded(PeerId)` e `= delete`. Usar `userLoaded(UserId)`.

### Style includes
- `st::boxLabel` -> precisa `#include "styles/style_layers.h"`
- `st::defaultBoxCheckbox` -> precisa `#include "styles/style_boxes.h"`
- `st::menuIconExport`, `st::menuIconInvite`, `st::menuIconLink` -> ja incluidos via style_menu_icons
- `st::menuIconTranslate` -> existe em `style_menu_icons`

### Self-sent message detection em api_updates.cpp
- Mensagens enviadas pelo usuario ja existem localmente quando `updateNewChannelMessage` chega
- `updateExistingMessage()` retorna true e seta `needToAdd = false`
- Hook deve ficar APOS `addNewMessage()` para garantir que o item existe no data layer

### AyuForward e callback em apiwrap.cpp
- `ApiWrap::forwardMessages()` tem 3 caminhos: fullAyuForward, intelligentForward, normal MTP
- Os caminhos AyuForward executam `crl::async` — o `successCallback` deve ser chamado apos completar
- Sem isso, qualquer latch esperando o callback faz timeout
- Fix: envolver callback em `shared_ptr<FnMut>` e chamar via `crl::on_main` apos o async

### MTPmessages_EditMessage
- Aceita 11 parametros (flags, peer, id, message, media, reply_markup, entities, schedule_date, schedule_repeat_period, quick_reply_shortcut_id, rich_message)
- Ultimos 3 ints + MTPInputRichMessage()

### MTPchannels_JoinChannel / MTPmessages_ImportChatInvite
- Retornam `MTPmessages_ChatInviteJoinResult` (nao `MTPUpdates`)
- Dois tipos: `chatInviteJoinResultOk` (tem vupdates) e `chatInviteJoinResultWebView`
- Usar `r.type() == mtpc_messages_chatInviteJoinResultOk` antes de acessar vupdates

### MTPcontacts_ResolveUsername
- Aceita 3 parametros: `MTP_flags(0), MTP_string(username), MTP_string()` (referer vazio)

### channel->inputChannel
- E metodo, precisa de `()`: `channel->inputChannel()`

### Ui::GenericBox::addRow com InputField
- Precisa `#include "ui/widgets/fields/input_field.h"` para tipo completo

---

## 11. ATUALIZACAO PARA AYUGRAM 7.2.9 + RECUPERACAO DE DOWNLOADS (2026-10-17)

### Merge do upstream
- `git merge v7.2.9` (tag do AyuGram) sobre o `dev` do Vgram. Base anterior: 7.0.9.
- Conflitos resolvidos (6 arquivos): `Telegram.rc`/`Updater.rc` (nome Vgram + versao 7.2.9), `setup.iss`
  (`vgramsetup-*`), `main_window.cpp` (titulo "Vgram"), `window_peer_menu.cpp` (acoes do Vgram + `addBanFromChannel()` novo),
  `history_item.cpp` (`clearMediaAsExpired` passou a usar a versao do upstream, que ja contem o `saveDeletedMessages`).
- Todas as features exclusivas foram preservadas: clonagem (`bulk_forward`), copia sem download (`copy_forward`),
  sync de grupos (`sync_*`), membros (`member_tools`), VPS multi-contas (`vps/*`), traducao no forward, backup/restore.
- Submodulos atualizados: `cmake`, `codegen`, `lib_base`, `lib_ui`, `lib_tl`, `lib_lottie`, `lib_spellcheck`, `lib_webview`,
  `MicroTeX`, `cmark-gfm`, `hunspell`. `ThirdParty/rlottie` foi removido pelo upstream (substituido por **tlottie**, em Rust).

### Toolchain nova (fora do repositorio)
- `D:\TBuild\Libraries\win64	lottie` clonado em `31f1b542f8`, patch `patches/tlottie.patch` (repo `patches` em `519aaa08`),
  compilado com `cargo rustc --release --features c-api --crate-type staticlib --target x86_64-pc-windows-msvc`
  (`+crt-static`). Artefatos esperados pelo cmake: `tlottie/out/lib/tlottie.lib` e `tlottie/out/include/tlottie.h`.
- ffmpeg (n6.1.6) **recompilado em 2026-10-18** com `--enable-muxer=webm` e `--enable-encoder=libvpx_vp9` via
  `D:\TBuild\Libraries\win64\patchesuild_ffmpeg_win.sh` (msys64 + vcvars64, MSVC 14.44). `config_components.h` agora tem
  `CONFIG_WEBM_MUXER 1` e `CONFIG_LIBVPX_VP9_ENCODER 1`; libs atualizadas em `ffmpeg/lib*/*.a` e `local/lib`.
  Armadilhas ao rodar o script fora do prepare.py (a partir do Git Bash): limpar `ORIGINAL_PATH`, `PWD` e `OLDPWD` antes de
  chamar `bash --login`, senao o profile do msys2 perde o PATH do MSVC (`cl.exe: command not found`) e o `PKG_CONFIG_PATH`
  vira `D:/...` (o `D:` quebra a lista e o dav1d nao e encontrado). Receita completa na nota de sessao em
  `%LOCALAPPDATA%\Claude-Data\...\side-session-notes\...fmpeg-rebuild-webm-vp9.md`.

### O que o 7.2.9 traz (resumo do changelog 7.1 -> 7.2.9)
Editor de video (corte, qualidade, capa), mensagens de boas-vindas, fotos de perfil em video, proxy WEB, autodestruicao
de foto/video, restauracao de janelas abertas, botoes/arquivos em rich messages, envio de musicas, varios crash fixes,
correcoes de GIF/lottie, `OwningBytes` no FileLoader (evita dangling em imagens), endurecimento do MTProto (limite de gzip).

### Recuperacao de downloads parados (problema "nao baixa nada de nenhum canal")
Evidencia nos logs do perfil (`DebugLogs`): rajadas de `Network unreachable` / `Remote host closed socket` com centenas de
`restarting Connection` por periodo, sessoes de upload (320001..360001) reconectando sem parar. Ou seja, instabilidade de rede
entre o PC e os datacenters; quando passa, o cliente nem sempre retomava as partes pendentes rapido.
- **Watchdog automatico** em `storage/download_manager_mtproto.cpp/.h`: a cada 15 s, se um DC tem bytes requisitados e
  nenhuma parte concluiu ha 45 s (backoff 1x,2x,4x,8x), reinicia as conexoes daquele DC (`Instance::restart`) e, a partir
  da 3a tentativa, `reInitConnection` (reenvia initConnection/getConfig). Loga `Download Warning: dc N ...` em `log.txt`.
- **Botao manual** em Preferences -> Vgram -> Other -> **"Reconnect & resume downloads"**: `reInitConnection(1..5)` + `restart()`
  da conta ativa. Substitui o "fechar e abrir o app".

### Limite de contas
`Main::Domain::kMaxAccounts = 100` / `kPremiumMaxAccounts = 200` ja estava no codigo (AyuGram, 2024) e continua em 7.2.9;
`Domain::maxAccounts()` devolve >= 100. Nao ha limite de 4 no cliente: se o botao "Add account" nao aparecer, verificar se o
binario em uso e o `out/Debug/Vgram.exe` atual. Observacao: cada conta mantem suas proprias conexoes MTProto; com dezenas de
contas o consumo de memoria/sockets cresce proporcionalmente.

---

## 10. TAREFAS PENDENTES

1. ~~**[CRITICO] Chamar InstallSyncHooks na inicializacao**~~ - FEITO
2. ~~**[ALTO] Implementar buildTopicMappings**~~ - FEITO
3. ~~**[ALTO] Debug do OnSelfMessageSent**~~ - FEITO
4. ~~**[MEDIO] Sync de topicos**~~ - FEITO
5. ~~**[MEDIO] Sync de edicao**~~ - FEITO
6. ~~**[ALTO] Fix forward travando em grupos noForwards**~~ - FEITO (ForwardItemsWithRetry + apiwrap.cpp)
7. ~~**[ALTO] Split normal/ayu forward por batch**~~ - FEITO (apenas itens restritos usam AyuForward)
8. ~~**[MEDIO] Traducao na clonagem**~~ - FEITO (checkbox + TranslateTextSync)
9. ~~**[MEDIO] Traducao no forward**~~ - FEITO (Translate & Send no painel de forward)
10. ~~**[MEDIO] Backup/Restore de grupos**~~ - FEITO (CSV com admins + join automatico + mensagem)
10.1. ~~**[ALTO] Traducao com midia/links/topico correto + clone sem download**~~ - FEITO (`copy_forward.cpp`)
11. **[MEDIO] Populacao do message ID mapping no sync forward** - Para que sync de edicao funcione, precisa chamar `storeMessageMapping()` apos cada forward
12. **[BAIXO] Score da conta** - Mostrar flags/status da conta no perfil
13. **[BAIXO] Buscar invite links para grupos privados onde usuario e admin** - Usar `messages.getExportedChatInvites` no backup

---

## 10. AGENTE DE IA: SERVIDOR MCP EMBUTIDO + PROJETO vgram-agent (2026-12-12)

**Objetivo:** deixar um agente de IA (Claude Code, Codex CLI, Claude Desktop ou
um runner de API Anthropic/OpenAI) controlar a conta logada no Vgram para
minerar conteúdo de grupos/canais de origem, traduzir para pt-BR e publicar nos
tópicos certos do grupo de destino e nos clones, lembrando até onde já leu.

**Arquivos:** `ayu/features/agent/{mcp_server,mcp_tools,agent_config,agent_ui}.*`,
`tools/vgram-agent/**`, spec em `docs/superpowers/specs/2026-12-12-ai-agent-mcp-design.md`.

**Como funciona:**
- `VgramMcp::Server` (QTcpServer em 127.0.0.1:8765, HTTP/1.1 mínimo, JSON-RPC
  do MCP "Streamable HTTP" com resposta JSON, sem SSE). Exige
  `Authorization: Bearer <token>`; token gerado pelo Vgram e guardado em
  `AyuSettings` (`mcpEnabled`, `mcpPort`, `mcpToken`). Ligado em
  `AyuInfra::init` quando habilitado.
- Cada `tools/call` roda em `crl::async` (serializado por mutex) e usa os
  helpers síncronos (`Rpc<Request>` com latch + FLOOD_WAIT ≤120 s,
  `crl::on_main_sync` para tocar nos dados da sessão). A resposta volta para a
  thread principal e vai pelo socket.
- 20 ferramentas: `list_accounts`, `get_agent_config`, `list_folders`,
  `list_chats`, `get_chat_info`, `list_topics`, `get_messages` (after_id /
  before_id / topic), `search_messages`, `analyze_chat`, `send_message`,
  `copy_messages` (reusa `AyuCopy::CopyItemsSync`, nova opção
  `captionOverride`), `forward_messages`, `download_media`, `send_file`,
  `edit_message`, `delete_messages`, `mark_read`, `create_topic`,
  `mark_mined`, `agent_note`.
- `chat_id` no formato Bot API (`-100<id>` canais/supergrupos, `-<id>` grupos,
  `<id>` usuários); `@username` também é aceito.
- Config do agente por conta em `tdata/vgram_agent/<userId>.json`: origens
  (com `last_mined_id` / `last_run_at`), destino, clones, idioma, modo
  (copy/forward), instruções. `get_agent_config` calcula `new_since_cursor`
  a partir do último id conhecido do chat.
- Janela "AI agent (MCP server)..." em Preferences > Other: toggle/porta/token,
  comandos prontos (Claude Code, Codex, `.mcp.json`), lista de origens com
  busca, "Select all visible", botões por **pasta do Telegram** (marca todos os
  chats da pasta), destino, clones, idioma, modo, instruções, Save.
- Log de auditoria: `Desktop\vgram_agent.log` (toda chamada de ferramenta).

**Projeto do agente (`tools/vgram-agent/`):** `CLAUDE.md` (regras: nunca ler
o histórico inteiro, sempre `mark_mined`, checar `memory/seen.md`, limite de 40
posts por execução), `.mcp.json`, `.claude/settings.json` (permite
`mcp__vgram__*`), comandos `/mine`, `/analyze`, `/status`, `/learn`, pasta
`memory/` (profile, rules, style, glossary, seen), `run_daily.ps1` para o
Agendador do Windows e `api_runner/run.py` (loop de agente para API Anthropic
ou OpenAI usando as mesmas ferramentas).

**Status:** compila (syntax check); aguardando teste do usuário.

## 9. BACKUP/IMPORT DE GRUPOS E CANAIS SEM TRAVAR (2026-12-12)

Substitui o `DoBackupGroups` / `DoImportBackup` de `settings_other.cpp` (seção 6).

### Arquivos criados:
- `Telegram/SourceFiles/ayu/features/backup/chat_backup.{h,cpp}` - namespace `VgramBackup`: `BackupJob`, `RunExportJob`, `RunImportJob`, `ReadBackupCsv`
- `Telegram/SourceFiles/ayu/features/backup/chat_backup_ui.{h,cpp}` - caixas de seleção e janela de progresso (`BackupWindow`)

### Por que travava:
O backup antigo rodava na thread da UI: para cada chat privado disparava `channels.getParticipants` via `crl::on_main` e esperava o latch **na própria main thread**, então a resposta nunca chegava e cada chat congelava o Vgram por 10 s (e os admins nem eram salvos). O import rodava em `crl::async`, mas sem janela, sem Stop, com 1 min de espera por item e sem tratar FLOOD_WAIT.

### Como funciona agora:
1. **Backup** (Preferences > Other > "Backup Groups & Channels"): caixa com opção "Get or create invite links for private chats where I am admin" (padrão ligado), botão "Save to" (`Documents\vgram_backup_<data>.csv`), lista de chats com busca, "Select all visible" e contador (tudo marcado por padrão). Start abre a janela de progresso.
2. Por chat (worker thread, `crl::async`): snapshot do peer na main thread -> público: link `t.me/<username>`; privado: se admin e sem link em cache, `messages.getExportedChatInvites` (link permanente do próprio usuário) e, se não houver, `messages.exportChatInvite` cria um; depois `channels.getParticipants(admins)` (dono primeiro). 400 ms entre chats.
3. **Import** ("Import Backup"): diálogo de arquivo -> `ReadBackupCsv` (aceita aspas escapadas, `@` nos usernames, links `t.me/<nome>` como username) -> caixa com as entradas juntáveis (busca / select all) -> janela de progresso.
4. Por entrada: username -> `contacts.resolveUsername`; se já é membro, **Skipped**; senão `channels.joinChannel`. Link -> `messages.checkChatInvite` (`chatInviteAlready` = Skipped) e `messages.importChatInvite`. Sem link mas com admins -> mensagem a até 5 admins pedindo link (5 s entre eles) -> **Request sent**. 3 s entre joins com contagem regressiva na janela.
5. Erros mapeados: `USER_ALREADY_PARTICIPANT` = skipped; `INVITE_REQUEST_SENT` = request sent; `CHANNELS_TOO_MUCH` = para o job (fatal) com aviso; `INVITE_HASH_EXPIRED/INVALID`, `USERNAME_NOT_OCCUPIED`, `USERS_TOO_MUCH`, `CHANNEL_PRIVATE` = failed com motivo legível.
6. Toda requisição passa por `SendSync` (timeout 20 s com cancelamento real; respostas atrasadas ignoradas) e `WithRetries` (FLOOD_WAIT até 15 min: espera o tempo pedido mostrando "Telegram asked to wait: N s left"; timeout: `mtp().restart()` e 1 retentativa).
7. Janela: barra `%v/%m chats`, tempo decorrido, chat atual + passo, lista colorida (verde done, amarelo skipped/request sent, vermelho failed), Pause, Stop, Open folder, Close. Fechar a janela para o job.
8. CSV mantém as colunas antigas (`type,title,username,invite_link,id,members,admin_usernames`), então backups antigos continuam importando. Log em `Desktop\vgram_backup.log`.

---

## 8. DOWNLOAD EM MASSA DA MÍDIA DE GRUPOS E CANAIS (2026-12-12)

### Arquivos criados:
- `Telegram/SourceFiles/ayu/features/download/bulk_download.{h,cpp}` - modelo (`DownloadJob`, `DownloadChat`, máscara `MediaTypes`), paginação do histórico via `messages.search`, classificação por tipo, nomes de arquivo, 2 downloads em paralelo, log
- `Telegram/SourceFiles/ayu/features/download/bulk_download_ui.{h,cpp}` - caixa de seleção (tipos, pasta, chats) e janela de progresso
- `ayu_settings.{h,cpp}`: `bulkDownloadDir` (última pasta) e `bulkDownloadTypes` (máscara) persistidos em `ayu_settings.json`

### Como funciona:
1. Clique direito em grupo/canal -> "Download all media..." (qualquer membro), ou Vgram Preferences > Other -> "Download media from chats in bulk...".
2. Caixa: tipos (Photos, Videos and GIFs, Documents, Audio and voice; Stickers desmarcado), pasta de destino (diálogo, lembra a última), lista de chats com busca e "Select all visible".
3. Por chat: pasta `<destino>\<nome do chat>\{Photos,Videos,Documents,Audio,Stickers}\`. Chats com o mesmo nome ganham sufixo ` (<peerId>)`. Histórico percorrido do mais novo ao mais antigo, 100 mensagens por página, fóruns inclusos (sem separar por tópico).
4. Documentos usam o nome original; sem nome vira `video_<data>_<msgId>.mp4` etc.; fotos `photo_<data>_<msgId>.jpg`. Nome repetido na mesma pasta ganha `_<msgId>`.
5. Arquivo já existente com o tamanho esperado é pulado ("skipped"): rodar de novo na mesma pasta continua de onde parou. Não há arquivo de job.
6. Download pelo downloader do próprio Telegram (`DocumentData::save` para um caminho; `PhotoData::load` + bytes da `PhotoMedia`), então funciona em chats com encaminhamento bloqueado. 2 arquivos por vez, retentativa 1x, falha se 5 min sem progresso.
7. Janela com Pause/Stop/Open folder. Log em `Desktop/vgram_bulk_download.log`. Disco com menos de 100 MB livres após uma falha aborta o job.

### Spec:
- `docs/superpowers/specs/2026-12-11-bulk-media-download-design.md`

## 7. TRANSFERÊNCIA DE PROPRIEDADE E CLONAGEM PARA OUTRA CONTA (2026-12-07)

### Arquivos criados:
- `Telegram/SourceFiles/ayu/features/transfer/ownership_transfer.{h,cpp}` - pré-checagem, convite cruzado entre contas, SRP + `messages.editChatCreator`, cópia de foto e permissões
- `Telegram/SourceFiles/ayu/features/transfer/bulk_transfer_job.{h,cpp}` - job em massa retomável (JSON), pipeline clone -> join -> transfer
- `Telegram/SourceFiles/ayu/features/transfer/bulk_transfer_ui.{h,cpp}` - caixa de seleção, janela de progresso, oferta de retomada
- `bulk_forward.{h,cpp}` refatorado: `CloneGroupCore` (clone sem UI) reutilizado pelo job

### Como funciona:
1. Clique direito em grupo/canal -> "Transfer ownership to account..." (só criador) ou "Clone to account..." (qualquer membro). Ou Vgram Preferences > Other -> "Transfer / clone groups in bulk...".
2. Caixa: conta destino (outras contas logadas no Vgram), modo, opções de clone (ocultar remetente, traduzir), lista de chats com busca e "Select all visible", senha 2FA da conta atual.
3. Por item: [clone na conta atual + foto + permissões] -> conta atual exporta link de convite e a sessão da conta destino entra -> `account.getPassword` + SRP + `messages.editChatCreator`. A conta atual continua admin.
4. Janela de progresso não modal com status por item, Pause/Stop. Log em `Desktop/vgram_bulk_transfer.log`.
5. Job salvo em `%APPDATA%/.../vgram_bulk_job_<userId>.json`; ao reabrir o Vgram, oferece "Resume" (pede a senha de novo). Senha nunca vai para disco.

### Limites conhecidos:
- Telegram exige 2FA ativa há 7+ dias e sessão logada há 24h+ na conta doadora (`PASSWORD_TOO_FRESH_X` / `SESSION_TOO_FRESH_X` são mostrados com o prazo).
- Grupos básicos (não supergrupo) não são migrados automaticamente; a transferência falha com "Basic group: convert to supergroup first."
- Erros por item que não abortam o job: `CHANNELS_ADMIN_PUBLIC_TOO_MUCH`, `ADMINS_TOO_MUCH`, `CHANNELS_TOO_MUCH`, `USER_PRIVACY_RESTRICTED`.
- Senha errada aborta o job no primeiro item (no modo clone, a primeira cópia já terá sido criada e fica registrada no job).

### Spec e plano:
- `docs/superpowers/specs/2026-12-07-bulk-ownership-transfer-design.md`
- `docs/superpowers/plans/2026-12-07-bulk-ownership-transfer.md`
