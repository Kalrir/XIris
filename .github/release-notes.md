# How XIris's release notes are written

Workspace's drafts and whoever prepares a release both follow this page.

**Where they come from**
- Each pull request has a `## Release notes` section: one or two short bullets a player would understand, or
  "No user-facing changes." Pull requests don't edit `CHANGELOG.md`, so two of them never clash there.
- At a release those bullets become two texts:
  - **`CHANGELOG.md`** has everything a player could notice, grouped by topic (Lamps, Water, Settings, Fixes).
  - **The release page** has the ten or so that matter most, most important first, with a link to the changelog.

**How they read**
- Say what the player sees or can do, in plain words. Leave out causes, code, tests and cleanup.
- Start with the change in **bold**, then a sentence at most two. One bullet for a group of related fixes.
- Name a setting as the panel does, in bold, and say where it is and whether it is on at first.
- Say plainly when something will look different, run slower or work differently with existing settings.
- Only what is in this release. No promises, no guesses about speed: a number only if it was measured.
- Don't name other people's add-ons or plugins. "Some frame rate plugins" is enough.
- Thank people who found or made something by name. Add the issue as (#123), never "fixes #123".
- A Workspace draft cites pull requests so nothing is missed. The published texts cite only issues players opened.
