# Touchscreen screens

Every screen of the UI as the firmware draws it, in the default Copper accent, at the panel's native
800x480. They are rendered on the host by the desktop preview in
`tools/ui_preview`, which runs the real `ui` component against fake data, so
they match the code rather than a mock-up. The clock in each shot is the time
the preview was run.

To regenerate them:

```sh
cmake -S tools/ui_preview -B build-preview
cmake --build build-preview -j
./build-preview/ui_preview docs/screens
```

Add a preset name (`Amber`, `Teal`, `Blue`, `Green`, `Violet`, `Rose`) to render
every screen in that accent colour instead.

CI renders the same set on every push (the "UI preview screenshots" job, artifact `ui-screenshots`).

| Screen | |
|---|---|
| 01-dashboard-empty | ![01-dashboard-empty](01-dashboard-empty.png) |
| 02-dashboard | ![02-dashboard](02-dashboard.png) |
| 03-quick-adjust | ![03-quick-adjust](03-quick-adjust.png) |
| 04-zone-heating | ![04-zone-heating](04-zone-heating.png) |
| 04b-zone-frost-adjust | ![04b-zone-frost-adjust](04b-zone-frost-adjust.png) |
| 05-zone-setting | ![05-zone-setting](05-zone-setting.png) |
| 06-zone-frost | ![06-zone-frost](06-zone-frost.png) |
| 06b-zone-frost-setting | ![06b-zone-frost-setting](06b-zone-frost-setting.png) |
| 07-zone-offline | ![07-zone-offline](07-zone-offline.png) |
| 08-zone-floor-hold | ![08-zone-floor-hold](08-zone-floor-hold.png) |
| 09-zone-fault | ![09-zone-fault](09-zone-fault.png) |
| 10-zone-hold | ![10-zone-hold](10-zone-hold.png) |
| 11-dashboard-toast | ![11-dashboard-toast](11-dashboard-toast.png) |
| 12-hot-water | ![12-hot-water](12-hot-water.png) |
| 13-hot-water-boost | ![13-hot-water-boost](13-hot-water-boost.png) |
| 14-schedule | ![14-schedule](14-schedule.png) |
| 15-schedule-edit | ![15-schedule-edit](15-schedule-edit.png) |
| 16-hot-water-timer | ![16-hot-water-timer](16-hot-water-timer.png) |
| 17-rename | ![17-rename](17-rename.png) |
| 18-settings | ![18-settings](18-settings.png) |
| 19-settings-timezone | ![19-settings-timezone](19-settings-timezone.png) |
| 19b-settings-accent | ![19b-settings-accent](19b-settings-accent.png) |
| 19c-zone-new-accent | ![19c-zone-new-accent](19c-zone-new-accent.png) |
| 20-zones-scanning | ![20-zones-scanning](20-zones-scanning.png) |
| 21-zones | ![21-zones](21-zones.png) |
| 22-bus-diagnostics | ![22-bus-diagnostics](22-bus-diagnostics.png) |
| 22b-bus-diagnostics-scrolled | ![22b-bus-diagnostics-scrolled](22b-bus-diagnostics-scrolled.png) |
| 23-system | ![23-system](23-system.png) |
| 23b-system-update | ![23b-system-update](23b-system-update.png) |
| 23c-system-install | ![23c-system-install](23c-system-install.png) |
| 23d-system-updating | ![23d-system-updating](23d-system-updating.png) |
| 25-matter-pairing | ![25-matter-pairing](25-matter-pairing.png) |
| 26-matter-paired | ![26-matter-paired](26-matter-paired.png) |
| 27-pin-entry | ![27-pin-entry](27-pin-entry.png) |
| 28-settings-pin-on | ![28-settings-pin-on](28-settings-pin-on.png) |
| 30-settings-wifi-not-set-up | ![30-settings-wifi-not-set-up](30-settings-wifi-not-set-up.png) |
| 31-wifi-scanning | ![31-wifi-scanning](31-wifi-scanning.png) |
| 32-wifi-none-found | ![32-wifi-none-found](32-wifi-none-found.png) |
| 33-wifi-networks | ![33-wifi-networks](33-wifi-networks.png) |
| 34-wifi-password | ![34-wifi-password](34-wifi-password.png) |
| 35-wifi-password-shown | ![35-wifi-password-shown](35-wifi-password-shown.png) |
| 36-wifi-connecting | ![36-wifi-connecting](36-wifi-connecting.png) |
| 37-wifi-wrong-password | ![37-wifi-wrong-password](37-wifi-wrong-password.png) |
| 37b-wifi-try-again | ![37b-wifi-try-again](37b-wifi-try-again.png) |
| 38-wifi-not-found | ![38-wifi-not-found](38-wifi-not-found.png) |
| 39-wifi-timed-out | ![39-wifi-timed-out](39-wifi-timed-out.png) |
| 40-wifi-connected | ![40-wifi-connected](40-wifi-connected.png) |
| 40b-wifi-change-network | ![40b-wifi-change-network](40b-wifi-change-network.png) |
| 40c-wifi-change-failed | ![40c-wifi-change-failed](40c-wifi-change-failed.png) |
| 41-wifi-forget | ![41-wifi-forget](41-wifi-forget.png) |
| 41b-wifi-reconnecting | ![41b-wifi-reconnecting](41b-wifi-reconnecting.png) |
| 42-wifi-opened-connected | ![42-wifi-opened-connected](42-wifi-opened-connected.png) |
| 43-wifi-other-name | ![43-wifi-other-name](43-wifi-other-name.png) |
| 43b-wifi-other-password | ![43b-wifi-other-password](43b-wifi-other-password.png) |
| 44-settings-wifi-connected | ![44-settings-wifi-connected](44-settings-wifi-connected.png) |
