# ELRS Backpack (`backpack`)

The goggles and an ExpressLRS radio talk over the goggles' own Wi-Fi: nothing to plug in, nothing to change on the
radio or on other receivers.

```
radio (TX backpack) ))) ESP-NOW ))) goggles' Wi-Fi ─► backpack ─► Analog FPV: channel, recording, text
                    (((         (((                ◄─ backpack ◄─ goggles' IMU (core.hub): head tracking
```

Status: **beta.** On goggles (firmware 01.00.1600), with a RadioMaster TX16S MKII and Nomad, head tracking and the
channel change work; the recording needs an Analog FPV that takes the request, which none published does yet. The
Wi-Fi changes hands with DJI's own and with the published Network mod (0.3.2) and back, also when both start at once
(see [Sharing the Wi-Fi](#sharing-the-wi-fi-with-network-and-dji)). Not yet checked: long bursts of OSD lines, a power cycle.

## Using it

1. Install the mod. For the channel and REC also the Analog FPV mod: the channel works with any version; the recording
   needs one that reads `rec-toggle` in its data folder, which the published one (0.9.0) does not yet.
2. Give it the radio's ExpressLRS bind phrase in the tinkerglass web app (or with `tg config`): the goggles show
   text settings but have no keyboard to type one.
3. The mod listens while the goggles' own Wi-Fi and the Network mod are off: when one of them starts, it steps aside,
   and it listens again once they stop.
4. **More > tinkerglass > Mods > ELRS Backpack**: on. Home shows whether it is listening.

| On the radio | On the goggles |
|---|---|
| VTX Administrator > **Send VTx** | The analog channel changes. With analog off it is kept for the next time |
| The DVR switch | Analog FPV is asked to start or stop recording, while analog is on. **Its published versions do not take this yet**: support is pending in [tinkerglass-mod-analog#10](https://github.com/tinkerglass-org/tinkerglass-mod-analog/pull/10), and until then nothing is recorded. Home and the log say only that the request was passed on. A "stop" the radio did not start is ignored: it says one as it boots |
| ExpressLRS OSD messages | Text from a race timer's ExpressLRS backpack (lap times and the like; Backpack's `Timer_main.cpp`), not from the radio: no published Analog FPV shows it |

Channels outside 5470 to 5969 MHz (band L1 to L4) are refused: the goggles' radio does not take them.

**Analog FPV from radio** on the mod's page: `All` (default) lets the radio do all three, `Off` none, `Custom`
shows a switch for each.

## At power-on

The mod remembers how it was left: on when the goggles were switched off, it is on again as soon as their UI runs; off,
it stays off. There is nothing to set. tinkerglass has to start at power-on too (the web app's **Start automatically at
power-on**, or `tg boot on`). Only switching the mod on or off changes what it remembers, not a crash, a reload of the
UI or the end of a session.

If its last start failed, crashed or took the goggles down before it listened, it is not started again by itself: Home
says **Not started**, and switching it on tries again. The same goes for goggles switched off in the few seconds a
start takes.

A library in the UI (`preload/autostart.c`) only leaves core.menu a launch request, and nothing while the mod was left
off; the program decides. Both files are in the mod's data directory: `last-state`, and `starting` while a start is
under way.

## Head tracking

The goggles send the head's movement to the radio as ExpressLRS's own head trackers do (`module_base.cpp`: pan, roll,
tilt), so a radio set up for those works as it is, with DJI digital as with analog. HDZero's Goggle 1 and 2 send pan,
tilt, roll: coming from those, swap TR2 and TR3.

| On the radio (ExpressLRS Lua > Backpack) | |
|---|---|
| **HT Enable** | a switch (AUX): on, the goggles recenter and send; off, they stop. `On`: always, recenter from the goggles |
| **HT Start Channel** | `EdgeTX`: the trainer inputs TR1 to TR3 for the mixer; or the AUX channels from there |

Scale, reverse and limit the axes in the radio's mixer. The angles go as ExpressLRS's head trackers send them: -180
to 180 degrees over the whole channel; pan higher to the right, tilt higher looking down, roll higher with the right
ear down; all three relative to where the head looked when it was recentered. (Pan and tilt went the other way round in
0.2.0.)

### Radio setup

Only what is particular to this mod; the rest is as for any ExpressLRS head tracker.

- **ExpressLRS Lua > Backpack**: **HT Enable** (`On`, or the AUX channel and direction that turn it on; each time it
  turns on, the goggles recenter) and **HT Start Channel** (`EdgeTX` for the trainer inputs, or the first AUX channel
  the three axes replace).
- **AUXn is channel n+4** (AUX1 = CH5, AUX5 = CH9), as ExpressLRS counts them (`AUX1 = 4`, zero-based, in its
  `common.h`).
- With `EdgeTX`: **Model Setup > Trainer**, **Mode** `Master/CRSF`. The axes arrive as **TR1** pan, **TR2** roll,
  **TR3** tilt.
- **OSD messages** in the same Lua folder belong to a race timer's backpack, which sends text to the pilot's UID; the
  radio sends none, so without a timer it does nothing here (see OSD messages below).

On the goggles: **Mods > ELRS Backpack**, the **Head tracking** setting (on by default) and **Recenter** (straight
ahead is where you look now). Home says **Head tracking** while it sends.

If Home stays on **Waiting**, with the mod on and the bind phrase set:

1. Move the radio's HT switch off and on (with **HT Enable** on `On`: set it to `Off`, then `On`).
2. Press **Bind** in the ExpressLRS Lua, propellers off, then turn the radio off and on. The radio's backpack has a bind
   phrase of its own; Bind gives it the module's. ExpressLRS 3.x does this only with the receiver on and connected.
3. A backpack flashed with another phrase ignores Bind: flash the TX backpack again with the right one.

A change of **Telemetry** in the same Lua folder also restarts the radio's backpack, which forgets the HT switch: move it
again, or turn the radio off and on.

If Home says **Head tracking** but the channels do not move, the link works: check **HT Start Channel** and the trainer
mode above. With an AUX start channel the module replaces the channels after the radio, so the radio's own channel
monitor does not show them.

Nothing is sent unless the radio's HT switch is on. When the goggles' motion sensor is quiet for 200 ms or the mod is
switched off, the sending stops: it never repeats an old position. The radio lets go of the
channels a second after the last one. The motion sensor runs only while head tracking is sent.

As it starts listening, the mod asks the radio's backpack for what it keeps (`MSP_ELRS_REQU_VTX_PKT`): the state of
the HT switch, which the radio sends only when it changes, and the last VTx channel, which analog then takes as if
Send VTx was pressed.

The ask and its answer are ExpressLRS's own: what a VRx backpack sends as it starts (`RequestVTXPacket` in
`Vrx_main.cpp`, Backpack 1.5.9) and what the TX backpack answers, its last VTx and HT packets (`SendCachedMSP` in
`Tx_main.cpp`). As a VRx, the mod asks once a second until it is answered, and then no more; it asks once again each
time the HT switch goes on. A radio not heard after ten asks is asked every ten seconds, until it is. The radio
sends a change of the switch once, without a repeat: should that one frame be lost, move the switch again, as with
any ExpressLRS receiver. A channel in an answer that is the radio's last one is
not taken again, so a channel chosen on the goggles since stays.

The same asks find how to reach the radio's backpack. Every ExpressLRS backpack sends to the UID, and so does the mod
first, but TX backpacks do not all take the same frames: one tried on an ESP32 took both ways, and reports say some
take only frames to the UID and others only frames to everyone. The radio answers an ask as soon as it holds a state,
which it does once its HT switch has been sent: an answer says that way works. Two asks go to the UID, then one to
everyone, and so on; head tracking goes the way that was answered, and the log says which. The way is kept
for the UID in `addressing` in the mod's data folder and used from the start next time, while the asks try the UID
first again.

Without the Analog FPV mod, head tracking works alone: the channel, REC and OSD have nobody to ask and do nothing.

## OSD messages

A sender of OSD messages (a race timer's backpack) has to reach the goggles as the radio does: ESP-NOW to the bind
phrase's UID, from that UID as its address, on channel 1, at an ordinary rate. ExpressLRS's Long Range rate is a
modulation of Espressif's that the goggles' chip does not receive.

The messages are MSP `0x00B6` with DisplayPort's subcommands: clear (`2`), write (`3`: row, column, attribute,
text) and draw (`4`), on a grid of 50 by 18, plain ASCII; the attribute is ignored. Text that no draw follows within
half a second is shown anyway. The chip has few buffers: after a first message the mod reads them every 5 ms, but a
long burst of lines sent back to back may still lose some.

## How it hears the radio

The Wi-Fi chip receives ESP-NOW frames (vendor action frames) and acknowledges them, but its firmware hands none to
Linux in any mode. They stay in the chip's receive buffers, so the mod:

1. loads a copy of DJI's Wi-Fi driver with its logging turned off: the log level (at DJI's it writes three kernel
   lines per command and the goggles keep the kernel log on flash), and the two `netdev_info` calls of the send path,
   which log every frame sent whatever the level, made no-ops (see below); gives the interface the bind phrase's UID
   as its address and holds channel 1 as a hidden access point: its beacon has no name, it announces WPA2 and nothing
   on the goggles runs the handshake, so nobody can join it. It is there because Linux sends ESP-NOW (vendor action
   frames) only from an access point whose address is the frame's BSSID; the kernel stops it if the mod dies;
2. sends to the radio's backpack from the UID to the UID, as other backpacks do: an ESP8285 backpack (the one built
   into a Radiomaster Boxer, say) has only the UID as its ESP-NOW peer and does not hear a frame to everyone. To
   everyone only when the asks above found that the radio takes nothing else;
3. reads the receive buffers about 30 times a second with the driver's factory command that reads a register, which
   takes any address, and keeps the new ESP-NOW frames from that UID to that UID.

The buffers' places are those of firmware 01.00.1600 (`contract.json`); the mod does not start on a driver of another
size or with another log level word. While it listens the Wi-Fi driver logs nothing, its errors included. Only those
places are read: a read past the chip's memory crashes its firmware until the driver is loaded again. The command that
writes registers is never used.

Turning the mod off unloads the copy and puts DJI's driver back if it was loaded; if another Wi-Fi runs on the copy by
then, that happens once it stops (see [the keeper](#the-keeper)). A reboot does the same. While it listens the
goggles' Wi-Fi is taken.

ESP-NOW proves nothing about its sender, here as for any ExpressLRS backpack: someone in range who knows the bind
phrase, or takes the radio's address off the air, can send the same commands.

## Sharing the Wi-Fi with Network and DJI

What the mod relies on in the Network mod, and what it does should a later Network change it, is in one file,
`src/netmod.h`. With Network 0.3.2: while the mod swaps the driver and brings its access point up or down, it holds
Network's own state lock (`network.state.lock`, documented in Network's README), which Network's `up` waits for before
it publishes its state and touches the radio. A Network started meanwhile waits that second or so, then finds the
radio handed over. A thread of the mod watches (inotify) for Network's state file, for DJI's software starting
its Wi-Fi, and for `hostapd` or `wpa_supplicant` being run, apart from the listening, which can wait seconds on the chip. Then it gives the radio
back at once and without unloading anything: it stops sending and its access point, and, while no `hostapd` or
`wpa_supplicant` runs yet, makes the interface a station again with its own address. Network then comes up on the copy
of the driver, which differs from DJI's only in logging less. Once another Wi-Fi has had the radio, the mod listens
again only after 12 seconds with nobody holding it. Where Network is not installed, nothing of this is needed and
nothing is created. If its state file or lock ever change, `hostapd` and `wpa_supplicant` still tell that a Wi-Fi runs.

Another Wi-Fi's start is noticed as it happens. Its end is not yet: the mod, and the keeper below, ask every 3 seconds
whether anybody still holds the Wi-Fi, and the 12 seconds count from the last time somebody did. So listening again
takes up to about 15 seconds. The events that tell the end (the holder's process ending, Network's state file going
away) are not used yet; the 12 seconds are there because DJI's software does not say whether its Wi-Fi is off or about
to start again.

### The keeper

One process answers for giving the radio back: the keeper (`backpack-keeper`, the parent of the listening one). It
only waits, and normally ends together with the run it watches. Two cases need it:

- the mod is switched off while Network or DJI's Wi-Fi runs on the copy of the driver, which cannot be unloaded under
  it. The keeper stays until that Wi-Fi has been off for 12 seconds, puts DJI's driver back and ends;
- the run is killed or crashes, and leaves the interface with the UID as its address. The keeper gives everything back
  at once. If Network is already starting, it gives back the address first, before Network's `hostapd` runs, and the
  driver after Network stops.

Switching the mod on again meanwhile takes over the copy, and the old keeper ends. At the end of the session it makes a
last try for 2 seconds.

DJI's software writes the interface's address to `/data/misc/wifi/wifimac.txt` before it does anything else to start its
Wi-Fi: the mod hands the radio over then, half a second before DJI's `hostapd` runs, and that finds the interface with
its own address. A `hostapd` or `wpa_supplicant` that somebody else runs is seen as its file is opened: the mod stops its
access point in time for it to start, but it keeps the UID as its address. Where one of these cannot be watched, the
mod looks every 100 ms instead; its log says which.

What giving the radio back needs (the interface's own address, whether DJI's driver was loaded) is kept in
`radio.restore` beside the lock, for that boot. If the keeper is killed as well, the next switch on or off of the mod
goes on from there: on, it takes the copy still loaded as it is; off, it gives the radio back. If even that fails,
restart the goggles before using another Wi-Fi.

## What it changes, and what was tried

- **DJI's Wi-Fi driver, only in a copy, five words**: its log level (a data word), and the two `netdev_info` calls of
  `sprdwl_cfg80211_mgmt_tx` and `sprdwl_report_mgmt_tx_status` made no-ops (each call's instruction a `NOP`, and its
  relocation `R_AARCH64_NONE`, so that the kernel's loader does not write the call back). The copy is made only when the
  file has the expected size and each of the five words its expected value, so another firmware's driver is never
  changed; the offsets and values are in `contract.json`.
- **DJI's file is only read.** The copy is made in memory (`memfd_create`); only where a policy does not let a driver be
  loaded from there, in a file in the mod's run directory, removed once loaded.
- **The Wi-Fi chip's memory is only read**, through the driver's factory register command: the receive buffers listed in
  `contract.json` and nothing else, never the command that writes.
- **Another Wi-Fi goes first.** The mod does not start while a `hostapd` or `wpa_supplicant` runs or the Network mod's
  link is up or coming up, nor for 12 s after, and it gives the radio back when one starts: see
  [Sharing the Wi-Fi](#sharing-the-wi-fi-with-network-and-dji), and [the keeper](#the-keeper) for what is given back
  when. A reboot restores DJI's driver whatever happened.
- **Its lock**, `radio.lock` in its run directory, is held while it has the radio, and holds the boot's id while the
  driver is the copy, for a Network mod that looks at it; the published one does not.
- **One file of DJI's folder**: `/data/misc/wifi/wifi_board_config.ini`, which the driver reads as it loads, is created
  from DJI's board file when it is missing, as the Network mod does.

Tried on the authors' goggles (firmware 01.00.1600):

- with a RadioMaster radio: head tracking, its switch flipped ten times, Recenter, the radio switched off and on, Send
  VTx; the Network mod's hotspot, a home Wi-Fi joined with it, and DJI's own Wi-Fi from the menu with a phone on it, each
  started while the mod listened, which then listened again after they were off;
- with an ESP32 in the radio's place: the handovers with the Network mod many times, DJI's start replayed from its
  script, the run and its keeper killed, a reload of the UI with the mod left on, left off, killed, and while another
  Wi-Fi was on;
- with earlier versions: the recording and a race timer's OSD messages (0.1.x).

Not tried: a power-off with the mod left on, long bursts of OSD lines, and, since 0.2.0, the recording and the OSD
messages. Host tests: `test/`.

## Build and test

Put this folder under `mods-external/` of a tinkerglass checkout (see the platform's `docs/dev.md`, "Local mod
checkouts"), then:

```sh
./tg dev build --experimental
npx tsx --test mods-external/backpack/test/*.test.ts
./tg dev push backpack                 # RAM install; a reboot undoes it
```

The platform's `docs/safety.md` lists what every mod may touch; this mod's own rule is the first paragraph above.
