# IDs de item com 32 bits

O servidor aceita itens com ID acima de 65.535. O limite de hoje é 1.000.000 (`MAX_ITEM_ID` em `src/itemid.h`), porque os tipos ficam em uma tabela indexada pelo ID. Quem precisar de mais aumenta esse número e paga em memória.

## O que não muda

- Pacotes, mapas e itens salvos continuam com dois bytes para todo ID até 65.535. Os bytes são os mesmos de antes.
- Um servidor sem itens acima de 65.535 aceita os mesmos clientes que aceitava.

## Formato

| ID | Bytes |
|---|---|
| até 65.535 | `U16` |
| acima de 65.535 | `U16` com `0xFEFF`, depois `U32` com o ID |

A regra é a mesma nos dois sentidos da conexão, no OTBM, no banco (blobs de casas, autoloot, `wrapid`) e nos pacotes feitos em Lua.

Os IDs de 65.279 a 65.535 são reservados e o `items.otb` que usar um deles é recusado. O cliente lê `0xFF00` ou mais como fim do tile, e o Market usa os últimos como comandos.

No `items.otb`, os atributos `SERVERID` e `CLIENTID` podem ter tamanho 2 ou 4. O cache de mapa (`.tfsmc`) mudou de versão e é refeito sozinho na primeira carga.

## Lua

```lua
msg:addItemId(id)                -- já existia; grava o ID do tipo
msg:addRawItemId(id)             -- grava o número como veio
local id = msg:getItemId()
local id = NetworkGuard.readItemId(msg)  -- nil se faltar byte
```

Use essas funções no lugar de `addU16`/`getU16` sempre que o valor for um item.

## Clientes

Se o `items.otb` tiver algum ID acima de 65.535, só entra quem avisa que entende o formato: o AstraClient manda o marcador `W` no login. Os outros recebem uma mensagem pedindo para atualizar, porque perderiam a posição no pacote no primeiro item desses.

O cliente clássico 8.60 não entende o formato e fica de fora desses servidores.

## Banco

A migração 78 muda `itemtype` e `item_id` de `SMALLINT` para `INT UNSIGNED`, sem mudar nenhum valor. O MySQL recria essas tabelas, então faça backup e conte com alguns minutos em bancos grandes.

## Editores

Este trabalho cobre o servidor e o cliente. O editor de mapas e o editor de objetos também precisam gravar o formato acima para que alguém crie itens com ID maior.
