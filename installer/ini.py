"""dkb.ini: set the game language and keep everything else (keys and syntax as runtime/cfg.c reads them).

A new file starts from dkb.ini.example, whose lines are all commented defaults. The language goes into `lang`
(a Switch language code, runtime/ov_system.c): an active `lang = ...` line is rewritten in place, else the commented
`# lang = ...` line of the example is activated, else the line is added to [language] (created at the end if
missing). Other lines, comments and line order stay as they are.
"""
import os
import re
from pathlib import Path

# runtime/ov_system.c: the codes DKB_LANG offers. Each language appears once, under the code the game accepts.
LANGUAGES = ('ja', 'en-US', 'en-GB', 'fr', 'fr-CA', 'de', 'it', 'es', 'es-419', 'nl', 'pt', 'pt-BR', 'ru', 'ko',
             'zh-Hans', 'zh-Hant', 'pl', 'th')
# Older installer builds wrote these two codes; they are read as the canonical ones and rewritten on the next install.
ALIASES = {'zh-CN': 'zh-Hans', 'zh-TW': 'zh-Hant'}
# Their text falls back to the Switch shared fonts (runtime/ov_system.c), which the installer does not extract.
NEED_SHARED_FONTS = ('ko', 'zh-Hans', 'zh-Hant')

ACTIVE = re.compile(r'^(\s*)(?:dkb_)?lang(\s*=\s*)(.*?)(\s*)$', re.IGNORECASE)
COMMENTED = re.compile(r'^\s*[#;]\s*(?:dkb_)?lang\s*=.*$', re.IGNORECASE)
SECTION = re.compile(r'^\s*\[(.*)\]\s*$')


def canonical_language(lang):
    """The code LANGUAGES lists for lang: an alias of an older installer build is mapped, anything else is kept."""
    return ALIASES.get(lang, lang)


def set_language(text, lang):
    """text with `lang = <lang>` (an alias written as its canonical code); see the module docstring."""
    lang = canonical_language(lang)
    lines = text.splitlines()
    for i, line in enumerate(lines):
        m = ACTIVE.match(line)
        if m:
            lines[i] = f'{m.group(1)}lang{m.group(2)}{lang}'
            return '\n'.join(lines) + '\n'
    for i, line in enumerate(lines):
        if COMMENTED.match(line):
            lines[i] = f'lang = {lang}'
            return '\n'.join(lines) + '\n'
    for i, line in enumerate(lines):
        m = SECTION.match(line)
        if m and m.group(1).strip().lower() == 'language':
            lines.insert(i + 1, f'lang = {lang}')
            return '\n'.join(lines) + '\n'
    if lines and lines[-1].strip():
        lines.append('')
    lines += ['[language]', f'lang = {lang}']
    return '\n'.join(lines) + '\n'


def get_language(text):
    for line in text.splitlines():
        m = ACTIVE.match(line)
        if m:
            return m.group(3)
    return None


def get_value(text, key):
    """The value of key in dkb.ini's text as runtime/cfg.c cfg_load reads it: a key without "DKB_" (the prefix is
    accepted), case ignored; the value trimmed and out of double quotes; an empty value leaves the key unset; the later
    line wins; lines starting with '#', ';' or '[' are not settings. None when unset."""
    want, found = key.upper(), None
    for line in text.lstrip('\ufeff').split('\n'):
        s = line.strip(' \t\r')
        if not s or s[0] in '#;[' or '=' not in s:
            continue
        name, value = (part.strip(' \t\r') for part in s.split('=', 1))
        name = name.upper()
        name = name[4:] if name.startswith('DKB_') else name
        if len(value) >= 2 and value[0] == value[-1] == '"':
            value = value[1:-1]
        if name == want and value:
            found = value
    return found


def set_value(text, key, value, section):
    """text with the last active `key = value` line (the one that counts) rewritten, or added to [section]; value None removes active lines."""
    active = re.compile(r'^\s*(?:dkb_)?' + re.escape(key) + r'\s*=', re.IGNORECASE)
    lines = [line for line in text.splitlines() if value is not None or not active.match(line)]
    if value is not None:
        at = next((i for i in reversed(range(len(lines))) if active.match(lines[i])), None)
        if at is not None:
            lines[at] = f'{key} = {value}'
        else:
            at = next((i for i, line in enumerate(lines)
                       if SECTION.match(line) and SECTION.match(line).group(1).strip().lower() == section), None)
            if at is None:
                if lines and lines[-1].strip():
                    lines.append('')
                lines.append(f'[{section}]')
                at = len(lines) - 1
            lines.insert(at + 1, f'{key} = {value}')
    return '\n'.join(lines) + '\n'


def write(dest, lang, example=None, name='dkb.ini', fallback=None, change=None):
    """Write dest/<name> with lang (or, given change, with change(text) instead); an existing file keeps its other
    lines. Without that file, an existing dest/<fallback> (the older name) is the starting text. Returns the path."""
    path = Path(dest) / name
    old = Path(dest) / fallback if fallback else None
    if path.is_file() or (old and old.is_file()):
        text = (path if path.is_file() else old).read_text(encoding='utf-8-sig')
    elif example and Path(example).is_file():
        text = Path(example).read_text(encoding='utf-8')
    else:
        text = ''
    new = change(text) if change else set_language(text, lang)
    if path.is_file() and new == text:
        return path
    tmp = path.with_name(name + '.tmp')
    tmp.write_text(new, encoding='utf-8', newline='\n')
    os.replace(tmp, path)
    return path
