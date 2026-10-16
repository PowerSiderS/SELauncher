SE update server - publish.sh
=============================

publish.sh is the only door between your desk and the live update server. It
stages, diffs, prompts for the release message, and writes everything in an
order that can never let a player see an advertised version before its files.


WHERE THE FILES GO
------------------
Upload the bundle with SFTP (sftp://root@185.158.151.89) or FileZilla:

  SELauncher/vps/publish.sh   ->  /var/www/selauncher-publish/publish.sh
  SELauncher/vps/state/       ->  /var/www/selauncher-publish/state/

That state/ folder is pre-seeded with the current live history, so the script
knows the existing versions and keeps the old release notes. Nothing to import.

Then on the server:

  cd /var/www/selauncher-publish
  chmod +x publish.sh
  bash publish.sh doctor        <- checks paths and tools first

Always run it with bash, never sh:   bash publish.sh check

If your layout differs, override with environment variables:

  SE_SERVE_ROOT=/var/www/html/PowerSiderS     where the files are served from
  SE_WORK_ROOT=/var/www/selauncher-publish    where the staging lives
  SE_PUBLIC_BASE=http://185.158.151.89/PowerSiderS/


THE LAYOUT
----------
  /var/www/html/PowerSiderS/            served by Apache (the live tree)
      cstrike/ ...                      game payload
      launcher/                         launcher payload (base "launcher/")
      manifests/<version>.json          game file lists
      manifests/launcher-<v>.json       launcher file lists
      updates.json                      the catalogue clients fetch

  /var/www/selauncher-publish/          NOT served - staging, private
      incoming/                         upload changed GAME files here
      incoming-launcher/                upload changed LAUNCHER files here
      state/entries/                    one file per published release
      state/versions/                   the version currently advertised
      release.txt                       the message you last wrote
      publish.sh

Staging is outside the web root, so an update sitting in it is not reachable
by a client until you publish.


THE WORKFLOW
------------
1. Upload only what changed, keeping the tree structure:
      game      -> incoming/cstrike/maps/cstrike_canyon.bsp
      launcher  -> incoming-launcher/SELauncher.exe
                   incoming-launcher/SELauncher/<anything>

2. bash publish.sh check
   Shows added / changed / deleted for both kinds, with sizes. Nothing happens.

3. bash publish.sh publish
   It prints the diff, then a ready template with a launcher section (drawn in
   blue in the launcher) and a game section (green). One release can carry both.
   Enter a version (or accept the suggested bump), type one change per line,
   empty line finishes. It then shows the finished message and asks you to type
   "yes". Only then does anything move.

4. To delete files, list their paths in incoming/_delete.txt (one per line,
   relative to the served tree, # for comments). ./publish.sh check shows them
   with a "-".

Instead of typing the message twice, run:

  bash publish.sh template            writes release.txt to edit later
  vi release.txt                      then:
  bash publish.sh publish --release release.txt

  bash publish.sh publish --release release.txt --yes    skips the prompt


OTHER COMMANDS
--------------
  bash publish.sh versions    the versions currently advertised
  bash publish.sh discard     throw the staged upload away
  bash publish.sh import      rebuild state/ from updates.json (needs python3;
                              only needed if you edit updates.json by hand)


ORDER OF WRITES
---------------
For each kind it: copies files -> applies deletions -> rewrites the manifest
with fresh sha256 hashes -> writes the release fragment, and only when every
kind is done does it rewrite updates.json. So the file list and the files are
always in place before anything new is advertised.


LAUNCHER SELF-UPDATE
--------------------
The launcher only updates itself if updates.json carries a launcher entry with
a non-empty "manifest" pointing at manifests/launcher-<v>.json. publish.sh does
that for you, but you still have to upload a real launcher bundle first:

  incoming-launcher/SELauncher.exe
  incoming-launcher/SELauncher/...   (everything the launcher folder holds)

and exclude the runtime files - they are ignored automatically:
  launcher_config.json, engine.log, updates.json, launcher.bat,
  update_state.json, selauncher/update/

The launcher's own release notes are compiled into the executable
(resources/launcher_notes.txt at build time), so the notes you write in the
launcher section here are only used as a fallback for versions older than the
build that is reading them.

The version a build reports as its own is SE_LAUNCHER_VERSION in
CMakeLists.txt, NOT the notes file. Set it to the version you are about to
publish and rebuild. A build whose value lags behind believes it is older than
the release it already contains, and every fresh install then downloads that
release all over again. Right-click the exe > Properties > Details shows it.


QUICK SMOKE TEST
----------------
  bash publish.sh doctor
  bash publish.sh versions
  curl -s http://185.158.151.89/PowerSiderS/updates.json | head -40
