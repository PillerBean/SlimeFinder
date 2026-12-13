# SlimeFinder Release Policy

This file is a hard constraint for agents and maintainers working in this repository.

## No package / release publication without explicit user approval

- **Never create, publish, or upload a GitHub Release or any package artifact without the user explicitly approving that publication.**
  This includes:
  - stable / Latest releases;
  - Pre-release / test releases;
  - draft releases with uploaded assets;
  - portable zips, installers, or any other download attachment.
- The user's approval must cover **the act of publishing/uploading**, not just “fix it”, “update it”, or “build it”.
- Building and packaging locally for testing is allowed. Uploading the result anywhere does not become allowed because it is a test build.

## Stable releases

- A stable / Latest release additionally requires explicit approval that it is a **formal/stable** release.
- Never mark a release non-prerelease, set `make_latest=true`, or change a Pre-release to stable without that explicit approval.
- Hotfixes to a stable release are subject to the same rule.

## Default behavior

- Default to **local artifact only**. Do not publish a Release unless explicitly instructed.
- Do not change release flags, upload assets, or rewrite `version.json` / `version-beta.json` to point at a package that has not been approved for distribution.
- If an unauthorized release or asset was created, remove it and restore the manifests/docs to the last approved state.
- A request to “fix”, “publish”, “update the release”, “hotfix”, or “以本地更新” does not grant package-publication permission.

## Manifest rules

- `version.json` is the stable channel and must point to the last **user-approved stable** release.
- `version-beta.json` may point only to a package that the user has approved making available.
- Never generate or rewrite either manifest to point at an unapproved release.

## Local test build maintenance

- The user's canonical local test executable is:
  `dist\SlimeFinderQML\SlimeFinderQml.exe`
- After any accepted code/UI change, rebuild and refresh this local portable directory from the current source.
- Preserve the existing `dist\SlimeFinderQML\config.json` when refreshing.
- This is a local artifact only. Refreshing it does not authorize uploading it or creating a GitHub Release.

