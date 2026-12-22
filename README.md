# Super Metroid 3DS (fork)

Port nativo de **Super Metroid** para Nintendo 3DS, feito a partir do port de
[tinaut1986/sm-3ds](https://github.com/tinaut1986/sm-3ds), que por sua vez usa a reimplementação em C de
[snesrev/sm](https://github.com/snesrev/sm). Este fork muda a tela de baixo para o visual do próprio jogo (no
estilo de [kyannon/super-metroid-ds](https://github.com/kyannon/super-metroid-ds)), melhora o mapa e traz uma
versão mais leve para o Old 3DS.

**A ROM não vem junto.** Você precisa da sua própria cópia de Super Metroid (Japão/EUA).

*English summary at the end.*

---

## Duas versões

| | New 3DS (`-new`) | Old 3DS (`-old`) |
|---|---|---|
| Para | New 3DS, New 3DS XL, New 2DS XL | Old 3DS, 3DS XL, 2DS (roda também num New) |
| Velocidade | modo rápido de 804 MHz | 268 MHz, como o console original |
| ZL, ZR, C-stick | armas e atalhos nesses botões | não usa (o Old não tem) |
| HUD | na tela de baixo, por padrão | na tela de cima, por padrão (a tela de baixo se redesenha menos) |
| Configurações | `config.ini` | `config-old.ini` |
| Saves e estados | os mesmos arquivos nas duas versões | |

As duas são apps separados no menu HOME (cada uma tem o seu ID): uma não substitui a outra, nem o app do tinaut1986.
A versão Old também grava um registro de desempenho em `debug/sm-log-NN.txt`.

## O que este fork muda

- **Tela de baixo no visual do jogo:** mapa, status, armas e estados com os gráficos e cores do próprio Super
  Metroid.
- **Mapa:** posição da Samus em tempo real, cor das portas, zoom, navegação pelo mapa com os botões quando o jogo
  está pausado, salas fora de retângulo e opção de spoilers.
- **HUD na tela de baixo**, com as armas numa coluna à direita (do tamanho do míssil, fáceis de tocar), ou na tela de
  cima como no original.
- **Estados (save states):** a lista fica na ordem de criação; salvar por cima mantém o lugar e o número.
- **Tela larga (WIDE):** linhas extras em cima e embaixo no PIXEL PERFECT, e pedaços de cenário desenhados onde a sala
  do jogo não tinha nada (só desenho: colisão, mapa e save não mudam).
- **Atualização automática desligada** até o seu repositório ser configurado (veja "Compilar").

O resto (3D, tela larga, controles modernos, RetroAchievements, idiomas) vem do port original: veja
[docs/README-upstream.md](docs/README-upstream.md).

## Instalar

Precisa de um 3DS com custom firmware (Luma3DS) e do FBI para instalar `.cia`.

1. Baixe na página de Releases `SuperMetroid3DS-new.cia` (New 3DS) ou `SuperMetroid3DS-old.cia` (Old 3DS / 2DS) e
   instale com o FBI. Ou copie o `.3dsx` correspondente para `sdmc:/3ds/` e abra pelo Homebrew Launcher.
2. Copie a sua ROM para `sdmc:/3ds/Super Metroid 3DS/` (qualquer nome terminado em `.smc` ou `.sfc`). Só a versão
   **Japão/EUA** é aceita (SHA-1 sem cabeçalho `da957f0d63d14cb441d215462904c4fa8519c613`).
3. O som precisa do firmware DSP do console (`sdmc:/3ds/dspfirm.cdc`); se faltar, o jogo oferece extrair do próprio
   console.

## Compilar

### No GitHub (o "compilador" automático)

O workflow [.github/workflows/build.yml](.github/workflows/build.yml) roda a cada push: gera as duas versões, em
`.3dsx` e `.cia`, e deixa tudo para baixar na aba **Actions** (artefato da execução). Ao criar uma tag `vX.Y.Z`
(por exemplo `v1.1.0`), ele também publica uma Release com os quatro arquivos, e os consoles passam a receber a
atualização por ela (o workflow informa o próprio repositório ao jogo). O último número da versão vai no máximo
até 15 (limite do `.cia`).

Notas para o atualizador do console: `docs/release-notes/vX.Y.Z.md`, criado antes da tag.

### No Windows

1. Instale o [devkitPro](https://devkitpro.org/wiki/Getting_Started) com o grupo `3ds-dev` e, no shell MSYS2 do
   devkitPro, `pacman -S 3ds-curl 3ds-mbedtls 3ds-zlib`.
2. Para gerar os `.cia`, tenha o WSL instalado (o empacotamento usa os programas Linux de `tools/bin`). Sem WSL,
   saem só os `.3dsx`.
3. No PowerShell, na pasta do projeto:

   ```powershell
   .\build-all.ps1 -Version v1.1.0
   ```

   Os arquivos saem em `dist\`. Use `-Repo usuario/repositorio` para ligar o atualizador num build local.

### Com make

```sh
make -j FULL_NATIVE=1 3dsx                    # versão New 3DS
make -j FULL_NATIVE=1 OLD3DS=1 3dsx           # versão Old 3DS
make -j FULL_NATIVE=1 OLD3DS=1 cia            # .cia (Linux; no Windows use build-all.ps1)
```

Nenhuma ROM é necessária para compilar, e nenhuma ROM deve entrar no repositório (o workflow recusa).

## Créditos e licença

- [snesrev](https://github.com/snesrev/sm): a reimplementação em C do jogo (`sm/`, MIT; `sm/LICENSE.txt`).
- [tinaut1986](https://github.com/tinaut1986/sm-3ds): o port para 3DS em que este fork se baseia (MIT).
- [Charles Averill](https://github.com/CharlesAverill/sm-3ds): o esqueleto inicial do port.
- [kyannon/super-metroid-ds](https://github.com/kyannon/super-metroid-ds): a ideia da tela de baixo.
- [rcheevos](https://github.com/RetroAchievements/rcheevos): biblioteca do RetroAchievements (MIT).
- [Super Metroid Redux](https://github.com/ShadowOne333/Super-Metroid-Redux) (ShadowOne333): valores da opção HEAVY
  PHYSICS.

Super Metroid é © Nintendo; este projeto não contém dados do jogo. O código está sob a licença MIT (`LICENSE`), mais
as licenças próprias de `sm/` e `third_party/`.

---

## English summary

A fork of [tinaut1986/sm-3ds](https://github.com/tinaut1986/sm-3ds) (a native 3DS port of Super Metroid on
[snesrev/sm](https://github.com/snesrev/sm)) with a bottom screen in the game's own style, a better map (live
position, door colours, button navigation), save states kept in creation order, and a light **Old 3DS** build
(`make OLD3DS=1`: 268 MHz, no ZL/ZR, HUD on the top screen by default, its own `config-old.ini`, same saves). Both
builds have their own title IDs. The ROM is not included: bring your own Super Metroid (Japan, USA). GitHub Actions
builds both as `.3dsx` and `.cia` on every push and publishes them on `v*` tags; `build-all.ps1` does the same on
Windows (the `.cia` through WSL). The self-updater is off unless a repository is set (`UPDATE_REPO`, which CI fills
in). Licences: MIT, plus those in `sm/` and `third_party/`.
