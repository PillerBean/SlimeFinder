# SlimeFinder Release Policy

This file is a hard constraint for agents and maintainers working in this repository.

## Stable releases require explicit user approval

- **Never publish a stable / Latest GitHub Release without the user explicitly approving a stable release.**
  This applies to every release, including hotfixes for an existing stable version.
- Building, packaging, testing, and uploading a **Pre-release** test build is allowed when the task calls for it.
- A stable release means all of the following:
  - GitHub Release is not marked `Pre-release`;
  - `make_latest` is `true` or the release otherwise becomes Latest;
  - README / Wiki / `version.json` claim a new current stable version.

## Default behavior

- Default to **Pre-release** (`prerelease=true`, `make_latest=false`).
- Do not change a release from Pre-release to stable, and do not create a new stable release, unless the user explicitly says to publish a formal/stable release.
- A request to “fix”, “publish”, “update the release”, or “hotfix” does **not** grant stable-release permission.
- When withdrawing stable status, set `prerelease=true` and `make_latest=false`; restore the stable manifest to the last approved stable version.

## Manifest rules

- `version.json` is the stable channel and must point to the last **user-approved** stable release.
- `version-beta.json` is the test channel and may point to the newest test build.
- Never generate or rewrite the stable manifest to point at an unapproved release.
