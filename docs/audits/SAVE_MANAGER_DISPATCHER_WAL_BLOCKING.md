# Auditoria: bloqueio do Dispatcher por locks do banco durante saves

Branch: `fix/save-manager-dispatcher-wal-blocking`. Escopo: `SaveManager`, `Dispatcher`, `Database`, `DatabaseTasks`, `ThreadPool`, WAL (`player_save_async_pending`), `IOLoginData`, `ProtocolGame::login`, `reserveLogin`, `drainPlayerFlushAsync`, `recoverPendingFlushes`, `drainForShutdown`, foreign keys, transações, locks e timeouts, save assíncrono, recuperação após crash e quarentena.

Todos os números abaixo vêm de execuções reais (MySQL 8.0 descartável, WSL2, build `low-memory` Release). Nada foi estimado.

## 1. Resumo

O WAL de cada save de jogador era gravado **de forma síncrona na game thread**. A foreign key de `player_save_async_pending.guid` → `players.id` exige um lock compartilhado na linha do jogador em `players`. Quando outra transação segurava essa linha, o Dispatcher esperava, e com ele o servidor inteiro, por até `innodb_lock_wait_timeout` (50 s por padrão) **a cada tentativa**. Em seguida o jogador ia para a quarentena.

Duas origens do lock, ambas reproduzidas:

1. **Outra transação na linha do jogador**: um AAC, uma ferramenta, um script com `db.query`, uma transação lenta.
2. **O flush do próprio jogador ainda em andamento**: o worker faz `UPDATE players` primeiro e mantém a linha travada até o commit. Um segundo save do mesmo jogador (save periódico, `player:save()`, logout, stash) durante esse flush esperava atrás dele.

Com a correção, o Dispatcher **nunca espera por lock de linha** nesses caminhos. Quando a linha está ocupada, o WAL é gravado por um worker, na ordem do jogador, antes de aplicar o snapshot.

| Medição (lock wait de 2 s no teste) | `main` | com a correção |
|---|---|---|
| `savePlayer` com a linha travada por outra transação, tempo no Dispatcher | **2007 ms**, depois falha (jogador em quarentena) | **1,3 ms**, save concluído ao liberar o lock |

Com o padrão de 50 s, o primeiro caso congela o jogo por 50 s por tentativa.

## 2. Arquitetura anterior

```
Dispatcher                                   Worker (ThreadPool)
-----------                                  -------------------
buildPlayerSave()       (snapshot em RAM)
BEGIN
  DELETE wal WHERE guid
  INSERT wal (FK -> S-lock players.id)  <-- espera aqui, sem limite próprio
COMMIT
submit_task ------------------------------>  BEGIN
                                               UPDATE players ...     (X-lock players.id)
                                               DELETE/INSERT itens, storages...
                                               DELETE wal (geração)
                                             COMMIT
onPlayerFlushed() <------------------------  addTask
```

- Save durante um flush em andamento (`schedulePlayerFlush` com `flushInFlight`): gravava o WAL da geração nova **imediatamente**, no Dispatcher. O INSERT esperava o X-lock que o worker mantinha em `players.id` até o commit.
- Logout (`Player::onRemoveCreature` → `savePlayerSync`): WAL **e o flush completo** no Dispatcher (`flushPlayerSaveChecked`), até 3 vezes.
- `queuePlayerDelivery` (mailbox): WAL de vários jogadores numa transação no Dispatcher.

## 3. Nova arquitetura

### 3.1 Dispatcher: nunca esperar lock de linha

`SaveManager::writeWalNoWait` abre a transação do WAL e trava antes, **sem esperar**:

```sql
SELECT id   FROM players                   WHERE id   = ? FOR UPDATE NOWAIT;
SELECT guid FROM player_save_async_pending WHERE guid = ? FOR UPDATE NOWAIT;
```

- Conseguiu: grava o WAL como antes. O caminho normal fica igual, mas com dois round-trips locais a mais.
- Linha ocupada: `ROLLBACK` imediato. Só houve leituras com lock, então **nada foi escrito**. O resultado é `Busy`.
- Sem suporte a `NOWAIT` (anterior a MySQL 8.0.1 / MariaDB 10.3): detectado uma vez (erro 1064), aviso único no log e comportamento anterior. Se a sondagem falha por outro motivo (erro transitório), o resultado é "desconhecido": tratado como `Busy`, **nunca** como o caminho antigo, que espera.
- A garantia de "não esperar" vale para os locks que essas duas leituras sondam: a linha de `players` e as linhas do WAL do próprio jogador. Um *gap lock* de outro cliente no índice do WAL é invisível para elas. Para esse caso, a transação do WAL no Dispatcher (`DispatcherWalTransaction`) limita a espera a **1 s** (`innodb_lock_wait_timeout=1` na sessão do Dispatcher, o mínimo do servidor, restaurado ao fim). Estourou: `Busy`, nada escrito.
- As transações de save do próprio servidor (WAL no Dispatcher, WAL no worker e flush) rodam em **READ COMMITTED** quando o servidor permite (`binlog_format` diferente de `STATEMENT`, verificado uma vez). Assim o `DELETE` do WAL e o `walClearQuery` não criam *gap locks* que travariam o INSERT do WAL de outro jogador.
- Os erros esperados de lock ocupado (3572 no MySQL, 1205 no MariaDB) não vão para o log (`Database::QuietLockBusyScope`), para não gerar spam.

### 3.2 O que acontece com `Busy`, por tipo de save

| Chamada | Antes | Agora, linha livre | Agora, linha ocupada |
|---|---|---|---|
| Save do ciclo (`saveAll`, ordenado) | WAL no Dispatcher (podia esperar) | igual | snapshot vai para a fila do jogador; o **worker** grava o WAL e depois aplica |
| Save do ciclo com flush do jogador em andamento | WAL imediato no Dispatcher (esperava o worker) | fica em RAM na fila ordenada; WAL gravado ao ser despachado | idem |
| `savePlayer()` / `player:saveAsync()` (Supply Stash, Forge, Daily Reward: **exigem WAL durável**) | WAL no Dispatcher (podia esperar) | WAL gravado no Dispatcher antes de retornar `true` | **`false` imediato** (`DurableSaveResult::Busy`), nada escrito nem enfileirado, **sem quarentena**. O chamador desfaz a mudança |
| `player:save()` (Lua, exige durabilidade) | WAL + flush no Dispatcher | WAL no Dispatcher; jogador online: o worker aplica o WAL já durável (`Queued`); offline: flush no Dispatcher com `NOWAIT` em `players` | **falha imediata** (`false`), nada escrito, **sem quarentena** |
| Logout | WAL + flush no Dispatcher, até 3x | WAL no Dispatcher; o worker aplica (`Queued`) | snapshot vai para a fila ordenada (`Queued`, **ainda não durável**: o worker grava o WAL antes de aplicar); o relogin já espera essa fila |
| `queuePlayerDelivery` (mailbox) | WAL de todos no Dispatcher | igual | recusa imediata (`Failed`, o mailbox já trata: o item volta) |

Supply Stash com `Busy`: `stow` devolve as quantidades antigas e os itens voltam ao lugar (`HouseItemMoves` desfaz); nada foi gravado. `withdraw` não consegue desfazer itens já entregues, então sonda antes de mudar qualquer coisa (`SaveManager::canSaveDurableNow`, a mesma sonda NOWAIT, revertida). Se a linha for travada entre a sonda e o save, o resultado é `Busy` e o jogador vai para a quarentena, como em qualquer save que falha. Enquanto o próprio flush do jogador está executando (milissegundos; ele segura a linha de `players`), o stash responde "não é possível" e o jogador tenta de novo.

Por que o save durável não pode passar quando o próprio flush do jogador está executando: a FK `player_save_async_pending.guid → players.id` exige um S-lock na linha de `players`, que o flush segura em X até o commit. Remover a FK eliminaria essa espera, mas muda o schema e a limpeza em cascata do WAL ao apagar personagens. **Não foi feito**; fica como decisão do mantenedor.

### 3.3 Worker: WAL adiado

Quando o Dispatcher não pôde gravar o WAL, `dispatchPlayerFlush` atribui a geração no Dispatcher (`prepareWal`: contador, cabeçalho, `walClearQuery`) e o job faz:

1. `BEGIN; SELECT id FROM players WHERE id=? FOR UPDATE` (aqui **pode** esperar: é o worker). A linha de `players` é travada **antes** de tocar a tabela do WAL. Assim o worker nunca espera segurando *gap locks* no índice do WAL, o que travaria o INSERT do WAL de **outros** jogadores no Dispatcher.
2. `DELETE` + `INSERT` do WAL; `COMMIT` (com retry em deadlock / lock timeout, igual ao flush).
3. Só então `flushPlayerSaveChecked` aplica o snapshot e limpa a geração.

Se o worker não consegue gravar o WAL, o tratamento é o mesmo de uma falha de WAL no Dispatcher: snapshot salvo em `data/save-quarantine/<guid>.sql`, jogador em quarentena e login recusado.

## 4. Garantias de durabilidade e ordem

- **Ordem por jogador**: inalterada. Só existe um job ativo por GUID (`flushInFlight` / `activeFlushes`). O próximo snapshot só é despachado em `onPlayerFlushed`. O WAL adiado é gravado pelo mesmo job, antes do flush.
- **Gerações**: `nextWalGeneration` continua sendo usado só no Dispatcher. O `walClearQuery` de uma geração antiga nunca apaga uma mais nova, como antes.
- **Durável adiado × durável imediato**: um save `Durable` é **recusado** enquanto o job ativo ainda deve gravar o WAL da sua geração (`ActiveFlush::walOnWorker`). Sem isso, um WAL mais novo gravado no Dispatcher poderia ser sobrescrito pelo WAL mais antigo gravado depois pelo worker.
- **Deduplicação**: um pedido `Durable` só é considerado "já enfileirado" se o pendente idêntico já estiver no WAL. Esse bug foi pego pelo teste novo durante o desenvolvimento.
- **Janela de crash** (analisada, não ignorada): um snapshot aceito fica só em RAM em dois casos: (a) a linha estava ocupada e o worker ainda vai gravar o WAL; (b) um save ordenado do ciclo espera, na fila, atrás do flush ativo do mesmo jogador (isso já existia na `main` antes desta correção). Um crash nessa janela restaura a **última geração durável inteira** (ou o estado já confirmado em `players`), nunca um estado parcial: cada geração é um snapshot completo, aplicado numa única transação. Equivale ao crash ter acontecido um pouco antes do save. O teste 6 reproduz esse caso. Nenhuma chamada que promete durabilidade (`savePlayer()` / `player:saveAsync()`, `player:save()`, mailbox) retorna sucesso nessa situação.
- **Inventário, experiência, saldo bancário, storages**: verificados por valor exato após cada cenário (`PersistedState`).
- **Relogin**: `drainPlayerFlushAsync` continua esperando `flushInFlight` / `pendingFlushes`; o logout com linha ocupada entra nessa fila. Verificado (cenários 2 e 3).
- **Shutdown**: `drainForShutdown` espera também o WAL adiado (cenário 5). Se o drain estoura o prazo (30 s), todo snapshot aceito que ainda não tem WAL é gravado em `data/save-quarantine/<guid>.sql` antes de desistir (cenário 9).
- **Falha sem estado perdido em silêncio**: se o flush ativo termina `Indeterminate`, ou o worker não consegue gravar o WAL, o sucessor que espera na fila **não** é despachado; se ele não tem WAL, vai para o arquivo de emergência (é o estado mais novo). Cenário 7.
- **Duplicação de itens / rollback**: nenhum caminho que aplicava snapshots de forma atômica mudou (`savePlayersAtomic` inalterado). A falha do WAL adiado preserva o snapshot em disco e coloca o jogador em quarentena, como antes.

## 5. Testes de regressão (banco real)

`src/tests/test_save_dispatcher_wal_blocking_db.cpp` (registrado com `SKIP_RETURN_CODE 77`, `RESOURCE_LOCK disposable_database`). Usa 2 workers, `innodb_lock_wait_timeout=2` **por sessão** (nunca `SET GLOBAL`) e uma conexão MySQL independente segurando o lock (`RowLockHolder`).

Resultado com a correção: **passou**. Mesmo teste na `main` sem a correção: **falhou** no primeiro cenário (2007 ms no Dispatcher, save recusado).

| # | Cenário | Medição real (Dispatcher) | Verificado |
|---|---|---|---|
| 1 | Linha de `players` travada por outra transação | `savePlayer` 1,3 ms; pior latência de task 0,04 ms durante o lock; save de **outro** jogador 14,5 ms, commit durante o lock | estado exato após liberar; WAL limpo; sem quarentena |
| 2 | Flush do próprio jogador travado (segura `players`, espera `player_storage`) | save coalescido 0,09 ms; `player:save()` 0,75 ms (`Failed`, sem quarentena); logout 0,64 ms (`Queued`); pior latência 0,04 ms | relogin espera e recebe o último estado |
| 3 | `player:save()` e logout com a linha travada, nada em andamento | 0,38 ms (`Failed`, nada escrito, sem WAL) / 0,62 ms (`Queued`) | relogin não carrega a linha antiga; estado final exato |
| 4 | 40 saves com a primeira linha travada | 317 ms (sem lock: 364 ms) | os outros 39 fazem commit durante o lock; todos exatos no fim |
| 5 | Shutdown com save adiado pendente | drain 1903 ms (lock liberado em 800 ms) | `drainForShutdown` = completo; estado exato |
| 6 | Crash antes do WAL adiado ficar durável | — | recuperação encontra o estado anterior inteiro; o save conclui se o processo sobreviver |
| 7 | Worker não consegue gravar o WAL adiado, com um save mais novo na fila | — | quarentena, login recusado, sucessor **não** despachado; `data/save-quarantine/<guid>.sql` contém o estado mais novo; nada aplicado |
| 8 | *Gap lock* de outro cliente na tabela do WAL (leitura por intervalo em REPEATABLE READ) | 1001 ms (espera limitada a 1 s) | sem quarentena; o worker grava o WAL e aplica depois que o lock sai; estado exato |
| 9 | Drain do shutdown estoura o prazo com um save só em RAM na fila | — | o snapshot mais novo vai para o arquivo de emergência; preservar de novo o mesmo snapshot não gera erro |

Testes existentes, executados contra o mesmo MySQL: `test_save_system_db` e `test_market_delivery_db` **passaram**.

Após as correções do review (5.4): suíte sem banco 79/79; os 6 testes de DB 5 vezes seguidas contra MySQL 8 descartável, 30/30. Medido no Dispatcher (1ª execução): `savePlayer` durável com a linha travada 2,2 ms (`Busy`); save do ciclo com a linha travada 1,5 ms; save mais lento dos 40 com lock 16,4 ms; *gap lock* externo 1001 ms (cenário 8).

O tempo do drain no cenário 5 (≈1,1 s além da liberação) não foi investigado a fundo. A verificação exigida (drain só reporta sucesso depois do commit) passou.

### 5.1 Limites do que foi testado (não inventar)

- A "game thread" do teste é o `TaskReactor` real, executado pela thread do teste. A latência medida é a de tasks reais no Dispatcher, mas **não** há mapa, monstros, combate ou eventos Lua rodando. Isso mostra que o Dispatcher não fica bloqueado, não o comportamento de um servidor cheio.
- Não foram executados com banco real: falha de conexão MySQL no meio do WAL adiado, deadlock real entre workers, sobrecarga com milhares de jogadores, carga de produção. Os caminhos de deadlock e lock timeout reutilizam o mesmo retry do flush (`lastQueryWasDeadlock`).
- Apenas MySQL 8.0 foi usado nesta rodada; MariaDB (onde NOWAIT retorna 1205) não foi executado.
- Benchmarks de CPU/RSS do servidor completo, p50/p95/p99 do Dispatcher em produção e throughput de saves com clientes reais **não foram medidos**. Medir exige carga representativa, que não existe nesta infraestrutura.

### 5.2 Revalidação após rebase sobre `main` `e12b5461` (#360)

- **O problema ainda existe na `main` atual.** O mesmo teste, compilado sobre `e12b5461` sem a correção, falhou no primeiro cenário: `savePlayer` com a linha travada ficou **2003 ms** no Dispatcher (lock wait de 2 s do teste) e o save foi recusado.
- Com a correção: suíte sem banco 79/79 (6 testes de DB pulados, não contados), e os 6 testes de DB passaram contra MySQL 8.0.46 descartável.
- **O teste era instável, e foi corrigido.** Em 10 repetições ele falhou 2 vezes: (a) a comparação do total de 40 saves com lock × sem lock, e (b) um save de outro jogador que levou 418 ms, contra um limite de 250 ms. Para separar lock de disco, o teste foi repetido 20 vezes com `innodb_flush_log_at_trx_commit=2` e sem binlog: 20/20 passaram, com o save de outro jogador em p50 1,5 ms / máx 2,2 ms e o save mais lento dos 40 em máx 10 ms. Uma espera de lock não depende de fsync, então os picos eram latência de commit do disco virtual do WSL2. Mudanças no teste: o limite passou a ser metade do lock wait (uma espera de lock sempre o excede), e o cenário 4 agora mede cada save individualmente em vez de comparar totais.
- Depois disso, os 6 testes de DB rodaram **10 vezes seguidas com fsync ligado**: 60/60 passaram. Medido no Dispatcher: save com a linha travada p50 1,03 ms / máx 1,17 ms; save de outro jogador p50 6,4 ms / máx 11,4 ms; save mais lento dos 40 com lock, máx 57,6 ms.

### 5.3 Achado: o commit do WAL faz fsync no Dispatcher, um por jogador

Isso já existia na `main` e a correção não altera. Cada `schedulePlayerFlush` abre e confirma a sua própria transação do WAL no Dispatcher, então `saveAll` executa um fsync por jogador online. Medido neste ambiente (WSL2, MySQL 8 padrão), para 40 saves sem lock: **~300 ms** de Dispatcher com fsync, contra **p50 54 ms** sem fsync. Isso dá cerca de 6 ms de fsync por jogador, com picos de centenas de ms. A escala para centenas de jogadores é **extrapolação, não medição**; em disco NVMe de produção o custo por fsync é menor e precisa ser medido lá. Proposta, num PR separado: agrupar o WAL do ciclo numa única transação, com `SAVEPOINT` por jogador para manter o NOWAIT individual.

### 5.4 Correções após o review automático (Sourcery, CodeRabbit)

| Achado | Situação |
|---|---|
| `savePlayer()` podia retornar `true` com o snapshot só em RAM (Stash, Forge, Daily Reward contam com WAL durável) | **corrigido**: `true` só com WAL durável; `Busy` não grava nada e não coloca em quarentena; o Stash desfaz ou sonda antes |
| Erro transitório na sonda do NOWAIT caía no caminho antigo, que espera | **corrigido**: estado "desconhecido" = `Busy` |
| *Gap locks* no índice do WAL | **mitigado**: READ COMMITTED nas transações de save; espera limitada a 1 s para locks de outros clientes (cenário 8) |
| Locks em tabelas filhas no apply síncrono | **corrigido** para jogador online (apply sempre no worker); offline documentado |
| Falha de WAL no worker despachava o sucessor sem quarentena | **corrigido** (cenário 7) |
| Flush `Indeterminate` com sucessor só em RAM | **corrigido**: o sucessor vai para o arquivo de emergência |
| Timeout do drain no shutdown perdia snapshots só em RAM | **corrigido** (cenário 9) |
| "O worker só repete em deadlock" | **não procede**: `lastQueryWasDeadlock()` inclui 1205 (lock wait timeout) |
| Testes: gate de NOWAIT em runtime, sleep fixo de 300 ms, lock wait curto no cenário 4 | **corrigidos** |
| Cenário 6 não é um restart real | mantido: o processo original fica congelado (`WorkerGate`) e a recuperação roda num `SaveManager` novo que só vê o banco. Replay de WAL existente é coberto por `test_save_system_db` e `test_relogin_save_race_db` |

## 6. Outros caminhos síncronos de banco na game thread (inventário)

No InnoDB, um `SELECT` comum (leitura consistente) **não espera lock de linha**. Esses caminhos dependem só da latência do banco. Quem pode congelar o Dispatcher por lock são escritas e leituras com lock (`FOR UPDATE`).

| Caminho | Tipo | Situação |
|---|---|---|
| WAL do save (`schedulePlayerFlush`, `dispatchPlayerFlush`) | escrita | **corrigido** |
| Logout (`savePlayerSync`) | escrita | **corrigido** (NOWAIT + fila ordenada) |
| `player:save()` | escrita | **corrigido** (falha imediata em vez de esperar; jogador online: apply sempre no worker) |
| `savePlayer()` / `player:saveAsync()` (Stash, Forge, Daily Reward) | escrita | **corrigido** (WAL durável ou `Busy` imediato, sem quarentena) |
| `queuePlayerDelivery` (mailbox) | escrita | **corrigido** (recusa imediata) |
| `savePlayersAtomic` (market, guild, house, bed, echo raid, `luaplayer`) | escrita, transação atômica com SQL do chamador | **inalterado**: precisa ser síncrono e atômico com o estado do jogo. Pode esperar locks externos. Proposta: NOWAIT em `players` dos envolvidos, como o mailbox, mas isso muda o comportamento visível dessas features sob contenção e exige decisão |
| `saveWorldState` no `saveAll` (game/account storages, KV, casas/mapa) | escrita | **inalterado**: lê estruturas que só o Dispatcher pode acessar. Pode esperar locks externos nessas tabelas |
| `IOLoginData::savePlayerStorages` direto (fora de save pendente) | escrita | inalterado |
| `ProtocolGame::login`: `preloadPlayer`, `IOBan::*` | leitura consistente | não espera lock; depende de latência. `loadPlayerById` já roda no worker |
| `hasWalRow` / `canSavePlayersSync` | leitura consistente | idem |
| Lua `db.query` / `db.storeQuery` em scripts | qualquer | síncrono por definição; existem `db.asyncQuery` / `db.asyncStoreQuery` (`DatabaseTasks`) |
| `recoverPendingFlushes` | escrita | só na inicialização, antes de aceitar conexões |

## 7. Riscos residuais

- `player:save()` pode retornar `false` com mais frequência sob contenção (antes esperava). Scripts que verificam o retorno (`hireling.lua`) já tratam `false` como "nada foi salvo". O estado continua sendo salvo pelos saves seguintes.
- O INSERT do WAL no Dispatcher ainda pode esperar um *gap lock* que **outro cliente** (AAC, ferramenta) tenha no índice do WAL, mas no máximo **1 s** (o mínimo do servidor), e depois a gravação vai para o worker (cenário 8: 1001 ms). As transações de save do próprio servidor não criam mais esses locks (READ COMMITTED). Com `binlog_format=STATEMENT`, o servidor continua em REPEATABLE READ (aviso no log) e esses locks voltam a existir, também limitados a 1 s.
- `player:save()` de jogador **offline** ainda aplica o snapshot no Dispatcher: só a linha de `players` é travada sem esperar; as tabelas filhas (itens, storages) podem esperar lock. Jogador online sempre vai para o worker.
- A latência de rede/banco continua afetando todas as chamadas síncronas restantes da seção 6.
- Bancos sem `NOWAIT` mantêm o comportamento antigo (com aviso no log).

## 8. Rollback

A mudança fica em `SaveManager`, `IOLoginData::flushPlayerSaveChecked` (parâmetro opcional), `Database` (helpers) e no logout em `Player`. Sem mudança de schema, de formato do WAL ou de protocolo. Para reverter: `git revert` do commit. O WAL gravado pela versão nova é idêntico ao da antiga, então `recoverPendingFlushes` de qualquer versão o recupera.
