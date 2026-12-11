# Pinstant dashboard: design brief for mockups

This describes what the console's home screen (the "dashboard") needs to show
and let the player do. It is written for an image generator / designer to make
mockups. It describes features and content, not an existing design: feel free
to invent the visual style.

## The product

- **Pinstant** is a small games console (a Raspberry Pi 400, a keyboard-shaped
  computer) plugged into a TV.
- It is built for fun: retro and indie games, ports of classic PC games,
  emulators, and brand-new homebrew games.
- Games are installed on **SD cards** ("game cards"). The player can swap
  cards; each card holds a library of games.
- Games come from an online **marketplace** (all free for now).
- The player has an **account** for their library and **cloud saves**.
- It works fully offline. Online adds the store, updates and save sync.

## Viewing conditions

- 1920x1080 TV screen, viewed from a sofa 2–3 metres away. Large type,
  generous spacing, high contrast, nothing tiny.
- Controlled with a **keyboard or gamepad**: arrows / D-pad move a clearly
  visible **focus highlight**; Enter / A selects; Esc / B goes back. There is no
  mouse pointer.
- Everything must be readable at a glance. The game artwork is the star.
- Leave a safe margin of about 5% around the edges of the screen.

## Game artwork every game provides

Mockups should show these images in use:

| Image | Shape | Notes |
|---|---|---|
| Icon | square | small tiles and lists; the UI rounds the corners |
| Hero | very wide, about 3:1 | big key-art banner, no text in the image; the subject is on the right |
| Logo | transparent | the game's title as artwork, placed over the hero |
| Card | 16:9 | game tiles; may include the title |
| Cover | portrait 2:3 | "box art" views |
| Screenshots | 16:9 | store pages |

For mockups, use made-up games, for example:
- **Embervale**: cosy pixel-art adventure, sunset colours.
- **Starlit Racers**: neon arcade racing.
- **Mosslight**: forest platformer with a glowing spirit.
- **Circuit Haven**: cyberpunk city builder.
- **Skymeadow**: floating-island farming sim.
- **Fractal Depths**: crystal cave roguelike.

## Global layout

- **Top bar:**
  - **Left:** the Pinstant logo, then the signed-in player's avatar and name,
    or "Sign in".
  - **Middle:** a row of tabs: **Home · Games · Store · Library · Settings**.
  - **Right:** status icons: game card (inserted / missing), network (wired /
    offline), cloud-sync state (synced / syncing / offline), download in
    progress, clock.
- **Bottom hint bar:** small key/button hints for the current screen, for
  example "Enter Select · Esc Back · Home Menu".
- **Toasts:** brief notifications that slide in at the top right, for example
  "Game card inserted: 12 games", "Quake updated to 1.2",
  "Saves synced", "Card removed".

## Screens

### 1. Home

The first thing the player sees.

- **Hero area**, the top third or so, full width:
  - the hero art of the most recently played game (or a featured store game),
    with that game's logo over the left side;
  - beneath the logo, a short line ("Last played 2 hours ago",
    "Update available", "Suspended: resume where you left off");
  - big buttons: **Play** or **Resume**, **Details**, and **Quit** if the game
    is suspended;
  - the hero changes as the player moves along the shelf below.
- **"Continue playing" shelf:** a horizontal row of large game cards (16:9)
  for recently played games. The focused card grows slightly and glows.
  - One card may be marked **Suspended** with a small pause badge.
  - Cards for games not on the current card are greyed out with a
    "Card not inserted" note.
- **Second shelf: "From the store"**, with new and updated games, each
  showing a rating and a "Free" tag.
- **Small info panel** (right side, or a third shelf):
  - game card: name, space used / free as a bar;
  - downloads in progress, with progress bars;
  - friends online (a future feature: show 2–3 avatars with "playing X").

### 2. Games (installed)

Everything installed on the current game card.

- A grid of game cards (16:9 or covers, the player can switch), with title
  underneath.
- Small badges on cards: "Update", "New", "Suspended", age rating (e.g. PEGI
  16).
- Sort / filter chips at the top: Recent · A–Z · Category · Size.
- Empty state, when there's no card: a friendly illustration of an SD card
  going into the console, and the text "Insert a game card to see your games".
- Empty state, for a card with no games: "This card has no games yet", with a
  button **Browse the store**.

### 3. Game details

Opened from any game.

- Full-width hero with the logo at the top.
- Action buttons: **Play** (or **Install** / **Update** with size and a
  progress bar during download), **Delete from card**, and a **More by
  <creator>** link.
- Info block:
  - category;
  - age rating badge;
  - creator name (selectable);
  - version;
  - size on card;
  - last played;
  - cloud-save status ("Saves synced 5 min ago");
  - licence, e.g. "Open source: GPL-2.0".
- Description text, 3–6 lines.
- A strip of screenshots; selecting one opens it full screen.
- Star rating (average plus the number of ratings), and "Your rating" if
  owned.
- Links: Website, Source code (GitHub).
- A "Saves" panel: list of save files with dates, cloud/local status, and
  "Restore an older save".

### 4. Store (marketplace)

- Top: a **featured hero carousel**: big hero art with logo and a "Get"
  button, and dots to show multiple featured games.
- A search box (focusable, opens an on-screen keyboard when using a gamepad).
- Category chips: Action · Adventure · Puzzle · Racing · Shooter ·
  Platformer · Emulators · Dashboards · Tools.
- Shelves: "New", "Recently updated", "Top rated", "Open source",
  "Dashboards" (alternative home screens).
- Each store tile shows:
  - card art and title;
  - creator;
  - star rating;
  - age rating;
  - size;
  - a state: **Free**, **Installed**, **Update**, or **Downloading 42%**.
- **Creator page:** banner, avatar, name, short bio, links, and a grid of their
  games.
- **Offline state:** "Store unavailable offline. Your installed games still
  work."

### 5. Library

Every game the player owns on their account, installed or not.

- Toggle: **All · On this card · Not installed**.
- List or grid with cover art; non-installed games show a download button and
  their size.
- Shows which card a game is on, if the console knows ("On card
  'Blue 128GB'").

### 6. Settings

- **Game card:**
  - card name;
  - capacity bar (used / free);
  - file system;
  - **Rename card**;
  - **Set up this card**, **Format card** (red, with a warning);
  - **Check card**.
- **Account:**
  - avatar, name;
  - **Sign in / Sign out**;
  - the cloud saves on/off switch, and the time of the last sync.
- **Network:** connected/offline, IP address, marketplace status.
- **Display & sound:** resolution, overscan, volume (future).
- **Dashboard:** choose which dashboard (home screen) to use, from the
  installed ones.
- **System:** console name, software version, "Check for updates", storage,
  temperature and clock speed, licences/about.
- **Developer:** the debug-overlay toggle (also the F3 key).

## Dialogs and special states

Mock these as modal panels over a dimmed dashboard.

1. **New card inserted, not set up:**
   - title "This card isn't set up for games";
   - card name and size;
   - two choices:
     - **Use this card**: "keeps your files, adds a games folder";
     - **Format card**: "erases everything".
2. **Format confirmation** (a two-step, serious tone, red accent):
   - "Erase *Blue 128GB*? Everything on this card will be deleted. This can't
     be undone.";
   - buttons **Cancel** (focused by default) and **Erase card**;
   - then a progress screen.
3. **Card from a newer system:** "This card was set up by a newer version of
   Pinstant. Update your console to use it.", with **OK**.
4. **Card removed while a game was running:** "The game card was removed. Your
   progress up to the last save is safe."
5. **Sign in:**
   - "Sign in on your phone or computer";
   - a large short code (e.g. **K7Q-9MX**) and the address to visit;
   - a QR code;
   - a spinner: "Waiting for you to sign in…".
6. **Downloading / updating:**
   - a game card with a progress bar;
   - "Downloading update 2 of 3 · 14 MB of 38 MB · 12 s left";
   - **Pause** and **Cancel** buttons.
7. **Save conflict info** (just a notice, no choice needed): "Your newest save
   was kept. The other copy is saved as a backup."

## The in-game menu (system overlay)

A separate, smaller design that appears **over a running game** when the
player presses **Home** (or the gamepad's guide button). The game freezes
behind it.

- A translucent side panel or bottom sheet (the game stays visible, dimmed,
  behind it).
- At the top: the game's icon and title, play time this session, the clock,
  and battery/network/sync icons.
- Big buttons:
  - **Resume**;
  - **Suspend & go home** ("keeps your place");
  - **Quit game**, with a confirm "Quit Quake? Unsaved progress will be lost.".
- Smaller items: Screenshot, Debug overlay on/off, Settings shortcut.
- Future items (show them as "coming soon" or include them as a vision):
  - **Friends** (online list with "Join" buttons);
  - **Messages**;
  - **Invite to game**;
  - **Create multiplayer session**: a session card with a join code, a
    player list with avatars, "Ready" ticks, and **Start**.

## Boot and empty moments

- **Boot splash:** the Pinstant logo on a calm background with a subtle
  animation; no text except a small version number.
- **First run** (no card, not signed in): a welcome screen with three steps:
  "Insert a game card", "Connect to the network", "Sign in (optional)".

## Style direction (suggestions, not rules)

- Feels like a modern games console home screen: bold game art, smooth
  depth (soft shadows, slight glass/blur on panels), one strong accent colour
  for focus and primary buttons.
- **Dark theme by default** (TVs in living rooms). A light theme is optional.
- **Rounded corners** on tiles and panels; the focused item gets a bright
  outline or glow plus a slight scale-up.
- **Typography:** a clean geometric sans-serif, big titles, at most two
  weights.
- Friendly, playful, not corporate. It should make homebrew and retro games
  look as premium as big releases.
- **Accessibility:**
  - high contrast for text;
  - never rely on colour alone (badges have icons and words);
  - focus must always be obvious.

## Mockups wanted

1. Home, with a game hero focused and a suspended game in "Continue playing".
2. Games grid (installed games), with update/new badges.
3. Game details page.
4. Store front, with the featured carousel and shelves.
5. Settings → Game card, with the Format dialog open.
6. The "card isn't set up" dialog.
7. Sign-in screen with a big code.
8. The in-game Home overlay over a dark shooter game, including the future
   multiplayer-session panel.
