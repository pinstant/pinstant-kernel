"""Contact sheets of the mini-dash's button hints beside the dashboard's own.

  python3 test/run_context_tab_ui.py                      (the mini-dash pages, build/context_pad_*.ppm)
  bash test/pad_glyphs/capture_dash.sh <dashboard> <sdk> build/pad_glyphs   (the dashboard's hint bar)
  python test/pad_glyphs/preview.py <out dir>             (needs Pillow)
"""
from pathlib import Path
import sys
from PIL import Image, ImageDraw, ImageFont

root = Path(__file__).resolve().parents[2]
build = root / 'build'
out = Path(sys.argv[1]) if len(sys.argv) > 1 else build / 'pad_glyphs'
out.mkdir(parents=True, exist_ok=True)
STYLES = [('keys', 'Keyboard'), ('xbox', 'Xbox pad (and any generic pad)'), ('playstation', 'PlayStation pad'), ('nintendo', 'Nintendo (Switch) pad')]
try:
    font = ImageFont.truetype(str(root / 'src/ui/fonts/PlusJakartaSans[wght].ttf'), 20)
except OSError:
    font = ImageFont.load_default()

def label(d, xy, text, light):
    d.text(xy, text, fill=(40, 36, 46) if light else (200, 196, 208), font=font)

def dash_bar(theme, sty):
    """The dashboard's hint bar (1920x1080 capture): the right-aligned band."""
    im = Image.open(build / 'pad_glyphs' / f'dash_{theme}_hint_{sty}.ppm').convert('RGB')
    return im.crop((1920 - 640, 1080 - 18 - 72, 1920, 1080 - 18))

def mini(theme, sty, what):
    return Image.open(build / f'context_pad_{sty}_{theme}_{what}.ppm').convert('RGB')

# 1. the match: for each input, the dashboard's bar over the mini-dash's same row and its own bar
for theme in ('dark', 'light'):
    light = theme == 'light'
    bg = (244, 242, 247) if light else (13, 11, 16)
    sheet = Image.new('RGB', (1500, 60 + len(STYLES) * 330), bg)
    d = ImageDraw.Draw(sheet)
    label(d, (30, 18), f'Button hints, {theme} theme: the dashboard (top of each pair) and the mini-dash (same row, then its Game tab bar); right: its tab strip and a picker', light)
    for i, (sty, title) in enumerate(STYLES):
        y = 60 + i * 330
        label(d, (30, y + 8), title, light)
        label(d, (30, y + 62), 'dashboard', light); sheet.paste(dash_bar(theme, sty), (170, y + 40))
        rows = mini(theme, sty, 'rows')
        label(d, (30, y + 146), 'mini-dash', light); sheet.paste(rows.crop((0, 4, 640, 4 + 52)), (170, y + 130))
        game = mini(theme, sty, 'game')
        sheet.paste(game.crop((0, 720 - 100, 640, 720)), (170, y + 200))
        sheet.paste(game.crop((0, 130, 640, 210)), (830, y + 40))          # the tab strip's bumper hints
        sheet.paste(mini(theme, sty, 'picker').crop((0, 440, 640, 600)), (830, y + 140))   # the picker's own hint row
    sheet.save(out / f'pad-glyphs-match-{theme}.png')

# 2. every hint row the mini-dash shows, per input, both themes
for theme in ('dark', 'light'):
    rows = [mini(theme, s, 'rows') for s, _ in STYLES]
    w, h = rows[0].size
    sheet = Image.new('RGB', (w * 2 + 30, (h + 44) * 2 + 10), (244, 242, 247) if theme == 'light' else (13, 11, 16))
    d = ImageDraw.Draw(sheet)
    for i, (sty, title) in enumerate(STYLES):
        x, y = (i % 2) * (w + 30), (i // 2) * (h + 44)
        label(d, (x + 40, y + 10), title, theme == 'light')
        sheet.paste(rows[i], (x, y + 44))
    sheet.save(out / f'pad-glyphs-all-rows-{theme}.png')

# 3. whole panels: Game tab, Settings tab and a picker for each input, both themes
for theme in ('dark', 'light'):
    sheet = Image.new('RGB', (640 * 4, 720 * 3))
    for i, (sty, _) in enumerate(STYLES):
        for j, what in enumerate(('game', 'settings', 'picker')):
            sheet.paste(mini(theme, sty, what), (i * 640, j * 720))
    sheet.save(out / f'pad-glyphs-panels-{theme}.png')
# 4. the first tab, the Quit and Shut down screens, the Home key chooser (dark, keyboard hints)
def strip(names, name, w=640, h=720, cols=4):
    ims = [Image.open(build / f'{n}.ppm').convert('RGB') for n, _ in names]
    rows = (len(ims) + cols - 1) // cols
    sheet = Image.new('RGB', (w * cols, (h + 40) * rows), (13, 11, 16))
    d = ImageDraw.Draw(sheet)
    for i, (im, (_, title)) in enumerate(zip(ims, names)):
        x, y = (i % cols) * w, (i // cols) * (h + 40)
        label(d, (x + 20, y + 8), title, False)
        sheet.paste(im, (x, y + 40))
    sheet.save(out / name)

strip([('context_first_tab', 'First tab: a game that can be resumed'), ('context_first_tab_threaded', 'A game that cannot go to the dashboard'), ('context_first_tab_no_game', 'No game open')],
      'phase1-first-tab.png', cols=3)
strip([('context_quit_confirm', 'Quit game: asks first'), ('context_quit_confirm_no_resume', 'Quit game: a game with no resume point'),
       ('context_power_game', 'Shut down: a game is open'), ('context_power_no_resume', 'Shut down: the game cannot be saved'),
       ('context_power_no_game', 'Shut down: nothing open')], 'phase1-quit-and-shutdown.png', cols=5)
strip([('context_settings_home_row', 'Settings: the Home button keys row'), ('context_home_keys', 'The chooser'),
       ('context_home_keys_last', 'The last key stays on')], 'phase1-home-keys.png', cols=3)
# 5. the stop cards, dark over light
cards = [('working', 'Saving the game'), ('closing', 'Closing a game that cannot be saved'), ('restarting', 'Restarting'),
         ('ask_write', 'The write failed'), ('ask_full', 'The card is full'), ('ask_nosnapshot', 'The game cannot be saved'),
         ('ask_write_playstation', 'The question, PlayStation pad'), ('unplug', 'Safe to unplug'), ('unplug_unsaved_keys', 'Safe to unplug, game not saved')]
sheet = Image.new('RGB', (780 * 3, (360 * 2 + 50) * 3), (60, 60, 66))
d = ImageDraw.Draw(sheet)
for i, (n, title) in enumerate(cards):
    x, y = (i % 3) * 780 + 10, (i // 3) * (360 * 2 + 50)
    d.text((x, y + 10), title, fill=(235, 235, 240), font=font)
    for j, theme in enumerate(('dark', 'light')):
        sheet.paste(Image.open(build / f'safestop_{n}_{theme}.ppm').convert('RGB'), (x, y + 44 + j * 356))
sheet.save(out / 'phase1-stop-cards.png')
print('wrote', *sorted(p.name for p in out.glob('*.png')))

# 6. the Status tab's "Update waiting" notice
strip([('context_status_plain', 'Status: nothing waiting'), ('context_status_update_waiting', 'An update waits for the game to be closed'),
       ('context_status_update_waiting_unsaved', 'It waits because the game could not be saved')], 'status-update-waiting.png', cols=3)
# 7. the Devices list: every state, each hint set, both themes; the failure panel; a scan; a failed pairing put right
STY = [('xbox', 'Xbox'), ('playstation', 'PlayStation'), ('nintendo', 'Nintendo'), ('keyboard', 'Keyboard')]
strip([(f'context_devlist_states_{s}_{t}', f'{n} hints, {t}: new, failed, connected, known') for t in ('dark', 'light') for s, n in STY],
      'devices-states.png', h=1080)
strip([(f'context_devlist_failed_{s}_{t}', f'{n} hints, {t}: why it failed, above the actions') for t in ('dark', 'light') for s, n in STY],
      'devices-failed-panel.png', h=1080)
strip([('context_devlist_scan_0_before', '1. Before a scan'), ('context_devlist_scan_1_started', '2. Scan pressed: the spinner is in the button'),
       ('context_devlist_scan_2_spin_a', '3. Scanning (focus moved to the last row)'), ('context_devlist_scan_2_spin_b', '4. A moment later: the spinner has turned'),
       ('context_devlist_scan_3_first_found', '5. First device found: on top, focus stays on its row'),
       ('context_devlist_scan_4_second_found', '6. Second found: under the first'), ('context_devlist_scan_5_third_found', '7. Third found'),
       ('context_devlist_scan_6_pressed_while_scanning', '8. Button pressed while scanning: says so'),
       ('context_devlist_scan_7_done', '9. Scan over: "Scan again" replaces the spinner')], 'devices-scan-sequence.png', h=1080, cols=5)
strip([('context_devlist_flow_0_new', '1. A new device'), ('context_devlist_flow_1_pair', '2. Selected: Pair device'),
       ('context_devlist_flow_2_connecting', '3. Connecting: the row stays put'), ('context_devlist_flow_3_failed', '4. It failed: red, focus still on it'),
       ('context_devlist_flow_4_reason', '5. Selected: the reason, then Try again / Forget'), ('context_devlist_flow_5_trying', '6. Trying again'),
       ('context_devlist_flow_6_connected', '7. Connected: green, with its player'), ('context_devlist_flow_7_connected_actions', '8. Its actions now'),
       ('context_devlist_flow_8_known_failed', '9. A known device that failed keeps "Reconnect"')], 'devices-pair-fail-retry.png', h=1080, cols=5)
# the spinner in the button, enlarged, two frames
a = Image.open(build / 'context_devlist_scan_2_spin_a.ppm').convert('RGB').crop((40, 270, 600, 356))
b = Image.open(build / 'context_devlist_scan_2_spin_b.ppm').convert('RGB').crop((40, 270, 600, 356))
c = Image.open(build / 'context_devlist_scan_7_done.ppm').convert('RGB').crop((40, 270, 600, 356))
sheet = Image.new('RGB', (560 * 2, 86 * 2 * 3))
for i, im in enumerate((a, b, c)):
    sheet.paste(im.resize((1120, 172), Image.LANCZOS), (0, i * 172))
sheet.save(out / 'devices-scan-button.png')
