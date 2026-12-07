# Vgram: distribuição, instalação e auto-update (estado em 2026-10-18)

Este documento resume o que já está pronto, o que falta para o auto-update
funcionar para os usuários e como publicar as próximas versões. O detalhe
técnico do mecanismo de atualização está em `vgram-autoupdate.md`.

## 1. O que já está pronto

| Item | Estado | Onde |
|---|---|---|
| Build Release 7.2.9 (Vgram.exe, Updater.exe, Packer.exe) | pronto | `D:\TBuild\tdesktop\out\Release` |
| Instalador Windows x64 (Inno Setup) | pronto e testado | `out\Release\deploy\7.2\7.2.9\vgram-setup-win-x64-7.2.9.exe` (58 MB) |
| Versão portátil (zip) | pronta | `out\Release\deploy\7.2\7.2.9\vgram-portable-win-x64-7.2.9.zip` (75 MB) |
| Pacote de update assinado + feed `current6` | prontos | `out\Release\deploy\updates\` |
| Release `v7.2.9` no GitHub (instalador + zip) | publicada | https://github.com/acervohacker101/Vgram/releases/tag/v7.2.9 |
| Release `updates` no GitHub (feed do auto-update) | publicada | https://github.com/acervohacker101/Vgram/releases/tag/updates |
| Código do auto-update com chaves próprias | commitado em `dev` (e7639aea0d) e com push | `Telegram/Resources/update`, `storage/localstorage.cpp` |
| Chaves privadas | fora do repo, com backup | `D:\TBuild\VgramPrivate` e `E:\TBuild\VgramPrivate-backup` |

## 2. Dá para instalar o Vgram hoje? Sim

Em qualquer Windows 10/11 x64:

1. Copie `vgram-setup-win-x64-7.2.9.exe` para a máquina (pendrive, Drive,
   ou baixe da release `v7.2.9` no GitHub estando logado na sua conta,
   pois o repositório é privado).
2. Execute o instalador. O SmartScreen vai mostrar "Editor desconhecido"
   porque o exe não tem assinatura Authenticode: clique em "Mais
   informações" e "Executar assim mesmo". Isso só some com um certificado
   de code signing (pago, ver seção 6).
3. O Vgram instala em `%APPDATA%\Vgram Desktop` (por usuário, sem precisar
   de administrador) e cria atalho no menu Iniciar.

Alternativa sem instalar: descompacte o zip portátil em qualquer pasta e
rode `Vgram.exe`. Os dados ficam na própria pasta (`tdata`).

O que funciona: tudo, inclusive o editor de vídeo com saída WebM e a
conversão de video sticker em emoji (ffmpeg recompilado em 2026-10-18).

O que ainda NÃO funciona: a atualização automática. O app até procura
novas versões, mas recebe 404 (seção 3). Enquanto isso, atualizar é
instalar o novo setup por cima; os dados e a sessão são preservados.

## 3. Por que o auto-update ainda não funciona

O Vgram instalado consulta, sem login nem token:

```
https://github.com/acervohacker101/Vgram/releases/download/updates/current6
```

Esse endereço está compilado no app (`kVgramUpdatePrefix` em
`Telegram/SourceFiles/storage/localstorage.cpp`). Como o repositório
`acervohacker101/Vgram` é PRIVADO, o GitHub responde 404 para qualquer
acesso anônimo, e o cliente não tem como enviar credenciais. Então o feed
precisa estar em um endereço público.

Isso não tem relação com o acesso do Claude ou do `gh`: ambos usam a sua
conta e já conseguem ler e escrever no repo privado.

## 4. Como resolver (escolher UMA opção)

### Opção A: tornar o repositório público (recomendada)

Não exige recompilar nem republicar nada: o 7.2.9 já instalado passa a se
atualizar sozinho na próxima consulta (o app consulta a cada 8 a 16 h, ou
na hora em Configurações > Avançado > Verificar atualizações).

```bash
gh repo edit acervohacker101/Vgram --visibility public --accept-visibility-change-consequences
```

Depois, confirmar que o feed responde 200:

```bash
curl -sIL https://github.com/acervohacker101/Vgram/releases/download/updates/current6 | grep HTTP
```

Observações:
- O Telegram Desktop (e o AyuGram) são GPLv3. Distribuir o Vgram já obriga
  a disponibilizar o código-fonte, então o repo público também cumpre a
  licença.
- Antes de abrir, revise se há algo sensível no histórico do git (tokens,
  api_id/api_hash próprios, dados de clientes). As chaves de update NÃO
  estão no repo (só a pública).

### Opção B: repositório público separado só para o feed

Mantém o código privado. Criar, por exemplo, `acervohacker101/Vgram-updates`
(público, pode ficar vazio) e usar a release `updates` dele como host.
Exige trocar o endereço compilado e republicar:

1. Em `Telegram/SourceFiles/storage/localstorage.cpp`, trocar
   `kVgramUpdatePrefix` para
   `https://github.com/acervohacker101/Vgram-updates/releases/download/updates/`.
   Opcionalmente trocar também o link de fallback em
   `core/update_checker.cpp` (`https://github.com/acervohacker101/Vgram/releases`).
2. Subir a versão em `Telegram/build/version` (ex.: 7.2.9 -> 7.2.10,
   `AppVersion` 7002010) com `Telegram\build\set_version.bat`.
3. Build Release + instalador: `Telegram\build\vgram_release.bat`.
4. Pacote de update: `Telegram\build\vgram_publish.bat`.
5. Publicar no repo novo:
   ```bash
   gh release create updates --repo acervohacker101/Vgram-updates --prerelease --title "Vgram updates feed" --notes "feed" out\Release\deploy\updates\current6 out\Release\deploy\updates\current out\Release\deploy\updates\td-update-win-x64-7002010
   ```
6. Instalar o novo setup nas máquinas (a última vez manual; dali em diante
   o auto-update funciona).

### Opção C: outro host (GitHub Pages, Cloudflare R2, VPS)

Mesmos passos da opção B, com o prefixo apontando para o host escolhido.
Requisitos do host: HTTPS, arquivos estáticos, suporte a `Range` (download
em partes) e redirecionamentos só para HTTPS. GitHub Pages limita arquivos
a 100 MB (o pacote de update tem 56 MB, cabe).

## 5. Como publicar uma versão nova (ciclo normal)

Pré-requisitos já atendidos: VS 2022 BuildTools, Inno Setup, `gh` logado,
`D:\TBuild\VgramPrivate` presente.

1. Código pronto no branch `dev`, commit feito.
2. Subir a versão: `Telegram\build\set_version.bat 7.2.10` (ou editar
   `Telegram/build/version`). A versão nova tem de ser maior que a
   instalada nos clientes, senão eles não atualizam.
3. `Telegram\build\vgram_release.bat`: compila Release (demorado: mais de
   duas horas em 4 núcleos; use no máximo 2 compiladores em paralelo em
   máquinas com 16 GB, senão o `cl.exe` estoura memória), gera o zip
   portátil e o instalador em `out\Release\deploy\<major>\<versão>\`.
4. `Telegram\build\vgram_publish.bat`: assina e gera
   `out\Release\deploy\updates\{current6, current, td-update-win-x64-<AppVersion>}`.
5. Publicar:
   ```bash
   gh release create v7.2.10 --repo acervohacker101/Vgram --latest --title "Vgram Desktop 7.2.10" --notes "..." out\Release\deploy\7.2\7.2.10\vgram-setup-win-x64-7.2.10.exe out\Release\deploy\7.2\7.2.10\vgram-portable-win-x64-7.2.10.zip
   gh release upload updates --repo acervohacker101/Vgram out\Release\deploy\updates\current6 out\Release\deploy\updates\current out\Release\deploy\updates\td-update-win-x64-7002010 --clobber
   ```
   O `--clobber` substitui o `current6` e o `current` antigos na release
   fixa `updates`. Pacotes de versões antigas podem ficar lá ou ser
   apagados.
6. Teste: em um Vgram instalado com a versão anterior, Configurações >
   Avançado > Verificar atualizações. Deve aparecer "Atualizar" e, ao
   reiniciar, o `Updater.exe` troca os arquivos. Log em
   `<pasta de dados>\log.txt` (linhas `Update Info:`).

## 6. Pendências e cuidados

- **Backup das chaves.** `D:\TBuild\VgramPrivate` (cópia em
  `E:\TBuild\VgramPrivate-backup`). Guarde também fora da máquina (pendrive
  ou cofre de senhas). Sem `update-key.pem` não dá para publicar updates; sem
  `root-private.pem` não dá para trocar a chave de release. Perder a raiz
  obriga a recompilar e reinstalar manualmente em todos os clientes.
- **Assinatura Authenticode (opcional).** Remove o aviso do SmartScreen.
  Exige certificado de code signing (OV ou EV) de uma CA; depois,
  `signtool sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 /a Vgram.exe`
  antes de gerar o instalador e assinar também o setup.
- **Updater.exe de versões antigas.** O 7.2.9 publicado já tem o Updater
  correto; versões anteriores do Vgram (sem auto-update) precisam do
  instalador manualmente.
- **Debug e Release no mesmo `out\`.** O `out\` está configurado com
  `DESKTOP_APP_DISABLE_AUTOUPDATE=OFF` e `TDESKTOP_BUILD_PACKER=ON`; o Debug
  continua funcionando. PDBs do Release vão para `E:\TBuild\pdb` porque o
  D: é FAT32 e não comporta arquivos de 4 GB.
- **ffmpeg.** Recompilado com webm muxer e libvpx_vp9; se precisar refazer,
  ver a nota em `DEVELOPMENT_STATUS.md` seção 11 (armadilhas de
  `ORIGINAL_PATH` e `PWD` ao rodar o script do msys2 fora do prepare.py).
