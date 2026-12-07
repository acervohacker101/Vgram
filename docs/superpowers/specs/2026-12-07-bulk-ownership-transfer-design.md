# Vgram: transferência de propriedade e clonagem para outra conta, em massa

Data: 2026-12-07. Base: Vgram `dev` sobre AyuGram 7.2.9 (TL layer 229).

## 1. Objetivo

Permitir que a conta ativa do Vgram, para 1 ou muitos (50+) grupos e canais
selecionados de uma vez:

1. **Transfira a propriedade** de grupos/canais que ela criou para outra conta
   que esteja logada no mesmo Vgram.
2. **Clone e transfira**: crie uma cópia idêntica (tópicos, mensagens, mídia,
   foto, descrição, permissões padrão) e entregue a propriedade da cópia à
   outra conta logada. O original fica intacto.

Em ambos os casos a conta original continua no grupo como administradora
(decisão do usuário). Todas as contas doadoras têm 2FA ativa (confirmado).

## 2. Abordagem escolhida

"Clonar na conta dona e transferir". A clonagem reutiliza integralmente o
pipeline existente em `ayu/features/forward/bulk_forward.cpp`
(`DuplicateGroupImpl`), que já lida com fóruns, mídia protegida
(download + reupload), tradução e verificação. A transferência usa o mesmo
mecanismo do Telegram Desktop (`boxes/peers/channel_ownership_transfer.cpp`):
`account.getPassword` + SRP + `messages.editChatCreator`. A única operação
realmente cruzada entre contas é fazer a conta destino entrar no grupo.

Alternativas descartadas: (B) conta destino cria e conta dona preenche como
admin, sem 2FA, mas exige promoção cruzada e mudar o pipeline de clonagem
para destino pré-criado em outra sessão; (C) conta destino lê a origem,
inviável para grupos privados/protegidos.

## 3. Pontos de entrada (UI)

- Menu de contexto de grupo/canal (lista de chats e cabeçalho do histórico),
  logo após as ações Vgram existentes em `window_peer_menu.cpp`:
  - "Transfer ownership to account..." (só se `amCreator()`).
  - "Clone to account..." (qualquer grupo/canal em que `amIn()`).
  Ambos abrem a caixa em massa com aquele chat já marcado e o modo
  correspondente selecionado.
- Vgram Preferences > Other (`settings_other.cpp`): botão
  "Transfer / clone groups in bulk..." abre a caixa sem pré-seleção.
- Ao iniciar o Vgram, se existir job pendente para a conta ativa (seção 7),
  toast/caixa "Resume bulk transfer?" com Resume / Discard.

Só aparecem se houver pelo menos uma outra conta com sessão ativa
(`Core::App().domain().accounts()` com `account->sessionExists()`).

## 4. Caixa de seleção em massa (`BulkTransferBox`)

Conteúdo, de cima para baixo:

1. **Target account**: dropdown com as outras contas logadas (nome + telefone).
2. **Mode**: rádio "Transfer ownership" / "Clone and transfer copy".
3. **Clone options** (visíveis só no modo clone): "Hide sender name",
   "Translate content to:" + código de idioma. Mesmos defaults da clonagem atual.
4. **Lista de chats**: checkbox por grupo/canal, com nome, tipo
   (group / channel / forum) e contagem de membros; campo de busca;
   botões "Select all" / "Clear"; contador "N selected". Fonte:
   `session->data().enumerateGroups` + `enumerateBroadcasts`.
   No modo Transfer a lista mostra apenas `amCreator()`; no modo Clone, todos
   em que `amIn()`.
5. **2FA password** da conta atual (`Ui::PasswordInput`). Obrigatória nos dois
   modos (a cópia também é transferida). Fica só em memória, dentro do job,
   e é zerada ao terminar ou cancelar. Nunca vai para disco nem para o log.
6. Botões "Start" / "Cancel".

Validação ao clicar Start: destino escolhido, ≥1 chat, senha não vazia.

## 5. Pré-checagem (antes de criar qualquer coisa)

Com o primeiro chat selecionado que a conta criou (ou, no modo clone, com
qualquer chat criado pela conta; se não houver, pula a pré-checagem e o erro
aparecerá no primeiro item):

`messages.editChatCreator(peer, inputUserEmpty, inputCheckPasswordEmpty)`.
Erros tratados exatamente como o Telegram Desktop:
- `PASSWORD_MISSING`: "A conta precisa de 2FA"; não inicia.
- `PASSWORD_TOO_FRESH_X` / `SESSION_TOO_FRESH_X`: mostra o prazo em
  horas/dias; não inicia.
- Qualquer outro erro (esperado, ex.: `USER_ID_INVALID` por user vazio):
  pré-checagem OK.

A senha em si é validada no primeiro `editChatCreator` real:
`PASSWORD_HASH_INVALID` aborta o job inteiro antes de tocar nos demais itens
(no modo clone o primeiro clone já terá sido criado; o job registra o id da
cópia e marca o item como "copy created, transfer failed: wrong password").

## 6. Pipeline por item

Sequencial, em thread `crl::async`, com os mesmos utilitários da clonagem
(`WaitWhilePaused`, `TimedCountDownLatch`, retry e espera em `FLOOD_WAIT_X`
lendo o X do erro, máximo 3 tentativas por passo, 2 s entre itens).

Para cada chat selecionado, nesta ordem:

1. **Clone** (modo clone apenas). Chama a clonagem existente e obtém o
   `PeerData*` da cópia. Depois completa a fidelidade da cópia:
   - foto: baixa a foto do grupo original (`PeerData::userpic`/`photoId` via
     `Data::FileOrigin`) e envia com `channels.editPhoto(inputChatUploadedPhoto)`;
     se a origem não tem foto, pula;
   - permissões padrão: `messages.editChatDefaultBannedRights` com os
     `defaultRestrictions()` da origem (só se origem for grupo);
   - descrição já é copiada pela clonagem atual.
   Falha em foto/permissões não impede a transferência; vira aviso no log.
   Grupo básico (`ChatData`) de origem vira supergrupo na cópia, como hoje.
2. **Garantir que a conta destino é membro** do peer a transferir
   (original no modo transfer, cópia no modo clone):
   a. Sessão da conta destino: se `data().peerLoaded(peerId)` existir e
      `amIn()`, pula para (d).
   b. Sessão atual: `messages.exportChatInvite(peer)` → link; extrai o hash
      (`t.me/+HASH` ou `/joinchat/HASH`).
   c. Sessão destino: `messages.importChatInvite(hash)`;
      `USER_ALREADY_PARTICIPANT` conta como sucesso; `INVITE_REQUEST_SENT`
      (grupo com aprovação) → sessão atual aprova com
      `messages.hideChatJoinRequest(approved)`.
   d. Sessão atual: recarrega participantes para conhecer o usuário destino
      com access hash válido: canais/supergrupos
      `channels.getParticipants(recent, 0, 200)`; grupo básico
      `messages.getFullChat`. Verifica `session->data().user(destUserId)`
      não `isInaccessible()`; se ainda inacessível, repete uma vez após 2 s,
      depois falha o item com "target user not loaded".
3. **Transferir**: `account.getPassword` → `ParseCloudPasswordCheckRequest`
   → `ComputeCloudPasswordHash(algo, senha)` → `ComputeCloudPasswordCheck`
   → `messages.editChatCreator(peer, inputUser(destino), srp)`. O SRP é
   recalculado a cada item porque o `srp_id` é de uso único.
   Erros por item (registrados, job continua): `CHANNELS_ADMIN_PUBLIC_TOO_MUCH`,
   `CHANNELS_ADMIN_LOCATED_TOO_MUCH`, `ADMINS_TOO_MUCH`, `CHAT_CREATOR_REQUIRED`,
   `PARTICIPANT_MISSING`, `USER_PRIVACY_RESTRICTED`, `CHANNELS_TOO_MUCH`
   (destino já está em 500 chats). Erros que abortam o job:
   `PASSWORD_HASH_INVALID`, `PASSWORD_MISSING`, `*_TOO_FRESH_*`,
   `AUTH_KEY_*`/sessão caiu.
4. **Registrar**: status do item = Done / Skipped / Failed(reason), id da
   cópia (modo clone), timestamps. Persiste o job (seção 7).

Grupo básico (`ChatData`) no modo transfer: `messages.editChatCreator`
aceita `inputPeerChat`; se o servidor devolver `CHAT_ID_INVALID` ou exigir
migração, o item falha com "convert to supergroup first" (não migramos
automaticamente, para não alterar o grupo original sem pedir).

A conta atual **não sai** do grupo após transferir.

## 7. Persistência e retomada

Arquivo `tdata/vgram_bulk_jobs_<userId>.json` no diretório de trabalho
(`cWorkingDir()`), um job por conta. Campos: `version`, `mode`,
`targetUserId`, `cloneOptions` (hideSender, translateTo), `createdAt`,
`items[]` com `peerId`, `title`, `status` (pending / cloning / copyCreated /
joining / transferring / done / skipped / failed), `copyPeerId`, `error`,
`updatedAt`. Gravado após cada mudança de status. Sem senha.

Retomada: o job recarrega, pede a senha de novo, confere que a conta destino
ainda está logada e continua do primeiro item não `done/skipped/failed`.
Item em `copyCreated` retoma direto no passo 2 (não clona de novo). Item em
`cloning` (cópia parcial) é tratado como pendente: clona de novo e o log
avisa que a cópia parcial anterior ficou na conta para o usuário apagar.
Ao terminar (todos resolvidos) o arquivo é removido. "Discard" também remove.

## 8. Janela de progresso (`BulkTransferWindow`)

`QWidget` não modal e minimizável, no padrão da `CloneProgressWindow`:
cabeçalho com destino e modo; barra de progresso de itens (feitos/total);
item atual com fase (Cloning: N/M messages / Inviting target /
Transferring); lista rolável com um status por item e o motivo de falha;
botões Pause/Continue, Stop e, ao final, Close. Mensagens da clonagem
(mensagens enviadas, arquivo em transferência) vêm do `DuplicateState` do
item em andamento.

Log em texto `Desktop/vgram_bulk_transfer.log`, no mesmo formato do
`vgram_clone.log`, uma linha por passo, sem a senha.

## 9. Arquivos

Novos:
- `ayu/features/transfer/ownership_transfer.{h,cpp}`: `Preflight`,
  `EnsureTargetIsMember`, `TransferOwnershipSync`, `CopyPhotoAndRights`,
  parse de erros. Funções síncronas sobre latch, chamadas da thread do job,
  recebendo `not_null<Main::Session*>` explícito para cada lado.
- `ayu/features/transfer/bulk_transfer_job.{h,cpp}`: struct `BulkJob`,
  loop do pipeline, persistência JSON, retomada.
- `ayu/features/transfer/bulk_transfer_ui.{h,cpp}`: `ShowBulkTransferBox`,
  `BulkTransferWindow`, `MaybeOfferResume`.

Alterados:
- `bulk_forward.{h,cpp}`: expor `CloneGroupSync(session, sourcePeer, options,
  state) -> PeerData*` extraído de `DuplicateGroupImpl` (sem toast nem abrir o
  chat), mantendo `DuplicateGroupImpl` como wrapper que chama o novo e faz a
  parte de UI. Nenhuma mudança de comportamento no fluxo atual.
- `ayu/ui/context_menu/context_menu.{h,cpp}`: `AddTransferOwnershipAction`,
  `AddCloneToAccountAction`.
- `window/window_peer_menu.cpp`: chamar as duas ações nos mesmos três
  pontos das ações Vgram atuais.
- `ayu/ui/settings/settings_other.cpp`: botão da caixa em massa.
- `main/main_session.cpp` ou `ayu_infra`: chamar `MaybeOfferResume` após a
  sessão carregar.
- `Telegram/CMakeLists.txt`: novos arquivos em `ayugram_files`.

## 10. Testes

Manual, com os perfis de teste (`D:\TBuild\vgram-729-test`, cópia sem
`user_data`), duas contas logadas:
1. Transferir 1 supergrupo criado → destino vira criador, origem continua
   admin, toast de sucesso.
2. Transferir com senha errada → aborta no primeiro item, nenhum outro tocado.
3. Clonar e transferir 1 fórum com 3 tópicos e mídia → cópia com foto,
   tópicos e mensagens, destino criador.
4. Lote de 5 (mistura de grupos e canais, um em que a conta não é criadora
   no modo transfer → não aparece na lista).
5. Fechar o Vgram no meio de um lote de 3 → reabrir, Resume, continua sem
   duplicar o item já concluído.
6. Conta destino sem espaço (simular com `CHANNELS_TOO_MUCH` não é prático):
   garantir pelo menos que o erro genérico aparece na lista com o texto do
   servidor.

## 11. Fora do escopo

Copiar membros (já existe Export/Import members), transferir para contas não
logadas, sair do grupo após transferir, migrar grupo básico automaticamente,
clonar para a conta destino sem passar pela conta atual.
