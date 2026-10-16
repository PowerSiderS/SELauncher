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

That state/ folder is the release history tracked by this source snapshot. It
now advertises launcher 1.0.0 with one release note. It retains the current
game 1.2.0 manifest entry, with its old changelog notes removed, so game
updates still work while the Updates tab has only the requested launcher
message. Replacing the server's state does not change the live updates.json by
itself. Clients already recording a launcher version above 1.0.0 will not
auto-downgrade to this build.

When using FileZilla, upload state/ as a mirror or manually delete these stale
launcher entries from the VPS after uploading, since a normal folder copy does
not remove remote files:

  /var/www/selauncher-publish/state/entries/20260405-0-1.0.1.json
  /var/www/selauncher-publish/state/entries/20261015-0-1.0.2.json
  /var/www/selauncher-publish/state/entries/20260331-1-1.0.0.json
  /var/www/selauncher-publish/state/entries/20260401-1-1.1.0.json

Keep /var/www/selauncher-publish/state/entries/20261013-1-1.2.0.json and the
public manifests/ directory. This removes old changelog messages while
preserving the current game update manifest.

To apply this release history after uploading it, run `bash publish.sh rebuild`
on the VPS. It asks before replacing the public catalogue. The existing game
and launcher payloads and manifests must already be present in the served tree.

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
      PreLauncher.exe                   optional direct installer download
      cstrike/ ...                      game payload clients download
      launcher/                         launcher self-update payload (base "launcher/")
      manifests/<version>.json          game file lists; required by catalogue entries
      manifests/launcher-<v>.json       launcher file lists; required by update entries
      updates.json                      public catalogue, beside cstrike/ and manifests/

  /var/www/selauncher-publish/          NOT served - staging, private
      incoming/                         upload changed GAME files here
      incoming-launcher/                upload changed LAUNCHER files here
      state/entries/                    one file per published release
      state/versions/                   the version currently advertised
      release.txt                       the message you last wrote
      publish.sh

Staging is outside the web root, so an update sitting in it is not reachable
by a client until you publish.

There are two different updates.json files. The server file is
/var/www/html/PowerSiderS/updates.json, at the public root beside the game
folders. The installed client also keeps a cache at
<install folder>/SELauncher/updates.json; that local cache is managed by the
launcher and must not be uploaded in place of the server catalogue. Do not put
the public catalogue inside /SELauncher/ or /launcher/.

The public manifests/ directory is required. Each installable catalogue entry
points to one of those JSON file lists, and the launcher uses it to verify and
download the matching game or launcher files. Keep the manifests referenced by
the live updates.json. Old, unreferenced manifests can be archived or removed
after confirming no live catalogue entry points to them; do not delete the
whole directory.

To host the one-file installer, upload the built PreLauncher.exe directly to
the public root shown above and offer that file as the download. It is separate
from the self-update payload and is not published by publish.sh. For launcher
self-updates, stage SELauncher.exe and the complete SELauncher/ runtime folder
under incoming-launcher/ as described below.


THE WORKFLOW
------------
1. Upload only what changed, keeping the tree structure:
      game      -> incoming/cstrike/maps/cstrike_canyon.bsp
      launcher  -> incoming-launcher/SELauncher.exe
                   incoming-launcher/SELauncher/<anything>

   The standalone installer is a separate static download: copy
   PreLauncher.exe to /var/www/html/PowerSiderS/PreLauncher.exe. Do not put it
   in incoming/ or incoming-launcher/; it is not part of either update manifest.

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
  bash publish.sh rebuild    rebuild public updates.json from state/ (asks first)
  bash publish.sh discard     throw the staged upload away
  bash publish.sh import      rebuild state/ from updates.json (needs python3;
                              only needed if you edit updates.json by hand)


ORDER OF WRITES
---------------
For each kind it: copies files -> applies deletions -> rewrites the manifest
with fresh sha256 hashes -> writes the release fragment, and only when every
kind is done does it rewrite updates.json. So the file list and the files are
always in place before anything new is advertised.

After publishing, the public tree should still have this shape:

  /var/www/html/PowerSiderS/
      updates.json
      manifests/
      cstrike/       (game files)
      launcher/      (launcher self-update files)
      PreLauncher.exe (optional installer download)

The publisher writes updates.json and manifests/ here automatically. Do not
upload the client's cached SELauncher/updates.json over the public catalogue.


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


PUBLIC NETWORK ADDRESS
----------------------
The launcher has to contact the update host, so its address is public in the
client binary and visible in network requests. Moving the URL to a DLL does
not hide it. The current direct-IP HTTP URL does not protect the VPS origin.
To mask and protect the origin, put the update site behind a domain and a
reverse proxy/CDN, serve it over HTTPS, rate-limit update requests, then
firewall the VPS so only the proxy can reach the web service. Set SE_PUBLIC_BASE
to that HTTPS domain when running publish.sh. Do not publish the origin IP in
the domain's public DNS records.

QUICK SMOKE TEST
----------------
  bash publish.sh doctor
  bash publish.sh versions
  curl -s http://185.158.151.89/PowerSiderS/updates.json | head -40
