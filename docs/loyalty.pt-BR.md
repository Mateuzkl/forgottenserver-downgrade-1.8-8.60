# Loyalty: fidelidade por conta

A conta ganha pontos por dia com Premium. Os pontos dão um título e um bônus de skill e Magic
Level. O saldo é da conta e vale em todos os mundos. A regra vem do PR 5207 do otland, adaptada
a este servidor.

## Ligar

Em `config.lua` (as opções estão em `config.lua.dist`):

| Perfil | Opções |
|---|---|
| Desligado (padrão) | `loyaltySystemEnabled = false` |
| Um ponto por dia | `loyaltySystemEnabled = true` e `loyaltyPointsPerDay = 1` |
| Servidor rápido | `loyaltySystemEnabled = true` e `loyaltyPointsPerDay = 10` |

No servidor rápido são 5 dias para o título Scout, 36 para o primeiro bônus e 360 para o bônus máximo.

- `loyaltyPointsPerDay`: inteiro de 1 a 100.
- `loyaltyCountFreePremium`: com `freePremium = true`, conta o dia para todas as contas.
- `loyaltySkillBonusEnabled`: `false` deixa só pontos, título e ranking.
- `loyaltyMaxBonusPercent`: inteiro de 0 a 50.

Um número inválido ou quebrado gera um aviso no console e vale o padrão. `/reload config` aplica
as mudanças em quem está online. Use os mesmos valores em todos os mundos do mesmo banco.

Títulos e faixas ficam só em `data/scripts/lib/loyalty.lua`. Depois de mudar, reinicie todos os mundos.

## Como os pontos são pagos

- O dia vira às 00:00 UTC (21:00 em Brasília). Recebe a conta que já existia e tinha Premium válido
  nesse instante. Premium que acaba exatamente na virada não conta para o dia novo.
- Conta com criação `0` (antiga) é tratada como já existente.
- Personagem do grupo que é sempre Premium não conta por isso: vale o Premium da conta.
- Na primeira vez que liga, o servidor anota o dia atual e não paga nada do passado.
- Ele confere ao iniciar, logo após a virada e a cada 10 minutos. Dias com o servidor desligado são
  pagos na volta, cada um avaliado separadamente.
- Antes de mudar o Premium de uma conta (Store, `!buypremium`, comandos), os dias pendentes são pagos
  com a validade antiga.
- Limite: se um site mudar `premium_ends_at` direto no banco entre a virada e a conferência, ou com o
  servidor desligado, vale a data nova. Não há histórico para reconstruir.
- Se o banco falhar bem no momento de uma compra de Premium, a compra não é recusada. O log avisa e os
  dias pendentes usam a validade nova.

### Pausa

Desligue a opção e reinicie (ou use `/reload config`). Os pontos ficam guardados, mas título, bônus e
ranking somem. Ao ligar de novo, os dias desligados não são pagos. Isso só vale se o servidor chegou a
rodar com a opção desligada: servidor fora do ar não é pausa.

### Vários mundos

Um mundo paga e os outros percebem o dia novo e atualizam quem está online neles. Em `server_config`:

| Linha | Conteúdo |
|---|---|
| `loyalty_day` | Último dia UTC pago |
| `loyalty_world_<id>` | Regra do mundo, ou `off` |

Se dois mundos ligados tiverem regras diferentes, nenhum paga e o log diz quais são. Os dias ficam
pendentes até as regras ficarem iguais. Um mundo apagado da tabela `worlds` deixa de contar.

## Bônus

O percentual vale sobre o progresso acumulado, não sobre o nível. Com 575 tentativas acumuladas e 5%, o
bônus é de 28 tentativas. Se isso alcança o próximo nível, o jogador usa um nível a mais.

- Vale em combate e em requisito de magia. Equipamentos e buffs somam depois, uma vez.
- Nível treinado, tentativas, mana gasta, ranking de skill e taxa de treino continuam sem o bônus.
- `!loyalty` mostra pontos, título, bônus e próximo marco. O Look mostra "a Scout of <mundo>".

Lua: `player:getLoyaltyPoints()`, `getLoyaltyTitle()`, `getLoyaltyPercent()`,
`getLoyaltySkillBonus(skill)` e `getLoyaltyMagicBonus()` (só a parte da fidelidade),
`getLoyaltySkillLevel(skill)` e `getLoyaltyMagicLevel()` (treinado mais fidelidade).

## Ranking

Categoria `Loyalty Points`, ID 9, só com o sistema ligado. Mostra uma linha por conta com pontos no mundo:
o personagem de maior nível, depois maior experiência, depois menor ID. O filtro de vocação vem antes
dessa escolha. Precisa de MySQL 8 ou MariaDB 10.2 em diante.

## Protocolo

Os pacotes `0xA0` e `0xA1` não mudaram de formato e já levam o nível com o bônus. O detalhamento usa o
extended opcode **154**, em JSON:

1. O servidor envia `{"v":1,"offer":true}` ao AstraClient ou Fonticak após o login, com o sistema ligado.
2. O cliente responde com `1` quando aceita o canal. Clientes que ignoram a oferta não recebem os detalhes.
3. O servidor envia os campos abaixo na resposta e nas atualizações.

| Campo | Tipo e limite | Sentido |
|---|---|---|
| `v` | 1 | Versão |
| `on` | booleano | Sistema ligado |
| `points` | 0 a 4294967295 | Pontos da conta |
| `percent` | 0 a 50, em % | Bônus atual |
| `title` | até 32 letras | Título, vazio se não há |
| `nextTitle`, `nextTitlePoints` | texto e pontos | Próximo título, vazio e 0 no último |
| `nextPercent`, `nextPercentPoints` | % e pontos | Próximo bônus, 0 no último |
| `magic` | 0 a 65535, em níveis | Parte da fidelidade no Magic Level |
| `skills` | 7 números, em níveis | Fist, Club, Sword, Axe, Distance, Shielding, Fishing |
| `progress` | 8 pares de inteiros de 0 a 10000, opcional | Progresso do Fonticak em centésimos de ponto percentual |

A ordem de `progress` é Fist, Club, Sword, Axe, Distance, Shielding, Fishing e Magic Level.
Cada par `[trained, effective]` indica o progresso no nível treinado e no nível atingido com
fidelidade, respectivamente. O valor 10000 corresponde a 100%. Cada nível tem seu próprio custo.
Por exemplo, `[5803,297]` com um nível extra indica 58,03% no nível treinado e 2,97% no seguinte.
Nesse caso, a parte roxa completa a barra do nível treinado e a dica mostra o progresso no nível seguinte.
Sem nível extra, a parte roxa vai de `trained` até `effective`.

O servidor omite `progress` para o AstraClient, com o sistema desligado ou quando o percentual
de fidelidade do personagem é zero. O Fonticak recebe uma atualização quando muda qualquer
centésimo de um dos dois valores, mesmo sem ganhar um nível extra. Se o servidor não oferecer
o canal, o cliente não envia nada.

## Migrações

O arquivo `N.lua` leva o banco da versão N para N+1. O último arquivo é um marcador vazio:

```lua
function onUpdateDatabase()
    return false
end
```

| Antes | Depois |
|---|---|
| `76.lua` real, última | `76.lua` igual, `77.lua` real (coluna `accounts.loyalty_points`), `78.lua` marcador |
| banco em 77 | banco em 78, e em 79 com os [IDs de 32 bits](item-ids.pt-BR.md) |

Para criar a próxima migração: transforme `79.lua` na migração real e crie `80.lua` como marcador. O
carregador só aceita o marcador se o arquivo tiver exatamente esse conteúdo (espaços e quebras de linha
livres) e nenhum arquivo de número maior. Qualquer outro `false`, erro de SQL ou de Lua para o servidor.

## Publicar

1. Faça backup do banco, do binário e da pasta `data`.
2. Pare **todos** os mundos do banco.
3. Troque o binário e a pasta `data` juntos. O binário antigo não conhece o marcador `79.lua` e não inicia com ele.
4. Inicie um mundo com o Loyalty ainda desligado. Confira:
   ```sql
   SELECT value FROM server_config WHERE config = 'db_version';   -- 79
   SHOW COLUMNS FROM accounts LIKE 'loyalty_points';              -- int unsigned, NOT NULL, 0
   ```
5. Inicie os outros mundos. Depois ligue a opção em todos e reinicie.

Voltar atrás: desligue a opção, e os pontos ficam guardados. Para voltar o binário, volte também a pasta
`data` do backup. A coluna pode ficar no banco. Antes de atualizar de novo, não mexa em `db_version`.

## Conferir em jogo

- [ ] Iniciar no Windows e no Linux com o sistema desligado: nada muda.
- [ ] Ligar, entrar com uma conta com pontos: mensagem de login, Look, `!loyalty`, skills e Magic Level.
- [ ] Astra: janela de skills, barra do topo e Cyclopedia mostram o mesmo número.
- [ ] Fonticak: conferir os oito pares e a atualização durante o treino de skills e Magic Level.
- [ ] Astra antigo, cliente clássico ou DLL: entram e mostram as skills.
- [ ] Ranking: categoria, páginas, filtro de vocação e My Rank.
- [ ] Dois mundos ligados na virada das 00:00 UTC: um só paga e os dois atualizam.
