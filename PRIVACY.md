# Until Dawn PC privacy policy

Last updated 24 December 2026

This policy covers the Windows software distributed by the [Until Dawn PC project](https://github.com/SuperCatElvis/UntilDawn_PC), including its built-in updater.

You can play without a project account. Your game files, saved progress, settings and diagnostic logs stay on your computer unless you choose to share them. **By default, the updater contacts GitHub when you launch the program.**

## Update checks and downloads

To turn off automatic checks, close the program, open `Config\settings.ini` in a text editor and set the following option. Save the file before launching again.

```ini
update_check = 0
```

Set it back to `1` to resume automatic checks. You can also [download releases manually](https://github.com/SuperCatElvis/UntilDawn_PC/releases).

When checks are enabled, the updater asks GitHub for the latest release over HTTPS. It downloads update files from GitHub only if you choose **Install**.

GitHub receives your connection's public IP address and standard request information, including the requested URL and a user-agent identifying the updater and its version. The updater disables cookies. It does not send your saves, game files, settings or logs with these requests.

See the [GitHub General Privacy Statement](https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement) for how GitHub handles requests, downloads and activity on its website.

## Files on your computer

The program reads the game files you provide to run the game. It also stores the following files locally.

| Location | Purpose |
| --- | --- |
| `savedata\` | Stores your progress so you can resume playing. |
| `Config\settings.ini` | Stores preferences such as language, game folder location and update settings. |
| `Logs\UntilDawn.log` | Records technical details to help diagnose problems. |

You can remove local logs when the program is closed. Back up your saves before removing the program or deleting its folders. Deleting `savedata\` can erase your progress.

## Bug reports and privacy questions

If you [open an issue](https://github.com/SuperCatElvis/UntilDawn_PC/issues), your GitHub username, report and any files you attach are public. Project maintainers use the information you share to investigate and resolve problems. Public reports can remain visible after an issue is closed.

Before sharing logs or screenshots, check for personal information such as your Windows username or private folder paths. Remove those details and share only what is needed to reproduce the issue. Please do not upload original game files.

For general privacy questions, contact the maintainers through the issue tracker. If you need help removing personal information from an existing report, link to the report without repeating the information.
