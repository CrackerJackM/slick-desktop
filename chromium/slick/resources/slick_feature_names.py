# Copyright 2026 Redline Development
# Use of this source code is governed by the GPL-3.0 license that can be
# found in the LICENSE file.
"""Slick's names for features Chromium already has: tab groups are Bays, themes are Wraps and the
task manager is Dyno. layer.py copies this next to Helium's name_substitution_utils.py, which
calls it on every English string. Other languages keep their own ordinary words.
"""
import re

# Prompts that ask for permission keep the words people know.
KEEP = re.compile(r'IDS_EXTENSION_PROMPT_')

TAB_GROUP = re.compile(r'\btab[ -](group)(s?)\b', re.I)
TASK_MANAGER = re.compile(r'\btask manager\b', re.I)

# In these, a plain "group" is a tab group too. "to group related tabs" is the verb and stays.
GROUP_MESSAGES = re.compile(
    r'IDS_(TAB_GROUP|TAB_CXMENU_|TABS_TITLE_CXMENU|(HISTORY_CLOSED_)?(REOPEN|RESTORE)_GROUP|'
    r'OPEN_GROUP_IN_BROWSER_MENU|NEW_TAB_IN_GROUP|TAB_AX_|GROUP_AX_LABEL|'
    r'TUTORIAL_(TAB_GROUP|ADD_TAB)|DATA_SHARING_)')
GROUP = re.compile(r'\b(group)(s?)\b(?! (?:related|tabs)\b)', re.I)

# Only Slick's own look. The web store, page colours and reading mode still say theme.
THEME_MESSAGES = re.compile(
    r'IDS_(SETTINGS_THEMES|SETTINGS_RESET_TO_DEFAULT_THEME|SETTINGS_PICK_A_THEME_COLOR|'
    r'THEME_INSTALL_INFOBAR_LABEL|EXTENSION_EXTERNAL_INSTALL_ALERT_THEME|NEW_TAB_ATTRIBUTION_INTRO|'
    r'NTP_CUSTOMIZE_THEMES_HEADER|NTP_CUSTOMIZE_CHROME_\w+|NTP_THEMES_CONTAINER_LABEL|'
    r'NTP_THEME_MANAGED_DIALOG_\w+|TUTORIAL_CUSTOMIZE_CHROME_\w+_THEME)$')
THEME = re.compile(r'\b(theme)(s?)\b', re.I)


def like(found, word):
    return word.capitalize() if found[0].isupper() else word


def swap(regex, word, text):
    return regex.sub(lambda m: like(m[0], word) + m[2], text)


def rename(message):
    """Renames the features in one <message>. Returns whether anything changed."""
    name = message.get('name', '')
    if KEEP.match(name):
        return False

    def fix(text):
        if not text:
            return text
        text = swap(TAB_GROUP, 'bay', text)
        text = TASK_MANAGER.sub('Dyno', text)
        if GROUP_MESSAGES.match(name):
            text = swap(GROUP, 'bay', text)
        if THEME_MESSAGES.match(name):
            text = swap(THEME, 'wrap', text)
        return text

    changed = False
    text = fix(message.text)
    if text != message.text:
        message.text, changed = text, True
    for child in message:
        tail = fix(child.tail)
        if tail != child.tail:
            child.tail, changed = tail, True
    return changed
