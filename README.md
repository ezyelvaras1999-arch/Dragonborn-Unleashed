# Dragonborn Unleashed

Plugin SKSE único para **Skyrim LE 1.9.32 (SKSE 1.7.3)**: lock-on e auto-aim, movimento direcional e câmara livre (TDM), sensores de ambiente e controlos de combate, num só DLL e num só menu (**KHA-OS**). Sem Papyrus, sem MCM.

Versão: 0.3.0-dev. Licença: GPL-3.0 (ver `LICENSE`).

## Instalar
1. Em *Actions* corra o workflow **Dragonborn Unleashed LE** (ou faça push) e baixe o artefacto `DragonbornUnleashed-instalacao`.
2. Instale o zip no MO2. Plugins: `Keytrace.esp` e `DragonbornUnleashedEnv.esp`.
3. Log: `Documentos\My Games\Skyrim\SKSE\DragonbornUnleashed.log`. Definições: `SKSE\Plugins\DragonbornUnleashed.ini` (secção `[DragonbornUnleashed]`; movimento em `[Movement.*]`).

## Estrutura
- `src/` código: `DragonbornUnleashed.cpp` (plugin), `move/` (módulo de movimento/câmara), `KhaosHost.h` (menu KHA-OS).
- `dist/Data/` ficheiros que entram no pacote (ESP, ini).
- `.github/workflows/build.yml` compila com MSVC e monta o pacote.

## Estado
- O módulo de movimento foi limpo: já não tem menu ImGui, TK Dodge, ponte Theia, Detours nem código de natação/cavalo que não era usado. Natação e cavalo voltam mais tarde, escritos de raiz.
- Motor do lock e da câmara (`CameraMotor`, primeira aba do KHA-OS, aplica-se ao vivo): **Hook** (normal) aplica as escritas do lock e da câmara uma só vez por frame, no fim do update da câmara de 3.ª pessoa; **Thread antiga** escreve de imediato, como antes. Em 1.ª pessoa, a cavalo ou sem o gancho vivo escreve-se sempre de imediato.
- O suporte ao `LockOn.dll` (Simple Lock-On) foi retirado: o lock próprio substitui-o.
- O cavalo usa a câmara do jogo nesta fase.
- Assets externos mantêm os nomes originais: `SoftTargetDot` (widget) e `SoftTarget\LockOnReticle.swf`.

## Capturar teclas no menu

No KHA-OS, carrega numa ação de tecla (por exemplo "Tecla do lock") e prime a tecla, o botão do rato ou o botão do comando. Esc cancela, Tab é ignorado e Retrocesso limpa. Enquanto espera, o jogo ignora o input e aparece um aviso com o tema do KHA-OS; a etiqueta da ação mostra a tecla atual. No `.ini` o teclado é o código DIK, o rato é 256 mais o botão e o comando é 512 mais o botão do jogo (ver comentários do `.ini`).

## Arco (zip C)

- Corrigido o balanco lateral da camera ao mirar com arco no motor Hook: a thread de 1 ms agora le o valor pendente (ainda por escrever no frame) em vez do valor real, por isso as correcoes acumulam e o erro encolhe entre frames.
- O encaixe ao puxar o arco e mais suave e ajustavel (`LockBowSnapMs`, `LockBowSnapSpeed`, `LockBowSnapSmooth`, `LockBowSmooth`, `LockBowSpeed`).
- O lock nao larga a meio do puxao por distancia: `LockBowRangeMult` (por omissao 2.0).
- `ArrowGravityZero=1`: flechas e virotes sem gravidade; o log regista (`arrow:` e `shot:`) a velocidade e o tempo de puxao de cada disparo para medir a potencia.
- `AimGroundMargin=20`: a mira nunca fica abaixo dos pes do alvo.

## Flechas e suavidade (zip D)

- Corrigido o ajuste das flechas (o zip C procurava o registo do projetil com o tipo de formulario errado, por isso nunca atuava). Agora a gravidade vai a 0 e a velocidade/alcance usam `ArrowSpeedMult` / `ArrowRangeMult` (1.0 = vanilla; no KHA-OS). O log diz `arrow:` com os valores originais do jogo, ou o motivo se falhar.
- A previsao de mira usa a velocidade real da flecha.
- `AimSmoothTarget=1`: a posicao do alvo e extrapolada entre frames e a velocidade e medida pelo tempo real, filtrada (~100 ms).
- `LockBowAccel=900`: com o arco puxado limita a variacao da velocidade do corpo/camera (graus/s2). O log mostra `bowsmooth:` (velocidade do corpo, velocidade do alvo, erro) a cada 100 ms.

## Soft target e arco (zip E)

- `SoftSelect` (primeira aba do KHA-OS): 0 intencao (cone), 1 circulo (o mais perto, 360 graus), 2 misto (omissao: o mais perto, com preferencia ligeira pelo lado da intencao). Substitui o antigo `Shape`.
- `LockBowFollow=18`: com o arco puxado o corpo segue o alvo com um seguidor criticamente amortecido (velocidade continua), para nao tremer com alvos que se movem na lateral. 0 = comportamento do zip D.

## Mira calma com alvo em movimento (zip F)

- `LeadSmoothMs=250`: o avanco da previsao (mira - posicao do alvo) e filtrado a parte; o ruido da velocidade do alvo deixa de chegar ao corpo e a camara.
- `AimTolerance=1.0`: o ponto de mira so se mexe quando se afasta mais do que esta tolerancia (graus); 0 desliga.
- `DotAtAim=0`: com 1 o dot desenha-se no ponto de mira previsto em vez de no corpo do alvo.
- Log: linhas `lead:` (avanco bruto, filtrado, tolerancia absorvida) enquanto o arco/magia esta a ser usado.

## Behavior - procura so de leitura (zip G)

- `BehaviorScan=1` (ini): 8 s depois do arranque, numa thread de prioridade baixa, procura no `TESV.exe` (em memoria) as strings `0_master`, `Behaviors`, `.hkx`, `hk_2010`, os pontos do codigo que as usam e as vtables (RTTI) das classes Havok/behavior. Escreve linhas `behavior-scan:` no log. Nao altera nada no jogo e nao faz hooks.
- Serve para eu localizar o carregamento do behavior sem depurador; a injecao so entra depois, noutro zip.

## Behavior - leitura das funcoes e desvio de registo (zip H)

- O scan escreve tambem o texto completo das strings `behavior`/`master`/`hkx`, os primeiros 256 bytes das funcoes `004333E0`, `0055ED60` e `01023580`, as chamadas que fazem e quem as chama.
- `BehaviorTrace=1`: um desvio minimo (so regista; nao altera argumentos, registos nem retorno) em `004333E0` e `0055ED60`. Linhas `behavior-trace:` com o retorno, `ecx` e os 4 primeiros argumentos (com o texto, se forem strings). No maximo 70 linhas por funcao. Se a funcao nao comecar como esperado, nao instala nada. 0 desliga.

## Behavior - construtoras e trace pela vtable (zip I)

- O trace por desvio das duas funcoes do zip H nao foi chamado ao carregar um save (nao carregam behaviors): `BehaviorTrace` passa a 0 por omissao.
- O scan procura agora quem usa `hk_2010.2.0-r1`, `strPlayerCharacterBehavior1stPGraph`, `behaviorFilenames`, `behaviorPath` e `Behaviors` (codigo e ponteiros em dados) e as funcoes que escrevem as vtables de `hkbBehaviorGraph`, `hkbCharacter`, `hkbBehaviorGraphData` e `hkbCharacterData` (construtoras provaveis).
- `BehaviorVtable=1`: troca, nas vtables dessas 4 classes, os ponteiros das funcoes por um desvio que so regista (2 primeiras chamadas de cada slot com `this` e retorno, mais um resumo de chamadas a cada 5 s) e continua com a funcao original. Nao altera o codigo das funcoes. Linhas `vtable-trace:` no log. 0 desliga.

## Behavior - estrutura das classes e mapa dos grafos (zip J, so leitura)
- O scan despeja agora a reflexao Havok guardada no `TESV.exe` (linhas `behavior-scan: reflection:`): nomes, tipos e offsets dos campos de `hkbBehaviorGraph`, `hkbBehaviorGraphData`, `hkbBehaviorGraphStringData`, `hkbStateMachine` (+ StateInfo/TransitionInfo), `hkbClipGenerator`, `hkbCharacter`, `hkbCharacterData`.
- Mapa dos grafos vivos (linhas `graph:` e `tree:`): usa as instancias de `hkbBehaviorGraph` apanhadas pelo trace da vtable; escreve nome, eventos, variaveis e a arvore de geradores/maquinas de estado (so leitura, depois de carregar um save).
- Com `BehaviorVtable=1` instala tambem um trace so de registo nas construtoras `00BD62E0` (hkbBehaviorGraphData) e `00BFEF10` (hkbCharacterData); linhas `behavior-trace: ctor`. Se o inicio da funcao nao for o esperado, nao instala.
- Nenhuma chave nova no ini. Limite do log do scan subiu para 1500 linhas.

## Behavior - correcao da reflexao e carregador (zip K, so leitura)
- A reflexao Havok usa nomes de campos sem `m_` (`name`, `rootGenerator`...): corrigida a deteccao do tamanho da entrada e os nomes procurados. Passa a despejar tambem bytes brutos de 3 classes para confirmar o formato.
- Despeja a funcao `00DFA120` (a que cria `hkbBehaviorGraphData`, provavel carregador de behaviors) e a que contem `00BD43C2` (cria `hkbCharacterData`), com os seus chamadores.
- O trace das construtoras (zip J) ficou desligado: ja sabemos quem as chama.

## Behavior - leitura de variaveis dos grafos (zip L, so leitura)
- Guarda ate 48 instancias de grafos (antes 12) e lista os nomes (`graph: captured`).
- A cada 0,4 s (30 s apos o arranque, ate ~20 min) le variaveis dos grafos (`SpeedSampled`, `Direction`, `IsSneaking`, `bSprintOK`, `IsDodging`, `DodgeID`, `DodgeSpeed`...) e escreve so as mudancas (`behavior-watch:`). Se o grafo tem `IsPlayer`/`iIsPlayer`, so regista o do jogador. Limite 500 linhas.
- Despeja tambem as outras 4 funcoes que usam a versao Havok (00D69C90, 00DCB860, 00DFBF10, 00E771C0) com chamadores, para achar o carregador de behaviors.
- Sem chaves novas no ini (usa `BehaviorScan`).

## Velocidade por marcha e salto (zip N)
- `SpeedWalk`/`SpeedRun`/`SpeedSprint`/`SpeedSneak`/`SpeedSwim` + `SpeedPercent` (geral): % do valor do jogo, so para o jogador, por `SpeedMult` (valor do actor 30). A marcha vem dos estados do jogador (jogador + 0x68: 0x40 correr, 0x80 andar, 0x100 sprint, 0x200 sneak, 0x400 nadar); verifica-se no log (`movement-values: gait flags`). Valor original reposto ao voltar a 100 e antes de gravar o save.
- `JumpHeightMult`: multiplicador de `fJumpHeightMin` (endereco 01B16214, verificado pelo nome). Combina com o bonus de obstaculos (`ObstacleJumpBonus`). `JumpMoveMult`: multiplicador de `fJumpMoveMult` (01B16244). Removido `PlayerJumpBonus` (o valor do actor JumpingBonus nao tem efeito no jogo).
- Diagnostico (so leitura): `behavior-watch: diag` mostra onde estao os valores das variaveis do grafo (conjunto vivo e inicial) e o valor de `IsPlayer`. Captura ate 96 grafos.
