#!/usr/bin/env python3
"""Prints SQL that creates the load-test accounts and characters used by loadbot.py.

For disposable test databases only. Each account `<prefix><n>` (password
"loadbot") gets one level-100 character `<Prefix><n>`, placed at the temple of
the given town (position 0,0,0 means "temple" on login).

  python3 tools/loadbot/seed_accounts.py --count 500 | mysql <test database>

Plain INSERTs in one transaction: an account or character that already exists makes
the mysql client stop with a duplicate-key error and nothing is committed, so a
character is never attached to an unrelated existing account.
"""

import argparse
import re


def sql_string(value: str) -> str:
    """A MySQL string literal (default sql_mode: backslash escapes are active)."""
    return "'" + value.replace("\\", "\\\\").replace("'", "''") + "'"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--account-prefix", default="loadbot")
    parser.add_argument("--char-prefix", default="Loadbot")
    parser.add_argument("--password", default="loadbot")
    parser.add_argument("--first", type=int, default=1)
    parser.add_argument("--count", type=int, default=50)
    parser.add_argument("--first-account-id", type=int, default=900000)
    parser.add_argument("--town", type=int, default=1)
    parser.add_argument("--level", type=int, default=100)
    parser.add_argument("--health", type=int, default=100000)
    args = parser.parse_args()
    # Names are protocol strings too: keep them to the characters both sides accept.
    if not re.fullmatch(r"[A-Za-z0-9]{1,20}", args.account_prefix):
        parser.error("--account-prefix: 1-20 letters or digits")
    if not re.fullmatch(r"[A-Za-z]{1,20}", args.char_prefix):
        parser.error("--char-prefix: 1-20 letters")
    if args.count < 1 or args.first < 0 or args.first_account_id < 1:
        parser.error("--count must be positive, --first and --first-account-id not negative")

    level = args.level
    experience = (50 * (level - 1) ** 3 - 150 * (level - 1) ** 2 + 400 * (level - 1)) // 3
    print("START TRANSACTION;")
    for n in range(args.first, args.first + args.count):
        account_id = args.first_account_id + n
        print(f"INSERT INTO `accounts` (`id`, `name`, `password`, `type`) VALUES "
              f"({account_id}, {sql_string(f'{args.account_prefix}{n}')}, SHA1({sql_string(args.password)}), 1);")
        print(f"INSERT INTO `players` (`name`, `account_id`, `level`, `vocation`, `health`, `healthmax`, "
              f"`experience`, `mana`, `manamax`, `cap`, `town_id`, `conditions`) VALUES "
              f"({sql_string(f'{args.char_prefix}{n}')}, {account_id}, {level}, 4, {args.health}, {args.health}, "
              f"{experience}, 1000, 1000, 10000, {args.town}, '');")
    print("COMMIT;")


if __name__ == "__main__":
    main()
