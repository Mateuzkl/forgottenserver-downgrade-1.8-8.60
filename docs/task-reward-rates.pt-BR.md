# Multiplicadores das recompensas das tasks

As chaves ficam no `config.lua`. Quem já tem um `config.lua` próprio pode copiar só as linhas que quer mudar. Chave ausente ou inválida vale `1.0`.

| Chave | O que muda | Quando vale |
|---|---|---|
| `rateHuntingTaskPoints` | Hunting Task Points da janela de Prey | Depois de reiniciar |
| `rateBountyTaskExperience` | XP das Bounty Tasks | Nas próximas ofertas |
| `rateBountyTaskPoints` | Bounty Points | Nas próximas ofertas |
| `rateWeeklyKillTaskExperience` | XP de cada kill task semanal | Nas próximas tasks geradas |
| `rateWeeklyDeliveryTaskExperience` | XP de cada entrega semanal | Nas próximas tasks geradas |
| `rateWeeklyTaskPoints` | Hunting Task Points do fechamento semanal | Na próxima task concluída |
| `rateWeeklyTaskSoulseals` | Soulseals do fechamento semanal | Na próxima task concluída |

Fora a primeira, basta `/reload config`.

## 5× de XP nas Bounty e Weekly Tasks

```lua
rateBountyTaskExperience = 5.0
rateWeeklyKillTaskExperience = 5.0
rateWeeklyDeliveryTaskExperience = 5.0
```

Pontos e Soulseals continuam em 1×.

## Regras

- O multiplicador é aplicado uma vez sobre a recompensa pronta (grade, dificuldade, upgrade e bônus) e o resultado é arredondado para baixo.
- `0` desliga só aquela recompensa. A task continua podendo ser concluída e resgatada.
- `rateExp`, stages e o XP dos monstros não mudam.
- Uma recompensa já gerada e salva não é multiplicada de novo no login, no resgate ou no reset semanal.
- Concluir uma task semanal recalcula os pontos e Soulseals da semana inteira com as taxas do momento.
- Comprar a expansão semanal recalcula o XP e o total da semana com as taxas do momento.
- O máximo por recompensa é 4.294.967.295.

## Limite da janela

O pacote das Bounty e das Hunting Tasks leva no máximo 65.535. O pacote não mudou, para não quebrar clientes antigos. Acima disso a janela mostra 65.535, e o jogador lê o valor exato na aba Server Log do cliente, na oferta, na seleção e no resgate. O jogador recebe o valor real.

A base da Bounty continua limitada a 65.535 antes da taxa, como já era. Uma Bounty nesse limite com taxa `2.0` paga 131.070 XP.
