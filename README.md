# YUYK for Arduino Uno

A web control panel for the YUYK desktop robot (PommAI) running on an **Arduino Uno**, connected to a computer by its USB cable. It has the same 52 animated faces, 37 reactions and 19 head gestures as the ESP32 robot.

An Uno has only 32 KB of storage and the faces take about 870 KB, so they stay in the page: it sends each frame over USB, and the Uno draws it on the OLED and moves the two servos. Without a computer the Uno shows its own eyes, which blink and glance around now and then.

## What is here

| Path | What it is |
| :--- | :--- |
| `index.html` | The control panel: one file with every face inside. Open it in Chrome or Edge. |
| `arduino/pommai_uno/` | The sketch to upload to the Uno. It needs only the built-in Wire and Servo libraries. |

## Wiring

| Part | Wire | Uno pin |
| :--- | :--- | :--- |
| OLED, SSD1306 128×64, I2C | SDA, SCL, VCC, GND | A4, A5, 5V, GND |
| Pan servo (left and right) | orange (signal) | 9 |
| Tilt servo (up and down) | orange (signal) | 10 |
| Both servos | red (+), brown (−) | 5V and GND, or a separate 5 V supply with its − joined to GND |
| Touch sensor, TTP223 | OUT, VCC, GND | 2, 5V, GND |

- **Servo power:**
  - For a quick test, the servos can run from the Uno's 5V.
  - For everyday use, give them their own **5 V, 2 A** supply and join its − to the Uno's GND.
  - Put a 470 µF capacitor across the servo 5 V and ground.
- **If the picture freezes after a few seconds of head movement**, the display lost power or contact for a moment. Usually its wires flex as the head moves, or the servos pull the 5 V down. The Uno re-sends the display's settings every second, keeps looking for a display that stopped answering, and the page redraws the whole screen every 2 seconds, so the picture comes back by itself. To stop it happening:
  - Solder the display's wires, or use firm female jumpers, and leave them slack enough for the head to turn.
  - Give the servos their own 5 V supply, with its ground joined to the Uno.
  - Or switch off **Moves with the face** under *Head*.
- **OLED:** the Uno finds it at address 0x3C or 0x3D. If the screen stays dark, send `SCAN`: `I2C:none` means the display's wires or power are not connected.

## Use it

1. Open `arduino/pommai_uno/pommai_uno.ino` in the Arduino IDE, choose **Tools → Board → Arduino Uno** and the Uno's port, and press **Upload**.
2. Close the Serial Monitor, open `index.html` in Chrome or Edge, press **Connect**, and pick the Uno's port (often *USB-SERIAL CH340* or *Arduino Uno*).
3. Then:
   - Pick a **face** to show it; it stays until you pick another. The head moves with it: it follows what moves on the screen (a nodding face, eyes that look aside, a scanner bar) and holds a pose that suits the emotion, such as head down when sad or a small bounce when happy.
   - Pick a **reaction**: its emotion plays through about twice (2.5 to 6 seconds) with its head movement. Then the robot goes back to normal: the face you picked before, or its own eyes with the head facing forward.
   - Drag on the **head pad** to aim the head, or play a **gesture**.
   - A tap on the robot's head shows the next face.
   - **Auto** (on by default): left alone for 20 seconds, it does things by itself, such as reactions, little glances and new faces. From 10 pm to 7 am it is sleepy and much calmer. Use the page and it steps back. Switch it off under the robot's screen.

| Key | Does |
| :--- | :--- |
| Space | Pause or play |
| Arrow keys | Move the head |
| C | Face forward |
| N | Next face |
| R | A surprise reaction |
| / | Search the faces |

The page works on phones too, with a bottom bar for Faces, Reactions, Head and Console, and has a light, dark or automatic theme (the button beside **Connect**). It works when hosted on an `https` site such as GitHub Pages. Connecting to the Uno needs a browser that can use USB devices, which means Chrome or Edge on a computer; on a phone you can look through every face, reaction and gesture.

## Commands

The page uses these. You can also type them in its *Console* tab, or in the Arduino Serial Monitor at 500000 baud with a newline.

| Command | Effect |
| :--- | :--- |
| `PING`, `INFO` | Check that it answers; uptime, free memory and the OLED's address |
| `SCAN` | List every device on the display wires (A4, A5) |
| `SERVO:30,10`, `SERVO:30` | Turn to pan 30 and tilt 10, or pan only |
| `SERVO:CENTER`, `SERVO:TEST`, `SERVO:RELAX` | Face forward, move each axis alone, or stop the signal |
| `SERVO:STATUS`, `SERVO:MEASURE` | Moves and touches so far; the pulses measured on pins 9 and 10 |
| `G:NOD` or `G:2` | Play a head gesture |
| `M:10,-5` | A gentle move: slower and softer, used for the motion that goes with a face |
| `MOV:0`, `MOV:1` | Head movement off or on |
| `AUTO:0`, `AUTO:1` | The Uno's own glances off or on, while the page is not driving it |
| `IDLE`, `CLS` | Show its own eyes, or clear the screen |

To draw on the screen, the page sends `0x01`, a page number from 0 to 7, and 128 bytes. Each page is 8 rows, one byte per column, with the top row in bit 0. For only the columns that changed it sends `0x02`, the page, the first column, a count and that many bytes. The Uno answers `K` when it is ready for the next one. When its head is touched, it sends `EVENT:TOUCH:TAP` or `EVENT:TOUCH:LONG`, and `EVENT:OLED:FOUND` when the display answers again after a loose wire.

## Where it comes from

This is built from the `uno/` folder of the PommAI robot repository (`vistaratech/pomm-ai`). There, `uno/build.py` takes the faces, gestures and reactions from the ESP32 firmware and writes `index.html` and `gestures.h`, so the two robots match.
