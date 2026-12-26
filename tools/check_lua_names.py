#!/usr/bin/env python3
"""Fails when an active Lua script uses a global or calls a method that nothing defines.

Lua only reports such a name when the line runs, so a misspelt constant or a method of
another server stays hidden until a player uses the spell, item or command.

  python3 tools/check_lua_names.py            # needs luac on the PATH, or LUAC=/path/to/luac

Names come from the C++ sources, .luacheckrc and the scripts themselves. It does not know
the type of an object: a method counts as defined when any class has one with that name.
A name tested first (`if player.foo then`) is accepted.
"""

import collections
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys

LUAC = os.environ.get("LUAC") or next(filter(None, map(shutil.which, ("luac5.5", "luac5.4", "luac"))), "luac")
# Not loaded by default, or templates to copy.
SKIP = re.compile(r"^data/npc/crystalserver/|/#")
TOKENS = re.compile(r"""--\[(=*)\[.*?\]\1\]|--[^\n]*|\[(=*)\[.*?\]\2\]|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'""", re.S)
LUA_GLOBALS = set(
    "assert collectgarbage dofile error getmetatable ipairs load loadfile next pairs pcall print rawequal rawget "
    "rawset rawlen require select setmetatable tonumber tostring type xpcall _G _VERSION _ENV string table math io "
    "os debug utf8 coroutine package warn self".split())
LUA_METHODS = set("byte char find format gmatch gsub len lower match rep reverse sub upper close read write lines "
                  "seek flush setvbuf".split())
# Known gaps: the engine or the port has no such feature yet. Do not add a name to hide a typo.
KNOWN = {
    # data/startup/others/functions.lua, only reached by a call that is commented out
    "getGlobalStorage", "setGlobalStorage",
    # inside pcall in data/lib/others/soulpit.lua
    "addAttackSpell",
    # spells no monster uses
    "applyZoneEffect",
    # placeholders of the commented template in data/startup/tables
    "xxxxx", "yyyyy",
    # optional callbacks of NPC modules and of Class
    "constructor", "callbackOnAddFocus", "callbackOnCreatureAppear", "callbackOnCreatureDisappear",
    "callbackOnCreatureSay", "callbackOnFarewell", "callbackOnGreet", "callbackOnMessageDefault",
    "callbackOnPlayerCloseChannel", "callbackOnPlayerEndTrade", "callbackOnReleaseFocus", "callbackOnTradeRequest",
}


def git_files(*patterns):
    out = subprocess.run(["git", "ls-files", "-z", *patterns], check=True, capture_output=True, text=True).stdout
    return [name for name in out.split("\0") if name]


def read(path):
    with open(path, encoding="utf-8", errors="replace") as file:
        return file.read()


def strip(text):
    """The code without comments and string contents; line numbers stay the same."""
    # One pass, so that a comment mark inside a string (or a quote inside a comment) is not taken for one.
    return TOKENS.sub(lambda m: ("" if m[0].startswith("--") else '""') + "\n" * m[0].count("\n"), text)


def globals_of(path):
    run = subprocess.run([LUAC, "-l", "-p", path], capture_output=True, text=True, errors="replace")
    if run.returncode != 0:
        return path, run.stderr.strip(), []
    return path, None, re.findall(r'\[(\d+)\]\s+(GET|SET)TABUP\s.*;\s*_ENV "([^"]+)"', run.stdout)


def main():
    scripts = git_files("data/*.lua")
    engine = "\n".join(read(path) for path in git_files("src/*.cpp", "src/*.h") if "/tests/" not in path)
    known = KNOWN | LUA_GLOBALS | set(re.findall(r'"([A-Za-z_]\w*)"', read(".luacheckrc")))
    # Names the engine gives to Lua: registered by name, or enums registered under their own name.
    exported = set(re.findall(r'"([A-Za-z_]\w*)"', engine))
    exported.update(re.findall(r"registerEnum\w*\((?:\w+,\s*)?(?:\w+::)*(\w+)\)", engine))
    code = {path: strip(read(path)) for path in scripts}
    problems = []

    assigned, used = set(), []
    with concurrent.futures.ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        for path, failure, names in pool.map(globals_of, scripts):
            if failure:
                problems.append((path, 0, failure))
            for line, kind, name in names:
                if kind == "SET":
                    assigned.add(name)
                elif not SKIP.search(path):
                    used.append((path, int(line), name))
    everything = "\n".join(code.values())
    # luac loads the names of a chunk with many constants differently: also read the assignments.
    assigned.update(re.findall(r"(?:^|\bthen\s+)(\w+)\s*=(?!=)", everything, flags=re.M))
    guarded = {}
    for path, line, name in used:
        if name in assigned or name in known or name in exported:
            continue
        if (path, name) not in guarded:
            guarded[path, name] = re.search(
                rf"(\b(if|elseif|and|or|not)|type\()\s*{name}\b\s*(then|and|or|==|~=|\))|\b{name}\s+(and|or)\b", code[path])
        if not guarded[path, name]:
            problems.append((path, line, f"global '{name}' is never defined"))

    methods = LUA_METHODS | KNOWN | exported
    for text in code.values():
        for pattern in (r"function\s+[\w.]+[.:](\w+)\s*\(", r"function\s+(\w+)\s*\(", r"\b(\w+)\s*=\s*function",
                        r"[\w\]]\.(\w+)\s*=(?!=)", r"[{,]\s*(\w+)\s*=(?!=)"):
            methods.update(re.findall(pattern, text))
    for path, text in code.items():
        if SKIP.search(path):
            continue
        for match in re.finditer(r"[\w)\]]:(\w+)\s*[({\"]", text):
            name = match[1]
            if name not in methods and not re.search(rf"\w\.{name}\b", text):
                problems.append((path, text.count("\n", 0, match.start()) + 1, f"method '{name}' is never defined"))

    for path, line, message in sorted(set(problems)):
        print(f"{path}:{line}: {message}")
    counts = collections.Counter(path for path, _, _ in problems)
    print(f"{len(scripts)} scripts checked, {len(set(problems))} problem(s) in {len(counts)} file(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
