# Control Center, screenshots, and the terms you accept before installing

## desktop | New
- **Control Center**: the top bar's speaker is now a glass panel with Network, Dark Mode, Do Not Disturb, UI Sounds, a volume slider, Screenshot and Settings.
- **Screenshots**: Ctrl+Shift+3 saves the whole screen, Ctrl+Shift+4 lets you drag over an area, as a PNG in ~/Desktop with a notification.
- **Terms and privacy**: before Install tOS or Try tOS, Recovery shows the Terms of Service, Privacy Policy and EULA of tOS (in the image: they read offline) and asks you to accept them. The same texts are in Settings, in the new Privacy pane and in a Legal row under Software Update, and on update.artfical.com. An install records when the terms were accepted (/etc/tos-terms-accepted).

## appstore | New
- nano, htop, tmux, ripgrep, jq, SQLite, OpenSSH, Wget, curl, strace and GDB are in the App Store.

## desktop | Developers
- `tools/gen_legal.py` makes the English texts in `assets/legal/` from the pages of artfical.com/legal/tos.
