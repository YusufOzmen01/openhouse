# Privacy

openhouse doesn't collect or send any of your personal data. There are no analytics or telemetry that leaves your computer

The only thing that goes online is a small update check called `openhouse-check`. SteamVR runs it each time it starts (on Linux, it can also run when Monado or WiVRn starts if you choose that during install). It asks GitHub (`api.github.com`) for the latest openhouse release, and if it's newer than yours, it shows you a dialog

- It doesn't send anything about you or your devices. It only asks GitHub for the releases, so see [GitHub's privacy statement](https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement) for their side of it
- `openhouse-overlay` does the same check
- If you want to turn it off, enable **Disable openhouse updates** on the overlay's Settings page or set the environment variable `OPENHOUSE_NO_UPDATE_CHECK=1`

Everything else stays on your computer

- The driver saves your room and settings on your computer (`roommap.json`, `settings.json`, `tracker_roles.json`, `hostframe.json` and `lastroom.json` in openhouse's config folder). It also reads and updates SteamVR's own `lighthousedb.json` and keeps a backup of it
- The driver talks with `openhouse-overlay` over `127.0.0.1` (port 36840) to show you what's going on and to change settings, record and so on. Nothing outside of your computer can connect to it
- To assign trackers, the driver matches connected serial numbers against SteamVR tracker settings and Standable's saved `dm_devices.json`. With **Roles from VRChat** enabled (the default when logs are found), it reads local VRChat logs for IK calibration lines and height. These sources are read-only. Automatic assignments stay in memory for the session. Only manual overrides go into `tracker_roles.json`. The local overlay receives roles, sources and detection status. Driver logs can include serials, roles and sources.
- Bug reports and recordings are saved on your computer (`Documents/openhouse reports`). They are only sent if you send them yourself. A report contains your device and base station serial numbers, your height (if openhouse has it), your room map and SteamVR's logs, which can include your Windows user name in file paths. When available, `info.txt` lists connected, enabled trackers by serial number with their current roles, assignment sources, exclusions, conflicts and detection status. Reports do not include raw VRChat logs or Standable profiles. Review the ZIP before sharing it.

## Third-party components

openhouse doesn't use any third-party service that sends data. The libraries it uses are listed in `licenses/` in each release and they only run on your computer
