# ESP32-C3 Meteo Logger

This repo describes a simple meteo logger based on ESP32-C3-zero that plugs into an outlet. The logger measures temperature, humidity, CO2, pressure, and illuminance in specified time interval. The measurements are stored to memory and can be read via web server running on the device. 

![Main page](./doc/main_page.png)
## List of components
- [ESP32-c3-zero](doc/esp32-c3-zero.md) 
- [BME280](doc/bme280.md) - temperature, humidity, pressure sensor 
- [SCD41](doc/scd41.md) - CO2, temperature, humidity sensor
- [HLK-PM03](doc/hlk-pm03) - AC/DC converter module
- [vdrs07h275bse](doc/vdrs07h275bse.md) - vishay varistor
- [bh1750](doc/bh1750.md) - light sensor (measure illuminance in lux)
- [df77s](doc/df77s.md) - thermal fuse
- fuse 400 mA/250V
- [DS3231 + AT24C32IIC](doc/ds3231.md) - real-time clock + 32 KBit eeprom memory

The circuit diagram is [here](./doc/circuit.jpg).

The device fits to a plug-in splittrer. 
![Device](./doc/meteo_station.png)

## Code
To program the ESP32 do the following:
1. Open the source code in an editor: [source code](code/code.ino) (wire)
2. In the header set the SSID and PASSSWORD to access LAN via 2.4G WIFI:
```
const char* ssid = "your_router_2.4G";  // Enter SSID here
const char* password = "password";  //Enter Password here
```
3. Compile and upload the code to ESP32.
The steps 2 and 3 can be conveniently accomplished in [ArduinoIDE](https://docs.arduino.cc/software/ide/).

## Setting fixed IP on router

On startup, the logger prints MAC address of the ESP32 as well as the current IP on UART port than needs to be connected to a terminal. The IP is necessary to access the device. It is useful to set the router to assign a fixed IP to the MAC address, so that the UART is not needed. 
## Web Server

Display current measurements:
```
http://<esp32-ip>/
```
Set real-time clock:
```
http://<esp32-ip>/setrtc?date=2026-06-14&time=15:30:00
```
Dump measurements from EEPROM memory:
```
http://<esp32-ip>/dump
```
Display hardware status and setup:
```
http://<esp32-ip>/status
```
Set measurements interval:
```
http://<esp32-ip>/setinterval?seconds=3600
```
## Links
These links where used when developing the logger:
- [Create A Simple ESP32 Weather Station With BME280](https://lastminuteengineers.com/bme280-esp32-weather-station/?utm_source=chatgpt.com)
- [OceanLabz](https://www.youtube.com/@Oceanlabzdotin)
- [Using ESP32 C3 Zero Devboard’s LED](https://todd-d.medium.com/using-esp32-c3-zero-devboards-led-4bf4618f1459)
- [Power ESP8266 with HLK-PM03 Converter | Random Nerd Tutorials](https://randomnerdtutorials.com/esp8266-hi-link-hlk-pm03/)
- [Cirkit Designer Tutorials](https://docs.cirkitdesigner.com/component/ca1b69d9-bf30-4c6b-9932-3da4d3fd243f/hlk-pm03)    

