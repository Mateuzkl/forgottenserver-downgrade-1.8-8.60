# Auditoria de Lifetime e Identidade de Userdata Lua + Cache Experimental

- **Data:** 2026-12-16
- **Repositório:** `Mateuzkl/forgottenserver-downgrade-1.8-8.60`
- **Commit base (`main`):** `29753491`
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

`test_lua_creature_identity` — 16 casos: handle antigo × endereço reutilizado (padrão `setMetatable` e `setCreatureMetatable`), closure e tabela, `__eq`, criaturas mortas diferentes, userdata legado sem token, token forjado, bind idempotente, balanço da pilha, conversões Creature/Player/Monster/`getThing`, criatura removida, relogin, finalizadores repetidos, finalizador Lua posterior no mesmo ciclo, `closeState` com handles pendentes, 200 gerações no mesmo endereço.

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
- User values preservados: token (uv 1) é o mesmo para todos os detentores; o ID gravado pelo `addEvent` (uv 2) é sempre o ID da mesma criatura.
- Finalizadores inalterados (§2.3), idempotentes.
- **Desligado por padrão** (ver §5.5). Contadores de hits/misses/stale/inserts opcionais, também desligados por padrão.

### 5.2 Mudanças de semântica

- `rawequal(a, b)` e uso como **chave de tabela**: dois pushes da mesma criatura viva passam a ser o mesmo objeto enquanto o primeiro não for coletado. É uma melhoria (`t[creature]` passa a funcionar entre callbacks), mas não é garantida — depois de coletado, o próximo push é um userdata novo. `__eq` continua sendo a comparação correta.
- Metatable genérica `"Creature"`: um push que pedisse `setMetatable(..., "Creature")` receberia, num acerto, o userdata com a metatable específica (superconjunto). Nenhum código de produção faz isso (só `test_condition_shared_lifetime`).
- `creature:remove()` zera o ponteiro do handle — agora para todos os detentores do userdata compartilhado. Como a criatura já foi removida, todos eles já a rejeitariam; a única diferença é quando `removeCreature` falha, caso em que os outros detentores também perdem o handle (o próximo push cria um novo).
- Tabela fraca não é limpa entre `lua_State`s; cada estado tem a sua.

### 5.3 Medição

`src/benchs/bench_lua_creature_push.cpp` (Google Benchmark 1.8.3), **Lua 5.5.0 com patch**, build `balanced` (Release `-O3 -march=native`, mimalloc, sem LTO), mesmo arquivo de benchmark nas três árvores, executado só depois de a máquina ficar ociosa (load de 1 min < 1,0), 5 repetições × ≥ 2 s, mediana. Medição refeita depois das correções de review (checagem de acerto endurecida no cache, token com número mágico no #357).

- Mundo com N jogadores; cada tick chama `onThink(creature)` para todos, `onMove` para 20% e `onCombat(attacker, target)` para 10% — cada chamada empilha userdata de criatura pelo caminho real (`pushUserdata` + `setMetatable`).
- Alocador Lua contador (`lua_Alloc`) para alocações por callback; `tick_p50/p99` = latência do tick inteiro (proxy da latência do dispatcher).

**Tempo por tick (µs, mediana) e alocações por callback**

| Criaturas | `main` | #357 | #357 + cache | cache desligado |
|---|---|---|---|---|
| 250 | 103,9 · 1,08 aloc | 168,4 · 2,15 aloc | **91,3 · 0 aloc** | 167,0 · 2,15 aloc |
| 2 000 | 864,1 | 1 364 | **753,5** | 1 409 |
| 10 000 | 4 999 | 7 739 | **4 858** | 8 439 |

**Latência p99 do tick (µs)**

| Criaturas | `main` | #357 | #357 + cache |
|---|---|---|---|
| 250 | 216,2 | 335,8 | **169,1** |
| 2 000 | 1 682 | 2 890 | **1 396** |
| 10 000 | 17 260 | 38 280 | **8 711** |

**Push isolado** (`pushUserdata<Player>` + `setMetatable`, ns): `main` 136,4 · #357 288,4 · cache 96,9 (desligado: 302,6).

CV das repetições ≤ 4,6% em todas as linhas.

### 5.4 Conclusões

1. **O #357 custa caro sozinho**: o token é uma segunda alocação por push; push isolado 2,1× mais lento, tick +55–62%, p99 até 2,2× pior neste cenário sintético. É o preço da correção de segurança.
2. **O cache recupera o custo**: com acerto, zero alocações por callback; tick 37–46% mais rápido que o #357 sozinho e 3–13% mais rápido que o `main`; p99 1,2–2,0× melhor que o `main`.
3. **Sem acerto o cache custa um pouco**: com o cache desligado (todas as buscas falham), de 0% a 9% mais lento que o #357 sozinho.
4. **Limite da medição**: o acerto de 100% vem de criaturas vivas empilhadas repetidamente entre coletas. Em produção, cada ciclo completo de GC limpa as entradas de criaturas não referenciadas; a taxa real de acerto depende da frequência do GC e **não foi medida num servidor com clientes**. Os contadores de diagnóstico existem para isso.

**Recomendação:** manter o #360 como **experimental**. O ganho é mensurável e reproduzível no benchmark, mas o benefício em produção depende de uma taxa de acerto não medida, e o cache muda a semântica de `rawequal`/chave de tabela (§5.2). Fazer merge do #357 primeiro; decidir o #360 depois de medir a taxa de acerto em carga real.

### 5.5 Configuração (experimental, desligado por padrão)

```lua
-- config.lua (lido só na inicialização; sem reload)
luaCreatureUserdataCache = false       -- true liga o cache
luaCreatureUserdataCacheStats = false  -- true conta hits/misses/stale/inserts
```

- Com o cache desligado, `pushCachedCreatureUserdata` retorna na primeira instrução: o caminho é o mesmo do #357 (coluna "cache off" da §5.3).
- Com o cache ligado, uma linha `>> Experimental Lua creature userdata cache enabled` na inicialização.
- Com os contadores ligados, **uma** linha no shutdown: `>> Lua creature userdata cache: enabled=… hits=… misses=… stale=… inserts=…`. Nada é registrado por push ou por ciclo (sem spam no console). Desligados, nenhum contador é incrementado.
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
- **ASan/UBSan nas branches #358 e #359 e na do cache**: rodaram só em Release; o build sanitizado (Debug) foi feito para #357.
- **Build `full-performance` (LTO)**: não rodado; os benchmarks usam `balanced` (`-O3`, `-march=native`, mimalloc, sem LTO), suficiente para comparação relativa.
- **Carga de servidor real com clientes conectados**: não disponível; o benchmark (§5) simula ticks de callbacks.

### 9.1 CI e reviews automáticos

| Falha no CI | Causa real | Correção |
|---|---|---|
| `test_forge_inventory_safety` aborta (Clang) / SEGFAULT (Windows) em #357, #358, #359 | **Pré-existente no `main` `29753491`**. O `unique_ptr` estático do logger era destruído na saída sem zerar `loggerInitialized`; um destrutor estático posterior passava no `isLoggerInitialized()` das macros `LOG_*` e `g_logger()` lançava exceção dentro do destrutor (`std::terminate`) ou usava o logger destruído (MSVC). A ordem de destruição entre TUs não é especificada, por isso só alguns toolchains falhavam | O dono do logger zera a flag antes de destruí-lo; log tardio vira no-op. Commit idêntico nas três branches |
| `test_relogin_save_race_db` "Failed 0.00 sec" (GCC, Windows) em #359 | Sem banco, o teste devolve 77, mas não estava na lista de testes `*_db` com `SKIP_RETURN_CODE 77` | Registrado na lista (também ganha o `RESOURCE_LOCK disposable_database`) |
| #360 sem builds | Os workflows de build só disparam para PRs contra `main`; o #360 tem base `fix/lua-creature-userdata-lifetime` | Builds disparados por `workflow_dispatch` (já existente) na branch do #360; nenhum workflow alterado |

Findings dos bots (Sourcery, Greptile, Vortex, CodeRabbit) foram corrigidos com testes de regressão (token forjado/transplantado, finalizador com metatable estrangeira, handles de item liberados comparando iguais, timeout global do MySQL, gates e threads seguros contra exceção, acerto do cache com token transplantado ou metatable trocada) ou respondidos na thread com a justificativa (colisão de ID no cache, `ProtocolGame::login` real, replay legado de `onlinetime`).

## 10. Riscos residuais

- Estouro de `monsterAutoID` (`0x40000000` + 2³⁰ spawns) invade a faixa de NPC; IDs guardados por scripts poderiam resolver outra criatura. Improvável em uptime realista.
- Scripts que guardam userdata de criatura através do tempo agora recebem `nil` em vez de outra criatura — comportamento correto, mas pode revelar scripts de terceiros que dependiam silenciosamente do erro.
- O token de Tile ainda é lido sem `luaL_testudata`.
- Bloqueio do dispatcher no INSERT do WAL (§6).
