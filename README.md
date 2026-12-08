# Dryers-mega-code-base-of-doom

This repository utilizes the VSCode extention PlatformIO to flash the esp32 with C++. The esp32 communicates via WiFi to the python server running on a computer. WiFi credentials are hard coded into the C++ and are currently configured with the Mines network setup.

The Python application collects live data, displays it, and stores it as a CSV. On the GUI, you can control the fan speeds, turn on/off hardware, or override the control systems with manual values.