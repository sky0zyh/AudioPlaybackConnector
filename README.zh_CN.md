# AudioPlaybackConnector
[English](./README.md) | **简体中文**

Windows 10 2004+ 蓝牙音频接收 (A2DP Sink) 连接工具。

微软在 Windows 10 2004 加入了蓝牙 A2DP Sink 支持。但是需要第三方软件来管理连接。\
已经有了一个可以实现此功能的 app。但是它不可以隐藏到通知区域，而且不开源。\
所以我写了这个 app，提供一个简单的，现代且开源的替代品。

# 预览
![预览](https://cdn.jsdelivr.net/gh/ysc3839/AudioPlaybackConnector@master/AudioPlaybackConnector.gif)

# 使用方法
* 要体验此维护分支的改动，请使用下方的编译方法。原作者发布的版本可以在[原项目发布页](https://github.com/ysc3839/AudioPlaybackConnector/releases)下载。
* 在系统蓝牙设置中添加蓝牙设备。你可以右键点击通知区域的 AudioPlaybackConnector 图标然后选择“蓝牙设置”。
* 点击 AudioPlaybackConnector 图标然后选择想要连接的设备。
* 在手机上播放一首歌，并在手机的媒体输出选项中选择电脑。

## 手机显示已连接，但电脑没有声音

让手机继续播放，暂停电脑上其他正在发声的应用。右键托盘图标，选择 **Audio status（音频状态）**。窗口会列出本程序管理的播放连接、Windows 默认多媒体输出、音量与静音状态，并显示两秒内采样到的最高电平。这个读数包含送往该输出的所有应用。可以按 Ctrl+C 复制窗口内容。

在托盘右键菜单里选择 **Reconnect audio（重新连接音频）→ 手机名称**。程序会关闭这部手机的播放连接，再向 Windows 请求建立新连接。如果菜单里没有这部手机，左键点击托盘图标，从设备列表里选择它。听一下刚才那首歌是否恢复。如果仍然无声，请记下故障时间、重连前后的音频状态，以及电脑本地音频通过同一输出设备能否听见。

如果手机一直在播放，单独重连后电脑依旧无声，右键选择 **Restart Bluetooth and reconnect...（重启电脑蓝牙并重连）**。确认后，电脑的所有蓝牙设备会短暂断开，包括蓝牙键盘、鼠标和耳机。程序会关开一次电脑蓝牙，等待之前的音频设备重新出现，再请求连接。以电脑能否听到手机正在播放的声音判断是否恢复。

## 在 Windows 上编译

安装 Visual Studio Build Tools，勾选“使用 C++ 的桌面开发”和 Windows SDK（10.0.19041 或更新版本）。在项目目录打开 Developer PowerShell，运行下面的命令。

```powershell
msbuild AudioPlaybackConnector.sln -restore -p:RestorePackagesConfig=true -p:Configuration=Release -p:Platform=x64
```

生成的程序位于 `x64/Release/AudioPlaybackConnector64.exe`。试用前，请从托盘菜单退出旧版程序。
