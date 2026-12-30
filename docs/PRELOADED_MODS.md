# Preloaded feature controls

The shared runner reads trusted package metadata from
`mods/preloaded/packages/<package>/<version>/manifest.toml`. A title declares
that directory in its ordinary distribution resources. The shared build entry
indexes manifest paths; their features and options are read from the bundled
files at launch, including SDL's APK asset reader on Android.

The host supports declarative features and Boolean, choice and integer options.
It shows their names, groups, descriptions, author and source fields on the
existing Mods page alongside the engine's controls. It does not load native
code from a package. A title keeps its own data and statically linked hooks.

Each `[[target]]` names the title's `GameSpec.short_name` and the original
cartridge's lowercase SHA256. The loader filters by game ID; runtime feature
queries also require the verified original image hash to match. Failure to
read a package or match an image leaves the original game available. A package
that cannot be read is shown on the Mods page at once. With verified-cartridge
notifications, an image mismatch appears as soon as the launcher validates
the selected original. Older launcher headers bind the hash at game start,
so they can show a mismatch only on a Mods page opened afterward.

Preferences share `settings.ini` with the common controls:

```ini
[mods.preloaded/example.localization/localization]
enabled = 1
language = "en"
```

A feature's section is written only once the player has a choice for it:
one loaded from this file or migrated from a legacy file, or one made on the
Mods page. An untouched feature is not written and keeps following its
manifest default, so a later default change reaches existing players. Writing
a feature's section stores all of its options. Other `[mods.preloaded/...]`
sections that no bundled feature of this program claims (for example another
program of the same title sharing this file) are kept and written back
unchanged, up to 256 sections of 64 keys each.

The ordinary UI-thread commit saves common controls and these choices together.
This provider performs no background preparation or whole-chain worker commit.
Changes apply when the title queries them at its next activation/reset boundary.

## Title hook API

Include `preloaded_mods.h`; the shared runner initializes the catalog and binds
the verified original image before guest execution.

```c
int on = genesis_preloaded_mod_feature_enabled("example.localization", "localization");
char language[16];
int has_language = genesis_preloaded_mod_option("example.localization", "localization",
                                               "language", language, sizeof language);
```

Latch the result at the title's own safe activation point. Runtime hooks retain
their ordinary memory guards, state serialization and failure behavior. Report
one plain player-facing sentence when a requested feature cannot be applied:

```c
genesis_preloaded_mod_report_error("example.localization", "localization",
                                  "English could not be applied to the selected content.");
```

Keep the base game running. Pass `NULL` as the reason after a successful retry
to clear the previous message. The report is synchronized with UI reads and
does not change the player's saved enabled choice.

## Trusted plugins

A feature may need code that is part of the executable. The package names it
and never carries it:

```toml
[[plugin]]
feature = "visual-remix"
id = "segagenesisrecomp.visual_remix"
```

An executable registers the plugins it provides before the catalog is read
(`genesis_preloaded_mod_register_plugin`). A feature that names a plugin the
executable does not provide stays off, shows "This build does not include the
plugin this mod needs." on its Mods row and, when the player had enabled it,
prints that sentence once at startup. `genesis_preloaded_mod_plugin_package`
returns the enabled, compatible package that names a plugin, with its
directory. The only plugin today is the optional Visual Remix presentation
adapter; see `VISUAL_REMIX.md`.

## One-time preference migration

A package may declare a previous title preference file as data:

```toml
[[legacy_settings]]
feature = "localization"
file = "old-language.ini"
enabled_key = "enabled"
section = ""
option_keys = { language = "language" }
```

The file must be a basename in the application settings directory. `section`
is optional and defaults to the legacy file's root. An existing shared feature
section always wins. Otherwise the host reads the declared enabled/option keys,
validates them against the manifest and saves the selection through the common
settings writer once. The old file is left intact. A failed save is reported
and retried on the next launch.

When a saved or migrated choice is invalid (an unknown option value or a
malformed enabled value), the feature is turned off and its Mods row shows
"The saved mod choice is unavailable. Choose an option again." while it is
off. Changing the feature or one of its options clears the sentence. The next
save stores the feature as off with valid option values.

No title names, preference filenames, language choices or hook implementations
belong in the engine. The manifest and the title's data/hooks supply them.

## Image identity and linked title hooks

On launcher versions with verified-cartridge notifications, the shared runner
binds the original image SHA as soon as the launcher validates a selection.
An unavailable mod never refuses base-game Play. Older launcher headers bind
the image at game start. Both feature and option queries require the enabled
feature and compatible original image; a reported failure is also printed to
stderr for standalone starts.

The C API is external by default, including title libraries. Only isolated
engine unit targets define `GENESIS_PRELOADED_MODS_STUBS=1`.

Host save envelopes use the CRC captured from the verified original image,
not the mutable loaded cartridge. A title's save hooks restore its own data
overlays after loading. Tracked title `.inc` data contributes to the shared
build identity along with code and metadata, so changed localization content
rejects older snapshots cleanly without migration.
