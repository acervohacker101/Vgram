# Vgram x AyuGram 7.2.9: análise de atualização (2026-12-07)

Pergunta analisada: o pacote `C:\Users\vitor\Downloads\AyuGramDesktop-7.2.9`
traz algo que o Vgram precise incorporar, sem perder as features exclusivas
do Vgram?

## 1. Resultado em uma linha

Não há nada a incorporar do zip: ele é idêntico, byte a byte, à tag `v7.2.9`
que o branch `dev` do Vgram já mergeou em 2026-10-18 (commits `2b5de51c20` e
`5a27c3caa4`). O que existe de novo no AyuGram são apenas 2 commits no
branch `dev` do upstream, posteriores à tag, e nenhum release novo.

## 2. Como foi verificado

| Verificação | Método | Resultado |
|---|---|---|
| Zip x tag `v7.2.9` | `git hash-object` de todos os 6557 arquivos do zip comparado com `git ls-tree -r v7.2.9` | 0 arquivos diferentes |
| Zip x base do merge (`d4b7546e77`) | idem | 0 arquivos diferentes |
| Submódulos (lib_ui, lib_base, tgcalls, cmake, etc.) | `git ls-tree` dos ponteiros de submódulo em `v7.2.9` e em `HEAD` | idênticos; `git submodule status` sem desvios |
| Mudanças upstream perdidas no merge | para cada arquivo que o Vgram alterou, cruzou linhas que o AyuGram adicionou entre 7.0.9 e 7.2.9 com linhas que o Vgram removeu | nenhuma perda funcional; só diferenças intencionais (branding, chaves de update, workflows canary removidos) |
| Novidades no upstream | `git fetch upstream`; `git log HEAD..upstream/dev` | 2 commits (ver seção 4) |
| Releases | API do GitHub | AyuGram: último release ainda é v7.2.9 (2026-10-05). Telegram Desktop oficial: v7.5.1 (2026-12-04) |

O zip do GitHub não inclui submódulos (pastas `lib_*`, `ThirdParty/*` e
`cmake` vêm vazias), então ele nem serviria como base de build sozinho.

## 3. Features exclusivas do Vgram (preservadas)

Arquivos que existem no Vgram e não existem no AyuGram 7.2.9:

- `ayu/features/forward/bulk_forward.{h,cpp}`: clonagem de grupo/canal
  (Duplicate group/channel), Forward all messages / Forward entire topic.
- `ayu/features/forward/copy_forward.{h,cpp}`: cópia sem download
  (CopyItemsSync/Async), Translate & Send, progresso por arquivo.
- `ayu/features/members/member_tools.{h,cpp}`: Export members to CSV, Add all
  members to my group.
- `ayu/features/sync/sync_manager.*`, `sync_hooks.*`: grupos sincronizados
  (Add to sync group, Sync now, Verify sync), hooks em `api_updates.cpp`
  e `main_session.cpp`.
- `ayu/features/vps/*`: cliente do VPS worker, backups, jobs multi-conta.
- `storage/download_manager_mtproto.*`: watchdog de download travado e
  botão "Reconnect & resume downloads" em Preferences > Other.
- Auto-update próprio: `Resources/update/*`, `config.h`, `packer.cpp`,
  `update_checker.cpp`, `localstorage.cpp` (prefixo `kVgramUpdatePrefix`),
  `build/vgram_release.bat`, `build/vgram_publish.bat`, `docs/vgram-autoupdate.md`.
- Branding Vgram: ícones, `Telegram.rc`, `Updater.rc`, `setup.iss`,
  `lang.strings`, `CMakeLists.txt`, `lib/xdg/*`.

Arquivos do AyuGram que o Vgram modificou (pontos de atenção em merges
futuros, pois são onde conflitos podem aparecer):

- `ayu/features/forward/ayu_forward.{h,cpp}`: `forwardMessages` agora usa
  `AyuCopy`/VPS e a implementação original virou `forwardMessagesLegacy`;
  download por mensagem com limpeza do disco após envio.
- `ayu/features/forward/ayu_sync.cpp`: timeouts 1 min -> 10 min e 5 min -> 90 min.
- `apiwrap.cpp`: `successCallback` chamado após o AyuForward assíncrono.
- `window/window_peer_menu.cpp` e `ayu/ui/context_menu/context_menu.*`: 7 ações
  Vgram no menu de contexto.
- `history_view_draft_options.{h,cpp}` e `history_view_compose_controls.cpp`:
  botão "Translate & Send..." e `topicRootId`.
- `ayu/ui/settings/settings_other.cpp`: backup/import de grupos, reconectar.

## 4. O que realmente está pendente

### 4.1 Commit de correção do upstream (recomendado aplicar)

`0f2a31bb42` "fix: honor similar channels visibility setting in search"
(2026-10-20): 1 arquivo, `dialogs/ui/dialogs_suggestions.cpp`, 8 linhas.
Faz a opção "ocultar canais semelhantes" valer também na busca. Testado com
`git apply --check`: aplica limpo em `HEAD`, sem tocar em nada do Vgram.

```
git cherry-pick 0f2a31bb42
```

### 4.2 Commit de limpeza do upstream (opcional)

`9a01e8b53e` "chore: cleanup agents stuff": remove `.agents/`, `.claude/`,
`.grok/`, `.github/scripts`, `.github/telegram-bot-api`, workflows canary e
encolhe `AGENTS.md`. Não aplica com cherry-pick porque o Vgram já removeu os
workflows canary (`bb65839ebe`); o resto (~16 mil linhas de scripts de
automação do AyuGram que o Vgram não usa) ainda está no repo. Pode ser
removido à mão com `git rm -r .agents .claude/commands .claude/scripts .grok
.github/scripts .github/telegram-bot-api` e `AGENTS.md` copiado do upstream.
Sem efeito no binário.

### 4.3 Pendências do próprio Vgram (não têm relação com o AyuGram)

- Auto-update continua sem funcionar: o repo `acervohacker101/Vgram` ainda é
  PRIVADO e o feed `.../releases/download/updates/current6` responde 404
  (verificado hoje). As opções estão em `docs/vgram-distribuicao.md`.
- `docs/vgram-distribuicao.md` está sem commit (untracked).
- `Telegram/ThirdParty/rlottie/` (20 MB, untracked) é resto da base 7.0.9;
  o lib_lottie atual usa `tlottie`. Pode ser apagado.
- O build Release em `out\Release` é de 2026-10-18 16:59; o último commit
  (`e7639aea0d`, 17:24) alterou `localstorage.cpp`, `update_checker.cpp`,
  `config.h`, `packer.cpp` e chaves de update. Se o Release foi gerado antes
  dessas alterações finais, o instalador 7.2.9 publicado pode não ter o
  prefixo/chaves finais; confirmar antes de publicar o próximo release.

## 5. Contexto: distância do Telegram Desktop oficial

O AyuGram 7.2.9 é baseado no Telegram Desktop 7.2.9 (layer 229). O Telegram
oficial já está em 7.5.1. O Vgram só consegue acompanhar quando o AyuGram
rebasear, porque as features do AyuGram (e as do Vgram sobre elas) dependem
do fork. Enquanto o upstream `AyuGram/AyuGramDesktop` ficar em 7.2.9 não há
merge grande a fazer; quando sair o próximo tag, o procedimento é o do
`UPDATE_GUIDE.md` mais o passo do `tlottie` descrito em
`docs/vgram-autoupdate.md` e na memória do projeto.
