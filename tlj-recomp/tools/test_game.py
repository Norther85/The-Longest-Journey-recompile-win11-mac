#!/usr/bin/env python3
"""A game folder for test runs, work/game-test: the data linked to game/, with
its own preferences.ini and no saves, so a test never touches the player's.

    py -3 tools/test_game.py            make it, or put its settings back
    build\\tlj.exe --run --headless --game work\\game-test ...
"""
import os
import shutil
import subprocess

from rebase import GAME, LANG

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.realpath(GAME)
DST = os.path.join(ROOT, 'work', 'game-test' + ('' if LANG == 'en' else '-' + LANG))
OWN = {'preferences.ini', 'save'}

os.makedirs(DST, exist_ok=True)
for n in os.listdir(SRC):
    s, d = os.path.join(SRC, n), os.path.join(DST, n)
    if n.lower() in OWN or os.path.lexists(d):
        continue
    if os.path.isdir(s):
        subprocess.run(['cmd', '/c', 'mklink', '/J', d, s], check=True, stdout=subprocess.DEVNULL)
    elif n.lower().endswith(('.ini', '.txt', '.log')):
        shutil.copy2(s, d)               # small and maybe written to
    else:
        os.link(s, d)
orig = os.path.join(ROOT, 'work', 'preferences.ini.orig')
with open(orig, encoding='latin-1', newline='') as f:
    text = f.read().replace('bool_UseHardware=1', 'bool_UseHardware=0')   # GOG's own change
with open(os.path.join(DST, 'preferences.ini'), 'w', encoding='latin-1', newline='') as f:
    f.write(text)
print(DST)
