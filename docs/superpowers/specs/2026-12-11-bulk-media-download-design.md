# Vgram: download em massa da mídia de grupos e canais

Data: 2026-12-11. Status: aprovado pelo usuário nas perguntas de design; aguardando OK no texto final.

## Objetivo

Baixar para o disco todos os arquivos de mídia de um grupo ou canal, ou de vários de uma vez, cada chat na sua própria pasta com o nome do chat. Entrada pelo menu de contexto do chat (um chat) e por uma caixa de seleção múltipla (vários chats), no mesmo estilo do "Transfer / clone groups in bulk".

## Decisões (respostas do usuário)

| Pergunta | Decisão |
|---|---|
| Conteúdo | Só arquivos de mídia: fotos, vídeos, GIFs, documentos, áudios e voz. Sem texto das mensagens. |
| Organização | `<pasta base>\<nome do chat>\<Fotos | Vídeos | Documentos | Áudios>\arquivo`. Sem subpasta por tópico, sem prefixo de data. |
| Pasta base | Diálogo de pasta na hora, pré-posicionado na última usada (lembrada nas configurações do Vgram). |
| Tipos padrão | Fotos, Vídeos e GIFs, Documentos, Áudios e voz marcados. Stickers desmarcados. |

## Fora de escopo

- Exportação de texto/HTML (a exportação oficial do Telegram continua disponível no menu).
- Mídia de mensagens de serviço, enquetes, localização, contatos, webpages (previews).
- Limite de tamanho por arquivo (baixa tudo; o usuário pode parar a qualquer momento).

## Entradas na interface

1. Menu de contexto do chat (lista de chats e cabeçalho do histórico): **"Download all media..."**. Visível só para grupos e canais em que a conta está (`amIn()`), como pedido; chats privados e bots ficam fora.
2. Vgram Preferences > Other: botão **"Download media from chats in bulk..."** logo após "Transfer / clone groups in bulk...".
3. Ambos abrem a mesma caixa `ShowBulkDownloadBox(controller, preselected)`:
   - Checkboxes de tipo: Photos, Videos & GIFs, Documents, Audio & voice, Stickers (desmarcado).
   - Campo de busca, "Select all visible", contador, lista de todos os grupos/canais da conta com checkbox (preselected já marcado).
   - Linha "Destination: <última pasta>" com botão "Change..." (abre `FileDialog::GetFolder`). Se nunca foi escolhida, o padrão é `Core::App().settings().downloadPath()` ou a pasta Downloads do sistema.
   - Botões Start / Cancel. Start exige ao menos um chat e uma pasta.

## Pipeline (worker thread, padrão do clone e do transfer)

Para cada chat selecionado, em ordem:

1. **Pasta**: `base/<SanitizeFileName(chat->name())>/`. Nome saneado: remove `\ / : * ? " < > |`, controla espaços nas pontas, limita a 100 caracteres; se vazio, usa `chat_<peerId>`. Se dois chats selecionados tiverem o mesmo nome, o segundo ganha sufixo ` (<peerId>)`.
2. **Enumeração**: pagina o histórico inteiro com `messages.search` (filtro vazio, `offset_id`, 100 por página), reaproveitando a função `LoadMessageBatch` do clone (hoje no namespace anônimo de `bulk_forward.cpp`; passa a ser exposta em `bulk_forward.h` como `LoadHistoryPage`). Em fóruns não separa por tópico: a busca sem `top_msg_id` cobre o grupo todo.
3. **Filtro**: para cada `HistoryItem` com `media()`:
   - `photo()` → Fotos, se marcado.
   - `document()`: `sticker()` → Stickers; `isVideoFile() || isAnimation() || isGifv() || isVideoMessage()` → Vídeos; `isVoiceMessage() || isAudioFile() || isSong()` → Áudios; qualquer outro → Documentos. Temas e papéis de parede entram em Documentos.
4. **Nome do arquivo**: documentos usam `document->filename()`; se vazio, `<tipo>_<msgId>.<ext>` com extensão pelo mime. Fotos: `photo_<AAAA-MM-DD>_<msgId>.jpg`. Colisão de nome na mesma pasta: acrescenta `_<msgId>` antes da extensão. Nome saneado com a mesma função.
5. **Pular existentes**: se o arquivo final já existe com o tamanho esperado (`document->size`), conta como "skipped" e não baixa. É isso que torna o job retomável sem estado em disco.
6. **Download**:
   - Documento: `document->save(origin, finalPath)` na main thread; o worker espera em `session->downloaderTaskFinished()` + verificação de `document->loading()` até terminar (mesmo padrão do `CopyPhotoAndRightsSync`), com timeout de 10 min por arquivo e progresso lido de `document->progress()`. Em falha (`document->cancelled()` ou arquivo ausente), marca o arquivo como failed e segue.
   - Foto: `photo->load(PhotoSize::Large, origin)`, espera `media->loaded()` e grava `media->image(Large)->original().save(path, "JPG", 95)`.
   - Em chats com encaminhamento bloqueado (`noforwards`) o download direto continua funcionando; não passa pela interface de "salvar como" que o Telegram bloqueia.
7. **Concorrência**: 2 arquivos em paralelo por chat (duas "faixas" de download) para não saturar a conexão; FLOOD_WAIT e erros de rede são tratados pelo downloader do próprio Telegram (retentativas internas). Entre chats, 1 s de pausa.
8. **Pausa / parada**: botões Pause e Stop na janela, como no transfer. Stop cancela o download em andamento (`document->cancel()`) e encerra; os arquivos já salvos ficam.

## Janela de progresso

`BulkDownloadWindow` (QWidget, cópia adaptada da `BulkTransferWindow`):

- Cabeçalho: "Downloading media to <pasta base>".
- Barra geral "N/M chats".
- Linha "Current: <chat> — <arquivo> (x MB / y MB, z MB/s)".
- Lista com uma linha por chat: `<nome> — Pending | Enumerating (n messages) | Downloading k/t files | Done (k files, s skipped, f failed, X MB) | Failed (<motivo>)`.
- Botões Pause / Stop / Open folder / Close.
- Log em `Desktop\vgram_bulk_download.log` com cada arquivo (ok, skipped, failed + motivo).

## Persistência

- Última pasta: novo campo `bulkDownloadDir` em `AyuSettings` (salvo em `ayu_settings.json`).
- Tipos escolhidos: também em `AyuSettings` (`bulkDownloadTypes`, bitmask) para a caixa já abrir como da última vez.
- Não há arquivo de job: "pular existentes" cobre a retomada.

## Arquivos

- Novo `Telegram/SourceFiles/ayu/features/download/bulk_download.{h,cpp}`: modelo (`DownloadJob`, `DownloadChat`, `MediaTypes`), `SanitizeFileName`, enumeração + filtro + download (worker), `RunDownloadJob(job, session, onChanged, onFinished)`.
- Novo `Telegram/SourceFiles/ayu/features/download/bulk_download_ui.{h,cpp}`: `ShowBulkDownloadBox(controller, PeerData *preselected)`, `BulkDownloadWindow`.
- `ayu/features/forward/bulk_forward.{h,cpp}`: expõe `LoadHistoryPage` (renomeação de `LoadMessageBatch`).
- `ayu/ui/context_menu/context_menu.{h,cpp}`: `AddDownloadAllMediaAction`.
- `window/window_peer_menu.cpp`: chama a ação nos dois menus (lista e histórico).
- `ayu/ui/settings/settings_other.cpp`: botão em Other.
- `ayu/ayu_settings.{h,cpp}`: `bulkDownloadDir`, `bulkDownloadTypes`.
- `Telegram/CMakeLists.txt`: 4 arquivos novos.
- `DEVELOPMENT_STATUS.md`: seção da feature.

## Erros e limites conhecidos

- Chat sem permissão de ver histórico (saiu do grupo) → "Failed (not a member)".
- Mídia expirada/apagada do servidor → arquivo failed, segue.
- Disco cheio → `save` falha; o chat é marcado Failed com "disk error" e o job para (não adianta continuar).
- Nome de pasta/arquivo com emoji ou caracteres fora do Windows: saneados; emoji mantidos (NTFS aceita).

## Desvios na implementação (2026-12-12)

- Subpastas em inglês, como o resto da interface do Vgram: `Photos`, `Videos`, `Documents`, `Audio`, `Stickers`.
- A paginação do histórico ficou em `bulk_download.cpp` (`LoadPageSync`), sem mexer em `bulk_forward.cpp`, para não recompilar o clone.
- Documentos sem nome ficam `<tipo>_<AAAA-MM-DD>_<msgId>.<ext>` (com a data, para ordenar), não só `<tipo>_<msgId>`.
- Download de cada chat é página a página (baixa os arquivos de 100 mensagens, depois carrega as próximas 100), então o total de arquivos cresce durante o processo em vez de ser conhecido no início.
- Timeout por arquivo é por estagnação (5 min sem progresso), não um teto fixo de 10 min, para não derrubar vídeos grandes nem arquivos que esperam na fila do downloader do Telegram.
- Arquivo existente com o mesmo nome e tamanho diferente é baixado de novo (quase sempre é um parcial de queda de energia ou crash); a colisão real de nomes entre mensagens recebe o sufixo `_<msgId>` já na primeira passagem.

## Testes manuais

1. Menu de contexto num canal pequeno com fotos, vídeos e PDFs → pasta com 4 subpastas e contagem batendo com a aba "Mídia compartilhada".
2. Rodar de novo na mesma pasta → tudo "skipped", nada baixado de novo.
3. Caixa em massa com 3 chats, um deles com nome repetido → segunda pasta com sufixo `(peerId)`.
4. Stop no meio → arquivo parcial não fica (`save` cancelado remove o temporário), rodar de novo continua de onde parou.
5. Chat com encaminhamento bloqueado → baixa normalmente.
6. Fórum → tudo numa pasta só, sem perder mensagens de tópicos.
