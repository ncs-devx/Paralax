# Home (painel) — especificação para Windows e Mac

Regra do projeto: igual nos dois sistemas e para Claude e Codex. Windows feito em 16/12/2026 (`Home::` em `src/main.cpp`).

- **Acesso:** botão de casa à esquerda de "+ Nova sessão" (destacado quando a Home está aberta). O app **abre na Home**, mesmo ao restaurar sessões; clicar num cartão ou numa sessão da lista abre o chat; iniciar sessão nova abre o chat dela. Sem ações no painel (nada de aprovar/digitar): o cartão só leva ao chat.
- **Contadores:** Trabalhando, Aguardando (sem aprovação), Pede aprovação, Não vistos.
- **Limites da conta:** um painel para Claude e outro para Codex (5 h e semanal, barra e "reinicia ..."), tomados da primeira sessão daquela IA que tenha dado.
- **Cartão por sessão:** logo da IA, nome, pasta (último nome do caminho), pet (60 px, animado só se trabalha), estado com as cores de novidade (âmbar = terminou, laranja = aprovação, nunca vermelho), barra de contexto (verde ≥ 40 %, âmbar ≥ 15 %, laranja abaixo), 3 últimas linhas da conversa acima do prompt (sem molduras/blocos/braille) e rodapé "há N min · N tarefas · fila N". Colunas pelo espaço (mín. 320 px); rolagem pela roda.
- **Atividade recente** (coluna à direita se largura ≥ 1060 px): terminou, pede aprovação, mensagem entregue, sessão iniciou/encerrou. Só da execução atual (não é salva).
- **Estilo:** fundo muito escuro, linhas finas, cantos em "colchetes" de HUD, número grande em fonte mono, ciano para atividade. Nada pisca.
- **Custo:** redesenha a cada 450 ms só com a Home visível; os pets, a 33 ms, só a área do pet. A prévia vem de uma leitura da tela guardada por saída nova (`Terminal::PreviewLines`).
