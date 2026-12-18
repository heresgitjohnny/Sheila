# Sheila firmware 2.0.1

For the Waveshare ESP32-S3-Touch-LCD-3.49. The same firmware is written to work on V1 and V2 boards, so you don't need to know which you have.

**Before you rely on it:** this has been compiled and tested in simulation, but not yet run on a real board. The first start on yours is the real test of the screen, touch, microphones and speaker. See "If something goes wrong" below.

## Talking to Sheila

| Control | What it does |
|---|---|
| **BOOT button** or **Talk on the screen** | Hold it while you speak and let go when you're done. Or tap once to start and again to stop |
| **PWR button** | Tap once to start talking and again to stop. On battery, press it for about a second to switch on. Hold for 2 seconds to switch off: when the screen says so, let go, and the power goes (on USB power it restarts instead) |

Sheila only listens between those presses. Press while she's speaking to interrupt her.

**Fixed in 2.0.1:** on battery, holding PWR to switch off restarted the board instead, and a quick press didn't always switch it on.

**New in 2.0:** Sheila appears on the conversation screen whenever she talks. She waves, blinks, and moves her mouth with the sound of her voice. While she's there she covers the Talk button, so press her to interrupt.

After 5 idle minutes the screen turns off and the connection closes. Press a button or touch the screen to wake her, and she'll check your voice again.

## Put it on the board

You need Python 3.10 or later, a USB-C cable that carries data, and `outputs.json` from the backend deployment. You don't need to install ESP-IDF.

```bash
cd sheila-firmware
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt
python flash.py ../sheila-backend/outputs.json
```

On its first start, the firmware makes a security key inside the chip to encrypt your Wi-Fi password and sign-in. **This permanently uses one of the chip's six key slots.** You can still put any other firmware on the board later. `flash.py` asks before it goes ahead.

If it can't find the board, put it in download mode: hold BOOT, press and release RESET, then release BOOT.

### Updating from version 1

Run the same `flash.py` command. Your Wi-Fi, sign-in and touch set-up are kept, and no second key slot is used, although it asks the question again. The backend doesn't change.

## First start

1. **Tap the three yellow rings** to line up the touch screen. If the picture is upside down, press BOOT.
2. **Choose your Wi-Fi.** The board only supports 2.4 GHz, and not networks that ask for a user name, such as most workplace and university Wi-Fi.
3. **Sign in** with your user name, password and authenticator code.
4. **Read the numbers aloud**: three sets if you're enrolling, otherwise one.
5. **Tap a model**, then hold BOOT and ask away.

### Enrol your voice on this device

If you enrolled on your laptop, do it again here, because the microphones sound different. Run this from the backend folder before you sign in on the device:

```bash
python tools/users.py reenrol yourname
```

## If something goes wrong

To see what the board is doing:

```bash
python flash.py --log
```

| Problem | Try this |
|---|---|
| Screen stays dark | Press RESET, then look at the log |
| `I/O expander not answering` or `audio chips not answering` in the log | Unplug USB and the battery for 10 seconds |
| Taps land in the wrong place | Settings (the gear), then "Line up the touch screen". If you can't reach Settings, run the erase command below |
| No sound | Turn up the volume with + on the conversation screen, and check that a speaker is plugged into the board's speaker socket |
| "Too short" when reading the numbers | Keep holding until you've read all eight |
| Your voice is refused | Re-enrol on the device. If it continues, check the scores as in step 8 of the backend guide |
| "Couldn't reach Sheila" | Check that `python tools/sign_in.py yourname` works from the same Wi-Fi |

To erase the Wi-Fi, sign-in and touch set-up, use "Erase everything" in Settings, or:

```bash
python -m esptool --chip esp32s3 erase-region 0x9000 0x6000
```

## Security

- The password is never stored. Wi-Fi details and the sign-in token are encrypted with the key inside the chip, which can't be read out.
- Someone with the device in hand could still install altered firmware that uses that key. Stopping that needs Secure Boot and flash encryption, which can't be undone, so they aren't turned on. If the device is lost, sign the user out:

  ```bash
  aws cognito-idp admin-user-global-sign-out --user-pool-id POOL_ID --username yourname
  ```

## Changing the firmware

The source is in `main/`. `app.c` runs the whole journey, `board.c` has the pins and `face.c` moves Sheila's face.

Her pictures come from `art/sheila.png`. `art/make_sheila.py` draws the mouth shapes, closed eyes and wave, and writes `main/sheila_art.c`. If you change the picture, update the positions at the top of that script.

```bash
# with ESP-IDF 5.5 installed and active
idf.py build
mkdir -p mybuild && cp build/bootloader/bootloader.bin build/partition_table/partition-table.bin build/sheila.bin mybuild/
python flash.py ../sheila-backend/outputs.json --app mybuild
```

`host_tests/run.sh` tests the sign-in maths, Sheila's face, the screens and the full journey on a computer.

Third-party code in the build: ESP-IDF, `esp_websocket_client` and `esp_codec_dev` (Apache 2.0), and LVGL (MIT). `components/esp_codec_dev` is a trimmed copy of the one in Waveshare's examples for this board.
