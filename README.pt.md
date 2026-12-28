[English](README.md) | **Português** | [简体中文](README.zh.md)

<img src="tray/icons/wayvibrance.svg" width="96" alt="">

# Way Vibrance

**Digital Vibrance / boost de saturação + ganhos RGB por canal + perfis por
aplicação para Linux no Wayland (KDE Plasma)** — o equivalente ao
[vibrance-gui](https://github.com/x64christ/Vibrance-GU) /
[VibranceGUI](https://vibrancegui.com) do Windows, onde as ferramentas de
driver não existem. Funciona em **qualquer sessão Wayland do KDE Plasma 6**
com composição OpenGL: o ajuste de cor acontece dentro do próprio KWin (o
único compositor dono do display) como um efeito de desktop padrão —
visualmente equivalente à vibrância de driver.

| Janela principal | Editor de perfil | Menu da bandeja |
|---|---|---|
| ![Janela principal](docs/screenshots/app.jpg) | ![Editor de perfil](docs/screenshots/profiles.jpg) | ![Menu da bandeja](docs/screenshots/tray.png) |

## O que você recebe

- Vibrância global (0–200%) + ganhos R/G/B por canal, presets, bandeja + autostart
- **Perfis por aplicação/jogo**: globs `app:` (app_id/WM_CLASS) ou `title:`,
  cada um com vibrância + ganhos próprios, aplicados **por janela** (mesmo
  sem foco) com custo extra de GPU zero
- Hotkey global configurável, seletor de monitor para "só o monitor primário"
- Interface em inglês, português do Brasil e chinês simplificado, conforme o
  idioma do sistema ou a escolha em *Configurações* (a CLI é só em inglês)
- CLI, estado persistente (`kwinrc`) e pegada **só em espaço do usuário: sem
  daemon, sem telemetria** (a única requisição de rede é a verificação de
  atualizações que você dispara no menu ☰ → Verificar atualizações)
- Guia completo, API D-Bus e todos os detalhes: **[docs/FEATURES.pt.md](docs/FEATURES.pt.md)**

## Requisitos

- KDE Plasma 6 (KWin ≥ 6.0), sessão Wayland, composição OpenGL.
- Validado na matriz de contêineres: Arch (KWin 6.8), Fedora 44/45, Debian
  13/14 (testing), Ubuntu 26.04/26.10 — o mesmo fonte, sem pin de versão.

## Instalação

**Pacotes prebuilt**: baixe o artefato da sua distro **e release exatos** na
[última release](https://github.com/Machad3x/way-vibrance/releases) — o
efeito é compilado contra o KWin daquele release (a API de efeitos não tem
promessa binária entre versões):

- RPM `.fc44/.fc45` — Fedora; no Atomic (Silverblue/Kinoite):
  `rpm-ostree install ./way-vibrance-*.rpm`
- `.deb` — Debian 13/14-testing (`~debian13`/`~debian14`) e Ubuntu
  26.04/26.10 (`~ubuntuXX.YY`); instale com `sudo apt install ./…deb`
- `.pkg.tar.zst` — Arch & derivadas (`sudo pacman -U …`)
- Pacotes são fornecidos **apenas para releases ainda suportadas upstream**
  (ex.: Ubuntu 25.04/25.10 saíram da matriz ao chegarem ao EOL).
- Para regenerar tudo localmente: `scripts/package.sh` (matriz podman)

**Ou compile (qualquer distro suportada):**

```
./scripts/build.sh   # checa dependências (instala só o que falta, nunca
                     # atualiza o sistema) → configure → build → install
```

Controle manual: `cmake --build build && sudo cmake --install build`.

Depois faça **logout + login** para o KWin carregar o plugin (binários de
plugin não podem ser trocados a quente). Ative em *Configurações do Sistema
→ Efeitos da Área de Trabalho → Aparência → Way Vibrance* ou apenas rode
`wayvibrance-tray`.

## Desinstalação

`./scripts/uninstall.sh` — faz o hot-unload do efeito na sessão em execução
e remove exatamente o que o `scripts/build.sh` instalou. Usa o manifesto do
build, aceita `--prefix ~/.local` (instalações sem root), `--dry-run` para
prévia; só pede sudo quando é necessário.

A configuração é **mantida** por padrão e seus caminhos são impressos —
adicione `--purge-config` para também remover a seção `[Effect-wayvibrance]`
e seu subgrupo de perfis do `kwinrc` e apagar `wayvibrancerc` + a entrada de
autostart.

Instalou via **pacote**? Use o gerenciador da sua distro:
`pacman -Rns way-vibrance` · `dnf remove way-vibrance` ·
`apt remove way-vibrance` · `rpm-ostree uninstall way-vibrance`.

## Uso

- **Janela**: uma barra lateral com três páginas. *Cor global* tem o controle
  de vibrância e o equilíbrio de vermelho/verde/azul, *Perfis por aplicativo*
  lista os apps com valores próprios (clique em um para editar) e
  *Configurações* reúne o atalho, as opções de início, o seletor de monitor e
  o idioma.
  Arraste o controle, clique em uma marca de porcentagem ou digite o número; o
  pequeno botão circular **↺** aparece quando o valor difere de 100% e
  restaura só ele. Tudo segue o tema claro/escuro do sistema e funciona pelo
  teclado.
- **Menu da bandeja**: ligar/desligar, presets rápidos de vibrância (0–200%,
  de 25 em 25) e início automático. O ícone fica cinza com o efeito desligado.
- **CLI**: `wayvibrance --help` mostra tudo
  (`wayvibrance 1.5`, `toggle`, `rgb …`, `primary …`, `app list|set|del|pause|resume|name|reset|focused`).

## Notas que importam

- O cursor do mouse não é afetado (hardware plane) e ganhos RGB ≠ 100% usam
  o caminho offscreen (um pouco mais pesado, mas ainda barato). A lista
  completa de [limitações](docs/FEATURES.pt.md#limitações-conhecidas) e os
  [detalhes de compatibilidade de versão](docs/FEATURES.pt.md#compatibilidade-de-versão)
  estão na documentação.
- Tudo roda em espaço do usuário: sem daemons, sem telemetria; a única
  requisição de rede é a verificação de atualizações que você dispara
  (menu ☰ → Verificar atualizações); escreve apenas em
  `~/.config/{kwinrc,wayvibrancerc}` —
  [privacidade & pegada](docs/FEATURES.pt.md#privacidade--pegada).
- Segurança frente a anticheats: a correção de cor ocorre no compositor do
  desktop, *depois* de o jogo apresentar seus frames — nenhuma interação
  com o processo do jogo, a mesma categoria da vibrância de driver
  ([detalhes](docs/FEATURES.pt.md#segurança-frente-a-anticheats)).

## Roadmap

Vibrância "de verdade", valores por saída, HDR, backend Vulkan, pacotes
prebuilt/CI, OSD — veja **[docs/ROADMAP.pt.md](docs/ROADMAP.pt.md)**.

## Estado

Funcional e em uso diário; release atual **v0.6.8** — hardening pós-release e conclusão da linha de
hardening: confiança D-Bus ancorada no PID do compositor e revalidada a cada
troca de dono, tetos de string em todos os pontos de entrada incluindo as
identidades de janela, tray totalmente assíncrono e à prova de congelamento,
matching de glob orçado com teste fuzz versionado no CI, tentativas de
compilação de shader e cache limitados com backoff exponencial, persistência
atômica dos perfis restrita ao próprio grupo do efeito no kwinrc, setters
D-Bus com limite de taxa, observação do arquivo de config para edições externas e
desinstalador à prova de manifesto adulterado e de symlinks. A bandeja agora
traz uma barra lateral com páginas separadas, cartões derivados do tema, um
controle de vibrância que mostra a faixa de cores, botões de reset por valor e
chaves que seguem a paleta. O CLI é
distribuído e instalado como `wayvibrance`; configs, perfis por app e hotkeys
existentes são preservados. Permanecem o suporte multi-distro de build
(Arch/Fedora/Debian/Ubuntu, sem nunca atualizar o sistema), os **pacotes
prebuilt** por release compilados e verificados por instalação em matrizes de
contêineres (anexados automaticamente pela CI), a seleção real da saída do
monitor primário e a documentação em inglês, português e
chinês.

## Desenvolvimento

Os testes versionados (rodam com `ctest --test-dir build` e no CI) incluem:
`glob_match_test` (fuzz do glob matcher contra a referência congelada da
v0.6.1 e os tetos de orçamento de passos), `config_roundtrip_test` (ida e
volta da serialização dos perfis por app), `dbus_security_test` (verificação
do dono no D-Bus, que recusa em caso de dúvida), `i18n_test` (escolha do
idioma e catálogos completos), além dos testes de widgets, tema, sliders,
chaves e versão.

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build --parallel
sudo cmake --install build
scripts/dev.sh {load|unload|toggle|status}   # hot-load na sessão
scripts/package.sh [fedora|debian|ubuntu|arch]  # prebuilts → dist/
```

As traduções ficam em `tray/translations/*.ts`. Depois de mudar um texto em
`tr()`, rode `cmake --build build --target update_translations` e traduza as
entradas novas.

Docs (inglês é o padrão; português e chinês simplificado no seletor de cada
página):
[recursos & referência](docs/FEATURES.pt.md) ·
[roadmap](docs/ROADMAP.pt.md) ·
[RESEARCH.pt.md](docs/RESEARCH.pt.md) (as descobertas da API do KWin por
trás de cada decisão de projeto).

## Assistência de IA

Este projeto foi **vibe-coded com assistência de IA**: código, pesquisa e
documentação foram gerados e refinados junto com um agente de codificação
(OpenCode), sob direção e revisão do mantenedor. O histórico completo da
colaboração está preservado no git log.

## Licença

GPL-2.0-or-later (compatível com o KWin). Veja [LICENSE](LICENSE).
