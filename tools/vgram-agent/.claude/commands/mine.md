---
description: Minerar o conteúdo novo das origens configuradas e publicar no grupo de destino
---
Execute o fluxo padrão descrito em CLAUDE.md ("Fluxo padrão (/mine)").

Argumentos opcionais: $ARGUMENTS
- vazio: todas as origens com conteúdo novo;
- `dry-run`: faça tudo, mas em vez de publicar liste o que publicaria (tópico,
  texto final, ids de origem) e NÃO chame mark_mined;
- um nome/id de chat: só essa origem;
- `limit N`: no máximo N posts.

Ao terminar, mostre o resumo: origens lidas, posts por tópico, itens
descartados e por quê (resumido), cursores salvos.
