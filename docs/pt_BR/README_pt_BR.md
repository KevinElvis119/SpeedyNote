# SpeedyNote

<div align="center">

<img src="https://i.imgur.com/tesbk4U.png" width="200" alt="SpeedyNote Logo">

**Um aplicativo de anotações extremamente rápido e multiplataforma para quem usa caneta stylus**

*Feito para estudantes que precisam de anotações com qualidade de iPad em hardware barato*

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)
[![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20Android%20%7C%20iPadOS-brightgreen)]()
[![Qt](https://img.shields.io/badge/Qt-6.x-41CD52?logo=qt)]()
[![Site](https://img.shields.io/badge/Site-speedynote.org-blue)](https://www.speedynote.org)

<a href="https://flathub.org/en/apps/org.speedynote.SpeedyNote"><img src="https://flathub.org/assets/badges/flathub-badge-i-en.png" alt="Get it on Flathub" height="54"></a>
&nbsp;&nbsp;
<a href="https://hellogithub.com/repository/alpha-liu-01/SpeedyNote"><img src="https://abroad.hellogithub.com/v1/widgets/recommend.svg?rid=e86680d007424ab59d68d5e787ad5c12&claim_uid=e5oCIWstjbEUv9D" alt="Featured｜HelloGitHub" height="54"></a>

[English](../../README.md) • [中文](../zh_Hans/README_zh_Hans.md) • [Português](./README_pt_BR.md)

</div>

---

## Por que o SpeedyNote?

| O problema                                                        | A solução do SpeedyNote                                        |
| ----------------------------------------------------------------- | -------------------------------------------------------------- |
| O OneNote não oferece suporte a anotações em PDF                  | Suporte completo a PDF com renderização rápida                 |
| O Xournal++ fica extremamente lento com PDFs grandes              | Entrada a 360 Hz em um Celeron N4000 (1,1 GHz)                 |
| GoodNotes/Notability custam mais de US$ 10 e exigem iPad          | Gratuito e de código aberto, roda em tablets de US$ 50         |
| A maioria dos aplicativos de notas é só para celular ou só para desktop | A mesma experiência no Windows, Linux, macOS, Android e iPadOS |

---

## Recursos

### Desempenho em primeiro lugar

- **Leitura da caneta a 360 Hz** em hardware modesto (testado: Celeron N4000 @ 1,1 GHz)
- **Abertura instantânea de PDFs** — documentos grandes abrem em segundos, não em minutos
- **Baixo consumo de memória** — C++ nativo, sem o peso do Electron
- **Builds nativos para ARM64** — otimizados para notebooks Snapdragon e Chromebooks Rockchip

### Ferramentas de desenho profissionais

- **Traço sensível à pressão** com as ferramentas Caneta, Marca-texto e Destaque
- **Traços vetoriais** — sempre nítidos em níveis de zoom não extremos
- **Edição em várias camadas** (estilo SAI2) — adicione, exclua, reordene e mescle camadas
- **Borracha por traço** com suporte completo a desfazer/refazer
- **Gestos de toque** — panorâmica com dois dedos, pinça para zoom e rejeição de palma

### Modos de documento

- **Cadernos paginados** — anotações tradicionais página a página (`.snb`)
- **Tela sem limites (Edgeless)** — quadro branco infinito com tiles carregados sob demanda (`.snb`)
- **Fundos em PDF** — anote PDFs com links internos clicáveis
- **Compartilhamento** — pacotes de anotações `.snbx` facilitam o compartilhamento entre plataformas.

### UX pensada para tablet

- **Barras de ação** — botões contextuais aparecem quando você precisa deles
- **Subbarras de ferramentas** — acesso rápido às configurações sem navegar por menus
- **Painel de páginas** — navegação por miniaturas com arrastar para reordenar
- **Sumário do PDF** — clique em entradas do sumário para ir direto às seções

### Recursos avançados

- **OCR de caligrafia** — reconheça anotações manuscritas no próprio dispositivo para busca e seleção de texto (macOS e Linux); suporta alfabetos latinos, chinês, japonês e coreano
- **Objetos de link** — crie links clicáveis para notas markdown, URLs ou posições
- **Notas markdown** — anexe notas de rich text a qualquer página ou posição
- **Edição com várias abas** — trabalhe em vários documentos ao mesmo tempo

---

## Capturas de tela

<!-- TODO: Substituir pelas capturas reais -->

| Anotação em PDF                          | Painel de camadas                          | Miniaturas de páginas                     |
| ---------------------------------------- | ------------------------------------------ | ----------------------------------------- |
| ![PDF](https://i.imgur.com/xgmYhfK.png)  | ![Camadas](https://i.imgur.com/NelpAMv.png) | ![Páginas](https://i.imgur.com/A93UeAT.png) |

| Tela sem limites                             | Barra de ação                              | Subbarra de ferramentas                        |
| -------------------------------------------- | ------------------------------------------ | ---------------------------------------------- |
| ![Edgeless](https://i.imgur.com/wHLeyIj.png) | ![Ação](https://i.imgur.com/wHLeyIj.png)   | ![Subbarra](https://i.imgur.com/VSvZaxA.png)   |

| Objetos de link                                 | Suporte a Markdown                           | Android                                     |
| ----------------------------------------------- | -------------------------------------------- | ------------------------------------------- |
| ![Objetos de link](https://i.imgur.com/QkEw57Y.png) | ![Markdown](https://i.imgur.com/yKVJw5E.png) | ![Android](https://i.imgur.com/rfAJMNF.png) |

---

## Primeiros passos

### Requisitos do sistema

| Plataforma  | Mínimo                     | Recomendado       |
| ----------- | -------------------------- | ----------------- |
| **Windows** | Windows 7 SP1              | Windows 11        |
| **macOS**   | macOS 12                   | macOS 15+         |
| **Linux**   | Ubuntu 22.04 / Fedora 38   | Qualquer um com Qt 6.4+ |
| **Android** | Android 8.0 (API 26)       | Android 13+       |
| **iPadOS**  | iPadOS 16.0                | iPadOS 17+        |

**Hardware:** Qualquer CPU x86_64 ou ARM64. Testado em Intel Core i5 470UM (2010), Celeron N4000, Snapdragon 7c Gen 2, Rockchip RK3399 e Apple M4.

### Instalação

#### Windows / macOS / Linux

Baixe a versão mais recente em **[GitHub Releases](https://github.com/alpha-liu-01/SpeedyNote/releases)** ou no **[site oficial](https://www.speedynote.org)**.

| Plataforma    | Pacote                            |
| ------------- | --------------------------------- |
| Windows       | instalador `.exe`                 |
| macOS         | imagem de disco `.dmg`            |
| Arch Linux    | `yay -S speedynote`               |
| Android       | pacote `.apk`                     |

#### iPadOS

**Opção 1: Sileo** (iPads com jailbreak) — Adicione o repositório APT do SpeedyNote e instale pelo Sileo  
**Opção 2: TrollStore** — Baixe o `.ipa` em [GitHub Releases](https://github.com/alpha-liu-01/SpeedyNote/releases) e instale pelo TrollStore  
**Opção 3: Compilar do código-fonte** — Consulte o [Guia de compilação para iPadOS](../build_docs/IOS_BUILD_GUIDE.md)

> Builds para iPadOS exigem um dispositivo com jailbreak ou o TrollStore. A distribuição pela App Store não está disponível no momento.

---

## Compilando do código-fonte

### Pré-requisitos

| Plataforma | Requisitos                                                                    |
| ---------- | ----------------------------------------------------------------------------- |
| Todas      | CMake 3.16+, compilador C++17                                                 |
| Windows    | MSYS2 com toolchain clang64/clangarm64                                        |
| macOS      | Xcode Command Line Tools, Homebrew                                            |
| Linux      | Pacotes de desenvolvimento do Qt 6.4+, MuPDF (OCR de caligrafia opcional; consulte o guia do Linux) |
| Android    | Docker (consulte o [Guia de compilação para Android](../build_docs/ANDROID_BUILD_GUIDE.md)) |
| iPadOS     | macOS, Xcode 15+, Qt 6.9.3 para iOS (consulte o [Guia de compilação para iPadOS](../build_docs/IOS_BUILD_GUIDE.md)) |

### Compilação rápida

```bash
# Clone o repositório
git clone https://github.com/alpha-liu-01/SpeedyNote.git
cd SpeedyNote

# Build limpo no Windows (pronto para empacotamento)
./compile.ps1

# Build incremental de desenvolvimento no Windows
./compile.ps1 -dirty

# macOS
./compile-mac.sh

# Linux
./compile.sh
# Ou gere os pacotes: ./build-package.sh
```

### Guias detalhados de compilação

- [Guia de compilação para Windows](../build_docs/SpeedyNote_Windows_Build_en.md)
- [Guia de compilação para macOS](../build_docs/SpeedyNote_Darwin_Build_en.md)
- [Guia de compilação para Android](../build_docs/ANDROID_BUILD_GUIDE.md)
- [Guia de compilação para iPadOS](../build_docs/IOS_BUILD_GUIDE.md)

---

## Formatos de arquivo

| Formato | Descrição                     | Uso                                   |
| ------- | ----------------------------- | ------------------------------------- |
| `.snb`  | Pasta de bundle com tiles     | Tela sem limites, projetos grandes    |
| `.snbx` | Bundle compactado (ZIP)       | Compartilhamento, backup              |

**Observação:** o formato legado `.spn` da versão 0.x não é suportado.

---

## Interface de linha de comando (desktop)

O SpeedyNote inclui uma CLI poderosa para operações em lote no Windows e no Linux. Perfeita para scripts, automação e sincronização de anotações entre dispositivos.

### Início rápido

```bash
# Exportar todos os cadernos para PDF
speedynote export-pdf ~/Notes/ -o ~/PDFs/

# Fazer backup dos cadernos em pacotes .snbx
speedynote export-snbx ~/Notes/ -o ~/Backup/

# Importar pacotes .snbx
speedynote import ~/Downloads/*.snbx -d ~/Notes/
```

### Comandos

| Comando       | Descrição                                  |
| ------------- | ------------------------------------------ |
| `export-pdf`  | Exporta cadernos para o formato PDF        |
| `export-snbx` | Exporta cadernos para pacotes `.snbx`      |
| `import`      | Importa pacotes `.snbx` como cadernos      |

### Exportar para PDF

```bash
speedynote export-pdf [OPÇÕES] <entrada>... -o <saída>
```

| Opção                | Descrição                                            |
| -------------------- | ---------------------------------------------------- |
| `-o, --output`       | Arquivo de saída (único) ou diretório (em lote)      |
| `--dpi <N>`          | Resolução da exportação (padrão: 150)                |
| `--pages <INTERVALO>`| Intervalo de páginas, por exemplo "1-10,15,20-25"    |
| `--no-metadata`      | Não preserva os metadados do PDF                     |
| `--no-outline`       | Não preserva os favoritos do PDF                     |
| `--annotations-only` | Exporta somente os traços (fundo em branco)          |
| `--overwrite`        | Sobrescreve arquivos existentes                      |
| `--recursive`        | Procura em diretórios recursivamente                 |
| `--dry-run`          | Pré-visualiza sem criar arquivos                     |

**Exemplos:**

```bash
# Um único caderno para PDF
speedynote export-pdf ~/Notes/Lecture.snb -o ~/Desktop/lecture.pdf

# Todos os cadernos em 300 DPI
speedynote export-pdf ~/Notes/ -o ~/PDFs/ --dpi 300

# Exportar somente as anotações (sem fundo)
speedynote export-pdf ~/Notes/*.snb -o ~/PDFs/ --annotations-only

# Pré-visualizar o que seria exportado
speedynote export-pdf ~/Notes/ -o ~/PDFs/ --dry-run
```

### Exportar para SNBX

```bash
speedynote export-snbx [OPÇÕES] <entrada>... -o <saída>
```

| Opção          | Descrição                                            |
| -------------- | ---------------------------------------------------- |
| `-o, --output` | Arquivo de saída (único) ou diretório (em lote)      |
| `--no-pdf`     | Não incorpora o PDF de origem (arquivos menores)     |
| `--overwrite`  | Sobrescreve arquivos existentes                      |
| `--recursive`  | Procura em diretórios recursivamente                 |
| `--dry-run`    | Pré-visualiza sem criar arquivos                     |

**Exemplos:**

```bash
# Backup com PDFs incorporados
speedynote export-snbx ~/Notes/ -o ~/Backup/

# Backup sem PDFs (menor)
speedynote export-snbx ~/Notes/ -o ~/Backup/ --no-pdf

# Um único caderno
speedynote export-snbx ~/Notes/Project.snb -o ~/Desktop/project.snbx
```

### Importar pacotes SNBX

```bash
speedynote import [OPÇÕES] <entrada>... -d <destino>
```

| Opção              | Descrição                                           |
| ------------------ | --------------------------------------------------- |
| `-d, --dest`       | Diretório de destino dos cadernos                   |
| `--add-to-library` | Adiciona os cadernos importados à linha do tempo do launcher |
| `--overwrite`      | Sobrescreve cadernos existentes                     |
| `--recursive`      | Procura em diretórios recursivamente                |
| `--dry-run`        | Pré-visualiza sem importar                          |

**Exemplos:**

```bash
# Importar pacotes
speedynote import ~/Downloads/*.snbx -d ~/Notes/

# Importar e adicionar à biblioteca (aparece no launcher)
speedynote import ~/Downloads/*.snbx -d ~/Notes/ --add-to-library

# Importar de um diretório
speedynote import ~/Backup/ -d ~/Notes/ --recursive --add-to-library
```

> **Observação:** no Android, os cadernos importados são adicionados automaticamente à biblioteca. No desktop, use `--add-to-library` para que apareçam na linha do tempo do launcher.

### Opções comuns

Estas opções funcionam com todos os comandos:

| Opção           | Descrição                                    |
| --------------- | -------------------------------------------- |
| `--verbose`     | Mostra o progresso detalhado                 |
| `--json`        | Gera os resultados em JSON (para scripts)    |
| `--fail-fast`   | Interrompe no primeiro erro                  |
| `-h, --help`    | Mostra a ajuda do comando                    |
| `-v, --version` | Mostra a versão                              |

### Códigos de saída

| Código | Significado                             |
| ------ | --------------------------------------- |
| 0      | Todas as operações tiveram sucesso      |
| 1      | Alguns arquivos falharam ou foram ignorados |
| 2      | Todos os arquivos falharam              |
| 3      | Argumentos inválidos                    |
| 5      | Cancelado (Ctrl+C)                      |

### Exemplo de script

```bash
#!/bin/bash
# Sincroniza anotações do tablet para o PC via SSH

TABLET="user@tablet:/storage/emulated/0/Notes"
LOCAL="$HOME/Notes"
BACKUP="$HOME/Backup"

# Copia novos arquivos .snbx do tablet
rsync -av "$TABLET/*.snbx" "$BACKUP/incoming/"

# Importa para a biblioteca local
speedynote import "$BACKUP/incoming/" -d "$LOCAL" --json | \
  jq '.status == "success"' && rm "$BACKUP/incoming/"*.snbx

# Exporta as anotações atualizadas como PDF para referência
speedynote export-pdf "$LOCAL" -o "$HOME/PDFs/" --dpi 150
```

---

## Idiomas suportados

O SpeedyNote oferece suporte a vários idiomas:

- English
- 简体中文 (chinês simplificado)
- Español (espanhol) (tradução automática)
- Français (francês) (tradução automática)
- German (alemão) (tradução automática)
- Português do Brasil (tradução automática)

> Contribuições com novos idiomas são bem-vindas!

---

## Contribuindo

Contribuições são bem-vindas! Fique à vontade para:

- Relatar bugs em [GitHub Issues](https://github.com/alpha-liu-01/SpeedyNote/issues)
- Sugerir recursos
- Adicionar traduções
- Enviar pull requests

---

## Licença

O SpeedyNote é licenciado sob a **GNU General Public License v3.0**.

- Livre para usar, modificar e distribuir
- Código-fonte sempre disponível
- Uso comercial permitido (versão da Play Store)
- Trabalhos derivados também devem ser GPL v3

Consulte [LICENSE](../../LICENSE) para mais detalhes.

### Bibliotecas de terceiros

| Biblioteca        | Licença | Uso                     |
| ----------------- | ------- | ----------------------- |
| Qt 6              | LGPL v3 | Interface gráfica       |
| MuPDF             | AGPL v3 | Renderização/exportação de PDF |
| QMarkdownTextEdit | MIT     | Editor de Markdown      |
| miniz             | MIT     | Compressão ZIP          |

---

## Apoie o projeto

Se o SpeedyNote ajuda você, considere:

- [Comprar um café para o desenvolvedor](https://buymeacoffee.com/alphaliu01)
- Dar uma estrela neste repositório
- Comprar a versão Android no Google Play
- Relatar bugs e sugerir melhorias
- [Contribuir com traduções](../TRANSLATION_GUIDE.md)

---

<div align="center">

**Feito para estudantes que merecem ferramentas melhores**

*SpeedyNote v1.x*

</div>
