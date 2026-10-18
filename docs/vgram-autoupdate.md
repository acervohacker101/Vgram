# Vgram auto-update (Windows x64)

Como o Vgram instalado detecta uma nova versão, baixa, verifica e se
atualiza sozinho, usando o mecanismo do Telegram Desktop com chaves e
servidor próprios. Tudo é client-side mais um host HTTPS estático.

## Fluxo

1. `Core::Updater` (`SourceFiles/core/update_checker.cpp`) roda a cada 8 a
   16 h (`UpdateDelayConstPart`/`UpdateDelayRandPart` em `config.h`) ou ao
   clicar em "Verificar atualizações". O `HttpChecker` faz GET em
   `<prefixo>/current6` (`Platform::AutoUpdateVersion()` é 6 no Windows).
2. A resposta é um JSON por plataforma (`Platform::AutoUpdateKey()` devolve
   `win64`): `{"win64":{"stable":{"released":"7002010","testing":"7002010",
   "link":"/td-update-win-x64-7002010"}}}`. Se `released` for maior que o
   `AppVersion` em execução, o `HttpLoader` baixa `<prefixo> + link` para
   `<workdir>/tupdates/`.
3. `UnpackUpdate` reconhece o envelope v2 (`TDUP`), chama
   `Core::Updates::VerifyUpdate` (`core/update_verify.cpp`): confere a
   assinatura raiz Ed25519 do manifesto embutido no pacote, a autorização do
   canal (`channels.stable`) e a assinatura Ed25519 da chave de release sobre
   `signedRegion || SHA256(payload)`. Só então descomprime (LZMA) para
   `tupdates/temp` e grava `tupdates/temp/ready`.
4. Na próxima inicialização, `checkReadyUpdate` copia o `Updater.exe` novo e
   `Launcher` o executa com `-update -exename "Vgram.exe"`.
   `_other/updater_win.cpp` substitui os arquivos na pasta do exe e relança
   `Vgram.exe -noupdate`.

## Chaves

| Arquivo | Onde | Uso |
|---|---|---|
| `root-private.pem` | `D:\TBuild\VgramPrivate\` (fora do repo) | assina `manifest.min.json` (raiz, offline) |
| `update-key.pem` | `D:\TBuild\VgramPrivate\` | chave de release `vg-rl-2026a`, assina cada pacote (Packer `-local-key`) |
| `rsa-v1-private.pem` + `packer_private.h` | `D:\TBuild\VgramPrivate\` | fallback v1 (RSA 1024/SHA-1), ver abaixo |
| `Resources/update/root-public.pem` | repo | pública da raiz, embutida no cliente |
| `Resources/update/manifest.min.json` | repo | `format 1`, `manifest_version 1`, chave `vg-rl-2026a` (Ed25519), canais `stable` e `beta` |
| `Resources/update/manifest.sig` | repo | 64 bytes, Ed25519 puro da raiz sobre os bytes exatos do JSON |

Os três arquivos de `Resources/update` são embutidos verbatim em
`update_keys_data.h` por `cmake/update_keys_header.cmake`; qualquer byte a
mais no JSON invalida a assinatura. Regenerar o manifesto:

```bash
openssl pkeyutl -sign -rawin -inkey D:/TBuild/VgramPrivate/root-private.pem \
  -in manifest.min.json -out manifest.sig
openssl pkeyutl -verify -rawin -pubin -inkey root-public.pem \
  -in manifest.min.json -sigfile manifest.sig
```

A raiz poderia ser a mesma chave Ed25519 da release (o código só exige que
`root-public.pem` seja Ed25519 e que o `x` da chave de canal sejam 32 bytes),
mas são chaves separadas de propósito: a raiz fica offline e só é usada para
rotacionar ou revogar chaves de release (`revoked`, `manifest_version`
maior é adotado pelo cliente e persistido em `tdata/update-manifest`).

Chave privada nunca entra em log, mensagem ou commit. O `x` do manifesto é
a pública raw em base64url:

```bash
openssl pkey -pubin -in update-key-public.pem -outform DER | tail -c 32 \
  | base64 -w0 | tr '+/' '-_' | tr -d '='
```

## Verificação v1 (RSA)

O AyuGram tinha desativado o caminho v2 no cliente
(`if (false && Updates::IsV2UpdateFile(...))`, commit 672d071abf); o Vgram
reativou. O Packer com `-channel stable -local-key` só emite v2 e não toca
nas chaves RSA. Mas um pacote v2 inválido ainda cai no caminho v1, que
aceita qualquer arquivo assinado pela RSA de `UpdatesPublicKey`
(`config.h`). Como essa era a chave pública do Telegram, ela foi trocada por
uma RSA 1024 própria do Vgram (a mesma em `_other/packer.cpp`), com a privada
em `D:\TBuild\VgramPrivate\rsa-v1-private.pem`. O Packer inclui
`_other/packer_private.h` (gitignored); o arquivo local é só um
`#include "D:/TBuild/VgramPrivate/packer_private.h"`. O v1 não é usado
para publicar, existe para que nenhuma chave de terceiros valide no Vgram.
`UpdatesPublicBetaKey` (alpha/beta v1) continua a do Telegram e é inerte sem
`cAlphaVersion()`.

## Servidor (prefixo)

`kVgramUpdatePrefix` em `SourceFiles/storage/localstorage.cpp`:
`https://github.com/acervohacker101/Vgram/releases/download/updates/`, uma
release fixa de tag `updates` cujos assets (`current6`, `current`,
`td-update-win-x64-<versão>`) são substituídos a cada publicação. O GitHub
redireciona (302 https) para `objects.githubusercontent.com`; o cliente segue
com `NoLessSafeRedirectPolicy` e usa `Range`. Alternativas: GitHub Pages
(limite de 100 MB por arquivo) ou domínio próprio (Cloudflare R2 etc.). Para
trocar, basta a constante.

O `autoupdate_url_prefix` enviado pela config do DC do Telegram é ignorado
(`writeAutoupdatePrefix` só migra um `tdata/prefix` legado do AyuGram). Um
`tdata/prefix` não vazio sobrescreve o padrão, para testes locais.

Link de fallback quando o updater está desativado
(`UpdateApplication`): `https://github.com/acervohacker101/Vgram/releases`.

## Publicar

Pré-requisito: `out\Release` com `Vgram.exe`, `Updater.exe`, `Packer.exe`
(`DESKTOP_APP_DISABLE_AUTOUPDATE=OFF`, `TDESKTOP_BUILD_PACKER=ON`, ver
`vgram_release.bat`).

```bat
Telegram\build\vgram_publish.bat [-dry] [-version N] [-out DIR]
```

Roda `Packer.exe -version <AppVersion> -path Vgram.exe -path Updater.exe
-path modules\x64\d3d\d3dcompiler_47.dll -target win64 -channel stable
-keys-loc Telegram\Resources\update -local-key <pem> -local-key-id
vg-rl-2026a` dentro de `out\Release`, move `td-update-win-x64-<versão>` para
`out\Release\deploy\updates\`, escreve `current6` e `current` e imprime o
`gh release upload updates ... --clobber`. O Packer verifica o arquivo final
com o mesmo código do cliente antes de gravar. Variáveis:
`VGRAM_UPDATE_KEY`, `VGRAM_UPDATE_KEY_ID`, `VGRAM_RELEASE_PATH`.

Para subir uma nova versão: `set_version.bat`/`build\version` → build
Release → `vgram_release.bat` (instalador) → `vgram_publish.bat` → upload
dos três arquivos. O instalador e o pacote de update saem do mesmo build.

## Teste local

1. `vgram_publish.bat -version 7002010 -out D:\TBuild\vgram-update-test\feed`
   (empacota os binários atuais com versão maior que a instalada).
2. `python -m http.server 8000 --directory D:\TBuild\vgram-update-test\feed`
3. Em `<workdir>\tdata\prefix` escrever `http://127.0.0.1:8000/` (sem
   quebra de linha é opcional, o valor é `trimmed`).
4. Rodar o Vgram Release instalado: `Vgram.exe -workdir <workdir> -debug`
   (`-debug` ignora `cManyInstance`, útil se outro Vgram estiver aberto).
   O checker respeita um intervalo de 8 a 16 h desde a última consulta
   (`cLastUpdateCheck`, gravado mesmo quando a consulta falha). Para forçar
   a consulta já na inicialização, criar antes um arquivo vazio
   `<workdir>\tupdates\td-update-win-x64-<versão>`: `Updater::start`
   consulta sempre que `FindUpdateFile()` encontra algo, e o `Loader`
   descarta um arquivo menor que um chunk antes de baixar. Alternativa pela
   interface: digitar `testupdate` na busca das Configurações
   (`settings_codes.cpp`, zera `cLastUpdateCheck`).
5. Em `<workdir>\log.txt` (ou `DebugLogs\` com `-debug`) esperar
   `Update Info: Loading using HTTP from
   'http://127.0.0.1:8000/td-update-win-x64-7002010'` e o aparecimento de
   `<workdir>\tupdates\temp\ready`. Clicar "Reiniciar": `Updater.exe` grava
   `<workdir>\DebugLogs\<data>_upd.txt` com cada arquivo copiado e relança
   `Vgram.exe -noupdate`.
6. Apagar `tdata\prefix` ao terminar.

Executado em 2026-10-18 com o Release 7.2.9 instalado em
`D:\TBuild\vgram-729-test` e o pacote `td-update-win-x64-7002010` (56 MB a
partir de 245 MB): consulta a `/current6`, download, verificação v2,
extração para `tupdates\temp` com `ready`, e na reinicialização o
`Updater.exe` substituiu `Vgram.exe`, `Updater.exe` e `d3dcompiler_47.dll`
("Update succeed!" em `DebugLogs\<data>_upd.txt`) e relançou
`Vgram.exe -noupdate`. O aviso "failed to clear path tupdates\ready" do
Updater é sobre a pasta legada inexistente, inofensivo.

## Rotação e revogação

Nova chave de release: gerar `update-key-2027a.pem`, adicionar à lista
`keys` com id novo, apontar `channels.stable`/`beta` para ela, incrementar
`manifest_version`, opcionalmente listar a antiga em `revoked`, reassinar
com a raiz e publicar um pacote (o manifesto novo viaja dentro do envelope e
é adotado pelos clientes antigos, pois a raiz é a mesma). Perder a raiz
exige novo build para todos os clientes.
