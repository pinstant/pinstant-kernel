# Grouped scrolling lists

Emulated uses a shared group-header geometry helper (`src/ui/ui_group_header.h`).
Reserve the header height above the focused child when computing the scroll target.
This keeps the entire header below navigation whether entering a group from above
or below, and also when navigating later rows of a large group.

The header stays at its natural position until it reaches the content viewport top.
It then floats there; the group end pushes it out as the following group arrives.
Paint its theme-background backplate and content after the children and the
navigation gradient, clipped below the navigation bar. The fade must not dim
a pinned wordmark. While pinned,
clip children below the header. Keep offscreen items registered for keyboard and
controller navigation, but use the same clip rectangle for pointer picking and
focus decoration so covered content cannot receive clicks or draw over the header.

System wordmarks use a cached padded Gaussian blur of their alpha silhouette,
tinted white on dark themes and black on light themes. Original RGB and alpha stay
unchanged. The halo texture is released alongside its parent cached artwork and
requires no rebuild when changing themes. This treatment is shared by grouped
headers, system tiles and system detail pages.

Validation: `python3 test/ui/test_group_headers.py` exercises first/later rows,
header pinning and push-off, pointer occlusion, and halo alpha/padding/source
preservation. `test/ui_host/build.sh` builds the actual renderer for host preview.

Artwork is bounded to 24 MiB, conservatively counting complete mip chains and
per-level padding. Card/cover thumbnails use 512-pixel textures. Eviction excludes
textures touched in the frame currently being built, so queued GPU draws retain
valid image references. `test/ui/test_art_budget.py` exercises 1,000 scrolling cards.
