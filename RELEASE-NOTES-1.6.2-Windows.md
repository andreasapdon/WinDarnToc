DarnToc 1.6.2 for Windows

### Fixed
• **ProRes trims now sync with the original by timecode.** The timecode track in an exported ProRes clip was the wrong length whenever the trim was longer than about 4 seconds and the camera stores timecode the way the Blackmagic Camera app does. Resolve then rejected the timecode, so the trim couldn't be lined up with its original. Trims of any length now keep a working timecode track that starts at the In point.
• **Trims from phone footage get the right start timecode.** iPhone apps such as Blackmagic Camera don't space frames perfectly evenly, so counting frames to work out a trim's timecode could put it about a frame late against the original. DarnToc now takes timecode from when each frame actually starts, as the camera's clock does. The timecode shown in DarnToc follows the same rule.
• Frame rates from these apps now show as the standard rate (for example 25 fps rather than 25.003).

### Good to know
• Timecode works in whole frames, so a trim from a phone clip can land up to half a frame from the original when synced by timecode, typically a few milliseconds. Blackmagic RAW clips, and ProRes with even frame timing, line up exactly.
• Blackmagic RAW trims are unchanged.

### Requirements
Windows 10 or 11, on x64 (Intel or AMD) or ARM64.

### Install
Download the zip for your PC: **DarnToc-1.6.2-windows-x64.zip** for most PCs, or **DarnToc-1.6.2-windows-arm64.zip** for Windows on ARM. Unzip it anywhere and run DarnToc.exe. This build isn't code-signed yet, so Windows may show "Windows protected your PC": click More info, then Run anyway.

---
DarnToc is not affiliated with or endorsed by Blackmagic Design or Apple. Blackmagic RAW is a trademark of Blackmagic Design Pty. Ltd. ProRes is a trademark of Apple Inc.
