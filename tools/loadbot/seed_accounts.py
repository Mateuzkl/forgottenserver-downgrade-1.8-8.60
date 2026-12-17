#!/usr/bin/env python3
"""Prints SQL that creates the load-test accounts and characters used by loadbot.py.

For disposable test databases only. Each account `<prefix><n>` (password
"loadbot") gets one level-100 character `<Prefix><n>`, placed at the temple of
the given town (position 0,0,0 means "temple" on login).

  python3 tools/loadbot/seed_accounts.py --count 500 | mysql <test database>
"""

import argparse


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

    level = args.level
    experience = (50 * (level - 1) ** 3 - 150 * (level - 1) ** 2 + 400 * (level - 1)) // 3
    print("START TRANSACTION;")
    for n in range(args.first, args.first + args.count):
        account_id = args.first_account_id + n
        print(f"INSERT IGNORE INTO `accounts` (`id`, `name`, `password`, `type`) VALUES "
              f"({account_id}, '{args.account_prefix}{n}', SHA1('{args.password}'), 1);")
        print(f"INSERT IGNORE INTO `players` (`name`, `account_id`, `level`, `vocation`, `health`, `healthmax`, "
              f"`experience`, `mana`, `manamax`, `cap`, `town_id`, `conditions`) VALUES "
              f"('{args.char_prefix}{n}', {account_id}, {level}, 4, {args.health}, {args.health}, {experience}, "
              f"1000, 1000, 10000, {args.town}, '');")
    print("COMMIT;")


if __name__ == "__main__":
    main()
