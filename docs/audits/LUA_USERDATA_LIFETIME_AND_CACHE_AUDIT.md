# Auditoria de Lifetime e Identidade de Userdata Lua + Cache Experimental

- **Data:** 2026-12-16 (cache revalidado em 2026-12-17)
- **Repositório:** `Mateuzkl/forgottenserver-downgrade-1.8-8.60`
- **Commit base (`main`):** `29753491` (fases 1, 2 e 6). #357, #358 e #359 foram integrados por squash: `c9b9e429`, `273a01fa` e `66271bd8`. O #360 foi revalidado sobre `66271bd8` (head `c013d89a` e seguintes).
- **Ambiente:** Ubuntu 24.04 / WSL2 (`6.18.58.1-microsoft-standard-WSL2`, 8 CPUs, 7,7 GiB), GCC 13.3.0, C++23 com `-Wall -Wextra -pedantic -Werror`, Ninja, ccache, **Lua 5.5.0 com `tools/patches/lua-5.5.0-write-barrier.patch`** (verificado pelo teste de write barrier do `build.sh`), MySQL 8.0.46 descartável via socket Unix.
- **Pull requests:**
  | Fase | Branch | PR |
  |---|---|---|
  | 1 — identidade/lifetime de criaturas | `fix/lua-creature-userdata-lifetime` | #357 |
  | 2 — finalizador e handles liberados de itens | `fix/lua-item-userdata-finalizer` | #358 |
  | 6 — validação do relogin com save pendente | `test/relogin-pending-save-validation` | #359 |
  | 3 — cache experimental de userdata de criatura | `perf/lua-creature-userdata-cache` | #360 |

---

## 1. Resumo

| # | Problema | Impacto | Status |
|---|---|---|---|
| 1 | Userdata de criatura sem token de lifetime → validação por endereço (ABA) | Handle antigo (global, tabela, closure, argumento de `addEvent`) opera sobre **outra** criatura alocada no mesmo endereço | Corrigido (#357) |
| 2 | `__eq` de criatura comparava endereços / `nil == nil` | Handle antigo igual a criatura nova no mesmo endereço; duas criaturas mortas diferentes "iguais"; criatura igual a Item no endereço liberado | Corrigido (#357) |
| 3 | Slot da pilha Lua vazado quando `lua_getiuservalue` retorna `LUA_TNONE` | Crescimento da pilha | Corrigido (#357) |
| 4 | 4 scripts guardavam userdata de criatura através do tempo | Cura/teleporte/remoção na criatura errada (antes da correção) | Corrigido (#357) |
| 5 | `luaItemGC` destruía o `shared_ptr` sem reconstruir | Use-after-free e liberação dupla da referência | Corrigido (#358) |
| 6 | `getThing` desreferenciava `shared_ptr` vazio de Container/Teleport | **Segfault** num simples `container == outro` em script | Corrigido (#358) |
| 7 | INSERT do WAL (`player_save_async_pending`, FK → `players`) roda no dispatcher | Thread do jogo congela enquanto a linha do jogador está travada (até 30 s, depois quarentena) | **Documentado, não corrigido** (§6) |
| 8 | `OfflinePlayer` tem tag de tipo `LuaData_Unknown` | Métodos de `OfflinePlayer` retornam nil (`promote.lua` offline) | Pré-existente, fora do escopo (§8) |
| 9 | Com o cache, `addEvent` gravava o ID da criatura agendada no uv 2 de um userdata **compartilhado** | Outro callback (com `debug`) podia trocar qual criatura o timer receberia | Corrigido (#360, §5.1) |
| 10 | `Creature.remove(x)` aceitava qualquer userdata e escrevia `nullptr` nele; o `__gc` de criatura confiava só na metatable | Escrita em userdata de outro tipo (ou além de um bloco menor) a partir de Lua | Corrigido (#357) |

Nenhuma alteração de protocolo 8.60, gameplay, DLL ou client. Nenhum `reload` usado.

---

## 2. Fase 1 — Identidade e lifetime de userdata de criatura

### 2.1 Bug original

Um userdata de criatura é `T*` cru + user value 1 com um token (`std::weak_ptr<Creature>`). O token só era criado em `setCreatureMetatable()`. A maioria dos caminhos C++ → Lua faz:

```cpp
Lua::pushUserdata<Player>(L, player);
Lua::setMetatable(L, -1, "Player");   // não cria o token
```

(events.cpp, npc.cpp, actions.cpp, movement.cpp, talkaction.cpp, weapons.cpp, creatureevent.cpp, combat.cpp, monster.cpp, store_service.cpp, echo_raid.cpp, …). Sem token, `getValidatedCreatureUserdata` caía em:

```cpp
if (!rawCreature || !Creature::isAlive(rawCreature) || rawCreature->isRemoved()) return nullptr;
return rawCreature;
```

`Creature::isAlive(p)` só diz que **alguma** criatura vive no endereço `p`. Depois que a criatura original é liberada e outra é alocada no mesmo endereço (o alocador faz isso rotineiramente), o handle antigo passa a operar sobre a nova.

Caminhos atingidos: variáveis globais e tabelas de módulo, upvalues de closures (`addEvent(function() creature:... end)`), argumentos de `addEvent` com `convertUnsafeScripts = false` (o `executeTimerEvent` validava por `getValidatedCreatureUserdata`), e o `__eq`.

Além disso, `setCreatureMetatable` montava o token via `g_game.getCreatureWeakRef(creature)` (busca por ID em `creatureSharedRefs`), que retorna vazio para criaturas ainda não registradas.

### 2.2 Reprodução

`test_lua_creature_identity` constrói jogadores sucessivos **no mesmo armazenamento** (destrutor via `shared_ptr` com deleter que só chama `std::destroy_at`), então o segundo vive exatamente no endereço do primeiro e `Creature::isAlive(endereço)` é verdadeiro.

No `main` (`29753491`), a versão do teste que só usa APIs já existentes falha em 9 casos, entre eles:

```
[FAIL] stale_player_handle_does_not_resolve_to_new_player_at_same_address: check failed: Lua::getUserdata<Player>(L, -1) == nullptr
[FAIL] stale_handle_in_closure_and_table_does_not_reach_replacement: check failed: runString(L, "return auditDelayed()") == "nil"
[FAIL] fresh_handle_to_replacement_works_and_never_equals_stale_handle: check failed: ... (staleHandle == freshHandle) == "false"
[FAIL] relogin_does_not_revive_old_session_handle: check failed: runString(L, "return oldSession:getName()") == "nil"
```

Ou seja: o handle antigo devolve o **novo** jogador.

### 2.3 Correção (`#357`)

- `pushUserdata<T>` cria o token para **todo** tipo derivado de `Creature` (`bindCreatureLifetime`). Nenhum caminho de push pode esquecê-lo; os 135 pushes existentes ficam cobertos sem alteração. `setCreatureMetatable` só cria se faltar (idempotente).
- O token usa `weak_from_this()` — identifica a alocação exata e expira quando o objeto morre, mesmo que o endereço seja reutilizado. Não depende mais do mapa de IDs.
- O token tem metatable própria (`_tfs_creature_lifetime`, `__metatable = false`) cujo `__gc` faz `reset()` (não `destroy_at`): finalizadores repetidos e finalizadores que rodam depois no mesmo ciclo encontram um `weak_ptr` vazio válido. `weak_ptr` vazio não possui nada, então a memória ser liberada pelo Lua sem destrutor não vaza.
- `getValidatedCreatureUserdata` aceita **somente** um token verificado com `luaL_testudata` (protege contra `debug.setuservalue` colocando outro userdata no slot). O fallback para ponteiro cru foi removido.
- `__eq` de criatura compara identidade de posse (`owner_before`): dois handles da mesma criatura continuam iguais mesmo depois da morte; handles de criaturas diferentes nunca são iguais; criatura nunca é igual a não-criatura (antes caía na comparação crua de ponteiros).
- `luaCreatureGC` zera o ponteiro cru e o token (idempotente).
- `creature:remove()` mantém a criatura viva durante os callbacks de logout de `kickPlayer`.
- `lua_getiuservalue` empilha um valor mesmo em `LUA_TNONE`; a validação agora sempre faz o pop.

Não foi introduzido nenhum `shared_ptr` persistente: o token é fraco e o cache (§5) usa valores fracos.

### 2.4 Pontos auditados

| Item | Resultado |
|---|---|
| `pushUserdata` / `setMetatable` / `setCreatureMetatable` | Centralizado em `bindCreatureLifetime` |
| `getUserdata` / `getCreature` / `getPlayer` / `getThing` | Todos passam por `getValidatedCreatureUserdata` para userdata |
| `luaCreatureGC` | Idempotente; sem destruição de objeto ainda alcançável |
| `Creature::isAlive` | Não é mais usado para validar userdata. Restam usos em `game.cpp` (já com `shared_ptr`) e `Lua::getCreature`/`getPlayer` por número (redundantes, inofensivos) |
| `getCreatureWeakRef` | Ainda usado por `Monster::addFriend/addTarget` com criatura viva passada pelo chamador — correto |
| `ScriptEnvironment` | `getCreatureByUID` mantém referências fortes temporárias por callback (`localCreatureRefs`) — adequado |
| `addEvent` / `executeTimerEvent` | Conversão por ID (com `convertUnsafeScripts`) ou validação por token (sem) — ambos seguros agora |
| Events, CreatureEvents, Actions, Movements, Spells, Combat, NPCs | Usam `pushUserdata` → token automático |
| IDs de criatura | Monotônicos por processo (players `0x10000000+`, monsters `0x40000000+`, NPCs `0x80000000+`); relogin gera ID novo. Reuso só por estouro (≈2³⁰ spawns de monstros invadiriam a faixa de NPC) — risco residual, ver §9 |
| Shutdown | `closeState` com handles vivos e mortos coberto por teste (ASan limpo) |

### 2.5 Scripts

Varredura de `addEvent` (244 chamadas, 121 closures) e de tabelas que guardam criaturas:

| Script | Problema | Correção |
|---|---|---|
| `spells_monsters/lisa_heal.lua` | closure usava `creature` capturado 6 s depois | resolve por `Creature(cid)` |
| `spells_monsters/glooth_fairy_healing.lua` | idem, 10 s | idem |
| `spells_monsters/plagueroot_teleport.lua` | `if creature then` (userdata é sempre truthy) 2 s depois | passa o ID e resolve |
| `movements/system/imbuments_instance_portal.lua` | tabela de módulo guardava o userdata do NPC e chamava `npc:remove()` na limpeza da instância | guarda o ID |

Os demais `addEvent` passam `getId()`. `outburst_explode.lua` e `sapling_explode.lua` passam `creature.uid` (que é `nil` em userdata de criatura) — bug funcional pré-existente, não de lifetime.

### 2.6 Testes

`test_lua_creature_identity` — 22 casos (contados em `src/tests/test_lua_creature_identity.cpp`): handle antigo × endereço reutilizado (padrão `setMetatable` e `setCreatureMetatable`), closure e tabela, `__eq`, criaturas mortas diferentes, userdata legado sem token, token forjado, bind idempotente, balanço da pilha, conversões Creature/Player/Monster/`getThing`, criatura removida, relogin, finalizadores repetidos, finalizador Lua posterior no mesmo ciclo, `closeState` com handles pendentes, 200 gerações no mesmo endereço, metatable de token em userdata estrangeiro, token movido entre handles e para um handle antigo no mesmo endereço, token retido aceito por um handle novo que reutiliza a memória do dono coletado (alocador `lua_Alloc` que força o reuso), metatable de criatura em userdata de 1 byte ou sem token e `Creature.remove()` em outro tipo de userdata.

`test_market_delivery` usava um `Player` na pilha sem dono `shared_ptr`; funcionava apenas via o fallback removido. Todo `Player` de jogo tem dono `shared_ptr`.

---

## 3. Fase 2 — Auditoria geral de lifetime

| Tipo | Representação | Finalização | Resultado |
|---|---|---|---|
| Item / Container / Teleport | `shared_ptr<Item>` forte | `luaItemGC` | **Bugs 5 e 6** (abaixo) |
| Tile | `Tile*` + token `weak_ptr<Tile>` (sem metatable) | `luaTileGC` destrói o token e zera o user value | Sem bug comprovado; token não é validado com `luaL_testudata` (só exploraria via `debug.setuservalue`) |
| Party | `Party*` + token com metatable `_tfs_party_lifetime` | `__gc` faz `reset()` | OK |
| House, Condition, KV | `shared_ptr` forte | `luaSharedPtrGC` (`destroy_at` + `construct_at`) | OK |
| Combat | `shared_ptr` forte | `delete`/`__gc`/`__close` fazem `reset()`; todos os métodos verificam nulo | OK |

### 3.1 `luaItemGC` (bug 5)

Fazia `std::destroy_at(ptr)` e deixava o objeto destruído no lugar. O Lua roda finalizadores na ordem inversa da marcação; um `__gc` Lua que roda depois no mesmo ciclo ainda alcança o handle. No `main`:

- finalizador posterior chamou `getId()` e obteve um valor lido de um Item **já liberado** (esperado `nil`);
- `__gc` repetido liberou a referência mais de uma vez (`use_count` abaixo do número real de donos).

Correção: `ptr->reset()`.

### 3.2 `getThing` (bug 6)

`item:remove()` sobre item já removido (ou remoção que falha) faz `itemPtr.reset()`. Para handles Container/Teleport, `getThing` fazia `getSharedPtr<Item>(...)->getContainer()` sem checar nulo. Reprodução no `main`:

```
#0 Lua::getThing(lua_State*, int)
#1 LuaScriptInterface::luaUserdataCompare(lua_State*)
#5 luaV_equalobj
```

Correção: checagem de nulo, como `getItemUserdata` já fazia.

`test_lua_item_userdata_lifetime` — 5 casos; no `main`: segfault + 2 falhas; com a correção: 5/5.

---

## 4. Fase 4 — Cache de itens (não implementado)

Não implementado. Riscos documentados para quando um profiling justificar:

- **split** (`item:split`, mover parte de uma pilha): cria outro objeto; um cache por endereço/ID de item não pode devolver o handle da pilha original para a parte nova.
- **transform** (`item:transform`, `Game::transformItem`): pode **substituir** o objeto (novo `Item` com outro tipo/classe — ex.: Item → Container) mantendo posição; o handle em cache passaria a ter a metatable errada (`Item` vs `Container`/`Teleport`), e a metatable de um userdata compartilhado não pode ser trocada sem afetar todos os detentores.
- **moveTo / merge**: o merge de pilhas destrói um dos objetos; o handle em cache do objeto absorvido precisa expirar (hoje expira porque é `shared_ptr` forte + `isRemoved`). Um cache com handles fortes **prolongaria a vida** de itens removidos, alterando o momento de liberação.
- **remove**: `item:remove()` zera o `shared_ptr` do handle; com cache, isso invalidaria o handle para todos os scripts que o compartilham.
- **Containers**: a metatable depende do tipo dinâmico (`setItemMetatable`); itens dentro de containers mudam de pai sem mudar de objeto — a chave não pode depender da posição.
- **Referências compartilhadas**: o handle de item é forte (`shared_ptr`); diferentemente de criaturas, não há token fraco — um cache com valores fracos ainda exigiria que o handle não fosse a única coisa mantendo o item vivo.

Retomar somente se o profiling mostrar `lua_newuserdatauv`/`pushItem` como gargalo relevante.

---

## 5. Fase 3 — Cache experimental de userdata de criatura

### 5.1 Desenho

Inspirado no Atlas #406, mas sem as suas propriedades perigosas:

| Atlas #406 | Este cache |
|---|---|
| Chave = endereço cru | Chave = ID da criatura, por `lua_State` (tabela no registry com chave light-userdata privada) |
| `shared_ptr` forte guardado no userdata | Nenhuma referência forte nova; o userdata continua `T*` + token fraco |
| Acerto aceito se o endereço bate | Acerto só se o token **não expirou** e o ponteiro do handle é o **endereço da criatura viva** sendo empilhada. Dois objetos vivos nunca dividem endereço, então nem reuso de endereço nem colisão de ID entregam outra criatura |
| (Revisor relatou monstros válidos voltando `nil`) | Entrada morta/invalidada = "stale" → aloca userdata novo; nunca devolve `nil` |

- Valores fracos (`__mode = "v"`): o cache não mantém userdata nem criatura vivos; a entrada some quando o userdata é coletado (antes do finalizador). Crescimento limitado ao número de userdata de criatura vivos no Lua.
- Inserção só quando o userdata recebeu a metatable **canônica** da criatura (`Player`/`Monster`/`Npc`). Um userdata compartilhado nunca tem a metatable trocada (`setMetatable`/`setCreatureMetatable` não retipam um userdata que já tem metatable).
- User values preservados: o token (uv 1) é o mesmo para todos os detentores.
- `addEvent` **não escreve** no userdata: o ID da criatura agendada (gravado em todo `addEvent`, com ou sem `warnUnsafeScripts`/`convertUnsafeScripts`) fica em `LuaTimerEventDesc::creatureIds`, do próprio timer. Antes ele ia para o uv 2 do argumento; com o cache esse userdata é compartilhado, e outro callback (com a biblioteca `debug`) podia trocar qual criatura o timer receberia. Na execução, `Lua::resolveTimerCreatureArgument` usa só o ID gravado pelo timer (ou, sem ID, o próprio handle validado pelo token) e ignora user values. Testes: `add_event_does_not_write_into_a_shared_creature_userdata` e `timer_argument_is_resolved_from_the_recorded_id_only`.
- Todo argumento de criatura de `addEvent` recebe um ID gravado (0 se não nomeia criatura viva), e `Lua::resolveTimerArgument` resolve esse argumento **antes** de olhar a metatable. Antes, o `executeTimerEvent` lia a metatable primeiro: com `debug.setmetatable` aplicado antes do disparo, um handle sem metatable passava sem resolução, e um com a metatable de `Item` era lido por `getSharedPtr<Item>` (confusão de tipo). Testes: `timer_argument_with_a_replaced_metatable_is_resolved_from_the_recorded_id` e `timer_argument_without_a_recorded_id_keeps_its_metatable_path`.
- Uma entrada do cache só tem o ponteiro lido depois que `getCreatureLifetimeToken` prova que é um handle de criatura inteiro (tamanho, serial e token). `debug.getregistry()` alcança a tabela do cache; antes, um userdata menor que um ponteiro colocado ali era lido fora dos limites (ASan: `heap-buffer-overflow`, READ de 8 bytes em `pushCachedCreatureUserdata`). Teste: `foreign_userdata_in_the_cache_table_is_never_read`.
- Finalizadores inalterados (§2.3), idempotentes.
- **Desligado por padrão** (ver §5.6). Contadores de hits/misses/stale/inserts opcionais, também desligados por padrão.

### 5.2 Mudanças de semântica

- `rawequal(a, b)` e uso como **chave de tabela**: dois pushes da mesma criatura viva passam a ser o mesmo objeto enquanto o primeiro não for coletado. É uma melhoria (`t[creature]` passa a funcionar entre callbacks), mas não é garantida — depois de coletado, o próximo push é um userdata novo. `__eq` continua sendo a comparação correta.
- Metatable genérica `"Creature"`: um push que pedisse `setMetatable(..., "Creature")` receberia, num acerto, o userdata com a metatable específica (superconjunto). Nenhum código de produção faz isso (só `test_condition_shared_lifetime`).
- `creature:remove()` zera o ponteiro do handle — agora para todos os detentores do userdata compartilhado. Como a criatura já foi removida, todos eles já a rejeitariam; a única diferença é quando `removeCreature` falha, caso em que os outros detentores também perdem o handle (o próximo push cria um novo).
- Tabela fraca não é limpa entre `lua_State`s; cada estado tem a sua.

### 5.3 Medição (benchmark)

Uma única sessão em `b4ea0d81`. A `main` e o #360 foram medidos em sequência, com a máquina ociosa antes de cada um (load de 1 min < 1,0). É a fonte de todos os números de benchmark do PR.

- **`main`** (`66271bd8`): o mesmo arquivo de benchmark compilado numa árvore sem o cache (macro `TFS_HAS_CREATURE_USERDATA_CACHE` ausente). Os argumentos `cache:0` e `cache:1` executam ali o mesmo código, então a diferença entre essas duas linhas mostra o ruído da medição.
- **#360**: o mesmo binário mede o cache desligado (`cache:0`) e ligado (`cache:1`).
- Build `balanced` (Release, `-O3 -march=native`, sem LTO). O `mimalloc` não estava instalado neste ambiente, então os builds usaram o alocador do sistema. A biblioteca Google Benchmark avisa que foi compilada em Debug; o código medido é Release.
- WSL2, 8 vCPUs. Tick: 5 repetições × ≥ 2 s, mediana. Push isolado: 5 repetições. Todo push miss: 10 repetições.
- Cada tick: `onThink` para todas as criaturas, `onMove` para 20%, `onCombat(attacker, target)` para 10%. Cada chamada empilha o userdata pelo caminho real (`pushUserdata` + `setMetatable`). Um alocador Lua contador mede as alocações por callback.
- O benchmark de tick liga os contadores do cache para reportar a taxa de acerto. Ligados ou desligados, eles não mudam o custo de forma mensurável (veja "Pior caso" abaixo).

**Tempo por tick (µs, mediana)**

| Criaturas | `main` (duas linhas de código idêntico) | #360 cache desligado | #360 cache ligado |
|---|---|---|---|
| 250 | 170 · 180 | 172 | **91,3** |
| 2 000 | 1 507 · 1 502 | 1 495 | **777** |
| 10 000 | 8 367 · 8 383 | 8 406 | **4 947** |

CV ≤ 2,4% em todas as linhas. Com o cache desligado, a diferença para a média das duas execuções da `main` é de −1,7%, −0,6% e +0,4% (250, 2 000 e 10 000 criaturas). Só a linha de 250 cai dentro da faixa observada da `main` (170–180 µs); as de 2 000 e 10 000 ficam ligeiramente fora (1 495 contra 1 502–1 507 µs; 8 406 contra 8 367–8 383 µs). As diferenças são menores que a variação entre as duas execuções da `main` em 250 criaturas (5,7%). O `setMetatable` do #360 faz uma checagem a mais (`cacheCreatureUserdata`, que retorna logo com o cache desligado), e essa checagem não aparece acima do ruído.

**Latência p99 do tick (µs), alocações e heap Lua**

| Criaturas | p99 `main` | p99 cache desligado | p99 cache ligado | aloc/callback | heap Lua no fim (KB): desligado → ligado |
|---|---|---|---|---|---|
| 250 | 353 · 342 | 347 | **147** | 2,15 → **0** | 439 373 → 350 |
| 2 000 | 2 917 · 3 046 | 3 126 | **1 061** | 2,15 → **0** | 423 300 → 773 |
| 10 000 | 39 828 · 39 194 | 55 904 | **6 760** | 2,15 → **0** | 296 559 → 3 418 |

No p99 de 10 000 criaturas, o cache desligado (55,9 ms) ficou acima da `main` (39,2–39,8 ms). A média do tick não mudou. Essa diferença no p99 não foi investigada e precisa de mais execuções para ser confirmada ou descartada.

O heap Lua no fim inclui o lixo ainda não coletado. Ele depende de quando o GC rodou, então serve para comparar a pressão no GC, não como memória permanente.

**Push isolado** (uma criatura, sempre **acerto**): `main` 317 ns · cache desligado 321 ns · cache ligado **99,1 ns**.

**Pior caso: todos os pushes dão miss** (`BM_LuaCreaturePushAllMisses`). São 20 000 criaturas, cada uma empilhada uma única vez, então com o cache ligado cada push é miss + insert:

| Configuração | ns por push (mediana) | CV |
|---|---|---|
| `main` (três linhas de código idêntico) | 356 · 373 · 360 | ≤ 7,7% |
| #360 cache desligado | 370 | 7,8% |
| #360 cache ligado, contadores **desligados** (padrão) | **604** | 3,1% |
| #360 cache ligado, contadores ligados | 591 | 2,6% |

Nesta sessão, sem acerto o cache ligado custou **+234 ns por push (+63%)**. Os contadores não mudam esse custo (604 contra 591 ns, dentro do ruído). Uma sessão anterior (`c013d89a`, contadores ligados) deu 522 contra 323 ns, ou seja +199 ns (+62%). As duas sessões ficam na faixa de ~200–235 ns por push, mas os números absolutos são diferentes.

### 5.4 Medição (servidor real sob carga)

O binário **full-performance** (LTO ligado, `-O3 -march=native`, sem mimalloc pelo mesmo motivo) rodou com o mapa e os scripts padrão e um MySQL 8 descartável. Um script Lua só desta execução (não faz parte do PR):
- coloca **3 000 monstros** no mapa;
- a cada segundo remove 100 e cria 100 novos (criaturas novas, reuso de endereço, misses, GC);
- a cada 50 ms passa todos os monstros para o Lua (`Game.getMonsters()` + métodos em cada um e num segundo monstro), cerca de 120 mil pushes por segundo;
- mede quanto cada timer atrasou em relação ao horário previsto (fila do dispatcher; resolução de 1 ms, `os.mtime`) e o tempo de CPU de cada passada.

O CPU e a RSS do processo vêm de `/proc`. Cada execução tem 20 s de aquecimento e 150 s medidos, alternando desligado e ligado.

| Execução | Commit | Cache | Contadores | Atraso p50 / p95 / p99 / máx (ms) | CPU da passada média / p99 (ms) | CPU do processo | RSS máx | Memória privada |
|---|---|---|---|---|---|---|---|---|
| A1 | `c013d89a` | desligado | — | 8 / 27 / 33 / 42 | 10,29 / 32,8 | 17,6% | 221 MB | 213 MB |
| A2 | `c013d89a` | ligado | ligados | 8 / 18 / 22 / 25 | 8,96 / 21,3 | 15,7% | 190 MB | 182 MB |
| A3 | `c013d89a` | desligado | — | 8 / 27 / 33 / 47 | 10,28 / 32,8 | 17,6% | 233 MB | 225 MB |
| A4 | `c013d89a` | ligado | ligados | 8 / 17 / 22 / 27 | 9,00 / 21,4 | 15,8% | 190 MB | 182 MB |
| B1 | `b4ea0d81` | desligado | — | 8 / 27 / 34 / 47 | 10,35 / 33,6 | 17,7% | 222 MB | 214 MB |
| B2 | `b4ea0d81` | ligado | **desligados** | 9 / 18 / 23 / 29 | 9,30 / 23,0 | 16,2% | 189 MB | 182 MB |
| B3 | `b4ea0d81` | desligado | — | 8 / 27 / 35 / 46 | 10,55 / 35,0 | 18,0% | 221 MB | 214 MB |
| B4 | `b4ea0d81` | ligado | **desligados** | 8 / 18 / 22 / 26 | 9,19 / 21,6 | 16,1% | 190 MB | 182 MB |

Contadores da execução A4 (linha única no shutdown): `hits=10197210 misses=24023 stale=0 inserts=24023`, **99,8% de acerto**. Os misses são as criaturas novas da troca contínua mais as entradas limpas pelo GC.

As execuções B usam a configuração padrão dos contadores (desligados) e o código final. Os resultados coincidem com as execuções A.

**O que esse teste não cobre:**
- **jogadores ou bots conectados**: não existe cliente/bot 8.60 neste ambiente; nenhum caminho de rede, login ou save de jogador foi exercitado sob carga;
- a taxa de acerto de um servidor de produção, onde os scripts não iteram todas as criaturas a cada 50 ms;
- execuções longas (horas).

Os números valem para este padrão de carga sintético num servidor real, não como garantia de produção.

### 5.5 Conclusões

1. **Cache desligado (padrão):** a média do tick e o push isolado ficam dentro do ruído da própria `main` (0,0–1%). O p99 de 10 000 criaturas ficou acima da `main` (55,9 contra 39,2–39,8 ms), diferença não investigada (§5.3). No servidor, as execuções com o cache desligado coincidem entre si.
2. **Cache ligado, com acerto:** sem alocações por callback, tick 47%, 48% e 41% mais rápido que o cache desligado em 250, 2 000 e 10 000 criaturas (41–49% contra a `main`). O p99 fica 2,4×, 2,9× e 8,3× menor que o do cache desligado em 250, 2 000 e 10 000 criaturas; contra a `main`, 2,3–2,4×, 2,7–2,9× e 5,8–5,9×. No servidor sob carga, com 99,8% de acerto: CPU do processo −9% a −11%, p99 do atraso do dispatcher de 33–35 para 22–23 ms, RSS máxima −14% a −18%.
3. **Cache ligado, no pior caso de miss** (`BM_LuaCreaturePushAllMisses`, todos os pushes dão miss): +234 ns por push (+63%) nesta sessão, +199 ns (+62%) numa sessão anterior. O cache só compensa quando a mesma criatura é empilhada de novo antes de o GC limpar a entrada. Os contadores mostram se isso acontece num servidor.

### 5.6 Configuração (experimental, desligado por padrão)

```lua
-- config.lua (lido só na inicialização; sem reload)
luaCreatureUserdataCache = false       -- true liga o cache
luaCreatureUserdataCacheStats = false  -- true conta hits/misses/stale/inserts
```

- Com o cache desligado, `pushCachedCreatureUserdata` retorna na primeira instrução: o caminho é o da `main` mais uma checagem que retorna logo; medido dentro do ruído da `main` (§5.3).
- Com o cache ligado, uma linha `>> Experimental Lua creature userdata cache enabled` na inicialização, em nível WARNING. Em INFO ela ficava invisível, porque a inicialização esconde INFO do console por padrão; isso foi visto no teste de carga.
- Com os contadores ligados, **uma** linha no console no shutdown: `>> Lua creature userdata cache: enabled=… hits=… misses=… stale=… inserts=…`. Ela é escrita sem passar pelo filtro de nível do console, porque um shutdown por SIGINT/SIGTERM eleva esse nível para CRITICAL antes (verificado no servidor: SIGTERM no meio da carga, linha presente). Nada é registrado por push ou por ciclo (sem spam no console). Desligados, nenhum contador é incrementado.
- Comparar com e sem cache: o benchmark `bench_lua_creature_push` já roda os dois modos (`BM_LuaCreatureCallbacksPerTick/<criaturas>/<0|1>`); num servidor, alternar `luaCreatureUserdataCache` entre duas inicializações e comparar a métrica de interesse com os contadores ligados.
- Testes: `cache_and_its_counters_are_off_by_default` (estado inicial do processo) e `counters_stay_at_zero_unless_enabled`.

---

## 6. Fase 6 — Relogin com save pendente (#359)

`test_relogin_save_race_db` exercita a barreira real do login (`reserveLogin` → `SaveManager::drainPlayerFlushAsync` → `loadPlayerById`) contra MySQL 8.0.46, com o worker de save bloqueado por um `SELECT … FOR UPDATE` mantido por uma segunda conexão:

| Cenário | Resultado no `main` |
|---|---|
| Logout + login imediato | Barreira só libera depois do commit; nova sessão carrega o estado do logout |
| Reconexões simultâneas | 2º `reserveLogin` recusado; 3 waiters liberados só após os 2 saves enfileirados |
| Banco lento (lock < timeout) | Espera o commit atrasado; sem timeout prematuro nem quarentena |
| Shutdown com save pendente | `drainForShutdown` espera o commit e reporta `complete` |
| Falha durante o save (lock > 3 tentativas) | Login recusado, GUID em quarentena, nada comitado, WAL preservado; recovery do restart persiste o estado mais novo |
| Crash com save pendente | O WAL sozinho restaura o estado; o flush original, liberado depois, é um replay inofensivo |

Experiência, saldo bancário, storage e contagem de item do inventário comparados em todos os casos. 5/5 execuções verdes.

**Achado (não corrigido):** o INSERT do WAL em `player_save_async_pending` roda **no dispatcher** e a tabela tem `FOREIGN KEY (guid) REFERENCES players(id)`; a checagem de FK precisa de lock compartilhado na linha do jogador. Se outra transação segura essa linha (o próprio worker durante um flush lento do mesmo jogador, ou um painel externo), **a thread do jogo para**. Na primeira versão do teste (lock tomado antes do save), o dispatcher ficou bloqueado 30 s (`MYSQL_OPT_READ_TIMEOUT`), recebeu `connection lost (2013)`, e o jogador foi para quarentena com snapshot de emergência — sem perda de dados, mas com o servidor congelado. Corrigir exige mudar o desenho do WAL (INSERT fora do dispatcher ou remover a FK).

---

## 7. Fase 5 — ASIO recycling allocator (descartado)

O Atlas #439 envolve os handlers de `Connection` (timers de leitura/escrita, `async_read`, `async_write`, `post` do `send`) e o `async_accept` em `bind_allocator(recycling_allocator<void>{}, h)` (Boost.Asio ≥ 1.80). O PR não publica medições.

Este projeto usa **Asio standalone 1.28.1** (`ASIO_VERSION 102801`). Nessa versão, handlers sem allocator associado já usam a alocação padrão do Asio, que recicla memória por thread em `asio::detail::thread_info_base` (`default_tag`, `executor_function_tag`, `cancellation_signal_tag`, cada um com `ASIO_RECYCLING_ALLOCATOR_CACHE_SIZE` slots). `recycling_allocator<void>` usa esse mesmo cache. Portanto envolver os handlers explicitamente não muda o número de alocações — consistente com a investigação anterior, que mediu a mesma quantidade de alocações com e sem a mudança. Os números daquela medição não foram reproduzidos neste relatório.

Decisão: manter a implementação atual; não introduzir código redundante.

---

## 8. Fora do escopo / pré-existente

- `OfflinePlayer`: `registerClass("OfflinePlayer", "Player", …)` recebe tag `LuaData_Unknown`, então `isType<Player>` falha e todos os métodos herdados retornam `nil`. Verificado no `main` e com a correção (mesmo resultado). Afeta `promote.lua` (caminho offline).
- `Lua::getThing` com índice negativo lê o slot errado (empilha a metatable antes de ler o valor). Nenhum chamador usa índice negativo hoje.
- `luaUserdataCompare` para itens: dois handles liberados comparam iguais (`nil == nil`).

---

## 9. Validação

| Execução | Resultado |
|---|---|
| Baseline `main`, Release (`balanced`, sem LTO), suíte completa | 80/80 (4 testes de DB pulados sem banco) |
| Baseline `main`, testes de DB contra MySQL 8 descartável | 4/4 |
| #357, Release (`balanced`), suíte completa | 81/81 |
| #357, **Debug** + ASan + UBSan (`low-memory`, `CMAKE_BUILD_TYPE=Debug`, `-g`, `-fsanitize=address,undefined`, sem LTO/mimalloc), suíte completa | 81/81, zero relatórios do sanitizer (LeakSanitizer ativo junto com o ASan) |
| #358, Release (`balanced`), suíte completa | 81/81 |
| #359, contra MySQL 8 descartável | 1/1 (6 cenários), 5 execuções |
| Cache, Release (`balanced`), suíte completa | 82/82 |

**Não executado:**
- **TSan**: o caminho alterado (pilha Lua, tokens, cache) roda só na thread do dispatcher; não há nova concorrência a validar. O save/relogin (Fase 6) foi exercido com threads reais, mas sem TSan.
- ~~ASan/UBSan nas branches #358 e #359 e na do cache~~: executados depois. A integração `main` + #357 + #358 + #359 deu 83/83 com 0 relatórios, e o #360 sobre a `main` nova deu 84/84 com 0 relatórios (§9.2).
- ~~Build `full-performance` (LTO)~~: executado para o #360 (§9.2). O teste de carga do servidor (§5.4) usa esse binário.
- **Carga de servidor real com clientes conectados (jogadores/bots)**: não disponível, porque não existe cliente/bot 8.60 neste ambiente. O servidor real rodou só com monstros (§5.4).

### 9.1 CI e reviews automáticos

| Falha no CI | Causa real | Correção |
|---|---|---|
| `test_forge_inventory_safety` aborta (Clang) / SEGFAULT (Windows) em #357, #358, #359 | **Pré-existente no `main` `29753491`**. O `unique_ptr` estático do logger era destruído na saída sem zerar `loggerInitialized`; um destrutor estático posterior passava no `isLoggerInitialized()` das macros `LOG_*` e `g_logger()` lançava exceção dentro do destrutor (`std::terminate`) ou usava o logger destruído (MSVC). A ordem de destruição entre TUs não é especificada, por isso só alguns toolchains falhavam | O dono do logger zera a flag antes de destruí-lo; log tardio vira no-op. Commit idêntico nas três branches |
| `test_relogin_save_race_db` "Failed 0.00 sec" (GCC, Windows) em #359 | Sem banco, o teste devolve 77, mas não estava na lista de testes `*_db` com `SKIP_RETURN_CODE 77` | Registrado na lista (também ganha o `RESOURCE_LOCK disposable_database`) |
| #360 sem builds | Os workflows de build só disparam para PRs contra `main`; o #360 tem base `fix/lua-creature-userdata-lifetime` | Builds disparados por `workflow_dispatch` (já existente) na branch do #360; nenhum workflow alterado |

Findings dos bots (Sourcery, Greptile, Vortex, CodeRabbit) foram corrigidos com testes de regressão (token forjado/transplantado, finalizador com metatable estrangeira, handles de item liberados comparando iguais, timeout global do MySQL, gates e threads seguros contra exceção, acerto do cache com token transplantado ou metatable trocada) ou respondidos na thread com a justificativa (colisão de ID no cache, `ProtocolGame::login` real, replay legado de `onlinetime`).

### 9.2 Revalidação do #360 sobre a `main` `66271bd8` (2026-12-17)

| Execução | Resultado |
|---|---|
| `c013d89a`: suíte completa, `low-memory` (Release) | **84/84** (testes de DB pulados sem banco, código 77), wall 1 121 s, maxrss 1,19 GB |
| Testes de DB contra MySQL 8 descartável | **5/5** (`account_manager`, `lunar_orb_transactions`, `market_delivery`, `relogin_save_race`, `save_system`) |
| **ASan + UBSan + LSan** (Debug, `low-memory`), suíte completa | **84/84, 0 relatórios do sanitizer**, wall 2 413 s, maxrss 1,76 GB |
| Build `balanced` (`tfs`) | OK |
| Build **`full-performance`** (`tfs`, LTO ligado, `-O3 -march=native`) | OK. O `mimalloc` não está instalado neste ambiente (`libmimalloc-dev`), então o build usou o alocador do sistema |
| CI do PR (`c013d89a`): GCC, Clang, Windows (MSVC/vcpkg), Docker, Lua lint/format/syntax | Todos verdes. O Windows falhou uma vez em `test_lua_stats_gate` (linha de origem de timer ausente no `lua.log`). Esse teste não passa por `addEvent` nem pelo cache, e a `main` e os commits anteriores do #360 passaram nesse job. Rodado de novo **sem mudança de código**, passou. No Linux passou 10/10 em execução repetida. Registrado como instabilidade do próprio teste, não regressão |
| `b4ea0d81` (ID 0 capturado, log em WARNING): `test_lua_creature_userdata_cache`, `test_lua_creature_identity`, `test_lua_timer_rejection`, `test_lua_item_userdata_lifetime`, `test_market_delivery` | 17/17, 22/22, 6/6, 5/5, 12/12 |
| `b4ea0d81`, ASan + UBSan + LSan nos testes de cache, identidade e timer | 3/3, **0 relatórios** |
| `b4ea0d81`, build `full-performance` (LTO) | OK (usado nas execuções B da §5.4) |
| Ordem de leitura do cache e resolução do timer antes da metatable: suíte completa, `balanced` | **84/84** (testes de DB pulados sem banco); `test_lua_creature_userdata_cache` 20/20 |
| Idem, **ASan + UBSan + LSan** (`low-memory`): cache, identidade, item, stats gate, timer, market delivery | 6/6, **0 relatórios**. Com a ordem de leitura antiga, o teste novo do cache gera `heap-buffer-overflow` no ASan |
| Benchmark e teste de carga | §5.3 e §5.4 |

Erros vistos no log do servidor durante o teste de carga, **não relacionados ao #360**: `talkactions/gm/condition.lua:71` usa a variável `promote` (vem do #323, `0ccc642d`, já está na `main`); e um arquivo de quarentena (`data/save-quarantine/920011.sql`) deixado pelos testes de DB na árvore usada para o teste.

## 10. Riscos residuais

- Estouro de `monsterAutoID` (`0x40000000` + 2³⁰ spawns) invade a faixa de NPC; IDs guardados por scripts poderiam resolver outra criatura. Improvável em uptime realista.
- Scripts que guardam userdata de criatura através do tempo agora recebem `nil` em vez de outra criatura — comportamento correto, mas pode revelar scripts de terceiros que dependiam silenciosamente do erro.
- O token de Tile ainda é lido sem `luaL_testudata`.
- Bloqueio do dispatcher no INSERT do WAL (§6).
- Cache ligado: ~200–235 ns a mais por push quando não há acerto (§5.3). Mudança de semântica de `rawequal` e de chave de tabela (§5.2). Taxa de acerto com jogadores reais não medida (§5.4).
- `test_lua_stats_gate` instável no Windows (§9.2), independente deste trabalho.
