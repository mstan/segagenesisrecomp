# Loaded cartridge mods

A title keeps the original retail cartridge as its build and launcher input.
Optional translations and other image patches are declared as `GenesisImageMod`
data in `GameSpec.image_mods`. The shared runner owns the Mods controls, saved
selection, patch parsing and application. No title launcher or patching script
is needed.

Each descriptor names an installed IPS/BPS resource, its SHA256, the expected
result SHA256 and size, and the initial enabled state. The runner applies the
selected changes to memory before guest execution. Original files are never
destinations. Disabling a patch starts from the original cartridge again.
The guarded transaction preserves target identity, expected bytes, conflict
checking, plan identity and rollback. Effective loaded length is separate from
the original cartridge identity, so expansion does not require accepting an
already-patched cartridge as the input.

Native function entries compare their decoded instruction spans with the
verified original. Changed instructions execute through the counted live-byte
fallback; unchanged code remains native. This entry contract covers patches
published before Play. It does not claim to invalidate a native body already
executing when an instruction changes, and does not prohibit image writes.

## Build-host resource preparation

Ordinary tracked patch files use the existing program `resources` list. When
an upstream distribution must stay intact and no patch bytes should live in
the title repository, a program can declare `external_resources` instead:

```json
{
  "url": "https://example.org/releases/translation.zip",
  "sha256": "<archive SHA256>",
  "bytes": 12345,
  "format": "zip",
  "archive_destination": "licenses/translation/upstream.zip",
  "members": [{
    "source": "translation/english.ips",
    "sha256": "<member SHA256>",
    "destination": "mods/translation/english.ips"
  }]
}
```

The shared build entry fetches and checks the archive in the build tree, then
stages the declared members beside the executable. ZIP uses the build host's
Python; 7z additionally requires 7-Zip on the build host. The release contains
the prepared resources, not a downloader or an archive utility. The shared
packager checks the same identities, preserves the unmodified upstream archive,
and records its URL and hashes in `SOURCE.json`. Normal release asset/path
checks still apply. Include the required upstream credits and terms.
