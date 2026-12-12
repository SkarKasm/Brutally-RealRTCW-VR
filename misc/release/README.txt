Making a release
================

Releases are made by GitHub itself (.github/workflows/release.yml):

1. Put the new zip in download/, named with its date:
     download/Brutally_RealRTCW_VR_Complete_2026-12-10.zip
2. Put its notes next to it, same date:
     download/CHANGES_2026-12-10.md
3. Point the Download link in README.md at the new zip.
4. Commit and push to main.

A few seconds later the Releases page has "v2026.12.10" with the notes and the zip, marked
Latest. Nothing happens for zips that already have a release, so older builds are left alone.
To run it by hand: the repository's Actions tab, "Make releases", Run workflow.
