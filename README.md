# Switch Na Mão Ports

**Cliente nativo de Nintendo Switch (Atmosphère) em C para o catálogo de ports no Gofile (`gofile.io/d/u743J0`)**, com **HUD gráfico 720p inspirado no Gofile**, atualização automática do token dinâmico (`wt.obf.js` via Duktape embutido), download em streaming com retomada e extração inteligente direto para o cartão SD.

---

## Recursos

- **HUD Gráfico 720p Estilo Gofile:**
  - Interface nativa 1280×720 renderizada diretamente no framebuffer do Switch usando a fonte do sistema (`PlSharedFontType_Standard`), tema Dark Navy (`#0F172A`), logo circular **Switch Na Mão** na sidebar, datas e tamanhos de cada arquivo, alerta visual para arquivos `>4GB FAT32` e modais de progresso em tempo real.
- **Zero Configuração & Auto-Atualização do Token `X-Website-Token` (`wt`):**
  - Pré-configurado com a pasta `gofile.io/d/u743J0` (com navegação completa em subpastas).
  - Embute o motor JavaScript **Duktape** para baixar e executar o `https://gofile.io/js/wt.obf.js` oficial do Gofile diretamente no Switch — se o Gofile trocar o salt ou a ofuscação, o app atualiza automaticamente ao detectar `401`.
  - Sincroniza automaticamente o offset de relógio usando o header HTTP `Date:` do servidor (funciona mesmo em Switch/emuMMC com data/hora dessincronizada).
  - Salva o `accountToken` em cache (`sdmc:/switch/SwitchNaMaoPorts/token.cache`) para evitar rate limit (`429`).
- **Download em Streaming com Retomada:**
  - Grava direto no SD com buffer de 256 KB (`.part`), retomando de onde parou caso o Wi-Fi oscile ou você cancele com `B`.
  - Validação prévia de espaço livre no SD e limite de 4 GB do FAT32.
- **Filtros e Ordenação (`ZL`):** alterne entre **Recentes** (recém-adicionados no topo), **Nome (A-Z)**, **Maior tamanho** e **Menor tamanho**.
- **Badges `Instalado` e `Nova versão!` + Gerenciador/Desinstalador (`-`):**
  - Registra cada port instalado em `sdmc:/switch/SwitchNaMaoPorts/installed.json`, marcando automaticamente itens **Instalados** e destacando **`Nova versão!`** quando o Gofile receber atualização (data mais nova ou tamanho diferente).
  - Aperte **`-`** para abrir o **Gerenciador de Ports Instalados** e desinstalar completamente qualquer jogo (remove o ícone da Home + todos os arquivos extraídos do SD).
- **Proteção de `.ini` / `.sav` (`Y`):** ativada por padrão — ao atualizar um port já instalado, não sobrescreve `.ini`, `.sav`, `.toml`, `.cfg` nem `.json` existentes.
- **Verificação Real de Espaço Descomprimido:** soma o tamanho descomprimido real de todos os arquivos dentro do `.zip`/`.rar` (+10% de margem) antes de começar a extrair.
- **Auto-Update via GitHub Releases (`ZR`):** verifica automaticamente novas versões em `ryusarto/SWITCHNAMAO` e atualiza o próprio `.nro` com 1 clique.
- **Instalação Automática Direto na Home do Switch (`.zip`, `.rar`, `.nsp`, `.nro`):**
  - **Suporte nativo a `.zip` e `.rar` (RAR3/RAR4/RAR5 via UnRAR 7.3.3 com NEON CRC32/AES):** ambos passam pela mesma análise inteligente de wrapper — se o arquivo vier dentro de uma pasta envoltório (ex.: `Pokemon Alpha Sapphire/switch/...` ou `NomeDoPort/retroarch/...`), remove automaticamente o envoltório e extrai direto na raiz `sdmc:/`.
  - **Forwarder automático para `.nro`:** quando o pacote instala um `.nro`, lê nome/autor/ícone do `.nro` e cria/instala o ícone direto no **menu HOME do Switch** usando `splCrypto` + `nx-hbloader` embutido em `romfs:/hbl/` + `ncm` + `ns` (baseado em `sphaira` / `OQB-updater`, sem precisar de `prod.keys`).
  - **Instalador nativo de `.nsp`:** quando o pacote traz um `.nsp` (dentro do `.zip` ou direto no Gofile), instala os NCAs + ticket (`.tik`/`.cert`) + CNMT diretamente no cartão SD e registra no **menu HOME do Switch** via `ncm` + `es` + `ns` (removendo o `.nsp` temporário depois).
  - **Créditos:** módulo de forwarder e `nx-hbloader` baseados nos projetos open-source `sphaira` (GPLv3), `OQB-updater` e `PortNX`.

---

## Instalação no Switch

1. Copie `SwitchNaMaoPorts.nro` para:
   ```
   sdmc:/switch/SwitchNaMaoPorts/SwitchNaMaoPorts.nro
   ```
2. Abra o Homebrew Menu em **Full RAM (Title Override)** segurando **`R`** ao iniciar qualquer jogo.
3. Execute **Switch Na Mão Ports**.

---

## Controles

| Botão | Ação |
| :--- | :--- |
| `Cima / Baixo` | Navegar pelos arquivos e pastas |
| `L / R` | Pular 10 itens |
| `A` | Abrir pasta ou baixar/instalar port direto na Home |
| `B` | Voltar pasta anterior (ou cancelar download em andamento) |
| `ZL` | Alternar ordenação (`Recentes` / `Nome (A-Z)` / `Maior` / `Menor`) |
| `-` (Minus) | Abrir **Gerenciador de Ports Instalados** (desinstalar por completo Home + SD) |
| `X` | Atualizar listagem do Gofile |
| `Y` | Alternar proteção de `.ini`/`.sav`/`.toml`/`.cfg`/`.json` |
| `ZR` | Verificar / instalar **Auto-Update** do Switch Na Mão Ports via GitHub Releases |
| `+` | Sair |

---

## Compilando do Código-Fonte

Requer **devkitPro** (`devkitA64`, `libnx`, `switch-tools`, `switch-curl`, `switch-jansson`, `switch-minizip`, `switch-zlib`, `switch-mbedtls`):

```bash
make -j$(nproc)
```
