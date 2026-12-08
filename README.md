# Dryers-mega-code-base-of-doom


## ESP32 (C++)
This repository utilizes the VSCode extention PlatformIO to flash the esp32 with C++. The esp32 communicates via WiFi to the Python server running on a computer. WiFi credentials are hard coded into the C++ and are currently configured with the Mines network setup.
The control system code and all hardware integration is written in this program. No sensor data/history is stored on the esp32, it is all sent over WiFi to the Python server.
To get the timing requirements for the control systems, functionality was split between the two cores on the esp32. Core 0 is dedicated for all network tasks to send data over WiFi while Core 1 is for everything else (sensor data pull, motor controls, heater controls, fan controls).
When powered, the esp32 automatically connects to the WiFi and searches for the Python server with the hardcoded IP address and network setup.


## Python Server and GUI
The Python application collects live data, displays it, and stores it as a CSV. When the esp32 connects to the server, it automatically creates `esp32_log.csv` (unless there is already one there) and appends data to it. On the GUI, the user can control the fan speeds, turn on/off hardware, or override the control systems with manual values.
On the left side of the window is the interface the user can interact with:

### System Status
This box shows the IP address that the esp32 needs to connect to and the total amount of samples collected with the timestamp of the last sample.
### Control Inputs
Here is where the user inputs fan speeds for the two chambers using percentages. After changing the input box, click "Update Parameters" to confirm the percentages. This box also shows live CFM flow for the two chambers, but this has not proven to be accurate so far, more work needs to be done with this (calculations happen in the esp32 code). Lastly, it shows the live steps per second the motor is at and the heater power percentage.
### Actuator Controls
This box allows the user to turn on or off the fans, motors, and heaters with toggle buttons. There is also a button to turn all off at once.
### Manual Overrides
This box has two check boxes to override the motor or heater control systems. When active, the user can manually input the heater percentage or steps per second for the motor and click "Apply Overrides" to send to the esp32 and turn off the automatic control systems for those values.
### Actions
The functionality in this box does not affect what is collected in the CSV. Here, the user can pause the live graphs. The user can also export the CSV to Excel format and clear the data in the live graphs.

### Live Graphs
On the right is the live graphs showing the temperature, pressure, and relative humidity of the three sensors. The units are labled along the y-axis and the sensors are labeled on the bottom.


## Controls
We utilized two control systems, one for the wheel speed and one for the heater power.

### Wheel Control System
The wheel control system uses a thermodynamic equation to predict an optimal wheel speed for a set water collecetion goal. It dynamically adjusts the mass enthalpy value of the fabric to settle on a true mass enthalpy value over the course of a multi-hour test.

### Heater Control System
The heater control system uses a PI controller and the heat energy equation to adjust the power to the heater to maintain the passed desired temperature. Required data period at 100ms, but this can be adjusted.