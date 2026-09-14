# Vgram Custom Features - Development Status

**Data**: 2026-08-27
**Base**: Vgram Desktop (fork do AyuGram Desktop, que é fork do Telegram Desktop)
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

## 4. AUTO-CLEANUP DE MIDIA (FUNCIONAL)

### Arquivo modificado:
- `Telegram/SourceFiles/ayu/features/forward/ayu_forward.cpp`

### O que faz:
Apos forward de grupo com `noForwards` (conteudo restrito), os arquivos baixados localmente sao deletados automaticamente. Deleta:
- Documentos listados no `documentPaths`
- Fotos temporarias criadas nos ultimos 10 minutos na pasta de download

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
11. **[MEDIO] Populacao do message ID mapping no sync forward** - Para que sync de edicao funcione, precisa chamar `storeMessageMapping()` apos cada forward
12. **[BAIXO] Score da conta** - Mostrar flags/status da conta no perfil
13. **[BAIXO] Buscar invite links para grupos privados onde usuario e admin** - Usar `messages.getExportedChatInvites` no backup
