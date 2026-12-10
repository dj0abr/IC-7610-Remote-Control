# IC-7610 Remote Control

[🇩🇪 Deutsch](RAEDME_de.md)

### Web-based remote control for the Icom IC-7610 with a Raspberry Pi 4

![Raspberry Pi 4 connections](pics/rpi4conn_en.png)

## The IC-7610 in your browser

An SSB signal appears on the waterfall. Click it, fine-tune it in the zoom view, and reply using PTT in the browser. Your IC-7610 stays in the shack while you operate from your PC, tablet, or smartphone at home on your LAN or away via a VPN.

- See the entire band at a glance. The Raspberry Pi uses I/Q data from the IC-7610 to generate two spectrum and waterfall displays. The full-band view shows where there’s activity. The zoom view shows the details around your receive frequency.
- Tune SSB by ear. **Demodulation runs directly on the Pi**. Adjustable receive filters, noise reduction, and an automatic notch filter help you hear voices through interference.
- **Operate FT4 and FT8 directly in the browser**. Click a decoded CQ call, complete the QSO, and record it in the ADIF logbook, all from the same interface. **WSJT-X isn’t required.**

<img src="pics/ft8.png" alt="Built-in FT8 operation" width="500">

## Features

- Uses I/Q data from the IC-7610 for the waterfall displays and demodulators
- High-quality RX audio filters, noise reduction, and automatic notch filtering
- Built-in FT4 and FT8 operation without additional software
- Built-in RTTY operation without additional software
- Built-in SSTV operation without additional software
- Two spectrum and waterfall displays for a wide view and precise tuning
- Browser interface for PCs, tablets, and smartphones
- Fully remote QSO operation in SSB, FT4, and FT8
- Operation at home or over the internet

![Web interface showing the full-band and zoom waterfalls in SSB mode](pics/ssb.png)

## Installation

The USB/IQ bridge requires a Raspberry Pi with USB 3.0 and [Raspberry Pi OS (64-bit)](https://www.raspberrypi.com/software/operating-systems/). The controller can run on the same Pi or on a separate Linux computer. Set up the [connections](#connections) first.

On Raspberry Pi OS, Debian, or Ubuntu, clone the repository with these commands.

```bash
sudo apt update
sudo apt install -y git ca-certificates
git clone https://github.com/dj0abr/IC-7610-Remote-Control.git "$HOME/kmcontrol"
cd "$HOME/kmcontrol"
```

| Script | Target system | Installs |
| --- | --- | --- |
| `./install_all.sh` | Raspberry Pi | USB/IQ bridge, backend, and web interface on the same device |
| `./install_bridge.sh` | Raspberry Pi | USB/IQ bridge on TCP port `50010` |
| `./install_controller.sh` | Linux computer | Backend and web interface for a bridge running separately |

The scripts install their dependencies using `apt`. The controller also supports `dnf`, `pacman`, and `zypper` on distributions whose package repositories provide the required [build dependencies](controller/README.md#backend-und-webgui). On other Linux systems, the installer uses the existing toolchain and libraries. It uses `sudo` when needed for system-wide installation.

The controller installers look for a local libft8multi source tree at `../libft8multi` and `../../ft8/libft8multi` relative to the project directory. If neither exists, they download the pinned libft8multi 0.3.6 commit from GitHub and build it locally. Set `LIBFT8MULTI_SOURCE_DIR` to use a different source tree or `LIBFT8MULTI_ROOT` to use an existing libft8multi installation at version 0.3.3 or later. Version 0.3.5 adds wrapping of parallel TX offsets to 300 Hz. Version 0.3.6 adds automatic CQ and directed-call replies at 0 dB or better. [libft8multi on GitHub](https://github.com/dj0abr/libft8multi)

The bridge installers download the FTDI driver directly from FTDI when needed. You can also set `KMCONTROL_FTDI_ARCHIVE` to point to an existing ARMv8 driver archive.

On systems running systemd, the installers set up the services and enable them at startup. When installing the controller, they prompt for the IC-7610 network credentials as needed. You can also set `KMCONTROL_ICOM_USER` and `KMCONTROL_ICOM_PASSWORD` beforehand. On Linux systems without a running systemd instance, `install_controller.sh` installs the programs for manual startup and prints the commands to run them.

When you install everything on one Pi, the backend automatically connects to the local bridge. If you install them separately, you can run `KMCONTROL_PI_HOST=192.168.10.140 ./install_controller.sh` with your Pi’s IP address or enter the address later in the web interface under **Setup**. Set `KMCONTROL_LISTEN_IP` to override the automatically selected local IPv4 address if needed. When the installation finishes, the installers display the bridge address or the web address on port `8086`, as applicable.

## Local access at home

On your home network, you can operate the IC-7610 directly from a browser on your PC, tablet, or smartphone.

Open [http://192.168.10.140:8086/](http://192.168.10.140:8086/) and replace the example IP with your Pi’s address. When switching devices, close the previous browser tab first to free up the control session.

## Access over the internet

When you’re away from home, connect to your home network over a VPN and open the web interface at the same address.

If your VPN requires port forwarding, forward the VPN service’s port on your home router. Keep web port `8086` closed on the router because the radio controls on that port are accessible without signing in.

## Connections

The IC-7610 is controlled over Ethernet. The I/Q data for reception and the waterfall displays reaches the Pi over USB.

- **IC-7610**. Connect the radio to your home network over Ethernet. Its address is listed under **MENU → SET → Network → IP Address**. In the **Network** menu, enable **Network Control** and configure credentials under **Network User1** or **Network User2**.
- **Raspberry Pi**. Connect the Pi to your home network. Find its IP address in your router’s DHCP device list or by running `hostname -I` on the Pi. Reserve the Pi’s IP address on the router so it stays the same after a restart. The Pi can then run without a monitor, keyboard, or mouse.
- **USB 3.0**. Connect the rear USB 3.0 port on the IC-7610 to a blue USB 3.0 port on the Pi using a USB 3.0 cable. USB 2.0 cannot keep up with the I/Q data stream.

## Basic settings

Under **Setup**, select the radio and audio devices for the web interface.

Enter the **IC-7610 IP address**. The installation script has already set the Pi’s address. Under **Output device** and **Input device**, select the speakers or headphones and the microphone on the device running your browser. If you only see **System default**, use the corresponding button to grant access to the devices.

On the IC-7610, open **MENU → SET → Connectors → MOD Input**. Set **DATA OFF MOD** to **LAN** for voice and **DATA1 MOD** to **LAN** for FT4, FT8, RTTY and SSTV. Turn **Split** off for transmit.

## Turn on audio

Click **Turn audio on** in the top right to start receive audio and enable the microphone. Grant microphone access when the browser prompts you.

When accessing the Pi’s IP address over HTTP, the browser needs an exception to allow microphone access. In Chrome or Chromium, open the following address, enter your Pi’s web address, set the option to **Enabled**, and restart the browser.

```text
chrome://flags/#unsafely-treat-insecure-origin-as-secure
```

```text
http://192.168.10.140:8086
```

With HTTPS or `localhost`, granting microphone access when prompted is enough. [Chromium documentation](https://www.chromium.org/Home/chromium-security/deprecating-powerful-features-on-insecure-origins/)

## A typical SSB QSO

Use the Fullband waterfall to find a signal and the Zoom waterfall to fine-tune it. Use the PTT button below the waterfalls to transmit.

1. Under **Receive**, select the band and the appropriate sideband. Click in the **Fullband** waterfall for coarse tuning and in the **Zoom** waterfall for fine-tuning.
2. Under **Setup → PTT mode**, choose **Hold** or **Toggle**. In **Hold** mode, transmission ends when you release PTT. In **Toggle** mode, it ends when you press PTT again or after five minutes.
3. Set the **RF power**, press **PTT**, and speak into the microphone. You can also use the **Space bar** when the cursor is outside an input field.

You can enable the **TX compressor** under **Setup**. Use the **Filter** menu to adjust the receive bandwidth, noise reduction, and notch filter.

## RTTY reception and transmission

Select **RTTY** under **Receive view** to decode 45.45 baud ITA2 with a 170 Hz shift. Tune MAIN until the two traces in the audio waterfall match the Mark and Space markers at 1000 and 830 Hz. Use the buttons, mouse wheel or arrow keys on the waterfall to tune in 10 Hz steps. **Reverse** swaps the two tones and is remembered by the browser.

Use **Start** to type and send live from the TX text field or **Send preset** to send a saved message. The transmitter sends ITA2 LTRS diddles while waiting for input. **Stop** interrupts transmission. Enter **§** to finish after the queued text. **Presets** stores five messages and both callsigns in the browser. The TX level and Reverse setting apply to the transmission when it starts.

## SSTV operation

Select **SSTV** under **Receive view** to open the send and receive images and the audio waterfall. All six modes are available for both reception and transmission. The **RX mode** and **TX mode** controls can be set independently.

| Mode | Image size | Approximate airtime including the mode header |
| --- | --- | ---: |
| Martin 1 | 320 × 256 | 1 min 55 s |
| Martin 2 | 320 × 256 | 59 s |
| Scottie 1 | 320 × 256 | 1 min 51 s |
| Scottie 2 | 320 × 256 | 1 min 12 s |
| Robot 36 | 320 × 240 | 37 s |
| Robot 72 | 320 × 240 | 1 min 13 s |

### Receiving an image

1. Tune **MAIN** to the signal and select the sideband used by the sending station. Leave **RX mode** on **Auto** to detect the mode from the header.
2. Use the waterfall controls, mouse wheel, or arrow keys to fine-tune in 10 Hz steps. The waterfall marks the 1200 Hz sync tone and the 1500–2300 Hz image tones.
3. Watch the image fill in line by line. If you tune in after the header, you can select the mode manually and receive the remainder as a partial image. Decoding also works with browser audio turned off.

### Sending an image

1. Choose **TX mode** before preparing the image. Drop a file onto the TX preview or click the preview to select one. The preview fits the image to the selected mode. Use **Edit image** to place callsigns, a locator, or one of five reusable text fields.
2. For TX, the IC-7610 must confirm the MAIN frequency and the selected sideband with DATA1 active. Turn off Split and set `DATA1 MOD` to `LAN`. Adjust **TX level** for the SSTV audio and **RF power** for the radio's output.
3. Click **Start**. After the upload and SSTV header, a white line follows the image rows as the radio sends them. Click **Stop** to interrupt the transmission.

[Controller and protocol details (German)](controller/README.md#sstv)

## FT4 and FT8 operation

In FT4 and FT8, the zoom waterfall gives way to a view with decoded messages and a separate audio waterfall. The radio automatically tunes to the standard frequency for the band.

1. Under **Receive view**, select **FT4/FT8** and choose the desired **Mode**. Enter your **Own callsign** and **QTH-Locator**. Synchronize the backend computer’s clock to keep the time slots aligned.
2. Click **Call CQ** to call CQ once, or click a decoded CQ line to start a QSO. Under **Auto mode**, select **Call CQ** to repeat your CQ call or **Answer CQ and directed calls** to respond automatically.

[Details on FT operation and the ADIF logbook (German)](controller/README.md#ft4-und-ft8)
