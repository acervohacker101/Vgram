---
description: Analisar por completo o grupo de destino (ou um chat dado) e gravar o perfil em memory/profile.md
---
1. `get_agent_config`; alvo = $ARGUMENTS se informado, senão `destination.chat_id`.
2. `analyze_chat(chat_id, sample_per_topic: 20, max_topics: 200)`. Se o grupo
   tiver muitos tópicos, complemente com `get_messages(topic_id, limit: 40)`
   nos tópicos mais ativos.
3. Escreva/atualize `memory/profile.md` com:
   - nome, descrição, nº de membros, data da análise;
   - tabela de tópicos: `topic_id | título | para que serve | exemplos de títulos de posts | frequência`;
   - padrão de formatação observado (emojis, negrito, tamanho, hashtags, créditos);
   - tipos de conteúdo que aparecem (notícias, ferramentas, cursos, CVEs, PDFs...);
   - regras de roteamento: "conteúdo do tipo X vai para o tópico Y";
   - o que NÃO aparece no grupo (para não introduzir).
4. Se `memory/style.md` estiver com o modelo padrão, ajuste-o ao estilo observado.
5. Mostre um resumo ao usuário e pergunte se o mapeamento de tópicos está certo.
