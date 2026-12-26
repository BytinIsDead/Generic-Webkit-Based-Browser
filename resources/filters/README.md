# GWB Shield filter lists

`gwb-default.txt` is the browser's built-in, clean-room filter list (APSL 2.0, the same
license as GWB). It blocks common ad networks, trackers and ad elements, works offline,
and uses the same Adblock Plus / uBlock Origin filter syntax that the native compiler in
`core/src/adblock.cpp` turns into WebKit content-blocker rules.

GWB Shield can also download full filter lists on request from their official servers
into the user's `<data folder>/filters` directory:

| File | Source | License |
| --- | --- | --- |
| `ublock-filters.txt`, `ublock-quick-fixes.txt`, `ublock-unbreak.txt`, `ublock-privacy.txt`, `ublock-badware.txt` | [uBlock Origin uAssets](https://github.com/uBlockOrigin/uAssets) | GPLv3 |
| `easylist.txt` | [EasyList](https://easylist.to/easylist/easylist.txt) | GPLv3 / CC BY-SA 3.0 |
| `easyprivacy.txt` | [EasyPrivacy](https://easylist.to/easylist/easyprivacy.txt) | GPLv3 / CC BY-SA 3.0 |

Those third-party lists are **not** part of the GWB repository or release packages; they
are data downloaded at runtime into the user's data folder, with attribution in Shield
settings. If uBlock Origin is installed as an extension, its bundled lists are also
discovered and compiled.

You can add your own rules in `filters/my-filters.txt` (also editable in the Settings window,
Shield -> My filters). The compiler accepts network filters (`||host^`, wildcards, `^`
separators, `|` anchors, `domain=`/`from=`, first/third-party, `match-case`, resource types such
as `script`, `image`, `stylesheet`, `font`, `media`, `xmlhttprequest`, `websocket`, `ping`,
`subdocument`, `document`, `popup`, negated types with `~`), exceptions (`@@`, including
`$document`, `$elemhide`, `$generichide`, `$specifichide`), cosmetic filters (`##`, `#@#`),
ABP extended selectors (`#?#`), procedural operators (`:has-text`, `:matches-css`, `:upward`,
`:xpath`, `:nth-ancestor`, `:matches-attr`, `:matches-path`, `:remove`, `:style`, ...), style
filters (`#$#`, `:style(...)`), HTML filters (`##^`), scriptlets (`##+js(name, ...)`, with
uBlock Origin scriptlet aliases), hosts-file lines (`0.0.0.0 domain`) and `$badfilter`.
Options that WebKit content blockers cannot express (`redirect=`, `removeparam`, `csp=`, `to=`,
`denyallow=`, `method=`, regular-expression filters, `trusted-*` scriptlets) are skipped and
shown in the Shield statistics.
