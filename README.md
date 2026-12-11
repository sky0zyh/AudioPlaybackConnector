# AudioPlaybackConnector
**English** | [简体中文](./README.zh_CN.md)

Bluetooth audio playback (A2DP Sink) connector for Windows 10 2004+.

Microsoft added Bluetooth A2DP Sink to Windows 10 2004. However, a third-party app is required to manage connection.\
There is already an app can do this job. However it can't hide to notification area and it's not open-source.\
So I write this app, provide a simple, modern and open-source alternative.

# Preview
![Preview](https://cdn.jsdelivr.net/gh/ysc3839/AudioPlaybackConnector@master/AudioPlaybackConnector.gif)

# Usage
* For this fork's changes, build the branch using the instructions below. The [original releases](https://github.com/ysc3839/AudioPlaybackConnector/releases) are also available.
* Add a bluetooth device in system bluetooth settings. You can right click AudioPlaybackConnector icon in notification area and select "Bluetooth Settings".
* Click AudioPlaybackConnector icon and select the device you want to connect.
* Start playback on the phone and select the PC as its media output.

## When the phone is connected but silent

Keep a track playing on the phone and pause other sound on the PC. Right-click the tray icon and choose **Audio status**. The report shows the app's playback sessions and samples the default multimedia output for two seconds. The peak includes audio from every app routed to that output. You can copy the dialog with Ctrl+C.

Choose **Reconnect audio** and select the phone to close its playback session and request a new one. If the phone is missing from that menu, left-click the tray icon and select it in the device picker. Check whether the same track becomes audible. If it stays silent, note the time, the before/after status and whether locally played audio can be heard on the same PC output.

If the phone keeps playing and reopening its session does not restore sound, choose **Restart Bluetooth and reconnect...**. Confirming briefly disconnects all Bluetooth devices on the PC, including keyboards, mice and headsets. The app turns Bluetooth off and back on, waits for the previous audio sources to reappear, then requests their connections again. Listen for the track on the PC to check whether playback has recovered.

## Build on Windows

Install Visual Studio Build Tools with Desktop development with C++ and a Windows SDK that includes `AudioPlaybackConnection` (10.0.19041 or newer). Run the following command in a Developer PowerShell opened in this repository.

```powershell
msbuild AudioPlaybackConnector.sln -restore -p:RestorePackagesConfig=true -p:Configuration=Release -p:Platform=x64
```

The executable is written to `x64/Release/AudioPlaybackConnector64.exe`. Exit any older version from its tray menu before testing this build.
