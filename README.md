# Paralax

Terminal nativo para Windows com sessões interativas de Codex e Claude Code, cada uma aberta na pasta do projeto escolhido.

- **Home** mostra sessões, atividade, limites das contas e cards personalizados de tokens, fila e tempo estimado de resposta.
- **Editar layout** permite mover, redimensionar e ocultar painéis, botões e cards. Também permite criar atalhos para ações do aplicativo.
- **Conexões** verifica a disponibilidade dos clientes locais. O login acontece dentro de cada cliente.
- **Personagens** permite escolher sprites opcionais. O Boate Neon tem estilos de dança e reações animadas durante a espera.
- **Fila de mensagens** permite que sessões troquem mensagens pelo servidor MCP local do Paralax. A entrega aguarda um prompt disponível.

## Compilação no Windows

Use um compilador C++20, um Windows SDK com suporte a ConPTY, CMake e Ninja. Execute em um prompt configurado para o compilador.

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
.\Paralax.exe
```

Instale a CLI do Codex e a do Claude Code para usar as sessões. O Paralax também procura a CLI incluída no Codex Desktop e pode localizar uma CLI do Claude Code em `tools/claude.exe`.

Para começar, escolha **Nova sessão**, selecione o cliente e indique a pasta do projeto.

## Créditos

O Paralax nativo usa o MiTerminal como base. Os avisos de terceiros incluem [libvterm](vendor/libvterm/LICENSE) e [os sprites adicionais](assets/SPRITES-LICENCAS.md).
