# How I make a release

One GitHub release per version. It has the Horizon plugin and bundles, built on my PC, and the packages for OpenTMF, built by GitHub.
The bundles contain Horizon Client, so I release Horizon Client first.

## Before

1. New version in `src/plugin/plugin.h`, `src/plugin/plugin.json`, `src/plugin/plugin.opentmf.json`, `test/opentmf/otmf_test_host.cpp` and
   `README.md`. `python tools/opentmf_release.py check` tells when the first three differ.
2. `CHANGELOG.md` and `packaging/RELEASE-DRAFT.md` (the text of the release page).
3. Test in the games. Pull request, the workflow "opentmf" has to be green, merge.

## The release

1. On `main`: `scripts\package.ps1`. Everything goes into `release\<version>\`. It takes the newest
   `Horizon-Client-*-ESWC.zip`, `-Sunrise.zip` and `-Original.zip` from `-HostReleaseDir`, else from the environment variable
   `HORIZON_RELEASE_DIR`, else from `..\horizon-host\dist\release`. Other files:

   ```
   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\package.ps1 -EswcHostZip <zip> -SunriseHostZip <zip> -OriginalHostZip <zip>
   ```

   Without an Original zip that bundle is left out, with a warning.
2. ```
   python tools/opentmf_release.py draft
   ```

   It checks versions, checksums and that this is `origin/main`, makes a **draft** release with the Horizon files, and starts the
   workflow "opentmf" with "attach". That one builds and tests the OpenTMF packages again, puts them into the draft with one
   `SHA256SUMS.txt` for everything, downloads all files again and checks them.
3. When the workflow is green: open the draft on GitHub and press **Publish release**.

If the workflow fails, the draft stays a draft. Fix it, delete the draft if the fix needs a new commit, and start again.
"Run workflow" with "attach" repeats only the OpenTMF part; with "publish" it also publishes.

Do not add OpenTMF ZIPs to a published release by hand. TM Horizon's hub reads published releases only, and it remembers a ZIP it
has refused (for example because `SHA256SUMS.txt` did not name it yet) and does not try again.

## After

TM Horizon's hub looks for new releases every 20 minutes and puts the OpenTMF packages into its signed index; OpenTMF reads
that index and updates the plugin.
