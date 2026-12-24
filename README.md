<p align="center"><img src="ui/app.png" width="160" alt=""></p>
<h1 align="center">Touch Keyboard Gesture Enhancement</h1>
<p align="center"><img src="ui/screenshot.png" width="720" alt="The app's window, with the main switch, the choice of model and a box to try it"></p>

Makes gesture (swipe) typing on the built-in Windows 11 touch keyboard more accurate.

Windows often picks the wrong word after a swipe, even a short and common one. This app chooses the word with newer models, FUTO Swipe and CleverKeys, which take the previous words into account. They can be combined with SwiftKey, the engine built into Windows, which knows names and words the models don't. The keyboard itself stays the same, and if the app is ever slow or stops, SwiftKey's own words are used.

Everything runs on your PC: nothing you type leaves it, and the internet is only used to download the models during setup.

## Install

1. Download `TouchKeyboardGestureEnhancement.exe` from [Releases](https://github.com/DarkionAvey/windows-touch-keyboard-gesture-typing-enhancement/releases) and open it. It isn't code-signed, so Windows may warn about an unknown publisher.
2. Tap **Install** and give Windows permission once.
3. Wait while it downloads the models and the tools that run them.
4. Tap **Calibrate** and swipe the four words it shows. Each keyboard layout needs this once, and **Improve** adds more words later; until then, Windows' own swiping is used there.

Needs Windows 11 24H2 or 25H2 on an x64 PC, and about 350 MB of space. English only for now; other languages keep SwiftKey's words.

## Build

Clone the repository and open `build.cmd`. Nothing needs to be installed: it downloads fixed versions of the [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) compiler, the .NET SDK, CMake and the sources of [ExecuTorch](https://github.com/pytorch/executorch) into `build\` (640 MB, over 2 GB unpacked) and creates `dist\TouchKeyboardGestureEnhancement.exe`, the same single file as in the releases. Pushing a tag such as `v1.0.0` makes GitHub build and publish a release with that version.

The `VERSION` file holds the version of the next build, and its last number goes up by one after each build. For a new major or minor version, edit the file; counting continues from there.

Crash reports are located in `%LOCALAPPDATA%\Touch Keyboard Gesture Enhancement\app.log` 

To report a swipe that gives the wrong word, turn on **Record swipes for debugging** in the app and repeat it. This saves `debug.log` in the same folder. It contains the swipes and the words around them, so check it before you share it.


## How it works

- `touch-keyboard-gesture-enhancement.exe` (`src/app.cpp`) is the background part: it shows the icon next to the clock and starts the engine.
- `gesture-engine.exe` (`engine/`) runs the models, without administrator rights. It is C++ with the parts of ExecuTorch that FUTO's models need built in, and loads ONNX Runtime for CleverKeys' model.
- The models learned from phone keyboards, so the engine (`engine/layout.h`) moves each swipe to where it would be there. **Calibrate** in the app measures this for the keyboard layout in use. Each layout keeps its own result, and without one the engine leaves the words to SwiftKey.
- The window (`ui/`) is a separate WinUI 3 program that is only started when you open it.
- `connector.dll` (`src/connector.cpp`) is loaded into the keyboard process, `ctfmon.exe`. It passes each swipe to the engine and puts the answer at the top of SwiftKey's list. If no answer comes within 250 ms, the list stays as it is.
- `swipe-start.dll` (`src/swipe-start.cpp`) is loaded into the keyboard's interface, `TextInputHost.exe`, while *Use custom swipe-start distance* is on. It changes the one instruction that reads how far a finger must move before a swipe starts, and puts it back when the option or the app is turned off. On a Windows build where that code looks different, it changes nothing and the app says so.
- `keys.dll` (`src/keys.cpp`) is loaded for a moment into the keyboard's interface, `TextInputHost.exe`, while you calibrate. It reads where the letter keys are and changes nothing. If that fails, or your swipes disagree with it, the calibration uses the words alone.
- `ctfmon.exe` runs with high rights, so placing the connector needs them too. Setup therefore installs the app in `Program Files`, where other programs can't change it, and adds a scheduled task for this step only.
- Every download is a fixed version with a known SHA-256 hash (`src/downloads.h`).

## Licences

This app is GPL-3.0-only. It includes part of FUTO's swipe-library (GPL-3.0). Setup downloads the FUTO Swipe models ([FUTO Model Weights License 1.0](https://huggingface.co/futo-org/futo-swipe)), the swipe model of [CleverKeys](https://github.com/tribixbite/CleverKeys) (GPL-3.0), a word list from [aosp-dictionaries](https://codeberg.org/Helium314/aosp-dictionaries), [ONNX Runtime](https://github.com/microsoft/onnxruntime) (MIT) and the Microsoft Visual C++ runtime it needs. The engine includes parts of ExecuTorch, XNNPACK and the libraries they use; their licences are in `THIRD-PARTY-NOTICES.txt` in the app's folder.

Not affiliated with Microsoft, SwiftKey, FUTO or CleverKeys.
