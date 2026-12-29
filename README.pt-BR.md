# Super Metroid 3DS

[English](README.md) · **Português (Brasil)**

Port nativo de **Super Metroid** para Nintendo 3DS. A tela de toque é desenhada no estilo do próprio jogo, com mapa
ao vivo, cor das portas, os equipamentos da Samus e um menu. São duas versões: uma completa para o New 3DS e uma mais
leve para o Old 3DS e o 2DS.

É um fork de [tinaut1986/sm-3ds](https://github.com/tinaut1986/sm-3ds), que roda a
[reimplementação em C do snesrev](https://github.com/snesrev/sm).

**A ROM não vem junto.** Você precisa da sua própria cópia de Super Metroid (Japão / EUA).

<p align="center">
  <img src="docs/screenshots/pt-play-map.png" width="400" alt="Tela de cima ampliada no Landing Site, com o mapa ao vivo e o HUD na tela de baixo">
  <img src="docs/screenshots/pt-play-samus.png" width="400" alt="Uma caverna de Crateria na tela de cima, com os equipamentos da Samus na tela de baixo">
</p>

<sub>Estas imagens foram geradas no PC pelo próprio código do port (tela de baixo) e pelo seu renderizador (tela de
cima), em 2x. Não são fotos de um console.</sub>

---

## Duas versões

| | New 3DS (`-new`) | Old 3DS (`-old`) |
|---|---|---|
| Para | New 3DS, New 3DS XL, New 2DS XL | Old 3DS, 3DS XL, 2DS (roda também num New) |
| CPU | modo de 804 MHz | 268 MHz, como o console original |
| ZL, ZR, C-stick | armas e atalhos | não usa (o Old não tem) |
| HUD por padrão | na tela de baixo | na tela de cima (a tela de baixo se redesenha menos) |
| Configurações | `config.ini` | `config-old.ini` |
| Saves e estados | os mesmos arquivos nas duas versões | |

As duas versões são apps separados no menu HOME, "Super Metroid 3DS New" e "Super Metroid 3DS Old". Cada uma tem o
seu próprio ID, então uma não substitui a outra nem o app do tinaut1986.

## O que este fork traz

- **Tela de baixo no estilo do jogo:** três abas, MAPA, SAMUS e MENU, com os gráficos e as cores do próprio jogo.
- **Mapa:**
  - Posição da Samus em tempo real.
  - Portas coloridas e salas desenhadas no formato real, não só como retângulos.
  - Zoom, e os itens que faltam pegar (todos aparecem com SPOILERS ligado).
  - Rolagem com os botões enquanto o jogo está pausado.
- **HUD na tela de baixo** (ou em cima, como no original). Um layout opcional põe as armas numa coluna à direita, cada
  ícone do tamanho do míssil.
- **Estados salvos** ficam na ordem em que foram criados. Salvar por cima mantém o lugar e o número.
- **Tela ampliada:** linhas extras em cima e embaixo no PIXEL PERFECT. Alguns pedaços de cenário são desenhados onde a
  sala do jogo não tinha nada; é só desenho, e colisão, mapa e saves não mudam.
- **Uma versão leve para o Old 3DS** (veja acima).

O resto vem do port do tinaut1986: 3D estereoscópico com profundidade por camada, a vista ampliada de 400x240,
controles modernos, RetroAchievements e traduções. Veja [docs/README-upstream.md](docs/README-upstream.md) (em
inglês).

| | | |
|:---:|:---:|:---:|
| ![Tela título: rosto da Samus e MENU](docs/screenshots/title-face.png) | ![Lista de estados salvos](docs/screenshots/pt-states.png) | ![Aba MENU](docs/screenshots/pt-menu.png) |
| Tela título | Estados salvos | MENU |

## Baixar

Baixe a versão mais recente na [página de Releases](https://github.com/Nerqs/SM-3ds/releases/latest). Cada Release
traz quatro arquivos:

- `SuperMetroid3DS-new.cia` e `SuperMetroid3DS-new.3dsx`: New 3DS / New 2DS XL.
- `SuperMetroid3DS-old.cia` e `SuperMetroid3DS-old.3dsx`: Old 3DS / 3DS XL / 2DS.

## Instalar

Precisa de um 3DS com custom firmware (Luma3DS) e do FBI para instalar `.cia`.

**Pela câmera:** no FBI, abra Remote Install > Scan QR Code e aponte para o código do seu console. Ele baixa e instala a
versão mais recente.

| New 3DS / New 2DS | Old 3DS / 3DS XL / 2DS |
| :---: | :---: |
| <img src="docs/qr/new.png" width="220" alt="QR code da versão New"> | <img src="docs/qr/old.png" width="220" alt="QR code da versão Old"> |

1. Instale com o FBI o `.cia` do seu console. Ou copie o `.3dsx` para `sdmc:/3ds/` e abra pelo Homebrew Launcher.
2. Copie a sua ROM para esta pasta do cartão SD (se ela não existir, o jogo cria na primeira vez que abrir):

   ```
   sdmc:/3ds/Super Metroid 3DS/
   ```

   - Qualquer nome terminado em `.smc` ou `.sfc` serve.
   - Só a versão **Japão / EUA** é aceita. O SHA-1 dela sem cabeçalho é `da957f0d63d14cb441d215462904c4fa8519c613`.
   - Um cabeçalho de copiadora de 512 bytes é removido automaticamente.
   - ROMs PAL ou modificadas são recusadas, com uma tela de erro que mostra o hash esperado.
3. O som precisa do firmware DSP do console (`sdmc:/3ds/dspfirm.cdc`). Se ele faltar, o jogo oferece extrair do
   próprio console; sem ele, o jogo roda sem som.

Saves, estados salvos e configurações ficam na mesma pasta da ROM.

## Controles

- **Direcional / Circle Pad:** mover.
- **START:** pausa. Com o jogo pausado, os botões rolam o mapa na tela de baixo.
- **Tela de toque:** troca as abas e controla cada uma.
- **Durante a intro:** o START oferece pular, para a estação Ceres ou direto para o planeta Zebes.
- **Dois esquemas,** escolhidos em MENU -> CONTROLES, onde todos os botões podem ser trocados:
  - **MODERNO:** B corre, L mira na diagonal, R + X / Y / B dispara míssil, super míssil ou a arma especial, e Y vira
    a morph ball. No New 3DS, uma arma pode ir no ZL ou no ZR.
  - **CLÁSSICO:** os botões do Super Nintendo.
- **Aba SAMUS:**
  - Toque numa arma para selecionar.
  - Segure um item ou raio por meio segundo para ligar ou desligar sem pausar.
  - Toque no tanque reserva para trocar entre AUTO e MANUAL.

## Opções que vale conhecer

- **MENU -> CONTROLES:** o esquema, os botões, SALTO DE BOMBA AUTO e CORRIDA AUTOMÁTICA.
- **MENU -> JOGO:** A CARGA ATRAI ITENS, FÍSICA PESADA e REDUX.
- **MENU -> TELA:** VISTA ampliada ou original, IMAGEM pixel perfect (o padrão: a escalada estica a imagem de forma desigual) ou escalada, onde fica o HUD e POSIÇÃO DO HUD
  (armas à direita).
- **MENU -> SOM:** volume até 400 %, com níveis separados para música e efeitos.
- **MENU -> GERAL:** idioma, SPOILERS para o mapa e a janela de itens, e atualizações.
- **MENU -> ESTADOS SALVOS:** quantos estados você quiser, cada um com uma imagem.

## Limites conhecidos

- A **versão Old 3DS ainda não foi testada num Old 3DS**. Num New 2DS XL com o modo rápido desligado (268 MHz) ela
  roda a uns 60 quadros por segundo, inclusive na página do mapa, mas isso é só uma aproximação: memória e gráficos
  não são iguais. Relatos de quem tem um Old 3DS são bem-vindos.
- Com a vista ampliada, algumas salas ainda mostram **margens pretas** onde o jogo não tem o que desenhar.
- A atualização automática fica desligada em builds locais. Os builds feitos pelo Actions deste repositório seguem as
  Releases dele.
- É um projeto de fã, **sem ligação com a Nintendo** e sem o apoio dela.

## Compilar

### GitHub Actions

O [.github/workflows/build.yml](.github/workflows/build.yml) roda a cada push e gera as duas versões em `.3dsx` e
`.cia` (salvas como artefato da execução). Uma tag `vX.Y.Z` também publica uma Release com os quatro arquivos, e o
atualizador dos consoles segue essas Releases. O último número da versão pode ser no máximo 15 (limite do `.cia`).

### Windows

1. Instale o [devkitPro](https://devkitpro.org/wiki/Getting_Started) com o grupo `3ds-dev`. Depois, no shell MSYS2 do
   devkitPro, rode `pacman -S 3ds-curl 3ds-mbedtls 3ds-zlib`.
2. Para gerar os `.cia`, instale o WSL: o empacotamento usa os programas Linux de `tools/bin`. Sem WSL, só saem os
   `.3dsx`.
3. No PowerShell, na pasta do projeto:

   ```powershell
   .\build-all.ps1 -Version v1.1.5
   ```

   Os arquivos saem em `dist\`. Acrescente `-Repo usuario/repositorio` para ligar o atualizador num build local.

### make

```sh
make -j FULL_NATIVE=1 3dsx               # versão New 3DS
make -j FULL_NATIVE=1 OLD3DS=1 3dsx      # versão Old 3DS
make -j FULL_NATIVE=1 OLD3DS=1 cia       # .cia (Linux; no Windows use build-all.ps1)
```

Nenhuma ROM é necessária para compilar, e nenhuma pode entrar no repositório (o workflow se recusa a compilar se
encontrar uma).

## Créditos e licenças

- [Nerqs](https://github.com/Nerqs): este fork (a tela de baixo no estilo do jogo, o mapa, a versão Old 3DS).
- [snesrev](https://github.com/snesrev/sm): a reimplementação em C do jogo (`sm/`, MIT, `sm/LICENSE.txt`).
- [tinaut1986](https://github.com/tinaut1986/sm-3ds): o port para 3DS em que este fork se baseia (MIT).
- [Charles Averill](https://github.com/CharlesAverill/sm-3ds): o primeiro esqueleto do port para 3DS.
- [kyannon/super-metroid-ds](https://github.com/kyannon/super-metroid-ds): a ideia do design da tela de baixo.
- [rcheevos](https://github.com/RetroAchievements/rcheevos): a biblioteca do RetroAchievements (MIT).
- [Super Metroid Redux](https://github.com/ShadowOne333/Super-Metroid-Redux) (ShadowOne333): os valores da FÍSICA
  PESADA.

Super Metroid é © Nintendo. Este projeto não contém dados do jogo. O código está sob a licença MIT (`LICENSE`), mais as
licenças de `sm/` e `third_party/`.
