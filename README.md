# ClassicHATE
ClassicHATE is a fork of ClassiCube and a Classic Minecraft-like custom client compatible with CSP and CPE.

Idea by Ludinko23

Main Programmer: dawidg81

Cross-Compiling on Linux!

How to build for Linux:
```
make linux
```
Dependencies
```
sudo apt install build-essential libx11-dev libxi-dev libgl1-mesa-dev libopenal-dev libcurl4-openssl-dev
```

How to build for Bindoj x64:
```
make mingw CC=x86_64-w64-mingw32-gcc
```
You will need MinGw32
```
sudo apt install gcc-mingw-w64-i686 g++-mingw-w64-i686
```
How to build for Bindoj 32biz:
```
make mingw CC=i686-w64-mingw32-gcc
```
You will need MinGw32
```
sudo apt install gcc-mingw-w64-i686 g++-mingw-w64-i686
```

How to build an APK installation file for Android:
```
cd android
./gradlew
```
Dependencies
```
sudo apt install git cmake ninja-build openjdk-11-jdk build-essential
```
Android NDK
```
mkdir -p ~/Android
cd ~/Android
wget https://dl.google.com/android/repository/android-ndk-r20b-linux-x86_64.zip
unzip android-ndk-r20b-linux-x86_64.zip
```
Android SDK
```
cd ~/Android
wget https://dl.google.com/android/repository/commandlinetools-linux-9477386_latest.zip
mkdir -p sdk/cmdline-tools
unzip commandlinetools-linux-9477386_latest.zip -d sdk/cmdline-tools/latest
```
To set enviroment variables
```
export ANDROID_HOME="$HOME/Android/Sdk"
export ANDROID_SDK_ROOT="$ANDROID_HOME"
export PATH="$PATH:$ANDROID_HOME/platform-tools:$ANDROID_HOME/cmdline-tools/latest/bin"
```

The 3DS
```
make 3ds
```
You need the Devkit for the 3dS!

*may not be 100% accurate :P*

## Licensing and attribution

ClassicHATE is derived from [ClassiCube](https://github.com/ClassiCube/ClassiCube). ClassiCube-derived code and third-party components retain their applicable licenses and notices.

The original contributions in [`src/Friends.h`](src/Friends.h), [`src/CCPSServers.c`](src/CCPSServers.c), and [`src/CCPSServers.h`](src/CCPSServers.h) are designated **PROPRIETARY** and are not licensed for reuse or redistribution without prior written permission from their respective contributor(s). Future original contributions can be designated in a commit by starting its subject with `PROPRIETARY:` and listing the specific files or paths under `Proprietary scope:` in the commit body. See [PROPRIETARY.md](PROPRIETARY.md) for the scope and rules. This designation does not change the licenses of other repository contents or override third-party rights.
