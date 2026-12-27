# **Particle Dynamics**
**The Particle Physics Engine that reaches the limit of CPU computation.**

# Performance Profile
- **1000000 objects** - 300 fps stable
- **1300000 objects** - 90 fps stable

**Update duration:** 6.007ms average / update

## Why am I not getting the promised performance?
### 1. Hardware differece
The test machine specs:
- **Host**: 83LY Legion Y7000 IRX10 
- **Kernel**: 7.3.5-arch1-1
- **CPU**: 13th Gen Intel i7-13650HX (20) @ 4.700GHz 
- **GPU**: NVIDIA GeForce RTX 5060 Max-Q / Mobile 
- **RAM**: 23744MiB

### 2. Force hardware acceleration
During my tests, I used a custom script to force the hardware to it's maximum limit.
*Note that this script is made custom to arch linux, against my own machine. Expect errors and changes required to the script if you attempt it yourself.*
```bash
# set all CPU to performace mode
echo "performance" | sudo tee /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference > /dev/null
# enable CPU turbo boost
echo 0 | sudo tee /sys/devices/system/cpu/intel_pstate/no_turbo > /dev/null
# unleash CPU frequency
sudo cpupower frequency-set -u $(cat /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq) > /dev/null
# enable all CPU cores
for ((i=1; i<$(nproc --all); i++)); do
	echo 1 | sudo tee /sys/devices/system/cpu/cpu$i/online > /dev/null
done
```

# Screenshot
<a href="https://www.youtube.com/watch?v=UdJj06Pi6-c">
  <img src="https://img.youtube.com/vi/UdJj06Pi6-c/maxresdefault.jpg" alt="Demo Video" width="600">
</a>

![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/euler/docs/readme-assets/final-1.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/euler/docs/readme-assets/final-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/euler/docs/readme-assets/final-3.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/euler/docs/readme-assets/final-4.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/euler/docs/readme-assets/final-5.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-1.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-3-1.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-3-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-4.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-5.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-6.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-7.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-8-1.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-8-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/show-8-3.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/physics-investigation-1.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/physics-investigation-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/physics-investigation-3.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/graphics-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/gs-demo-1.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/gs-demo-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/galaxy.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/galaxy-2.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/spiral.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/centrifuge.png)
![Screenshot](https://github.com/TXWD1234/TXParticleDynamics/raw/main/docs/readme-assets/centrifuge-2.png)

# Installation
## Build from source
*Make sure CMake, and a viable C++ compiler (recommand g++) is installed.*
**To build:**
1. Download and extract the source code / Clone the repo
2. `cd` into the project directory, and execute the following commands:
```bash
mkdir build && cd build
cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build .
cd bin
```
**To execute:**
1. Execute the binary via `./TXProject`
2. *If the program logged the following, try `prime-run ./TXProject` or similar:*
```
Initializing Application...
Initializing GLFW...
Initializing GLAD...
glGetTextureHandleARB is null
glMakeTextureHandleNonResidentARB is null
[FatalError]: Failed to init GLAD
[FatalError]: Failed to init Application
```
*Note that the program requires a GPU with OpenGL version at least 4.6 and with bindless texture support. NVIDIA GPUs are more prefered since the program was tested on such machine.*

## Pre-compiled binary
*The pre-compiled binary attached is targeting Arch Linux x86_64 (7.2.7-arch1-1).*
**To execute:**
1. Download and extract the binary archive
3. Execute the binary via `./TXProject`
6. *If the program logged the following, try `prime-run ./TXProject` or similar:*
```
Initializing Application...
Initializing GLFW...
Initializing GLAD...
glGetTextureHandleARB is null
glMakeTextureHandleNonResidentARB is null
[FatalError]: Failed to init GLAD
[FatalError]: Failed to init Application
```
*Note that the program requires a GPU with OpenGL version at least 4.6 and with bindless texture support. NVIDIA GPUs are more prefered since the program was tested on such machine.*

## Adjust the config and Play around with the Lua API
The engine exposes a set of Lua APIs that can be called in a lua script. Which means you can write you own script and experiment with the engine. Here's how to do it:
1. Create a new foldering in `demo/`. You can also just copy one of the existing demos.
2. Make sure there are 3 files: `configure.lua`, `init.lua` and `runtime.lua` in the folder. It's okay for a file to be empty
3. Edit entry `"script"` in `config/config.json` to your demo's path. It is the relative path from project root to the demo.
4. Take reference to the `api.lua` file and other existing demos.
5. Start writing your custom script!

## Compatibility Issues
**The pre-build binary does not work on Windows, and is compiled targeting Arch Linux. Windows users please download the source code and build from source.**
There are known issues for the graphics pipeline to render properly on the AMD GPUs. NVIDIA GPUs was tested to be compatible.

# Control
In the demo program, user can utilize the following keys to navigate the space simulated by the engine:
- **Moving the camera:** WASD / Mouse Middle / Left Button Drag
- **Zoom (in/out):** Mouse Middle Button
- **Pause:** Space Key
- **Speed up / Slow down:** Right / Left Arrow Key

# Credits
*Project for Hackathon: [Terra](https://terra.hackclub.com), hosted by [Hackclub](https://www.hackclub.com).*
Author: [TX_Jerry](https://github.com/TXWD1234)
Language: C++, Lua, glsl, CMake
Platform: Arch Linux